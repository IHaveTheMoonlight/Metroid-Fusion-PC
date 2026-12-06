// mf_difficulty_select.cpp - the Japanese file select's Difficulty window on
// the US file select (see mf_difficulty_select.h).
//
// The Japanese game opens a small window beside START/COPY/ERASE when an
// empty file is started: "Difficulty", then Easy / Normal / Hard with an
// arrow. It is the same frame sprites as the START panel (tiles 0xC0-0xE7,
// OBJ palette row 10; identical in the US VRAM and palette) and a text layer
// on BG0. The US file select keeps BG0 set up for its copy/erase prompts but
// hidden while the START panel is open, and asks its VBlank handler to show or
// hide it through gNonGameplayRam+0x11 (1 shows BG0, 2 hides it).
//
// FileSelectInput is hooked on entry. When this frame's A/START would start a
// new file (the state 2 and state 3 paths that lead to state 5), the press is
// swallowed and the window opens: BG0 rows 11-18 map columns 13-28 to the
// copy/erase prompt tiles 0x240-0x2BF (blank while the START panel is up),
// the text is lettered there with the cartridge's own font, and the frame and
// arrow sprites go in front of the frame's sprites before ResetFreeOam. While
// it is open every press is taken from gChangedInput; A/START picks the
// difficulty, closes the window and hands the game the A press, so the game
// starts the file exactly as before. B closes it and returns to the panel.
// What the window covered (BG0 map rows and tiles) is put back on close.
// Sounds are the file select's own, played by calling SoundPlay with a return
// trap in the header's logo data.

#include "mf_difficulty_select.h"

#include "gba_bus.h"
#include "launcher_rom_font.h"
#include "mod_function_hooks.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>

extern "C" unsigned long long g_runtime_state_epoch;

namespace {

constexpr uint32_t kFileSelectInput = 0x0809EAB0;     // push {r4-r7, lr}
constexpr uint32_t kDrawAllOamReset = 0x080A1230;     // FileSelectDrawAllOam: bl ResetFreeOam
constexpr uint32_t kSoundPlay = 0x0800270C;
constexpr uint32_t kSoundTrap = 0x08000070;           // header logo data, never executed

constexpr uint32_t gOamData = 0x03000DE8;
constexpr uint32_t gChangedInput = 0x030011EC;
constexpr uint32_t gNextOamSlot = 0x030011EE;
constexpr uint32_t gNonGameplayRam = 0x03001484;      // the file select's struct
constexpr uint32_t kFsState = gNonGameplayRam + 0x0A; // s16
constexpr uint32_t kFsSlot = gNonGameplayRam + 0x0D;
constexpr uint32_t kFsAction = gNonGameplayRam + 0x0E;   // START / COPY / ERASE cursor
constexpr uint32_t kFsDispcnt = gNonGameplayRam + 0x11;  // VBlank: 1 show BG0, 2 hide BG0
constexpr uint32_t kFileInfo = 0x03000B94;               // 3 x 0x14 bytes

constexpr uint16_t kKeyA = 1, kKeyB = 2, kKeyStart = 8, kKeyUp = 0x40, kKeyDown = 0x80;

// BG0: char block 2 (0x06008000), map 0x0600F000 in the START panel states.
constexpr uint32_t kBg0Map = 0x0600F000;
constexpr uint32_t kBgChars = 0x06008000;
constexpr int kRow0 = 11, kRows = 8;       // y 88-151
constexpr int kCol0 = 13, kCols = 16;      // x 104-231
constexpr uint16_t kFirstTile = 0x240;     // kRows * kCols tiles from here
constexpr uint16_t kBlankTile = 0x2FF;
constexpr uint32_t kMapBytes = kRows * 32 * 2;
constexpr uint32_t kTileBytes = kRows * kCols * 32;

constexpr uint16_t kSndMove = 0x1F9, kSndOpen = 0x1FB, kSndClose = 0x1FD;

// The Japanese file select's window sprites (attr0, attr1, attr2), frame
// first; the arrow's y is 104 + 16 * choice.
constexpr uint16_t kFrame[][3] = {
    {0x4080, 0xC04D, 0xA4E0}, {0x4080, 0xD0AC, 0xA4E0}, {0x4051, 0xE04D, 0xA4E0},
    {0x4051, 0xF0AC, 0xA4E0}, {0x4068, 0xC04D, 0xA4C0}, {0x4068, 0xD0AC, 0xA4C0},
    {0x0051, 0xA08D, 0xA4E4}, {0x4070, 0x808D, 0xA4C1}, {0x0080, 0x808D, 0xA4E4},
};
constexpr uint16_t kArrow[3] = {0x8000, 0x006D, 0x3152};
constexpr uint16_t kPanelArrow = 0x3152, kPanelArrowIdle = 0x3154;  // tile 0x152/0x154, row 3
constexpr int kSprites = static_cast<int>(std::size(kFrame)) + 1;

constexpr const char* kTitle = "Difficulty";
constexpr const char* kChoices[] = {"Easy", "Normal", "Hard"};

bool g_registered = false;
bool g_enabled = false;
int g_default = 1;             // where the arrow starts
MfDifficultyChosen g_chosen = nullptr;
bool g_open = false;
int g_choice = 1;
bool g_pass = false;           // FileSelectInput re-entered after a sound
bool g_in_sound = false;
ArmCpuState g_saved{};
unsigned long long g_epoch = ~0ull;
uint8_t g_map_backup[kMapBytes];
uint8_t g_tile_backup[kTileBytes];

// Font, from the ROM.
uint8_t g_glyph[0x60][16][16];  // ASCII 0x20-0x7F
uint8_t g_width[0x60];
bool g_font_ok = false;

uint8_t* ptr(uint32_t addr, uint32_t len = 1) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus) return nullptr;
    auto in = [&](uint32_t base, uint32_t size) { return addr >= base && addr - base + len <= size; };
    if (in(0x03000000u, 0x8000u)) return bus->iwram_ptr() + (addr - 0x03000000u);
    if (in(0x06000000u, 0x18000u)) return bus->vram_ptr() + (addr - 0x06000000u);
    return nullptr;
}
uint8_t r8(uint32_t a) { const uint8_t* p = ptr(a); return p ? *p : 0; }
uint16_t r16(uint32_t a) {
    uint16_t v = 0;
    if (const uint8_t* p = ptr(a, 2)) std::memcpy(&v, p, 2);
    return v;
}
void w8(uint32_t a, uint8_t v) { if (uint8_t* p = ptr(a)) *p = v; }
void w16(uint32_t a, uint16_t v) { if (uint8_t* p = ptr(a, 2)) std::memcpy(p, &v, 2); }

