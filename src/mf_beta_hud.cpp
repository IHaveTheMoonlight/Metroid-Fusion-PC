// mf_beta_hud.cpp - optional "Beta life bar" (see mf_beta_hud.h).

#include "mf_beta_hud.h"

#include "gba_bus.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

// --- Guest layout (Metroid Fusion USA, decomp 419e87c; same in MARS) ---------
constexpr std::uint32_t kMainGameMode = 0xBDE;   // iwram offset; 1 = in game
constexpr std::uint32_t kEquipment = 0x1310;     // gEquipment: u16 currentEnergy, u16 maxEnergy
constexpr unsigned kEnergyTile[2] = {0x50, 0x54}; // HudDrawOam: two 32x16 sprites

// HUD palette 3 (hud_common_pal) indices.
constexpr std::uint8_t kWhite = 1;
constexpr std::uint8_t kGreenLight = 15;  // a0f848
constexpr std::uint8_t kGreen = 11;       // 10f880
constexpr std::uint8_t kGreenMid = 12;    // 18b860
constexpr std::uint8_t kGreenDark = 13;   // 107038
constexpr std::uint8_t kNavy = 14;        // 202048
constexpr std::uint8_t kGrey = 10;        // 404040

constexpr int kW = 64, kH = 16;
constexpr int kBarInner = kW - 2;
constexpr int kBoxLeft = 9, kBoxRight = 60, kBoxTop = 6;
constexpr int kTextTop = 9;

// 4x5 digits and a slash.
constexpr const char* kFont[11][5] = {
    {".##.", "#..#", "#..#", "#..#", ".##."},
    {"..#.", ".##.", "..#.", "..#.", ".###"},
    {"###.", "...#", ".##.", "#...", "####"},
    {"###.", "...#", ".##.", "...#", "###."},
    {"#..#", "#..#", "####", "...#", "...#"},
    {"####", "#...", "###.", "...#", "###."},
    {".##.", "#...", "###.", "#..#", ".##."},
    {"####", "...#", "..#.", ".#..", ".#.."},
    {".##.", "#..#", ".##.", "#..#", ".##."},
    {".##.", "#..#", ".###", "...#", ".##."},
    {"...#", "..#.", "..#.", ".#..", "#..."},
};

bool g_enabled = false;

unsigned rd16(const std::uint8_t* p) { return p[0] | (p[1] << 8); }

bool oam_is_energy_sprite(const std::uint8_t* oam, unsigned slot, unsigned tile) {
    const std::uint8_t* e = oam + slot * 8u;
    const unsigned a0 = rd16(e), a1 = rd16(e + 2), a2 = rd16(e + 4);
    return (a0 & 0xC300u) == 0x4000u &&   // wide shape, normal, shown
           (a0 & 0x2000u) == 0 &&         // 16 colours
           (a1 & 0xC000u) == 0x8000u &&   // 32x16
           (a2 & 0x3FFu) == tile && (a2 >> 12) == 3u;
}

}  // namespace

void mf_beta_hud_set_enabled(bool enabled) { g_enabled = enabled; }
bool mf_beta_hud_enabled() { return g_enabled; }

unsigned mf_beta_hud_tile(unsigned i) {
    // i = 0..15: sprite (i / 8), tile row ((i / 4) % 2), column (i % 4).
    return kEnergyTile[i / 8u] + ((i / 4u) % 2u) * 32u + (i % 4u);
}

bool mf_beta_hud_frame(const gba::GbaBus& bus, std::uint32_t& key) {
    if (!g_enabled) return false;
    const std::uint8_t* ram = bus.iwram_ptr();
    const std::uint8_t* io = bus.io().raw();
    const std::uint8_t* oam = bus.oam_ptr();
    if (!ram || !io || !oam) return false;
    if (rd16(ram + kMainGameMode) != 1) return false;
    const unsigned dispcnt = rd16(io);
    if (!(dispcnt & 0x1000u) || (dispcnt & 0x0040u)) return false;  // OBJ on, 2D mapping
    if (!oam_is_energy_sprite(oam, 0, kEnergyTile[0]) ||
        !oam_is_energy_sprite(oam, 1, kEnergyTile[1]))
        return false;
    const unsigned energy = rd16(ram + kEquipment);
    const unsigned max_energy = rd16(ram + kEquipment + 2);
    if (max_energy == 0 || max_energy > 9999 || energy > 9999) return false;
    key = energy << 16 | max_energy;
    return true;
}

void mf_beta_hud_draw(std::uint32_t key, std::uint8_t* tiles) {
    const int energy = static_cast<int>(key >> 16);
    const int max_energy = static_cast<int>(key & 0xFFFFu);

    std::uint8_t px[kH][kW] = {};

    // Bar: white outline with clipped corners, four shaded rows of green.
    const int fill = energy >= max_energy ? kBarInner
                   : energy <= 0 ? 0
                   : std::clamp(energy * kBarInner / max_energy, 1, kBarInner - 1);
    constexpr std::uint8_t kFillRows[4] = {kGreenLight, kGreen, kGreenMid, kGreenDark};
    constexpr std::uint8_t kEmptyRows[4] = {kNavy, kNavy, kNavy, kGrey};
    for (int x = 1; x < kW - 1; ++x) px[0][x] = px[5][x] = kWhite;
    for (int y = 1; y <= 4; ++y) {
        px[y][0] = px[y][kW - 1] = kWhite;
        for (int x = 1; x < kW - 1; ++x)
            px[y][x] = x - 1 < fill ? kFillRows[y - 1] : kEmptyRows[y - 1];
    }

    // Box under the bar with "current/max": current in white, max in green.
    for (int y = kBoxTop; y < kH; ++y)
        for (int x = kBoxLeft; x < kBoxRight; ++x) px[y][x] = kNavy;
    char cur[8], max[8];
    std::snprintf(cur, sizeof cur, "%d", energy);
    std::snprintf(max, sizeof max, "%d", max_energy);
    const int glyphs = static_cast<int>(std::strlen(cur) + 1 + std::strlen(max));
    const int width = glyphs * 5 - 1;
    int x = kBoxLeft + ((kBoxRight - kBoxLeft) - width + 1) / 2;
    auto put = [&](int glyph, std::uint8_t colour) {
        for (int gy = 0; gy < 5; ++gy)
            for (int gx = 0; gx < 4; ++gx)
                if (kFont[glyph][gy][gx] == '#' && x + gx >= 0 && x + gx < kW)
                    px[kTextTop + gy][x + gx] = colour;
        x += 5;
    };
    for (const char* c = cur; *c; ++c) put(*c - '0', kWhite);
    put(10, kWhite);
    for (const char* c = max; *c; ++c) put(*c - '0', kGreen);

    // Into the sprites' tiles (2D mapping, 4bpp, low nibble = left pixel).
    for (unsigned i = 0; i < mf_beta_hud_tile_count; ++i) {
        std::uint8_t* tile = tiles + mf_beta_hud_tile(i) * 32u;
        const int ox = static_cast<int>(i / 8u) * 32 + static_cast<int>(i % 4u) * 8;
        const int oy = static_cast<int>((i / 4u) % 2u) * 8;
        for (int ty = 0; ty < 8; ++ty)
            for (int tx = 0; tx < 8; tx += 2)
                tile[ty * 4 + tx / 2] = static_cast<std::uint8_t>(
                    px[oy + ty][ox + tx] | (px[oy + ty][ox + tx + 1] << 4));
    }
}
