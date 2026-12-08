// mf_radar.cpp - the heart-monitor radar (see mf_radar.h).
//
// HudDrawOam builds the HUD sprites every in-game frame; the hook runs it,
// then appends the radar after them (return trap 0x08000040 in the header
// logo, which the game never executes).
//
// The radar borrows the last tiles of OBJ gfx slot 7 and colours 10-15 of
// palette row 15. What the game had there is backed up first. Once the frame's
// sprites are all in OAM (ResetFreeOam), any sprite drawn from those tiles or
// that palette row this frame (a room sprite using slot 7, the message or area
// banner) gets them back before the frame is shown, and the radar sits that
// frame out. A fresh copy is taken whenever the game has written over the
// radar (room loads, banners loading).

#include "mf_radar.h"

#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <cmath>
#include <cstring>

extern "C" unsigned long long g_runtime_state_epoch;

namespace {

constexpr uint32_t kHudDrawOam = 0x080719F8;
constexpr uint32_t kHudTrap = 0x08000040;  // header logo data, never executed
constexpr uint32_t kResetFreeOam = 0x08000ADC;  // end of each frame's OAM

constexpr uint32_t gEscapeStatus = 0x030008D7;
constexpr uint32_t gOamData = 0x03000DE8;
constexpr uint32_t gNextOamSlot = 0x030011EE;

constexpr int kEcgX = 196, kEcgY = 4;               // left of the minimap
constexpr uint16_t kEcgTile = 0x3DE;                // gfx slot 7, last two columns
constexpr uint32_t kEcgPal = 0x05000200 + 15 * 32;  // OBJ palette row 15
constexpr uint8_t kCross = 10, kRing = 11, kInside = 12, kTrace = 13, kHead = 14, kFaded = 15;
// The face is drawn on a 15x15 grid centred on pixel (7, 7), so the
// crosshair's one-pixel lines sit exactly in the middle.
constexpr int kCentre = 7;
constexpr int kTraceLeft = 2, kTraceCols = 11, kBaseline = kCentre;
constexpr int kFramesPerColumn = 3;                 // 20 columns a second
constexpr int kTileBytes = 4 * 32, kPalBytes = 6 * 2;  // colours kCross..kFaded

struct Source {
    MfRadarSource fn = nullptr;
    bool corrupt = false;
};
Source g_sources[kMfRadarSourceCount];

struct Ecg {
    float level = 0;    // shown level, 0 green .. 0.5 yellow .. 1 red
    float corrupt = 0;  // how much of it is a corrupted reading
    int cols[kTraceCols] = {};
    int frame = 0, phase = -1, until_beat = 10, amp = 4, glow = 0, idle = 0;
    bool extra = false;
    uint32_t rng = 0x1234567u;
} g_ecg;

bool g_registered = false;
int g_oam_slot = -1;  // our OAM entry this frame
bool g_hud_active = false;
uint32_t g_hud_return = 0;
// What the game had in our tiles / colours, and what we last wrote there.
bool g_drawn = false;
bool g_tiles_valid = false, g_pal_valid = false;
uint8_t g_backup_tiles[kTileBytes], g_backup_pal[kPalBytes];
uint8_t g_written_tiles[kTileBytes], g_written_pal[kPalBytes];
unsigned long long g_epoch = ~0ull;

uint8_t* ptr(uint32_t addr, uint32_t len = 1) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus) return nullptr;
    auto in = [&](uint32_t base, uint32_t size) { return addr >= base && addr - base + len <= size; };
    if (in(0x03000000u, 0x8000u)) return bus->iwram_ptr() + (addr - 0x03000000u);
    if (in(0x06000000u, 0x18000u)) return bus->vram_ptr() + (addr - 0x06000000u);
    if (in(0x05000000u, 0x400u)) return bus->pal_ptr() + (addr - 0x05000000u);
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

uint32_t ecg_random() {
    uint32_t x = g_ecg.rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return g_ecg.rng = x;
}
float ecg_unit() { return static_cast<float>(ecg_random() % 10000) / 10000.0f; }

