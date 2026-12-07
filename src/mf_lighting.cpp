// mf_lighting.cpp - present-time lighting (see mf_lighting.h).
//
// Reads guest RAM, OAM and VRAM on the guest thread during the present (the
// frame is finished, nothing is running) and never writes them. Positions
// are in the game's sub-pixels (4 per pixel); a thing's screen position is
// (position - gBg1XPosition) / 4 inside the native 240x160 picture, which the
// widescreen view keeps centred.
//
// Glowing things are "emitters": boxes of the presented frame around a beam,
// an X, a lit hatch or a lava pool. The host takes the bright pixels inside
// each box, so every glow has the shape and colour actually on screen.

#include "mf_lighting.h"
#include "mf_widescreen.h"

#include "gba_bus.h"
#include "host_overlay.h"
#include "launcher_ini.h"
#include "recomp_runtime_ui.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

const char* const kMfLightingNames[kMfLightingCount] = {"Off", "Subtle", "Moody"};

namespace {

using gbarecomp::OverlayColor;
using gbarecomp::OverlayEmitter;
using gbarecomp::OverlayLight;
using gbarecomp::OverlayLighting;

// --- Guest RAM (stock USA) ---------------------------------------------------
constexpr uint32_t gCurrentArea = 0x0300002C;
constexpr uint32_t gEffectYPosition = 0x03000044;    // liquid surface, sub-pixels; 0 = none
constexpr uint32_t gCurrentRoomEntry = 0x030000A4;   // damagingEffect +0x14
constexpr uint32_t gCurrentPowerBomb = 0x03000110;   // animationState, stage, semiMinorAxis, x @4, y @6
constexpr uint32_t gSpriteData = 0x03000140;         // 24 x 0x38
constexpr uint32_t gParticleEffects = 0x030007F8;    // 16 x 0x0C
constexpr uint32_t gProjectileData = 0x03000960;     // 16 x 0x20
constexpr uint32_t gPauseScreenFlag = 0x03000B84;
constexpr uint32_t gMainGameMode = 0x03000BDE;
constexpr uint32_t gBg1XPosition = 0x03001228;
constexpr uint32_t gBg1YPosition = 0x0300122A;
constexpr uint32_t gSamusData = 0x03001244;          // pose +1, x +0x16, y +0x18, xVelocity +0x1A
constexpr uint32_t gEquipment = 0x03001310;          // securityHatchLevel +0x0D
constexpr uint32_t gHatchData = 0x03004DEC;          // 6 x 4

constexpr int kSpriteCount = 24, kSpriteSize = 0x38;
constexpr int kParticleCount = 16, kParticleSize = 0x0C;
constexpr int kProjectileCount = 16, kProjectileSize = 0x20;
constexpr int kHatchCount = 6;
constexpr uint16_t kGameModeInGame = 1;
constexpr uint8_t kAreaSector6 = 6;  // NOC: always Moody
constexpr uint8_t kEffectLava = 2, kEffectLavaHaze = 3, kEffectAcid = 4;
constexpr uint8_t kSpriteWire = 0x25;

gba::GbaBus* bus() { return gbarecomp::active_bus(); }
const uint8_t* ptr(uint32_t addr, uint32_t len) {
    gba::GbaBus* b = bus();
    if (!b) return nullptr;
    if (addr >= 0x03000000u && addr - 0x03000000u + len <= 0x8000u)
        return b->iwram_ptr() + (addr - 0x03000000u);
    return nullptr;
}
uint8_t r8(uint32_t a) { const uint8_t* p = ptr(a, 1); return p ? *p : 0; }
uint16_t r16(uint32_t a) {
    uint16_t v = 0;
    if (const uint8_t* p = ptr(a, 2)) std::memcpy(&v, p, 2);
    return v;
}
int16_t s16(uint32_t a) { return static_cast<int16_t>(r16(a)); }

// --- Settings -----------------------------------------------------------------
constexpr const char* kMenuItem = "fusion.lighting";
const RecompRuntimeUiItem kMenuItems[] = {
    {kMenuItem, "Graphics", "Lighting",
     "Subtle: soft glows around shots, explosions, X, lit hatches and lava, "
     "and bloom on bright pixels; rooms keep their brightness. Moody: rooms "
     "are darker, Samus carries a light, and what glows lights up what is "
     "around it. Sector 6 is always Moody. Drawn over the picture; the game "
     "itself is unchanged. Also on the launcher's Q.O.L/Extras page.",
     RECOMP_RUNTIME_UI_CHOICE, 0, kMfLightingCount - 1, 1, kMfLightingNames,
     kMfLightingCount, nullptr},
};

std::string g_config_path;
bool g_loaded = false;
int g_mode = kMfLightingOff;
float g_fade = 0.0f;  // 0..1, eases lighting in and out of gameplay

// Moody: ambient light level (0-255, bluer in shadow), how strongly bright
// scenery lights its surroundings, bloom. Subtle is gentler throughout.
constexpr float kMoodyAmbient = 60.0f;
constexpr float kMoodyEmissive = 0.5f;
constexpr float kMoodyBloom = 0.25f, kSubtleBloom = 0.18f;
constexpr float kMoodyGlow = 1.0f, kSubtleGlow = 0.55f;  // emitter halos
constexpr float kBloomThreshold = 0.65f;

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
        if (in_section && line.starts_with("lighting = ") && line.size() == 12 &&
            line[11] >= '0' && line[11] < '0' + kMfLightingCount)
            return line[11] - '0';
    }
    return kMfLightingOff;
}