uint16_t rom16(const uint8_t* rom, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    return off + 2 <= size ? static_cast<uint16_t>(rom[off] | (rom[off + 1] << 8)) : 0;
}
uint32_t rom32(const uint8_t* rom, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    uint32_t v = 0;
    if (off + 4 <= size) std::memcpy(&v, rom + off, 4);
    return v;
}

int glyph_code(int c) {  // ASCII -> game character code (data/text.tbl)
    if (c < 0x40) return c + 0x20;
    if (c < 0x60) return c + 0x40;
    return c + 0x60;
}

void read_font(const uint8_t* rom, std::size_t size) {
    g_font_ok = false;
    const std::size_t font = lng_rom_font_locate(rom, size, kLngFusionFontPointers,
                                                 static_cast<int>(std::size(kLngFusionFontPointers)),
                                                 0x682FAC);
    std::size_t widths = 0x576234;
    const uint32_t at = rom32(rom, size, 0x08079130);  // GetCharacterWidth's pool word
    if (at >= 0x08000000u && at - 0x08000000u + 0x100 <= size) widths = at - 0x08000000u;
    if (!font || font + 0xE0 * 32 + 0x400 + 64 > size || widths + 0x100 > size) return;
    auto tile = [&](const uint8_t* t, int ox, int oy, uint8_t (*out)[16]) {
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) {
                const uint8_t b = t[y * 4 + x / 2];
                out[oy + y][ox + x] = (x & 1) ? (b >> 4) : (b & 15);
            }
    };
    for (int c = 0x20; c < 0x80; ++c) {
        const int code = glyph_code(c);
        const int w = std::clamp<int>(rom[widths + code], 0, 16);
        g_width[c - 0x20] = static_cast<uint8_t>(w);
        std::memset(g_glyph[c - 0x20], 0, sizeof(g_glyph[0]));
        const uint8_t* t = rom + font + code * 32;
        tile(t, 0, 0, g_glyph[c - 0x20]);
        tile(t + 0x400, 0, 8, g_glyph[c - 0x20]);
        if (w > 8) {
            tile(t + 32, 8, 0, g_glyph[c - 0x20]);
            tile(t + 0x400 + 32, 8, 8, g_glyph[c - 0x20]);
        }
    }
    g_font_ok = true;
}

