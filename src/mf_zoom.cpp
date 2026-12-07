#include "mf_zoom.h"

#include "launcher_ini.h"
#include "recomp_runtime_ui.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

namespace {

std::string g_config_path;
std::atomic<int> g_mode{kMfZoomOff};

int read_mode() {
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
        if (in_section && line.starts_with("camera_zoom = ") && line.size() == 15 &&
            line[14] >= '0' && line[14] < '0' + kMfZoomCount)
            return line[14] - '0';
    }
    return kMfZoomOff;
}

// Extra on-screen distance above and below the native picture, in subpixels
// (4 per pixel): 24px, the 20px rows a 1.25x view adds plus slack.
constexpr unsigned kMargin = 0x60;

// SpriteCheckOnScreen's vertical bounds. Stock code:
//   top    = u16(bgY + 0x200 - drawDistanceTop * 4)
//   bottom = u16(bgY + 0x200 + drawDistanceBottom * 4 + 0x280)
//   on screen when top < spriteY + 0x200 < bottom
// The rewrite (same 34 bytes, r7 is free here) keeps top and adds the margin
// to the sprite's y (r6) and twice the margin to bottom, so neither bound can
// wrap below zero.
constexpr std::uint32_t kSpriteSite = 0x0F5B0u;
constexpr std::uint8_t kSpriteStock[] = {
    0x60, 0x46,  // mov  r0, ip
    0x28, 0x30,  // adds r0, #0x28
    0x00, 0x78,  // ldrb r0, [r0]        drawDistanceTop
    0x80, 0x00,  // lsls r0, r0, #2
    0x08, 0x1A,  // subs r0, r1, r0
    0x00, 0x04,  // lsls r0, r0, #16
    0x00, 0x0C,  // lsrs r0, r0, #16
    0x01, 0x90,  // str  r0, [sp, #4]    top
    0x60, 0x46,  // mov  r0, ip
    0x27, 0x30,  // adds r0, #0x27
    0x00, 0x78,  // ldrb r0, [r0]        drawDistanceBottom
    0x80, 0x00,  // lsls r0, r0, #2
    0x80, 0x32,  // adds r2, #0x80       0x280
    0x80, 0x18,  // adds r0, r0, r2
    0x09, 0x18,  // adds r1, r1, r0
    0x09, 0x04,  // lsls r1, r1, #16
    0x0D, 0x0C,  // lsrs r5, r1, #16     bottom
};
constexpr std::uint8_t kSpriteZoom[] = {
    0x60, 0x46,  // mov  r0, ip
    0x27, 0x30,  // adds r0, #0x27
    0x47, 0x78,  // ldrb r7, [r0, #1]    drawDistanceTop
    0x00, 0x78,  // ldrb r0, [r0]        drawDistanceBottom
    0xBF, 0x00,  // lsls r7, r7, #2
    0xCF, 0x1B,  // subs r7, r1, r7
    0x3F, 0x04,  // lsls r7, r7, #16
    0x3F, 0x0C,  // lsrs r7, r7, #16
    0x01, 0x97,  // str  r7, [sp, #4]    top
    0x80, 0x00,  // lsls r0, r0, #2
    0x80, 0x32,  // adds r2, #0x80       0x280
    0x80, 0x18,  // adds r0, r0, r2
    0x09, 0x18,  // adds r1, r1, r0
    0xC0, 0x31,  // adds r1, #2*kMargin
    0x09, 0x04,  // lsls r1, r1, #16
    0x0D, 0x0C,  // lsrs r5, r1, #16     bottom
    0x60, 0x36,  // adds r6, #kMargin    sprite y
};