// --- Light sources ---------------------------------------------------------------
constexpr OverlayColor rgb(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) { return {r, g, b, a}; }

// How far a projectile type lights the room (view pixels); 0 = not at all.
float projectile_reach(uint8_t type) {
    if (type <= 4) return 36;          // beams
    if (type <= 9) return 54;          // charged beams
    if (type <= 14) return 48;         // missiles
    if (type == 15) return 50;         // flare
    if (type == 16 || type == 17) return 30;  // bomb fuses
    if (type == 18) return 24;         // diffusion flake
    return 0;
}

// Same for a particle effect: hits, explosions, trails, absorbs.
float particle_reach(uint8_t effect) {
    switch (effect) {
    case 0x01: return 64;                                   // bomb explosion
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: return 34;  // beam hits
    case 0x08: case 0x0A: case 0x0B: return 62;             // missile explosions
    case 0x09: case 0x0C: return 80;                        // super / charged diffusion
    case 0x1A: case 0x1B: case 0x1C: case 0x1E: return 42;  // absorbing an X
    case 0x1D: return 64;                                   // absorbing a core X
    case 0x2B: return 44;                                   // fire
    case 0x2C: return 60;                                   // absorbing suit
    case 0x2D: case 0x2E: case 0x34: return 58;             // explosions
    case 0x3B: case 0x3D: case 0x3E: case 0x3F: case 0x40: return 58;  // kills
    case 0x41: case 0x42: return 80;                        // getting a suit / beams
    case 0x43: case 0x44: case 0x45: return 28;             // charging
    default:
        if (effect >= 0x0E && effect <= 0x20) return 22;    // trails
        return 0;
    }
}

// An item/event message or an area name is on screen (PSPRITE_AREA_BANNER,
// PSPRITE_MESSAGE_BANNER): lighting steps aside so the text stays readable.
bool banner_showing() {
    for (int i = 0; i < kSpriteCount; ++i) {
        const uint32_t p = gSpriteData + i * kSpriteSize;
        if (!(r16(p) & 0x01) || (r8(p + 0x34) & 0x80)) continue;
        const uint8_t id = r8(p + 0x1D);
        if (id == 0x1D || id == 0x21) return true;
    }
    return false;
}

bool is_x_parasite(uint8_t id) {
    return id == 0x32 || id == 0x34 || id == 0x36 || id == 0x38 || id == 0x40 || id == 0xB9;
}

