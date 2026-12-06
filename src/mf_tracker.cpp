// mf_tracker.cpp - optional item tracker window (see mf_tracker.h).
//
// Everything drawn comes from the player's ROM: the text is the game's own
// message font, and on randomizer (MARS) ROMs every item, keycard, tank and
// Infant Metroid is the animated pickup graphic the randomizer shows in the
// game. The retail ROM has no pictures for most upgrades, so there the items
// are listed by name in the game font. Pixels are scaled by whole numbers.

#include "mf_tracker.h"

#include "launcher_ini.h"
#include "launcher_rom_font.h"
#include "recomp_runtime_ui.h"

#include <SDL.h>

#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

extern "C" uint8_t bus_read_u8(uint32_t addr);
extern "C" uint16_t bus_read_u16(uint32_t addr);

namespace {

// ---- Guest layout (Metroid Fusion USA; MARS keeps it) -----------------------
constexpr std::uint32_t kGameMode = 0x03000BDE;   // gMainGameMode (s16)
constexpr std::uint32_t kEquipment = 0x03001310;  // gEquipment
// MARS: the upgrades collected so far, whether or not they are switched on in
// the pause screen (beams, missiles/bombs, suit/misc, Infant Metroids).
constexpr std::uint32_t kMarsPermanent = 0x0300003B;

// gMainGameMode values whose equipment is the loaded file's.
bool mode_has_file(int mode) {
    switch (mode) {
        case 1:   // in game
        case 3:   // map / pause screen
        case 4:   // cutscene
        case 5:   // SA-X close-up
        case 8:   // game over
        case 9:   // ending
        case 11:  // credits
            return true;
        default:
            return false;
    }
}

// Equipment bits (include/constants/samus.h).
enum : std::uint8_t {
    kCharge = 1 << 0, kWide = 1 << 1, kPlasma = 1 << 2, kWave = 1 << 3, kIceBeam = 1 << 4,
};
enum : std::uint8_t {
    kMissiles = 1 << 0, kSuper = 1 << 1, kIceMissiles = 1 << 2, kDiffusion = 1 << 3,
    kBombs = 1 << 4, kPowerBombs = 1 << 5,
};
enum : std::uint8_t {
    kHiJump = 1 << 0, kSpeed = 1 << 1, kSpaceJump = 1 << 2, kScrew = 1 << 3,
    kVaria = 1 << 4, kGravity = 1 << 5, kMorph = 1 << 6,
};

// MARS pickup graphics (UpgradeSprite in mars-fusion-asm inc/enums.inc).
enum Sprite : int {
    kSprMissiles = 2, kSprMorph = 3, kSprCharge = 4, kSprLevel1 = 5, kSprBombs = 6,
    kSprHiJump = 7, kSprSpeed = 8, kSprLevel2 = 9, kSprSuper = 10, kSprVaria = 11,
    kSprLevel3 = 12, kSprIceMissiles = 13, kSprWide = 14, kSprPowerBombs = 15,
    kSprSpaceJump = 16, kSprPlasma = 17, kSprGravity = 18, kSprLevel4 = 19,
    kSprDiffusion = 20, kSprWave = 21, kSprScrew = 22, kSprIceBeam = 23,
    kSprMissileTank = 24, kSprEnergyTank = 25, kSprPowerBombTank = 26,
    kSprInfantMetroid = 30, kSpriteCount = 31,
};

// ---- ROM facts and graphics ---------------------------------------------------
struct RomInfo {
    bool supported = false;   // USA layout
    bool mars = false;        // MARS randomizer patch present
    int metroids_total = 0, metroids_required = 0;
    int start_energy = 99, start_missiles = 10, start_pbs = 10;
    std::uint8_t start_weapons = 0;
    int inc_missile_tank = 5, inc_energy_tank = 100, inc_pb_tank = 2;
    int inc_missile_data = 0, inc_pb_data = 0;
    // Tanks placed in the seed (MARS item locations); -1 when unknown.
    int total_energy_tanks = -1, total_missile_tanks = -1, total_pb_tanks = -1;
};
RomInfo g_rom;

// Game font: ASCII 0x20-0x7F, one 16x16 cell each in a 16x6 atlas. Ink is
// white (tinted when drawn) and the outline dark, like the in-game text.
constexpr int kGlyphCols = 16, kGlyphRows = 6;
std::vector<std::uint8_t> g_font_rgba;     // RGBA, (16*16) x (6*16)
std::uint8_t g_glyph_width[96] = {};
// Pickup graphics: 4 animation frames per sprite in colour (rows 0-3) and
// dimmed (rows 4-7), 16x16 each.
std::vector<std::uint8_t> g_icon_rgba;     // RGBA, (31*16) x (8*16)

unsigned rd16(const std::uint8_t* p) { return p[0] | (p[1] << 8); }
std::uint32_t rd32(const std::uint8_t* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

// One 8x8 4bpp tile row-major into `out` (stride in pixels).
void decode_tile(const std::uint8_t* t, std::uint8_t* out, int stride) {
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; x += 2) {
            const std::uint8_t b = t[y * 4 + x / 2];
            out[y * stride + x] = b & 15;
            out[y * stride + x + 1] = b >> 4;
        }
}

int glyph_code(int c) {   // ASCII -> game character code (data/text.tbl)
    if (c < 0x40) return c + 0x20;
    if (c < 0x60) return c + 0x40;
    return c + 0x60;
}

void read_font(const std::uint8_t* rom, std::size_t size) {
    // DrawCharacter: glyph tiles at 0x08682FAC + code*32 (right half +32 when
    // wider than 8, bottom half +0x400); GetCharacterWidth: 0x08576234[code].
    // Romhacks restyle or move both, so follow the game's own pointers.
    const std::size_t kFont = lng_rom_font_locate(rom, size, kLngFusionFontPointers,
                                                  static_cast<int>(std::size(kLngFusionFontPointers)),
                                                  0x682FAC);
    std::size_t kWidths = 0x576234;
    constexpr std::size_t kWidthsLiteral = 0x079130;  // GetCharacterWidth's pool word
    if (kWidthsLiteral + 4 <= size) {
        std::uint32_t at = 0;
        std::memcpy(&at, rom + kWidthsLiteral, 4);
        if (at >= 0x08000000u && at - 0x08000000u + 0x100 <= size) kWidths = at - 0x08000000u;
    }
    if (!kFont || kFont + 0xE0 * 32 + 0x400 + 64 > size || kWidths + 0x100 > size) return;
    const int aw = kGlyphCols * 16, ah = kGlyphRows * 16;
    g_font_rgba.assign(static_cast<std::size_t>(aw) * ah * 4, 0);
    for (int c = 0x20; c < 0x80; ++c) {
        const int code = glyph_code(c);
        const int w = std::clamp<int>(rom[kWidths + code], 0, 16);
        g_glyph_width[c - 0x20] = static_cast<std::uint8_t>(w);
        std::uint8_t px[16 * 16] = {};
        const std::uint8_t* t = rom + kFont + code * 32;
        decode_tile(t, px, 16);
        decode_tile(t + 0x400, px + 8 * 16, 16);
        if (w > 8) {
            decode_tile(t + 32, px + 8, 16);
            decode_tile(t + 0x400 + 32, px + 8 * 16 + 8, 16);
        }
        const int cx = ((c - 0x20) % kGlyphCols) * 16, cy = ((c - 0x20) / kGlyphCols) * 16;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < (w > 8 ? 16 : 8); ++x) {
                const std::uint8_t v = px[y * 16 + x];
                if (!v) continue;
                std::uint8_t* o = &g_font_rgba[((cy + y) * aw + cx + x) * 4];
                if (v == 3) { o[0] = 6; o[1] = 10; o[2] = 20; o[3] = 255; }   // outline
                else { o[0] = o[1] = o[2] = 255; o[3] = 255; }               // ink
            }
    }
}