bool any_source() {
    for (const Source& s : g_sources)
        if (s.fn) return true;
    return false;
}

// A source reporting a negative level has nothing to show right now (the
// roaming SA-X after it gives up for good).
bool any_visible_source() {
    for (const Source& s : g_sources)
        if (s.fn && s.fn() >= 0.0f) return true;
    return false;
}

// Does this OAM entry draw any of our tiles, or use palette row 15?
bool uses_radar(uint16_t a0, uint16_t a1, uint16_t a2) {
    if ((a0 & 0x0300) == 0x0200) return false;  // disabled
    if (a0 & 0x2000) return true;                // 256 colours: every row
    if ((a2 >> 12) == 15) return true;
    static constexpr uint8_t kW[3][4] = {{1, 2, 4, 8}, {2, 4, 4, 8}, {1, 1, 2, 4}};
    static constexpr uint8_t kH[3][4] = {{1, 2, 4, 8}, {1, 1, 2, 4}, {2, 4, 4, 8}};
    const int shape = a0 >> 14, size = a1 >> 14;
    if (shape > 2) return false;
    const int base = a2 & 0x3FF;
    for (int ty = 0; ty < kH[shape][size]; ++ty)
        for (int tx = 0; tx < kW[shape][size]; ++tx) {
            const int t = (base + ty * 32 + tx) & 0x3FF;  // 2D mapping
            if (t == kEcgTile || t == kEcgTile + 1 || t == kEcgTile + 32 || t == kEcgTile + 33)
                return true;
        }
    return false;
}

uint8_t* ecg_tile(int i) {
    return ptr(0x06010000u + (kEcgTile + (i / 2) * 32u + (i % 2)) * 32u, 32);
}
uint8_t* ecg_pal() { return ptr(kEcgPal + kCross * 2, kPalBytes); }

bool read_tiles(uint8_t* out) {
    for (int i = 0; i < 4; ++i) {
        const uint8_t* t = ecg_tile(i);
        if (!t) return false;
        std::memcpy(out + i * 32, t, 32);
    }
    return true;
}

// A save state taken while the radar was up already has it in VRAM; that is
// not worth restoring later.
bool looks_like_radar(const uint8_t* tiles) {
    const uint8_t top = tiles[0 * 4 + 3] >> 4;    // pixel (7, 0)
    const uint8_t left = tiles[7 * 4 + 0] & 0xF;  // pixel (0, 7)
    return top == kRing && left == kRing;
}

void backup_tiles() {
    g_tiles_valid = read_tiles(g_backup_tiles) && !looks_like_radar(g_backup_tiles);
}
void backup_pal() {
    const uint8_t* pal = ecg_pal();
    g_pal_valid = pal != nullptr;
    if (pal) std::memcpy(g_backup_pal, pal, kPalBytes);
}

// Puts back what the game had, unless the game has written there since.
void restore_slot7() {
    if (g_drawn) {
        uint8_t now[kTileBytes];
        if (g_tiles_valid && read_tiles(now) && std::memcmp(now, g_written_tiles, kTileBytes) == 0)
            for (int i = 0; i < 4; ++i) std::memcpy(ecg_tile(i), g_backup_tiles + i * 32, 32);
        uint8_t* pal = ecg_pal();
        if (g_pal_valid && pal && std::memcmp(pal, g_written_pal, kPalBytes) == 0)
            std::memcpy(pal, g_backup_pal, kPalBytes);
    }
    g_drawn = false;
}

uint16_t rgb(float r, float g, float b) {
    auto c = [](float v) { return static_cast<uint16_t>(std::clamp(v, 0.0f, 31.0f) + 0.5f); };
    return static_cast<uint16_t>(c(r) | c(g) << 5 | c(b) << 10);
}

// The beat as one big rounded swing, column by column, as in the prerelease
// footage: a crest amp pixels tall, then a slightly shallower trough. Up is
// negative; an extra (odd) beat swings the other way.
constexpr int kBeatLen = 10, kBeatCrest = 2;
int beat_sample(int phase, int amp, bool odd) {
    const float v = std::sin(6.2831853f * (phase + 0.5f) / kBeatLen);
    const float swing = (odd ? -1.0f : 1.0f) * amp * (v > 0 ? v : 0.8f * v);
    return static_cast<int>(std::lround(-swing));
}