constexpr std::size_t kMax = 96;
std::vector<OverlayLight> g_lights, g_glows;
std::vector<OverlayEmitter> g_emitters;
std::vector<uint8_t> g_hud_mask;

OverlayColor scaled(OverlayColor c, float k) {
    c.a = static_cast<uint8_t>(std::clamp(c.a * k, 0.0f, 255.0f));
    return c;
}

void add_light(float x, float y, float radius, OverlayColor c) {
    if (g_lights.size() < kMax) g_lights.push_back({x, y, radius, c});
}
void add_glow(float x, float y, float radius, OverlayColor c) {
    if (g_glows.size() < kMax) g_glows.push_back({x, y, radius, c});
}
OverlayEmitter& add_emitter(float x, float y, float w, float h) {
    if (g_emitters.size() >= kMax) g_emitters.pop_back();
    OverlayEmitter e;
    e.x = x;
    e.y = y;
    e.w = w;
    e.h = h;
    g_emitters.push_back(e);
    return g_emitters.back();
}

// One OAM entry's opaque pixels set to 1 in `mask` (view_w x view_h). `x` and
// `y0` are its native screen column and row (INT_MIN: decode the row from
// attr0); ox/oy place the native picture in the view.
void raster_obj(const uint8_t* vram, const uint8_t* oam, bool map_1d, uint16_t a0,
                uint16_t a1, uint16_t a2, int x, std::vector<uint8_t>& mask, int vw,
                int vh, int ox, int oy, int y_native = INT_MIN) {
    static constexpr int kSize[3][4][2] = {
        {{8, 8}, {16, 16}, {32, 32}, {64, 64}},
        {{16, 8}, {32, 8}, {32, 16}, {64, 32}},
        {{8, 16}, {8, 32}, {16, 32}, {32, 64}}};
    const bool affine = a0 & 0x100;
    if (!affine && (a0 & 0x200)) return;  // hidden
    if (((a0 >> 10) & 3) == 2) return;    // OBJ window, not drawn
    const int shape = (a0 >> 14) & 3;
    if (shape == 3) return;
    const int w = kSize[shape][(a1 >> 14) & 3][0], h = kSize[shape][(a1 >> 14) & 3][1];
    const bool dbl = affine && (a0 & 0x200);
    const int bw = dbl ? w * 2 : w, bh = dbl ? h * 2 : h;
    const bool bpp8 = a0 & 0x2000;
    int y0 = a0 & 0xFF;
    // Rows below the picture (a taller view) show 160.. as below it, as the
    // PPU does; otherwise the hardware wrap.
    const int below = vh - 160 - oy;
    if (y_native != INT_MIN) y0 = y_native;
    else if (below > 0 ? y0 >= 160 + below : y0 + bh > 256) y0 -= 256;
    const int tile = a2 & 0x3FF;
    const int row_tiles = map_1d ? (w / 8) * (bpp8 ? 2 : 1) : 32;
    int pa = 256, pb = 0, pc = 0, pd = 256;
    if (affine) {
        const int g = (a1 >> 9) & 31;
        auto param = [&](int k) {
            int16_t v;
            std::memcpy(&v, oam + g * 32 + 6 + k * 8, 2);
            return static_cast<int>(v);
        };
        pa = param(0), pb = param(1), pc = param(2), pd = param(3);
    }
    const bool hflip = !affine && (a1 & 0x1000), vflip = !affine && (a1 & 0x2000);
    for (int py = 0; py < bh; ++py) {
        const int sy = oy + y0 + py;
        if (sy < 0 || sy >= vh) continue;
        for (int px = 0; px < bw; ++px) {
            const int sx = ox + x + px;
            if (sx < 0 || sx >= vw) continue;
            int tx, ty;
            if (affine) {
                const int dx = px - bw / 2, dy = py - bh / 2;
                tx = ((pa * dx + pb * dy) >> 8) + w / 2;
                ty = ((pc * dx + pd * dy) >> 8) + h / 2;
                if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
            } else {
                tx = hflip ? w - 1 - px : px;
                ty = vflip ? h - 1 - py : py;
            }
            const int t = tile + (ty / 8) * row_tiles + (tx / 8) * (bpp8 ? 2 : 1);
            const std::size_t at = 0x10000u + static_cast<std::size_t>(t & 0x3FF) * 32u;
            uint8_t c;
            if (bpp8) {
                c = vram[std::min<std::size_t>(at + (ty % 8) * 8 + (tx % 8), 0x17FFF)];
            } else {
                const uint8_t v =
                    vram[std::min<std::size_t>(at + (ty % 8) * 4 + (tx % 8) / 2, 0x17FFF)];
                c = (tx & 1) ? (v >> 4) : (v & 0xF);
            }
            if (c) mask[static_cast<std::size_t>(sy) * vw + sx] = 1;
        }
    }
}