// ProjectileCheckOnScreen's vertical bounds (draw flag), same idea: top in sb,
// bottom in r8, the projectile's y + 0x100 in r5. The top bound's u16
// truncation is dropped to make room; it only ever turned a negative bound
// into a large one, and the unsigned compare treats both as "above".
constexpr std::uint32_t kProjectileSite = 0x081C34u;
constexpr std::uint8_t kProjectileStock[] = {
    0x3A, 0x7D,  // ldrb r2, [r7, #0x14]  drawDistance
    0x92, 0x00,  // lsls r2, r2, #2
    0x88, 0x1A,  // subs r0, r1, r2
    0x00, 0x04,  // lsls r0, r0, #16
    0x00, 0x0C,  // lsrs r0, r0, #16
    0x81, 0x46,  // mov  sb, r0           top
    0xA0, 0x20,  // movs r0, #0xa0
    0x80, 0x00,  // lsls r0, r0, #2       0x280
    0x12, 0x18,  // adds r2, r2, r0
    0x89, 0x18,  // adds r1, r1, r2
    0x09, 0x04,  // lsls r1, r1, #16
    0x09, 0x0C,  // lsrs r1, r1, #16
    0x88, 0x46,  // mov  r8, r1           bottom
};
constexpr std::uint8_t kProjectileZoom[] = {
    0x3A, 0x7D,  // ldrb r2, [r7, #0x14]
    0x92, 0x00,  // lsls r2, r2, #2
    0x88, 0x1A,  // subs r0, r1, r2
    0x81, 0x46,  // mov  sb, r0           top
    0xA0, 0x20,  // movs r0, #0xa0
    0x80, 0x00,  // lsls r0, r0, #2
    0xC0, 0x30,  // adds r0, #2*kMargin
    0x12, 0x18,  // adds r2, r2, r0
    0x89, 0x18,  // adds r1, r1, r2
    0x09, 0x04,  // lsls r1, r1, #16
    0x09, 0x0C,  // lsrs r1, r1, #16
    0x88, 0x46,  // mov  r8, r1           bottom
    0x60, 0x35,  // adds r5, #kMargin     projectile y
};
static_assert(sizeof(kSpriteStock) == sizeof(kSpriteZoom));
static_assert(sizeof(kProjectileStock) == sizeof(kProjectileZoom));
static_assert(2 * kMargin <= 0xFF && kSpriteZoom[26] == 2 * kMargin &&
              kSpriteZoom[32] == kMargin && kProjectileZoom[12] == 2 * kMargin &&
              kProjectileZoom[24] == kMargin);

template <std::size_t N>
const char* patch_site(std::uint8_t* rom, std::size_t size, std::uint32_t offset,
                       const std::uint8_t (&stock)[N], const std::uint8_t (&zoom)[N]) {
    if (offset + N > size) return "skipped (ROM too small)";
    if (std::memcmp(rom + offset, zoom, N) == 0) return "already applied";
    if (std::memcmp(rom + offset, stock, N) != 0) return "skipped (code differs)";
    std::memcpy(rom + offset, zoom, N);
    return "applied";
}

}  // namespace

void mf_zoom_init(const char* config_path) {
    g_config_path = config_path ? config_path : "";
    g_mode = g_config_path.empty() ? kMfZoomOff : read_mode();
}

int mf_zoom_get() { return g_mode; }

void mf_zoom_set(int mode) {
    g_mode = mode >= kMfZoomOff && mode < kMfZoomCount ? mode : kMfZoomOff;
}

int mf_zoom_view_percent() { return g_mode == kMfZoom125 ? 125 : 100; }

void mf_zoom_patch_rom(std::uint8_t* rom, std::size_t size) {
    if (!g_config_path.empty()) g_mode = read_mode();
    if (g_mode == kMfZoomOff || !rom) return;
    std::fprintf(stderr, "camera zoom: 1.25x; sprite draw distance %s, projectiles %s\n",
                 patch_site(rom, size, kSpriteSite, kSpriteStock, kSpriteZoom),
                 patch_site(rom, size, kProjectileSite, kProjectileStock, kProjectileZoom));
}

// --- In-game menu (Graphics > Camera zoom) -----------------------------------
namespace {
constexpr const char* kZoomMenuItem = "fusion.camera_zoom";
constexpr const char* kZoomNames[kMfZoomCount] = {"Off", "1.25x"};
const RecompRuntimeUiItem kZoomMenuItems[] = {
    {kZoomMenuItem, "Graphics", "Camera zoom",
     "1.25x: the camera pulls back to show a quarter more of the room in "
     "every direction, with Samus still in the middle. Space the original "
     "screen never showed is filled with the room's own walls. Menus, the "
     "map and cutscenes keep the normal view. Enemies near the new top and "
     "bottom edges show up fully after the game is restarted. Single player "
     "only. Also on the launcher's Q.O.L/Extras page.",
     RECOMP_RUNTIME_UI_CHOICE, 0, kMfZoomCount - 1, 1, kZoomNames, kMfZoomCount, nullptr},
};
}  // namespace

const void* mf_zoom_menu_items(std::size_t* count) {
    if (count) *count = std::size(kZoomMenuItems);
    return kZoomMenuItems;
}

int mf_zoom_ui_get(const char* key, int* value_out) {
    if (!key || std::strcmp(key, kZoomMenuItem) != 0) return 0;
    if (value_out) *value_out = g_mode;
    return 1;
}

int mf_zoom_ui_set(const char* key, int value) {
    if (!key || std::strcmp(key, kZoomMenuItem) != 0) return 0;
    if (value < kMfZoomOff || value >= kMfZoomCount) return 1;
    mf_zoom_set(value);
    if (!g_config_path.empty())
        launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", "camera_zoom",
                              std::to_string(value).c_str());
    return 1;
}