// One icon pixel (BGR555), in colour and as the dark "not collected" copy.
void put_icon_pixel(int sprite, int frame, int x, int y, unsigned c) {
    const int aw = kSpriteCount * 16;
    const int r = (c & 31) * 255 / 31, g = ((c >> 5) & 31) * 255 / 31, b = ((c >> 10) & 31) * 255 / 31;
    std::uint8_t* o = &g_icon_rgba[((frame * 16 + y) * aw + sprite * 16 + x) * 4];
    o[0] = static_cast<std::uint8_t>(r);
    o[1] = static_cast<std::uint8_t>(g);
    o[2] = static_cast<std::uint8_t>(b);
    o[3] = 255;
    const int l = (r * 3 + g * 6 + b) / 10;
    std::uint8_t* d = &g_icon_rgba[(((4 + frame) * 16 + y) * aw + sprite * 16 + x) * 4];
    d[0] = static_cast<std::uint8_t>(18 + l * 22 / 100);
    d[1] = static_cast<std::uint8_t>(26 + l * 26 / 100);
    d[2] = static_cast<std::uint8_t>(40 + l * 34 / 100);
    d[3] = 255;
}

void read_icons(const std::uint8_t* rom, std::size_t size) {
    // LoadTankGfx's literal pool ends {..., TankTiles, 0x06004A00, 0x80000040}.
    static const std::uint8_t kPool[] = {0x00, 0x4A, 0x00, 0x06, 0x40, 0x00, 0x00, 0x80};
    const std::uint8_t* end = rom + size;
    const std::uint8_t* hit = std::search(rom + 4, end, std::begin(kPool), std::end(kPool));
    if (hit == end) return;
    const std::uint32_t tiles_ptr = rd32(hit - 4);
    if (tiles_ptr < 0x08000000u || tiles_ptr - 0x08000000u + kSpriteCount * 512u > size) return;
    const std::uint8_t* tiles = rom + (tiles_ptr - 0x08000000u);
    // TankPalettes: which of the two palettes each sprite uses.
    static const std::uint8_t kPalSig[] = {0, 1, 0, 0, 0, 1, 0, 0, 1, 1, 1, 0, 1, 0, 0, 0,
                                           0, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    const std::uint8_t* pal_sel = std::search(rom, end, std::begin(kPalSig), std::end(kPalSig));
    if (pal_sel == end) return;
    // Palette 0: the common BG palette's first row; palette 1: MARS's tank
    // palette, written into row 13 of tileset 08's palette.
    const std::uint8_t* pals[2] = {rom + 0x40805C, rom + 0x46F134 + 13 * 32};
    const int aw = kSpriteCount * 16, ah = 8 * 16;
    g_icon_rgba.assign(static_cast<std::size_t>(aw) * ah * 4, 0);
    for (int s = 0; s < kSpriteCount; ++s) {
        const std::uint8_t* pal = pals[pal_sel[s] ? 1 : 0];
        for (int f = 0; f < 4; ++f) {
            std::uint8_t px[16 * 16];
            const std::uint8_t* frame = tiles + s * 512 + f * 128;
            decode_tile(frame, px, 16);
            decode_tile(frame + 32, px + 8, 16);
            decode_tile(frame + 64, px + 8 * 16, 16);
            decode_tile(frame + 96, px + 8 * 16 + 8, 16);
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x)
                    if (px[y * 16 + x]) put_icon_pixel(s, f, x, y, rd16(pal + px[y * 16 + x] * 2));
        }
    }
}