// One trace column a step: a gently rolling line between beats, then the
// beat. Faster and less regular as the level rises, until the swings run
// together; extra early beats in the red.
int next_sample() {
    const float level = g_ecg.level;
    int noise = 0;
    if (g_ecg.corrupt > 0.55f && ecg_unit() < (g_ecg.corrupt - 0.55f) * 0.8f)
        noise = static_cast<int>(ecg_random() % 3) - 1;  // a shaky line
    if (g_ecg.phase < 0) {
        if (--g_ecg.until_beat > 0) {
            const float roll = 0.75f * std::sin(6.2831853f * ++g_ecg.idle / 14.0f);
            return std::clamp(static_cast<int>(std::lround(roll)) + noise, -5, 5);
        }
        g_ecg.phase = 0;
        g_ecg.idle = 0;
        g_ecg.extra = level > 0.8f && ecg_unit() < 0.15f;
        const int wobble = level > 0.45f ? static_cast<int>(ecg_random() % 3) - 1 : 0;
        g_ecg.amp = std::clamp(4 + wobble + (g_ecg.extra ? 1 : 0), 3, 5);
    }
    const int v = beat_sample(g_ecg.phase, g_ecg.extra ? g_ecg.amp - 1 : g_ecg.amp, g_ecg.extra);
    if (g_ecg.phase == kBeatCrest) g_ecg.glow = 6;
    if (++g_ecg.phase >= kBeatLen) {
        g_ecg.phase = -1;
        const float bpm = 70.0f + 120.0f * level;
        float period = 60.0f * 60.0f / kFramesPerColumn / bpm;
        const float jitter = level < 0.4f ? 0.03f : 0.03f + (level - 0.4f) * 0.6f;
        period *= 1.0f + jitter * (ecg_unit() * 2.0f - 1.0f);
        if (level > 0.8f && ecg_unit() < 0.12f) period *= 0.55f;  // runs of quick beats
        g_ecg.until_beat = std::max(1, static_cast<int>(period + 0.5f) - kBeatLen);
    }
    return std::clamp(v + noise, -5, 5);
}

void update_level() {
    float target = 0, corrupt = 0;
    for (const Source& s : g_sources) {
        if (!s.fn) continue;
        const float v = std::clamp(s.fn(), 0.0f, 1.0f);
        if (v >= target) {
            target = v;
            corrupt = s.corrupt ? v : 0.0f;
        }
    }
    const float rate = target > g_ecg.level + 0.3f ? 0.04f : 0.008f;
    g_ecg.level += std::clamp(target - g_ecg.level, -rate, rate);
    g_ecg.corrupt += std::clamp(corrupt - g_ecg.corrupt, -0.008f, 0.008f);
}