// One pixel of the window's text layer (screen coordinates).
void put_pixel(int x, int y, uint8_t v) {
    const int col = x / 8 - kCol0, row = y / 8 - kRow0;
    if (col < 0 || col >= kCols || row < 0 || row >= kRows) return;
    const uint32_t tile = kFirstTile + row * kCols + col;
    uint8_t* p = ptr(kBgChars + tile * 32 + (y & 7) * 4 + (x & 7) / 2);
    if (!p) return;
    *p = (x & 1) ? static_cast<uint8_t>((*p & 0x0F) | (v << 4)) : static_cast<uint8_t>((*p & 0xF0) | v);
}

void letter(int x, int y, const char* text) {
    for (; *text; ++text) {
        const int c = static_cast<unsigned char>(*text);
        if (c < 0x20 || c >= 0x80) continue;
        const int w = g_width[c - 0x20];
        for (int gy = 0; gy < 16; ++gy)
            for (int gx = 0; gx < std::min(w, 16); ++gx)
                if (const uint8_t v = g_glyph[c - 0x20][gy][gx]) put_pixel(x + gx, y + gy, v);
        x += w;
    }
}

bool draw_window() {
    uint8_t* map = ptr(kBg0Map + kRow0 * 64, kMapBytes);
    uint8_t* tiles = ptr(kBgChars + kFirstTile * 32u, kTileBytes);
    if (!map || !tiles) return false;
    std::memcpy(g_map_backup, map, kMapBytes);
    std::memcpy(g_tile_backup, tiles, kTileBytes);
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < 32; ++c) {
            const bool ours = c >= kCol0 && c < kCol0 + kCols;
            const uint16_t e = ours ? static_cast<uint16_t>(kFirstTile + r * kCols + (c - kCol0)) : kBlankTile;
            std::memcpy(map + (r * 32 + c) * 2, &e, 2);
        }
    std::memset(tiles, 0, kTileBytes);
    letter(104, 88, kTitle);
    for (int i = 0; i < 3; ++i) letter(120, 104 + 16 * i, kChoices[i]);
    w8(kFsDispcnt, 1);
    return true;
}

void restore_window() {
    if (uint8_t* map = ptr(kBg0Map + kRow0 * 64, kMapBytes)) std::memcpy(map, g_map_backup, kMapBytes);
    if (uint8_t* tiles = ptr(kBgChars + kFirstTile * 32u, kTileBytes))
        std::memcpy(tiles, g_tile_backup, kTileBytes);
    w8(kFsDispcnt, 2);
}

// This frame's press starts a new file (FileSelectInput states 2 and 3).
bool starts_new_file(uint16_t changed) {
    if ((changed & kKeyB) || !(changed & (kKeyA | kKeyStart))) return false;
    const uint8_t slot = r8(kFsSlot);
    if (slot > 2) return false;
    const uint32_t info = kFileInfo + slot * 0x14u;
    const int16_t state = static_cast<int16_t>(r16(kFsState));
    const bool flag10 = static_cast<int8_t>(r8(info + 0x10)) == 1;
    if (state == 2) return !flag10;
    if (state == 3)
        return r8(kFsAction) == 0 && r8(info) == 0 && !flag10 &&
               static_cast<int8_t>(r8(info + 0x11)) == 1;
    return false;
}

// Call SoundPlay(id) and come back to FileSelectInput's entry.
int play_sound(ArmCpuState* cpu, uint16_t id) {
    g_saved = *cpu;
    g_in_sound = true;
    cpu->R[0] = id;
    cpu->R[14] = kSoundTrap | 1u;
    cpu->R[15] = kSoundPlay;
    return 1;
}

int on_sound_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!g_in_sound || !cpu) return 0;
    g_in_sound = false;
    std::memcpy(cpu->R, g_saved.R, sizeof(cpu->R));
    cpu->cpsr = g_saved.cpsr;
    cpu->R[15] = kFileSelectInput;
    g_pass = true;
    return 1;
}

int on_file_select_input(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu) return 0;
    if (g_pass) {
        g_pass = false;
        return 0;
    }
    if (g_epoch != g_runtime_state_epoch) {  // a save state: its VRAM, no window
        g_epoch = g_runtime_state_epoch;
        g_open = false;
    }
    const uint16_t changed = r16(gChangedInput);
    if (!g_open) {
        if (!g_enabled || !g_font_ok || !starts_new_file(changed)) return 0;
        w16(gChangedInput, 0);
        g_choice = g_default;
        if (!draw_window()) return 0;
        g_open = true;
        return play_sound(cpu, kSndOpen);
    }
    w16(gChangedInput, 0);
    if (static_cast<int16_t>(r16(kFsState)) != 2 && static_cast<int16_t>(r16(kFsState)) != 3) {
        g_open = false;  // something else moved the menu on
        restore_window();
        return 0;
    }
    if (changed & kKeyB) {
        g_open = false;
        restore_window();
        return play_sound(cpu, kSndClose);
    }
    if (changed & (kKeyA | kKeyStart)) {
        g_open = false;
        restore_window();
        g_default = g_choice;
        if (g_chosen) g_chosen(g_choice);
        w16(gChangedInput, kKeyA);  // the game starts the file (and plays its sound)
        return 0;
    }
    if ((changed & kKeyUp) && g_choice > 0) {
        --g_choice;
        return play_sound(cpu, kSndMove);
    }
    if ((changed & kKeyDown) && g_choice < 2) {
        ++g_choice;
        return play_sound(cpu, kSndMove);
    }
    return 0;
}