void read_rom(const std::uint8_t* rom, std::size_t size) {
    g_rom = RomInfo{};
    g_font_rgba.clear();
    g_icon_rgba.clear();
    if (!rom || size < 0x800000 || std::memcmp(rom + 0xAC, "AMTE", 4) != 0) return;
    g_rom.supported = true;
    read_font(rom, size);
    // MARS keeps a table of patcher pointers at 0x7FF000 (0xFF padding in the
    // retail ROM): minor/major locations, tank increments, metroid counts...
    auto rom_ptr = [&](std::uint32_t at) -> std::size_t {
        const std::uint32_t p = rd32(rom + at);
        if (p < 0x08000000u || p >= 0x08000000u + size) return 0;
        return p - 0x08000000u;
    };
    const std::size_t tank_inc = rom_ptr(0x7FF00C);
    const std::size_t metroids = rom_ptr(0x7FF010);
    if (rom_ptr(0x7FF000) && rom_ptr(0x7FF008) && tank_inc && metroids &&
        tank_inc + 10 <= size && metroids + 2 <= size) {
        g_rom.mars = true;
        g_rom.metroids_total = rom[metroids];
        g_rom.metroids_required = rom[metroids + 1];
        g_rom.inc_missile_tank = rd16(rom + tank_inc);
        g_rom.inc_energy_tank = rd16(rom + tank_inc + 2);
        g_rom.inc_pb_tank = rd16(rom + tank_inc + 4);
        g_rom.inc_missile_data = rd16(rom + tank_inc + 6);
        g_rom.inc_pb_data = rd16(rom + tank_inc + 8);
        const std::uint8_t* start = rom + 0x28D2AC;  // starting equipment
        g_rom.start_energy = rd16(start + 2);
        g_rom.start_missiles = rd16(start + 6);
        g_rom.start_pbs = start[9];
        g_rom.start_weapons = start[0xB];
        // Tanks placed in the seed: minor locations (16 bytes each, upgrade
        // at +5) and major locations (4 bytes each, upgrade first).
        const std::size_t minors = rom_ptr(0x7FF004), majors = rom_ptr(0x7FF008);
        constexpr int kMinors = 103, kMajors = 23;   // inc/structs.inc
        if (minors && majors && minors + kMinors * 16 <= size && majors + kMajors * 4 <= size) {
            int count[3] = {};
            auto add = [&](std::uint8_t upgrade) {
                if (upgrade >= 24 && upgrade <= 26) ++count[upgrade - 24];  // Missile, Energy, PB tank
            };
            for (int i = 0; i < kMinors; ++i) add(rom[minors + i * 16 + 5]);
            for (int i = 0; i < kMajors; ++i) add(rom[majors + i * 4]);
            g_rom.total_missile_tanks = count[0];
            g_rom.total_energy_tanks = count[1];
            g_rom.total_pb_tanks = count[2];
        }
        read_icons(rom, size);
    }
}

// ---- What the file has --------------------------------------------------------
struct Progress {
    bool valid = false;
    std::uint8_t beams = 0, weapons = 0, suit = 0;
    std::uint8_t security = 0;   // bit n = level n unlocked
    int max_energy = 0, max_missiles = 0, max_pbs = 0;
    int metroids = 0;
    bool operator==(const Progress&) const = default;
};

Progress read_progress() {
    Progress p;
    const int mode = static_cast<std::int16_t>(bus_read_u16(kGameMode));
    if (!mode_has_file(mode)) return p;
    p.valid = true;
    p.max_energy = bus_read_u16(kEquipment + 2);
    p.max_missiles = bus_read_u16(kEquipment + 6);
    p.max_pbs = bus_read_u8(kEquipment + 9);
    p.beams = bus_read_u8(kEquipment + 0xA);
    p.weapons = bus_read_u8(kEquipment + 0xB);
    p.suit = bus_read_u8(kEquipment + 0xC) & 0x7F;  // not the SA-X suit bit
    const std::uint8_t level = bus_read_u8(kEquipment + 0xD);
    if (g_rom.mars) {
        p.security = level;  // MARS: one bit per level
        p.beams |= bus_read_u8(kMarsPermanent);
        p.weapons |= bus_read_u8(kMarsPermanent + 1);
        p.suit |= bus_read_u8(kMarsPermanent + 2) & 0x7F;
        p.metroids = bus_read_u8(kMarsPermanent + 3);
    } else if (level <= 4) {
        p.security = static_cast<std::uint8_t>((2u << level) - 1u);  // levels 0..n
    }
    return p;
}

// ---- Settings ---------------------------------------------------------------
std::string g_config_path;
bool g_supported = false;     // solo run with a known ROM layout
bool g_want_open = false;
bool g_on_top = false;
bool g_still = false;         // item_tracker_still: no icon animation
int g_saved_x = SDL_WINDOWPOS_UNDEFINED, g_saved_y = SDL_WINDOWPOS_UNDEFINED;
int g_saved_w = 0, g_saved_h = 0;

std::string read_setting(const char* key) {
    std::ifstream file(g_config_path);
    std::string line;
    bool in_section = false;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) line.erase(0, 3);
        if (!line.empty() && line[0] == '[') {
            in_section = line == "[MetroidFusion]";
            continue;
        }
        if (!in_section) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        while (!k.empty() && k.back() == ' ') k.pop_back();
        while (!v.empty() && v.front() == ' ') v.erase(0, 1);
        if (k == key) return v;
    }
    return {};
}

void write_setting(const char* key, const std::string& value) {
    if (!g_config_path.empty())
        launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", key, value.c_str());
}

// ---- Window -------------------------------------------------------------------
SDL_Window* g_window = nullptr;
SDL_Renderer* g_renderer = nullptr;
SDL_Texture* g_font_tex = nullptr;
SDL_Texture* g_icon_tex = nullptr;
ImGuiContext* g_imgui = nullptr;
Uint32 g_window_id = 0;
Uint32 g_last_render = 0;
Uint32 g_geometry_dirty_at = 0;   // ms of the last move/resize not yet saved
int g_redraw_frames = 2;          // frames still to draw after an input event
Progress g_shown;                 // last progress read
Progress g_last_valid;            // last progress read from a loaded file
bool g_ever_valid = false;
bool g_menu_open = false;         // right-click menu
float g_menu_x = 0, g_menu_y = 0;  // layout units

struct ContextScope {
    ImGuiContext* prev;
    explicit ContextScope(ImGuiContext* ctx) : prev(ImGui::GetCurrentContext()) {
        ImGui::SetCurrentContext(ctx);
    }
    ~ContextScope() { ImGui::SetCurrentContext(prev); }
};