void draw_radar() {
    uint8_t now[kTileBytes];
    if (!g_drawn) {
        backup_tiles();
        backup_pal();
        g_drawn = true;
    } else {
        // The game wrote over the radar (a room or banner loaded): that is
        // what belongs there now.
        if (read_tiles(now) && std::memcmp(now, g_written_tiles, kTileBytes) != 0) backup_tiles();
        const uint8_t* pal = ecg_pal();
        if (pal && std::memcmp(pal, g_written_pal, kPalBytes) != 0) backup_pal();
    }
    update_level();

    if (++g_ecg.frame >= kFramesPerColumn) {
        g_ecg.frame = 0;
        std::memmove(g_ecg.cols, g_ecg.cols + 1, sizeof(int) * (kTraceCols - 1));
        g_ecg.cols[kTraceCols - 1] = next_sample();
    }
    if (g_ecg.glow) --g_ecg.glow;

    // Palette: green -> yellow -> red.
    const float t = g_ecg.level;
    float r, g, b;
    if (t < 0.5f) { const float k = t / 0.5f; r = 4 + 27 * k; g = 30; b = 8 - 6 * k; }
    else { const float k = (t - 0.5f) / 0.5f; r = 31; g = 30 - 25 * k; b = 2 + 2 * k; }
    float glow = 1.0f + 0.25f * g_ecg.glow / 6.0f;
    // A corrupted reading flickers its ring near the top.
    if (g_ecg.corrupt > 0.75f && ecg_unit() < (g_ecg.corrupt - 0.75f) * 1.2f) glow = 0.45f;
    // A dark navy face with a dim crosshair, as in the prerelease footage.
    const uint16_t colours[6] = {
        rgb(r * 0.3f + 1, g * 0.3f + 2, b * 0.3f + 6),           // crosshair
        rgb(r * 0.8f * glow, g * 0.8f * glow, b * 0.8f * glow),  // ring
        rgb(r * 0.07f + 1, g * 0.07f + 2, b * 0.07f + 5),        // inside
        rgb(r, g, b),                                             // trace
        rgb(r + (31 - r) * 0.6f, g + (31 - g) * 0.6f, b + (31 - b) * 0.6f),
        rgb(r * 0.45f, g * 0.45f, b * 0.45f),                     // older trace
    };
    if (uint8_t* pal = ecg_pal()) {
        std::memcpy(pal, colours, sizeof(colours));
        std::memcpy(g_written_pal, colours, sizeof(colours));
    }

    uint8_t px[16][16] = {};
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const float dx = static_cast<float>(x - kCentre), dy = static_cast<float>(y - kCentre);
            const float d = std::sqrt(dx * dx + dy * dy);
            px[y][x] = d < 5.6f ? (x == kCentre || y == kCentre ? kCross : kInside) : d < 7.6f ? kRing : 0;
        }
    // Each column runs from halfway to its left neighbour to halfway to its
    // right one, so slopes come out as gentle diagonals instead of steps.
    for (int c = 0; c < kTraceCols; ++c) {
        const int x = kTraceLeft + c;
        const int here = g_ecg.cols[c];
        const int left = c ? g_ecg.cols[c - 1] : here;
        const int right = c + 1 < kTraceCols ? g_ecg.cols[c + 1] : here;
        const int a = static_cast<int>(std::lround((here + left) * 0.5f));
        const int b = static_cast<int>(std::lround((here + right) * 0.5f));
        const int y0 = kBaseline + std::min({here, a, b}), y1 = kBaseline + std::max({here, a, b});
        const uint8_t ink = c == kTraceCols - 1 ? kHead : c < kTraceCols / 2 ? kFaded : kTrace;
        for (int y = std::max(0, y0); y <= std::min(15, y1); ++y)
            if (px[y][x] == kInside || px[y][x] == kCross) px[y][x] = ink;
    }
    // Static across the face of a corrupted reading.
    if (g_ecg.corrupt > 0.3f) {
        const int specks = static_cast<int>((g_ecg.corrupt - 0.3f) * 16.0f);
        for (int i = 0; i < specks; ++i) {
            const int x = 2 + static_cast<int>(ecg_random() % 12), y = 2 + static_cast<int>(ecg_random() % 12);
            if (px[y][x] == kInside || px[y][x] == kCross) px[y][x] = (ecg_random() & 3) ? kFaded : kTrace;
        }
    }
    // 4bpp tiles, 2D mapping: top row at kEcgTile, bottom row 32 tiles on.
    for (int ty = 0; ty < 2; ++ty)
        for (int tx = 0; tx < 2; ++tx) {
            uint8_t* tile = ecg_tile(ty * 2 + tx);
            if (!tile) return;
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; x += 2)
                    tile[y * 4 + x / 2] = static_cast<uint8_t>(
                        px[ty * 8 + y][tx * 8 + x] | px[ty * 8 + y][tx * 8 + x + 1] << 4);
            std::memcpy(g_written_tiles + (ty * 2 + tx) * 32, tile, 32);
        }
    const uint8_t slot = r8(gNextOamSlot);
    if (slot >= 128) return;
    const uint32_t oam = gOamData + slot * 8u;
    w16(oam + 0, kEcgY);                            // square, 4bpp
    w16(oam + 2, kEcgX | 1u << 14);                 // 16x16
    w16(oam + 4, kEcgTile | 15u << 12);             // priority 0, palette 15
    w8(gNextOamSlot, static_cast<uint8_t>(slot + 1));
    g_oam_slot = slot;
}