std::vector<uint8_t> g_object_mask;

// Rasterises this frame's sprites from OAM: the HUD's own pixels (so Moody
// leaves the energy, ammo and minimap exactly as drawn) and every other
// sprite except Samus (palette rows 0-1), so a beam glows but the wall it
// passes doesn't. Returns false without a HUD.
bool build_masks(int vw, int vh, float fox, float foy) {
    gba::GbaBus* b = bus();
    g_object_mask.assign(static_cast<std::size_t>(vw) * vh, 0);
    if (!b) return false;
    const uint8_t* vram = b->vram_ptr();
    const uint8_t* oam = b->oam_ptr();
    uint16_t dispcnt = 0;
    std::memcpy(&dispcnt, b->io().raw(), 2);
    const bool map_1d = dispcnt & 0x40;
    const int ox = static_cast<int>(fox), oy = static_cast<int>(foy);
    MfHudObj hud[8];
    const unsigned n = mf_widescreen_hud_objs(b, hud, 8);
    for (int i = static_cast<int>(n); i < 128; ++i) {
        uint16_t a[3];
        std::memcpy(a, oam + i * 8, 6);
        if (!(a[0] & 0x2000) && (a[2] >> 12) <= 1) continue;  // Samus
        int x = a[1] & 0x1FF;
        if (x >= 0x120) x -= 512;  // 0x100-0x11F: right margin (mf_widescreen)
        raster_obj(vram, oam, map_1d, a[0], a[1], a[2], x, g_object_mask, vw, vh, ox, oy);
    }
    if (!n) return false;
    g_hud_mask.assign(static_cast<std::size_t>(vw) * vh, 0);
    for (unsigned i = 0; i < n; ++i)
        raster_obj(vram, oam, map_1d, hud[i].attr0, hud[i].attr1, hud[i].attr2, hud[i].x,
                   g_hud_mask, vw, vh, ox, oy, hud[i].y);
    return true;
}

}  // namespace

void mf_lighting_init(const char* config_path) {
    g_config_path = config_path ? config_path : "";
    g_loaded = false;
}