bool rect_on_screen(int x, int y, int w, int h) {
    for (int i = 0; i < SDL_GetNumVideoDisplays(); ++i) {
        SDL_Rect d;
        if (SDL_GetDisplayUsableBounds(i, &d) != 0) continue;
        // At least a 64x32 corner of the title bar area must be visible.
        if (x + w - 64 > d.x && x + 64 < d.x + d.w && y + 32 > d.y && y < d.y + d.h - 32)
            return true;
    }
    return false;
}

void save_geometry() {
    if (!g_window) return;
    int x, y, w, h;
    SDL_GetWindowPosition(g_window, &x, &y);
    SDL_GetWindowSize(g_window, &w, &h);
    if (w <= 0 || h <= 0) return;
    g_saved_x = x, g_saved_y = y, g_saved_w = w, g_saved_h = h;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%d,%d,%d,%d", x, y, w, h);
    write_setting("item_tracker_window", buf);
    g_geometry_dirty_at = 0;
}

void close_window() {
    if (!g_window) return;
    if (g_geometry_dirty_at) save_geometry();
    if (g_imgui) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(g_imgui);
        ImGui_ImplSDLRenderer2_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext(g_imgui);
        ImGui::SetCurrentContext(prev == g_imgui ? nullptr : prev);
    }
    g_imgui = nullptr;
    if (g_font_tex) SDL_DestroyTexture(g_font_tex);
    if (g_icon_tex) SDL_DestroyTexture(g_icon_tex);
    g_font_tex = g_icon_tex = nullptr;
    if (g_renderer) SDL_DestroyRenderer(g_renderer);
    SDL_DestroyWindow(g_window);
    g_renderer = nullptr;
    g_window = nullptr;
    g_window_id = 0;
    g_menu_open = false;
}

SDL_Texture* make_texture(const std::vector<std::uint8_t>& rgba, int w, int h) {
    if (rgba.empty()) return nullptr;
    SDL_Texture* t = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ABGR8888,
                                       SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t) return nullptr;
    SDL_UpdateTexture(t, nullptr, rgba.data(), w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
#if SDL_VERSION_ATLEAST(2, 0, 12)
    SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest);   // crisp pixels
#endif
    return t;
}

// Layout size in game pixels (whole-number scaled to the window).
constexpr int kLayoutW = 176;
constexpr int kMargin = 8;

int layout_height();

void open_window() {
    // Default: beside the game window, three game pixels per layout pixel.
    SDL_Window* game = SDL_GetKeyboardFocus();
    int display = game ? SDL_GetWindowDisplayIndex(game) : 0;
    if (display < 0) display = 0;
    int w = kLayoutW * 2, h = layout_height() * 2;
    int x = SDL_WINDOWPOS_CENTERED_DISPLAY(display), y = SDL_WINDOWPOS_CENTERED_DISPLAY(display);
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(display, &usable) == 0) {
        if (kLayoutW * 3 + 40 < usable.w && layout_height() * 3 + 80 < usable.h)
            w = kLayoutW * 3, h = layout_height() * 3;
        if (game) {
            int gx, gy, gw, gh;
            SDL_GetWindowPosition(game, &gx, &gy);
            SDL_GetWindowSize(game, &gw, &gh);
            if (gx + gw + 12 + w <= usable.x + usable.w) x = gx + gw + 12;
            else if (gx - 12 - w >= usable.x) x = gx - 12 - w;
            else x = usable.x + usable.w - w - 24;
            y = std::clamp(gy, usable.y + 32, std::max(usable.y + 32, usable.y + usable.h - h));
        }
    }
    if (g_saved_w > 0 && g_saved_h > 0 &&
        rect_on_screen(g_saved_x, g_saved_y, g_saved_w, g_saved_h)) {
        x = g_saved_x, y = g_saved_y, w = g_saved_w, h = g_saved_h;
    }
    // Showing the window must not take focus away from the game.
    SDL_SetHint(SDL_HINT_WINDOW_NO_ACTIVATION_WHEN_SHOWN, "1");
    Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_HIDDEN;
    if (g_on_top) flags |= SDL_WINDOW_ALWAYS_ON_TOP;
    g_window = SDL_CreateWindow("Item Tracker - Metroid Fusion", x, y, w, h, flags);
    if (!g_window) {
        std::fprintf(stderr, "item tracker: SDL_CreateWindow failed: %s\n", SDL_GetError());
        g_want_open = false;
        return;
    }
    SDL_SetWindowMinimumSize(g_window, kLayoutW, layout_height());
    g_window_id = SDL_GetWindowID(g_window);
    g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_ACCELERATED);
    if (!g_renderer) g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_SOFTWARE);
    if (!g_renderer) {
        std::fprintf(stderr, "item tracker: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(g_window);
        g_window = nullptr;
        g_want_open = false;
        return;
    }
    g_font_tex = make_texture(g_font_rgba, kGlyphCols * 16, kGlyphRows * 16);
    g_icon_tex = make_texture(g_icon_rgba, kSpriteCount * 16, 8 * 16);
    ImGuiContext* prev = ImGui::GetCurrentContext();
    g_imgui = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_imgui);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    // The cursor is shared with the game window; leave it alone.
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.Fonts->AddFontDefault();
    ImGui_ImplSDL2_InitForSDLRenderer(g_window, g_renderer);
    ImGui_ImplSDLRenderer2_Init(g_renderer);
    ImGui::SetCurrentContext(prev);
    // Hidden test runs (GBARECOMP_TEST_HIDDEN) keep the tracker off screen too.
    const char* hidden = std::getenv("GBARECOMP_TEST_HIDDEN");
    if (!(hidden && hidden[0] && hidden[0] != '0')) {
        SDL_ShowWindow(g_window);
        if (game) SDL_RaiseWindow(game);
    }
    g_redraw_frames = 3;
    g_last_render = 0;
}

void set_open(bool open, bool persist) {
    g_want_open = open;
    if (persist) write_setting("item_tracker", open ? "1" : "0");
    if (!open) close_window();
}

// ---- Drawing ----------------------------------------------------------------
constexpr unsigned kBg = 0x060C18, kPanel = 0x0C1730, kLine = 0x1C3358;
constexpr unsigned kTitle = 0xF0F8FF, kHeader = 0x58E8FF, kMuted = 0x5A6E92, kGood = 0x60F088;