// All of this frame's sprites are in OAM now: hand the tiles and colours back
// if any of them needs those, before the frame is shown.
int on_oam_done(uint32_t, int, ArmCpuState*) {
    if (g_oam_slot < 0) return 0;
    const int ours = g_oam_slot;
    g_oam_slot = -1;
    const int count = std::min<int>(r8(gNextOamSlot), 128);
    const uint8_t* oam = ptr(gOamData, 128 * 8);
    if (!oam) return 0;
    for (int i = 0; i < count; ++i) {
        if (i == ours) continue;
        uint16_t a[3];
        std::memcpy(a, oam + i * 8, 6);
        if (!uses_radar(a[0], a[1], a[2])) continue;
        w16(gOamData + ours * 8u, 0x0200);  // hide ours this frame
        restore_slot7();
        break;
    }
    return 0;
}

// HudDrawOam builds the HUD sprites; run it, then add the radar after them.
int on_hud_draw_oam(uint32_t addr, int, ArmCpuState* cpu) {
    if (!cpu || g_hud_active || !any_source()) return 0;
    if (g_epoch != g_runtime_state_epoch) {
        // A save state was loaded: VRAM is the state's now.
        g_epoch = g_runtime_state_epoch;
        g_drawn = false;
        g_tiles_valid = g_pal_valid = false;
    }
    // The escape timer has the HUD, or no source has anything to show.
    if (r8(gEscapeStatus) || !any_visible_source()) {
        restore_slot7();
        return 0;
    }
    g_hud_active = true;
    g_hud_return = cpu->R[14];
    cpu->R[14] = kHudTrap | 1u;
    cpu->R[15] = addr;
    return 1;
}
int on_hud_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || !g_hud_active) return 0;
    g_hud_active = false;
    g_oam_slot = -1;
    draw_radar();
    cpu->R[15] = g_hud_return & ~1u;
    return 1;
}

void update_hooks() {
    const int on = g_registered && any_source() ? 1 : 0;
    gba_mod_set_function_hook_enabled("mf-radar-hud", on);
    gba_mod_set_function_hook_enabled("mf-radar-hud-trap", on);
    gba_mod_set_function_hook_enabled("mf-radar-oam-done", on);
}

}  // namespace

void mf_radar_init(const std::uint8_t* rom, std::size_t size) {
    for (Source& s : g_sources) s = Source{};
    g_ecg = Ecg{};
    g_hud_active = false;
    g_oam_slot = -1;
    g_drawn = false;
    g_tiles_valid = g_pal_valid = false;
    g_epoch = ~0ull;
    const std::size_t off = kHudDrawOam - 0x08000000u;
    // push {..., lr}: the same function in the retail ROM and randomizer seeds.
    const std::size_t off2 = kResetFreeOam - 0x08000000u;
    g_registered = rom && off + 2 <= size && (rom[off + 1] & 0xFE) == 0xB4 &&
                   off2 + 2 <= size && (rom[off2 + 1] & 0xFE) == 0xB4;
    if (g_registered) {
        gba_mod_register_function_entry_plugin("mf-radar-hud", kHudDrawOam, 1, &on_hud_draw_oam);
        gba_mod_register_function_entry_plugin("mf-radar-hud-trap", kHudTrap, 1, &on_hud_trap);
        gba_mod_register_function_entry_plugin("mf-radar-oam-done", kResetFreeOam, 1, &on_oam_done);
    }
    update_hooks();
}

void mf_radar_set_source(int id, MfRadarSource source, bool corrupt) {
    if (id < 0 || id >= kMfRadarSourceCount) return;
    g_sources[id] = Source{source, corrupt};
    update_hooks();
}

float mf_radar_level() { return g_ecg.level; }