// FileSelectDrawAllOam, before ResetFreeOam: the window's sprites go first
// (in front), and the panel's arrow turns to its idle outline.
int on_draw_all_oam(uint32_t, int, ArmCpuState*) {
    if (!g_open) return 0;
    const int count = std::min<int>(r8(gNextOamSlot), 128);
    uint8_t* oam = ptr(gOamData, 128 * 8);
    if (!oam || count + kSprites > 128) return 0;
    for (int i = 0; i < count; ++i) {
        uint16_t a2;
        std::memcpy(&a2, oam + i * 8 + 4, 2);
        if (a2 == kPanelArrow) {
            a2 = kPanelArrowIdle;
            std::memcpy(oam + i * 8 + 4, &a2, 2);
        }
    }
    std::memmove(oam + kSprites * 8, oam, static_cast<std::size_t>(count) * 8);
    auto put = [&](int i, uint16_t a0, uint16_t a1, uint16_t a2) {
        const uint16_t a[4] = {a0, a1, a2, 0};
        std::memcpy(oam + i * 8, a, 6);  // keep the affine word
    };
    put(0, static_cast<uint16_t>(kArrow[0] | (104 + 16 * g_choice)), kArrow[1], kArrow[2]);
    for (int i = 0; i < kSprites - 1; ++i) put(i + 1, kFrame[i][0], kFrame[i][1], kFrame[i][2]);
    w8(gNextOamSlot, static_cast<uint8_t>(count + kSprites));
    return 0;
}

}  // namespace

void mf_difficulty_select_init(const std::uint8_t* rom, std::size_t size, int default_choice,
                               MfDifficultyChosen chosen) {
    g_enabled = false;
    g_open = g_pass = g_in_sound = false;
    g_epoch = ~0ull;
    if (g_registered) gba_mod_set_function_hook_enabled("mf-difficulty-select", 0);
    g_default = std::clamp(default_choice, 0, 2);
    g_chosen = chosen;
    if (!rom) return;
    // The US file select (and hacks built on it): the code and pool words the
    // window relies on.
    const bool layout =
        rom16(rom, size, kFileSelectInput) == 0xB5F0 &&
        rom32(rom, size, 0x0809EAD4) == gNonGameplayRam &&
        rom32(rom, size, 0x0809EB8C) == gChangedInput &&
        rom16(rom, size, 0x080A1208) == 0xB570 &&
        rom32(rom, size, 0x080A1240) == gNonGameplayRam &&
        rom32(rom, size, 0x080A1244) == gNextOamSlot &&
        (rom16(rom, size, kDrawAllOamReset) & 0xF800) == 0xF000 &&
        (rom16(rom, size, kSoundPlay) & 0xFE00) == 0xB400 &&
        rom16(rom, size, kSoundTrap) != 0;
    if (!layout) {
        std::fprintf(stderr, "difficulty: file select not recognized; no Difficulty window\n");
        return;
    }
    read_font(rom, size);
    if (!g_font_ok) {
        std::fprintf(stderr, "difficulty: no font for the Difficulty window\n");
        return;
    }
    if (!g_registered) {
        gba_mod_register_function_entry_plugin("mf-difficulty-select", kFileSelectInput, 1,
                                               &on_file_select_input);
        gba_mod_register_function_entry_plugin("mf-difficulty-select", kDrawAllOamReset, 1,
                                               &on_draw_all_oam);
        gba_mod_register_function_entry_plugin("mf-difficulty-select", kSoundTrap, 1, &on_sound_trap);
        g_registered = true;
    }
    g_enabled = true;
    gba_mod_set_function_hook_enabled("mf-difficulty-select", 1);
}

void mf_difficulty_select_disable() {
    g_enabled = false;
    if (g_registered && !g_open && !g_in_sound) gba_mod_set_function_hook_enabled("mf-difficulty-select", 0);
}