ImU32 rgb(unsigned hex, float a = 1.0f) {
    return IM_COL32((hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF,
                    static_cast<int>(a * 255.0f));
}

ImTextureID tex_id(SDL_Texture* t) {
    return static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(t));
}

// Draws in layout pixels; a null draw list only measures.
struct Canvas {
    ImDrawList* dl = nullptr;
    float k = 1.0f;          // window pixels per layout pixel (whole number)
    ImVec2 o{0, 0};
    ImVec2 mouse{-1e9f, -1e9f};   // mouse in layout pixels

    ImVec2 p(float x, float y) const { return ImVec2(o.x + x * k, o.y + y * k); }
    void fill(float x, float y, float w, float h, unsigned c, float a = 1.0f) const {
        if (dl) dl->AddRectFilled(p(x, y), p(x + w, y + h), rgb(c, a));
    }
    void frame(float x, float y, float w, float h, unsigned c) const {
        if (!dl) return;
        fill(x, y, w, 1, c);
        fill(x, y + h - 1, w, 1, c);
        fill(x, y, 1, h, c);
        fill(x + w - 1, y, 1, h, c);
    }
    bool hover(float x, float y, float w, float h) const {
        return mouse.x >= x && mouse.x < x + w && mouse.y >= y && mouse.y < y + h;
    }
};

// Game-font text. `y` is the top of the 16-pixel cell (ink rows 3-13).
int text_width(const char* s) {
    int w = 0;
    for (; *s; ++s) {
        const unsigned char c = static_cast<unsigned char>(*s);
        w += (c >= 0x20 && c < 0x80) ? g_glyph_width[c - 0x20] : 8;
    }
    return w;
}

void text(const Canvas& cv, float x, float y, const char* s, unsigned color, float a = 1.0f) {
    if (!cv.dl) return;
    if (!g_font_tex) {   // no font in this ROM: ImGui's, roughly in place
        cv.dl->AddText(nullptr, 11.0f * cv.k, cv.p(x, y + 3), rgb(color, a), s);
        return;
    }
    const float aw = kGlyphCols * 16.0f, ah = kGlyphRows * 16.0f;
    for (; *s; ++s) {
        const unsigned char c = static_cast<unsigned char>(*s);
        if (c < 0x20 || c >= 0x80) { x += 8; continue; }
        const int i = c - 0x20, w = g_glyph_width[i];
        if (c != ' ') {
            const float u = (i % kGlyphCols) * 16.0f, v = (i / kGlyphCols) * 16.0f;
            const float gw = w > 8 ? 16.0f : 8.0f;
            cv.dl->AddImage(tex_id(g_font_tex), cv.p(x, y), cv.p(x + gw, y + 16),
                            ImVec2(u / aw, v / ah), ImVec2((u + gw) / aw, (v + 16) / ah),
                            rgb(color, a));
        }
        x += w;
    }
}

// Word-wrapped text, at most `max_lines` lines of 13 pixels.
void wrapped(const Canvas& cv, float x, float y, const char* s, unsigned color, int max_lines,
             float a = 1.0f) {
    const float max_w = kLayoutW - kMargin - x;
    std::string line, word;
    int lines = 0;
    auto flush = [&] {
        if (lines < max_lines) text(cv, x, y + lines * 13.0f, line.c_str(), color, a);
        ++lines;
        line.clear();
    };
    for (const char* c = s;; ++c) {
        if (*c && *c != ' ') { word += *c; continue; }
        const std::string next = line.empty() ? word : line + " " + word;
        if (!line.empty() && text_width(next.c_str()) > max_w) {
            flush();
            line = word;
        } else {
            line = next;
        }
        word.clear();
        if (!*c) break;
    }
    if (!line.empty()) flush();
}

void icon(const Canvas& cv, float x, float y, int sprite, bool have, int frame) {
    if (!cv.dl || !g_icon_tex) return;
    const float aw = static_cast<float>(kSpriteCount) * 16.0f, ah = 8 * 16.0f;
    const float u = sprite * 16.0f, v = (have ? frame : 4) * 16.0f;
    cv.dl->AddImage(tex_id(g_icon_tex), cv.p(x, y), cv.p(x + 16, y + 16),
                    ImVec2(u / aw, v / ah), ImVec2((u + 16) / aw, (v + 16) / ah));
}

struct Entry { const char* name; const char* full; int sprite; bool have; };

std::string g_hover;   // name under the mouse, shown in the footer

float header(const Canvas& cv, float y, const char* title, const char* right = nullptr,
             unsigned right_color = kTitle) {
    text(cv, kMargin, y, title, kHeader);
    const int tw = text_width(title);
    float line_end = kLayoutW - kMargin;
    if (right) {
        const int rw = text_width(right);
        text(cv, kLayoutW - kMargin - rw, y, right, right_color);
        line_end -= rw + 4;
    }
    if (line_end > kMargin + tw + 4) cv.fill(kMargin + tw + 4, y + 9, line_end - kMargin - tw - 4, 1, kLine);
    return y + 16;
}

// A row of pickup icons (MARS) or names in the game font (retail).
float entries(const Canvas& cv, float y, const Entry* e, int n, int frame) {
    if (g_icon_tex) {
        y += 2;
        const float step = 20.0f;
        for (int i = 0; i < n; ++i) {
            const float x = kMargin + i * step;
            if (e[i].have) cv.fill(x - 2, y - 2, 20, 20, kPanel);
            icon(cv, x, y, e[i].sprite, e[i].have, frame);
            if (cv.hover(x - 2, y - 2, 20, 20))
                g_hover = std::string(e[i].full) + (e[i].have ? "" : " (missing)");
        }
        return y + 16 + 8;
    }
    float x = kMargin;
    for (int i = 0; i < n; ++i) {
        const int w = text_width(e[i].name);
        if (x + w > kLayoutW - kMargin) { x = kMargin; y += 13; }
        text(cv, x, y - 3, e[i].name, e[i].have ? kTitle : kMuted, e[i].have ? 1.0f : 0.8f);
        if (cv.hover(x, y, w, 12)) g_hover = std::string(e[i].full) + (e[i].have ? "" : " (missing)");
        x += w + 7;
    }
    return y + 13 + 6;
}