void mf_lighting_overlay(gbarecomp::HostOverlay* ov) {
    if (!ov) return;
    if (!g_loaded) {
        g_loaded = true;
        if (!g_config_path.empty()) g_mode = read_mode();
        if (g_mode != kMfLightingOff)
            std::fprintf(stderr, "lighting: %s\n", kMfLightingNames[g_mode]);
    }
    const bool gameplay = r16(gMainGameMode) == kGameModeInGame && r8(gPauseScreenFlag) == 0 &&
                          !banner_showing();
    // Sector 6 is always Moody. Outside gameplay keep the last mode so the
    // fade out (pausing, banners) matches what was showing.
    static int shown_mode = kMfLightingOff;
    if (gameplay) shown_mode = r8(gCurrentArea) == kAreaSector6 ? kMfLightingMoody : g_mode;
    else if (g_fade <= 0.0f) shown_mode = g_mode;
    const int mode = shown_mode;
    const float target = mode != kMfLightingOff && gameplay ? 1.0f : 0.0f;
    static bool first = true;
    if (first) g_fade = target;  // a loaded game starts lit, not easing in
    first = false;
    static uint32_t tick = 0;
    ++tick;
    g_fade += std::clamp(target - g_fade, -0.08f, 0.08f);
    if (g_fade <= 0.0f || mode == kMfLightingOff) return;

    const int ivw = ov->view_width(), ivh = ov->view_height();
    const float vw = static_cast<float>(ivw), vh = static_cast<float>(ivh);
    const float ox = std::floor((vw - 240.0f) * 0.5f);
    const float oy = std::floor((vh - 160.0f) * 0.5f);
    const int camx = r16(gBg1XPosition), camy = r16(gBg1YPosition);
    auto to_view_x = [&](int x) { return static_cast<float>(x - camx) / 4.0f + ox; };
    auto to_view_y = [&](int y) { return static_cast<float>(y - camy) / 4.0f + oy; };
    auto on_screen = [&](float x, float y, float margin) {
        return x > -margin && x < vw + margin && y > -margin && y < vh + margin;
    };

    const bool moody = mode == kMfLightingMoody;
    g_lights.clear();
    g_glows.clear();
    g_emitters.clear();
    const float glow_k = moody ? kMoodyGlow : kSubtleGlow;

    // A box around (cx, cy) of half-size hw x hh whose bright pixels glow.
    auto emit = [&](float cx, float cy, float hw, float hh, float reach, uint8_t threshold,
                    float light) -> OverlayEmitter& {
        OverlayEmitter& e = add_emitter(cx - hw, cy - hh, hw * 2.0f, hh * 2.0f);
        e.threshold = threshold;
        e.glow = glow_k;
        e.light = light;
        e.light_radius = reach;
        e.light_alpha = 230;
        e.objects_only = true;
        return e;
    };

    // Samus carries a soft light.
    const float sx = to_view_x(r16(gSamusData + 0x16)), sy = to_view_y(r16(gSamusData + 0x18));
    if (on_screen(sx, sy, 96.0f)) {
        const uint8_t pose = r8(gSamusData + 0x01);
        // Positions are at her feet; the light sits at her chest (or the ball).
        const bool ball = pose == 0x0C || pose == 0x0D || pose == 0x0F || pose == 0x10 ||
                          pose == 0x12 || pose == 0x14 || pose == 0x1B || pose == 0x32 ||
                          pose == 0x33;
        const float cy = sy - (ball ? 7.0f : 18.0f);
        add_light(sx, cy, 90.0f, rgb(255, 236, 210, 110));
        add_light(sx, cy, 50.0f, rgb(255, 240, 220, 200));
        // Movement auras: shinespark gold, speed booster blue, screw attack green.
        const int xv = std::abs(s16(gSamusData + 0x1A));
        OverlayColor aura{0, 0, 0, 0};
        float reach = 0.0f;
        if (pose >= 0x23 && pose <= 0x25) aura = rgb(255, 228, 120), reach = 66.0f;
        else if (xv > 112) aura = rgb(120, 215, 255), reach = 58.0f;  // past the running cap of 96
        else if (pose == 0x1E) aura = rgb(130, 255, 140), reach = 54.0f;
        if (reach > 0.0f) {
            add_light(sx, cy, reach, aura);
            add_glow(sx, cy, reach * 0.5f, scaled(aura, 0.35f * glow_k));
        }
    }

    // Shots: the beam's own pixels glow and light the room in its colour.
    for (int i = 0; i < kProjectileCount; ++i) {
        const uint32_t p = gProjectileData + i * kProjectileSize;
        if ((r8(p) & 0x03) != 0x03) continue;  // exists + on screen
        const float reach = projectile_reach(r8(p + 0x0F));
        const float x = to_view_x(r16(p + 0x0A)), y = to_view_y(r16(p + 0x08));
        if (reach <= 0.0f || !on_screen(x, y, 24.0f)) continue;
        const float half = reach >= 48.0f ? 14.0f : 10.0f;
        emit(x, y, half, half, reach, 120, 3.0f);
    }

    for (int i = 0; i < kParticleCount; ++i) {
        const uint32_t p = gParticleEffects + i * kParticleSize;
        if (!(r8(p) & 0x01)) continue;
        const float reach = particle_reach(r8(p + 0x02));
        const float x = to_view_x(r16(p + 0x0A)), y = to_view_y(r16(p + 0x08));
        if (reach <= 0.0f || !on_screen(x, y, 32.0f)) continue;
        const float half = std::max(8.0f, reach * 0.35f);
        emit(x, y, half, half, reach, 110, 2.5f);
    }

    // X parasites and live wires: their hitbox (plus a margin) is the box.
    for (int i = 0; i < kSpriteCount; ++i) {
        const uint32_t p = gSpriteData + i * kSpriteSize;
        const uint16_t status = r16(p);
        if ((status & 0x03) != 0x03 || (status & 0x04)) continue;  // drawn on screen
        if (r8(p + 0x34) & 0x80) continue;                          // secondary sprite
        const uint8_t id = r8(p + 0x1D);
        const bool x_parasite = is_x_parasite(id), wire = id == kSpriteWire;
        if (!x_parasite && !wire) continue;
        const float x = to_view_x(r16(p + 0x04)), y = to_view_y(r16(p + 0x02));
        if (!on_screen(x, y, 48.0f)) continue;
        const float pad = wire ? 6.0f : 3.0f;
        const float top = s16(p + 0x0A) / 4.0f - pad, bottom = s16(p + 0x0C) / 4.0f + pad;
        const float left = s16(p + 0x0E) / 4.0f - pad, right = s16(p + 0x10) / 4.0f + pad;
        OverlayEmitter& e = add_emitter(x + left, y + top, std::max(4.0f, right - left),
                                        std::max(4.0f, bottom - top));
        e.glow = glow_k;
        e.objects_only = true;
        if (wire) {
            // Sector 4's live wires crackle white: a steady white light at
            // the tip that flickers a little, plus the sparks' own glow.
            const uint32_t n = (tick / 3u + static_cast<uint32_t>(i) * 7u) * 2654435761u;
            const float flicker = 0.8f + 0.2f * static_cast<float>((n >> 24) & 0xFF) / 255.0f;
            const float cx = x + (left + right) * 0.5f, cy = y;  // between its two sparks
            add_light(cx, cy, 60.0f * flicker, rgb(235, 242, 255, static_cast<uint8_t>(190 * flicker)));
            add_glow(cx, cy, 24.0f, scaled(rgb(230, 240, 255), 0.45f * glow_k * flicker));
            e.threshold = 80;
            e.tint = rgb(255, 255, 255, 210);
            e.glow = glow_k * 1.3f;
            e.light = 3.0f;
            e.light_radius = 46.0f;
            e.light_alpha = 210;
        } else {
            e.threshold = 90;
            e.light = 2.5f;
            e.light_radius = 32.0f;
            e.light_alpha = 220;
        }
    }

    // Hatches that would open for Samus glow in their own colour.
    const uint8_t security = r8(gEquipment + 0x0D);
    for (int i = 0; i < kHatchCount; ++i) {
        const uint32_t h = gHatchData + i * 4;
        const uint8_t b0 = r8(h), b1 = r8(h + 1);
        const uint8_t lock_type = b0 >> 5;
        const bool exists = b0 & 1, closed = (b1 & 3) == 0, locked = b1 & 4;
        if (!exists || !closed || locked || lock_type > security || lock_type > 4) continue;
        const float x = to_view_x(r8(h + 2) * 64), y = to_view_y(r8(h + 3) * 64);
        if (!on_screen(x + 8.0f, y + 32.0f, 48.0f)) continue;
        OverlayEmitter& e = add_emitter(x - 6.0f, y, 28.0f, 64.0f);
        e.glow = glow_k * 0.9f;
        e.light = 2.0f;
        e.light_radius = 46.0f;
        e.light_alpha = 200;
        if (lock_type == 0) {
            e.threshold = 170;  // white (level 0) hatches: only their brightest light
        } else {
            e.threshold = 80;
            e.min_saturation = 60;  // the coloured cap, not the grey frame
        }
    }

    // Lava (and acid) glow from the surface down and light the room above.
    const uint8_t effect = r8(gCurrentRoomEntry + 0x14);
    const uint16_t liquid = r16(gEffectYPosition);
    if (liquid && (effect == kEffectLava || effect == kEffectLavaHaze || effect == kEffectAcid)) {
        const float top = to_view_y(liquid);
        if (top < vh) {
            const bool acid = effect == kEffectAcid;
            const float from = std::max(0.0f, top - 2.0f);
            OverlayEmitter& body = add_emitter(0.0f, from, vw, vh - from);
            body.threshold = 40;
            body.min_saturation = 40;
            body.glow = glow_k * (acid ? 0.3f : 0.45f);
            body.light = acid ? 1.0f : 1.6f;
            body.light_radius = 0.0f;
            // Lights along the surface, each in the colour beneath it.
            for (float x = 0.0f; x < vw; x += 48.0f) {
                OverlayEmitter& e = add_emitter(x, from, 48.0f, 24.0f);
                e.threshold = 40;
                e.min_saturation = 40;
                e.glow = 0.0f;
                e.light = 0.0f;
                e.light_radius = acid ? 48.0f : 64.0f;
                e.light_alpha = acid ? 130 : 180;
            }
        }
    }

    if (r8(gCurrentPowerBomb) != 0) {
        const float axis = static_cast<float>(r8(gCurrentPowerBomb + 2));
        const float x = to_view_x(r16(gCurrentPowerBomb + 4)), y = to_view_y(r16(gCurrentPowerBomb + 6));
        if (axis > 0.0f && on_screen(x, y, 160.0f))
            add_light(x, y, std::max(40.0f, axis * 1.6f), rgb(255, 228, 170, 255));
    }

    const bool have_hud = build_masks(ivw, ivh, ox, oy);
    OverlayLighting l;
    l.bloom_threshold = kBloomThreshold;
    l.object_mask = g_object_mask.data();
    for (OverlayEmitter& e : g_emitters) e.glow *= g_fade;
    l.emitters = g_emitters.data();
    l.emitter_count = g_emitters.size();
    if (moody) {
        // Darkness eases in and out with g_fade so pausing does not pop.
        auto dim = [&](float dark) {
            return static_cast<uint8_t>(255.0f + (dark - 255.0f) * g_fade);
        };
        l.ambient = rgb(dim(kMoodyAmbient), dim(kMoodyAmbient + 6), dim(kMoodyAmbient + 28));
        l.lights = g_lights.data();
        l.light_count = g_lights.size();
        // The HUD's exact pixels stay fully lit.
        if (have_hud) l.keep_lit_mask = g_hud_mask.data();
        l.emissive = kMoodyEmissive * g_fade;
        l.bloom = kMoodyBloom * g_fade;
    } else {
        l.bloom = kSubtleBloom * g_fade;
    }
    for (OverlayLight& g : g_glows) g.color = scaled(g.color, g_fade);
    l.glows = g_glows.data();
    l.glow_count = g_glows.size();
    ov->lighting(l);
}

const void* mf_lighting_menu_items(std::size_t* count) {
    if (count) *count = std::size(kMenuItems);
    return kMenuItems;
}

int mf_lighting_ui_get(const char* key, int* value_out) {
    if (!key || std::strcmp(key, kMenuItem) != 0) return 0;
    if (!g_loaded && !g_config_path.empty()) {
        g_loaded = true;
        g_mode = read_mode();
    }
    if (value_out) *value_out = g_mode;
    return 1;
}

int mf_lighting_ui_set(const char* key, int value) {
    if (!key || std::strcmp(key, kMenuItem) != 0) return 0;
    if (value < 0 || value >= kMfLightingCount) return 1;
    g_loaded = true;
    g_mode = value;
    if (!g_config_path.empty())
        launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", "lighting",
                              std::to_string(value).c_str());
    return 1;
}

int mf_lighting_ui_enabled(const char* key) {
    (void)key;
    return 1;
}