int tanks_of(int amount, int inc) {
    if (inc <= 0 || amount < 0 || amount % inc) return -1;
    return amount / inc;
}

// Lays out (and, with a draw list, draws) the tracker; returns its height.
float layout(const Canvas& cv, const Progress& p, bool live, int frame) {
    g_hover.clear();
    float y = 4;
    text(cv, kMargin, y, "Item Tracker", kTitle);
    // Only when the numbers are not live: before a file is loaded, or held
    // from the last file while on the title screen or in a demo.
    if (!live) {
        const char* status = p.valid ? "Paused" : "No save";
        text(cv, kLayoutW - kMargin - text_width(status), y, status, kMuted);
    }
    y += 15;
    cv.fill(kMargin, y, kLayoutW - 2 * kMargin, 1, kLine);
    y += 5;

    if (g_rom.mars && g_rom.metroids_total > 0) {
        char right[32];
        std::snprintf(right, sizeof(right), "%d/%d", p.metroids, g_rom.metroids_required);
        y = header(cv, y, "Infant Metroids", right,
                   p.metroids >= g_rom.metroids_required ? kGood : kTitle);
        const int n = std::min(g_rom.metroids_total, 32);
        const int per_row = 8;
        y += 2;
        for (int i = 0; i < n; ++i) {
            const float x = kMargin + (i % per_row) * 20.0f, yy = y + (i / per_row) * 20.0f;
            const bool have = i < p.metroids;
            if (g_icon_tex) {
                if (have) cv.fill(x - 2, yy - 2, 20, 20, kPanel);
                // First frame only: the rest of the animation squashes it.
                icon(cv, x, yy, kSprInfantMetroid, have, 0);
            }
            if (cv.hover(x - 2, yy - 2, 20, 20)) {
                char t[48];
                std::snprintf(t, sizeof(t), "Infant Metroid %d%s", i + 1, have ? "" : " (missing)");
                g_hover = t;
            }
        }
        y += ((n + per_row - 1) / per_row) * 20.0f + 4;
    }

    const Entry beams[] = {
        {"Charge", "Charge Beam", kSprCharge, (p.beams & kCharge) != 0},
        {"Wide", "Wide Beam", kSprWide, (p.beams & kWide) != 0},
        {"Plasma", "Plasma Beam", kSprPlasma, (p.beams & kPlasma) != 0},
        {"Wave", "Wave Beam", kSprWave, (p.beams & kWave) != 0},
        {"Ice", "Ice Beam", kSprIceBeam, (p.beams & kIceBeam) != 0},
    };
    y = header(cv, y, "Beams");
    y = entries(cv, y, beams, 5, frame);

    const Entry weapons[] = {
        {"Missiles", "Missiles", kSprMissiles, (p.weapons & kMissiles) != 0},
        {"Super", "Super Missiles", kSprSuper, (p.weapons & kSuper) != 0},
        {"Ice", "Ice Missiles", kSprIceMissiles, (p.weapons & kIceMissiles) != 0},
        {"Diffusion", "Diffusion Missiles", kSprDiffusion, (p.weapons & kDiffusion) != 0},
        {"Bombs", "Bombs", kSprBombs, (p.weapons & kBombs) != 0},
        {"P. Bombs", "Power Bombs", kSprPowerBombs, (p.weapons & kPowerBombs) != 0},
    };
    y = header(cv, y, "Missiles & Bombs");
    y = entries(cv, y, weapons, 6, frame);

    const Entry suit[] = {
        {"Morph", "Morph Ball", kSprMorph, (p.suit & kMorph) != 0},
        {"Hi-Jump", "Hi-Jump", kSprHiJump, (p.suit & kHiJump) != 0},
        {"Speed", "Speed Booster", kSprSpeed, (p.suit & kSpeed) != 0},
        {"Space", "Space Jump", kSprSpaceJump, (p.suit & kSpaceJump) != 0},
        {"Screw", "Screw Attack", kSprScrew, (p.suit & kScrew) != 0},
        {"Varia", "Varia Suit", kSprVaria, (p.suit & kVaria) != 0},
        {"Gravity", "Gravity Suit", kSprGravity, (p.suit & kGravity) != 0},
    };
    y = header(cv, y, "Suit & Movement");
    y = entries(cv, y, suit, 7, frame);

    const Entry keys[] = {
        {"L1", "Security Level 1 (Blue)", kSprLevel1, (p.security & 0x02) != 0},
        {"L2", "Security Level 2 (Green)", kSprLevel2, (p.security & 0x04) != 0},
        {"L3", "Security Level 3 (Yellow)", kSprLevel3, (p.security & 0x08) != 0},
        {"L4", "Security Level 4 (Red)", kSprLevel4, (p.security & 0x10) != 0},
    };
    y = header(cv, y, "Security");
    y = entries(cv, y, keys, 4, frame);

    // Capacity: tank icon, tanks found, and the maximum.
    y = header(cv, y, "Tanks");
    int e_tanks = tanks_of(p.max_energy - g_rom.start_energy, g_rom.inc_energy_tank);
    int m_tanks = -1, pb_tanks = -1;
    if (g_rom.mars) {
        const int m_data = (p.weapons & kMissiles) && !(g_rom.start_weapons & kMissiles)
                               ? g_rom.inc_missile_data : 0;
        const int pb_data = (p.weapons & kPowerBombs) && !(g_rom.start_weapons & kPowerBombs)
                                ? g_rom.inc_pb_data : 0;
        m_tanks = tanks_of(p.max_missiles - g_rom.start_missiles - m_data, g_rom.inc_missile_tank);
        pb_tanks = tanks_of(p.max_pbs - g_rom.start_pbs - pb_data, g_rom.inc_pb_tank);
    }
    struct Tank { const char* name; const char* capacity; int sprite; int tanks; int total; int max; };
    const Tank tanks[] = {
        {"Energy Tanks", "Energy", kSprEnergyTank, e_tanks, g_rom.total_energy_tanks, p.max_energy},
        {"Missile Tanks", "Missiles", kSprMissileTank, m_tanks, g_rom.total_missile_tanks, p.max_missiles},
        {"Power Bomb Tanks", "Power Bombs", kSprPowerBombTank, pb_tanks, g_rom.total_pb_tanks, p.max_pbs},
    };
    // One row each. MARS: tank icon, found / placed in the seed, and the
    // maximum. Retail: name and maximum.
    const float row_h = g_icon_tex ? 20.0f : 13.0f;
    for (int i = 0; i < 3; ++i) {
        const Tank& t = tanks[i];
        const float ry = y + i * row_h;
        const bool known = p.valid && t.tanks >= 0;
        char count[24], max[16];
        if (!known) std::snprintf(count, sizeof(count), t.total >= 0 ? "?/%d" : "?", t.total);
        else if (t.total >= 0) std::snprintf(count, sizeof(count), "%d/%d", t.tanks, t.total);
        else std::snprintf(count, sizeof(count), "%d", t.tanks);
        std::snprintf(max, sizeof(max), "%d", t.max);
        const char* max_text = p.valid ? max : "--";
        if (g_icon_tex) {
            if (known && t.tanks > 0) cv.fill(kMargin - 2, ry, 20, 20, kPanel);
            icon(cv, kMargin, ry + 2, t.sprite, known && t.tanks > 0, frame);
            const bool all = known && t.total > 0 && t.tanks >= t.total;
            text(cv, kMargin + 24, ry + 1, count, all ? kGood : known ? kTitle : kMuted);
            text(cv, kLayoutW - kMargin - text_width(max_text), ry + 1, max_text, kMuted);
        } else {
            text(cv, kMargin, ry - 3, t.capacity, kMuted);
            text(cv, kLayoutW - kMargin - text_width(max_text), ry - 3, max_text, kTitle);
        }
        if (cv.hover(kMargin - 2, ry, kLayoutW - 2 * kMargin + 2, row_h)) {
            char h[96];
            if (known && t.total >= 0)
                std::snprintf(h, sizeof(h), "%s: %d of %d found, max %d", t.name, t.tanks, t.total, t.max);
            else if (known)
                std::snprintf(h, sizeof(h), "%s: %d found, max %d", t.name, t.tanks, t.max);
            else
                std::snprintf(h, sizeof(h), "%s: max %d", t.name, t.max);
            g_hover = h;
        }
    }
    y += 3 * row_h + 3;

    // Footer (two lines): what the mouse is over.
    cv.fill(kMargin, y, kLayoutW - 2 * kMargin, 1, kLine);
    y += 3;
    if (!g_hover.empty()) wrapped(cv, kMargin, y, g_hover.c_str(), kTitle, 2);
    else wrapped(cv, kMargin, y, "Right-click for options", kMuted, 2, 0.7f);
    return y + 13 + 16;
}

int layout_height() {
    const Canvas measure;
    const Progress p = g_ever_valid ? g_last_valid : g_shown;
    std::string keep = g_hover;
    const int h = static_cast<int>(std::ceil(layout(measure, p, g_shown.valid, 0)));
    g_hover = keep;
    return h;
}

void set_still(bool still) {
    g_still = still;
    write_setting("item_tracker_still", still ? "1" : "0");
    g_redraw_frames = std::max(g_redraw_frames, 2);
}

// Right-click menu, drawn in the game font.
void menu(const Canvas& cv, bool clicked) {
    if (!g_menu_open) return;
    const char* items[] = {g_on_top ? "Always on top: On" : "Always on top: Off",
                           g_still ? "Animations: Off" : "Animations: On", "Close tracker"};
    constexpr int kItems = 3;
    float w = 0;
    for (const char* s : items) w = std::max<float>(w, text_width(s));
    w += 12;
    const float h = 14.0f * kItems + 6;
    const float x = std::min(g_menu_x, kLayoutW - w - 2), y = g_menu_y;
    cv.fill(x, y, w, h, kPanel);
    cv.frame(x, y, w, h, kHeader);
    for (int i = 0; i < kItems; ++i) {
        const float iy = y + 3 + i * 14;
        const bool hot = cv.hover(x, iy, w, 14);
        if (hot) cv.fill(x + 1, iy, w - 2, 14, kLine);
        text(cv, x + 6, iy - 2, items[i], hot ? kTitle : kHeader);
        if (hot && clicked) {
            if (i == 0) {
                g_on_top = !g_on_top;
                SDL_SetWindowAlwaysOnTop(g_window, g_on_top ? SDL_TRUE : SDL_FALSE);
                write_setting("item_tracker_on_top", g_on_top ? "1" : "0");
            } else if (i == 1) {
                set_still(!g_still);
            } else {
                g_want_open = false;
            }
            g_menu_open = false;
        }
    }
    if (clicked && !cv.hover(x, y, w, h)) g_menu_open = false;
}

void render() {
    ContextScope scope(g_imgui);
    ImGui_ImplSDLRenderer2_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
    ImGuiIO& io = ImGui::GetIO();

    const Progress& p = g_ever_valid ? g_last_valid : g_shown;
    const bool live = g_shown.valid;
    // ~8 game frames each, like the pickups in the game; still icons stay on
    // the first frame.
    const int frame = g_still ? 0 : static_cast<int>((SDL_GetTicks() / 133) % 4);
    const float content_h = static_cast<float>(layout_height());
    const ImVec2 size = io.DisplaySize;
    const float k = std::max(1.0f, std::floor(std::min(size.x / kLayoutW, size.y / content_h)));
    Canvas cv;
    cv.dl = ImGui::GetBackgroundDrawList();
    cv.k = k;
    cv.o = ImVec2(std::floor((size.x - kLayoutW * k) * 0.5f),
                  std::floor(std::max(0.0f, (size.y - content_h * k) * 0.5f)));
    if (io.MousePos.x > -1e8f)
        cv.mouse = ImVec2((io.MousePos.x - cv.o.x) / k, (io.MousePos.y - cv.o.y) / k);
    cv.fill(0, 0, kLayoutW, content_h, kBg);
    layout(cv, p, live, frame);

    const bool right = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
    if (right) {
        g_menu_open = true;
        g_menu_x = cv.mouse.x;
        g_menu_y = std::min(cv.mouse.y, content_h - 50);
    }
    menu(cv, !right && ImGui::IsMouseClicked(ImGuiMouseButton_Left));
    if (g_menu_open) g_redraw_frames = std::max(g_redraw_frames, 2);

    ImGui::Render();
    SDL_SetRenderDrawColor(g_renderer, (kBg >> 16) & 0xFF, (kBg >> 8) & 0xFF, kBg & 0xFF, 255);
    SDL_RenderClear(g_renderer);
    ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), g_renderer);
    // Test hook: MF_TRACKER_CAPTURE=<file.bmp> saves every frame drawn.
    if (const char* shot = std::getenv("MF_TRACKER_CAPTURE")) {
        int w = 0, h = 0;
        SDL_GetRendererOutputSize(g_renderer, &w, &h);
        if (SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888)) {
            if (SDL_RenderReadPixels(g_renderer, nullptr, SDL_PIXELFORMAT_ARGB8888,
                                     surf->pixels, surf->pitch) == 0)
                SDL_SaveBMP(surf, shot);
            SDL_FreeSurface(surf);
        }
    }
    SDL_RenderPresent(g_renderer);
}

const RecompRuntimeUiItem kMenuItems[] = {
    {"fusion.item_tracker", "Graphics", "Item tracker window",
     "Opens a window showing the items, security levels and tanks you have "
     "collected (and Infant Metroids on randomizers). Right-click it for "
     "Always on top.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {"fusion.item_tracker_still", "Graphics", "Item tracker: still icons",
     "Stops the item tracker's icons from animating, for a calmer window.",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
};

}  // namespace

void mf_tracker_rom_init(const std::uint8_t* rom, std::size_t size,
                         const char* config_path, bool enabled) {
    close_window();
    g_config_path = config_path ? config_path : "";
    read_rom(rom, size);
    g_supported = g_rom.supported;
    g_on_top = read_setting("item_tracker_on_top") == "1";
    g_still = read_setting("item_tracker_still") == "1";
    int x, y, w, h;
    const std::string geo = read_setting("item_tracker_window");
    if (std::sscanf(geo.c_str(), "%d,%d,%d,%d", &x, &y, &w, &h) == 4 && w > 0 && h > 0)
        g_saved_x = x, g_saved_y = y, g_saved_w = w, g_saved_h = h;
    g_ever_valid = false;
    g_last_valid = g_shown = Progress{};
    g_want_open = enabled && g_supported;
}

void mf_tracker_window_event(const void* sdl_event) {
    const SDL_Event& e = *static_cast<const SDL_Event*>(sdl_event);
    if (!g_window || !g_imgui) return;
    {
        ContextScope scope(g_imgui);
        ImGui_ImplSDL2_ProcessEvent(&e);
    }
    g_redraw_frames = std::max(g_redraw_frames, 2);
    if (e.type == SDL_WINDOWEVENT && e.window.windowID == g_window_id) {
        switch (e.window.event) {
            case SDL_WINDOWEVENT_CLOSE:
                g_want_open = false;   // handled in the tick (persists the choice)
                break;
            case SDL_WINDOWEVENT_MOVED:
            case SDL_WINDOWEVENT_SIZE_CHANGED:
                g_geometry_dirty_at = SDL_GetTicks();
                break;
            default:
                break;
        }
    }
}

void mf_tracker_tick() {
    if (!g_supported) return;
    if (!g_want_open) {
        if (g_window) set_open(false, true);
        return;
    }
    if (!g_window) {
        open_window();
        if (!g_window) {
            write_setting("item_tracker", "0");
            return;
        }
    }
    const Uint32 now = SDL_GetTicks();
    if (g_geometry_dirty_at && now - g_geometry_dirty_at > 800) save_geometry();
    const Progress p = read_progress();
    if (p.valid) {
        g_last_valid = p;
        g_ever_valid = true;
    }
    if (!(p == g_shown)) {
        g_shown = p;
        g_redraw_frames = std::max(g_redraw_frames, 2);
    }
    // Redraw on changes and input (a couple of frames), for the icon animation
    // (about 8 times a second) and never more than about 30 times a second.
    const Uint32 idle = g_icon_tex && !g_still ? 66 : 500;
    if (now - g_last_render < 33) return;
    if (g_redraw_frames <= 0 && now - g_last_render < idle) return;
    if (SDL_GetWindowFlags(g_window) & SDL_WINDOW_MINIMIZED) return;
    g_last_render = now;
    if (g_redraw_frames > 0) --g_redraw_frames;
    render();
}

const void* mf_tracker_menu_items(std::size_t* count) {
    if (count) *count = sizeof(kMenuItems) / sizeof(kMenuItems[0]);
    return kMenuItems;
}

int mf_tracker_ui_get(const char* key, int* value_out) {
    if (!key) return 0;
    if (std::strcmp(key, "fusion.item_tracker") == 0) {
        if (value_out) *value_out = g_want_open ? 1 : 0;
        return 1;
    }
    if (std::strcmp(key, "fusion.item_tracker_still") == 0) {
        if (value_out) *value_out = g_still ? 1 : 0;
        return 1;
    }
    return 0;
}

int mf_tracker_ui_set(const char* key, int value) {
    if (!key) return 0;
    if (std::strcmp(key, "fusion.item_tracker") == 0) {
        if (g_supported) set_open(value != 0, true);
        return 1;
    }
    if (std::strcmp(key, "fusion.item_tracker_still") == 0) {
        if (g_supported) set_still(value != 0);
        return 1;
    }
    return 0;
}

int mf_tracker_ui_enabled(const char* key) {
    if (key && (std::strcmp(key, "fusion.item_tracker") == 0 ||
                std::strcmp(key, "fusion.item_tracker_still") == 0))
        return g_supported ? 1 : 0;
    return 1;
}
