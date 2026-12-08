// mf_lighting.cpp - present-time lighting (see mf_lighting.h).
//
// Reads guest RAM, OAM and VRAM on the guest thread during the present (the
// frame is finished, nothing is running) and never writes them. Positions
// are in the game's sub-pixels (4 per pixel); a thing's screen position is
// (position - gBg1XPosition) / 4 minus live BG1 screen-shake delta inside the
// native 240x160 picture, which the widescreen/zoom view keeps centred.
//
// Glowing things are "emitters": boxes of the presented frame around a beam,
// an X, a lit hatch, a terminal or a lava pool. The host extracts bright
// pixels inside each box, preserves thin self-emissive fixtures, and casts
// 2D soft wall shadows from the room's clipdata grid.

#include "mf_lighting.h"
#include "mf_widescreen.h"

#include "gba_bus.h"
#include "gba_ppu.h"
#include "host_overlay.h"
#include "launcher_ini.h"
#include "recomp_runtime_ui.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <array>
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

const char* const kMfLightingNames[kMfLightingCount] = {"Off", "Subtle", "Moody", "Retro"};

namespace {

using gbarecomp::OverlayColor;
using gbarecomp::OverlayEmitter;
using gbarecomp::OverlayLight;
using gbarecomp::OverlayLighting;
using gbarecomp::OverlayOccluderGrid;

// --- Guest RAM (stock USA / MARS) -------------------------------------------
constexpr uint32_t gCurrentArea = 0x0300002C;
constexpr uint32_t gCurrentRoom = 0x0300002D;
constexpr uint32_t gEffectYPosition = 0x03000044;    // liquid surface, sub-pixels; 0 = none
constexpr uint32_t gBackgroundsData = 0x03000084;    // pClipDecomp +0x18, w +0x1C, h +0x1E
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
constexpr uint32_t gTilemapPointers = 0x03004DDC;    // pClipCollisions +0x04
constexpr uint32_t gHatchData = 0x03004DEC;          // 6 x 4
constexpr uint32_t gColorFadingStage = 0x03004E59;   // non-zero during door/room fade-in/out

constexpr int kSpriteCount = 24, kSpriteSize = 0x38;
constexpr int kParticleCount = 16, kParticleSize = 0x0C;
constexpr int kProjectileCount = 16, kProjectileSize = 0x20;
constexpr int kHatchCount = 6;
constexpr uint8_t kEffectLava = 2, kEffectLavaHaze = 3, kEffectAcid = 4;
constexpr uint8_t kSpriteWire = 0x25;

gba::GbaBus* bus() { return gbarecomp::active_bus(); }
const uint8_t* ptr(uint32_t addr, uint32_t len) {
    gba::GbaBus* b = bus();
    if (!b) return nullptr;
    if (addr >= 0x03000000u && addr - 0x03000000u + len <= 0x8000u)
        return b->iwram_ptr() + (addr - 0x03000000u);
    if (addr >= 0x02000000u && addr - 0x02000000u + len <= 0x40000u)
        return b->ewram_ptr() + (addr - 0x02000000u);
    if (addr >= 0x08000000u && b->rom_ptr() && addr - 0x08000000u + len <= b->rom_size())
        return b->rom_ptr() + (addr - 0x08000000u);
    return nullptr;
}
uint8_t r8(uint32_t a) { const uint8_t* p = ptr(a, 1); return p ? *p : 0; }
uint16_t r16(uint32_t a) {
    uint16_t v = 0;
    if (const uint8_t* p = ptr(a, 2)) std::memcpy(&v, p, 2);
    return v;
}
uint32_t r32(uint32_t a) {
    uint32_t v = 0;
    if (const uint8_t* p = ptr(a, 4)) std::memcpy(&v, p, 4);
    return v;
}
int16_t s16(uint32_t a) { return static_cast<int16_t>(r16(a)); }

int wrap_delta(int d, int period) {
    d %= period;
    if (d < -period / 2) d += period;
    if (d >= period / 2) d -= period;
    return d;
}

// --- Settings -----------------------------------------------------------------
constexpr const char* kMenuItem = "fusion.lighting";
const RecompRuntimeUiItem kMenuItems[] = {
    {kMenuItem, "Graphics", "Lighting",
     "Subtle: soft coloured glows around shots, explosions, X, lit hatches and lava, "
     "and dual-scale bloom on bright pixels; rooms keep their brightness. Moody: "
     "linear-space lighting with cool hue-shifted shadows, 2D wall shadows, HDR beam "
     "punch and vivid neon fixtures. Retro: Moody with LutLight2D-style quantized "
     "pixel-art light bands. Drawn over the picture; the game itself is unchanged. "
     "Also on the launcher's Q.O.L/Extras page.",
     RECOMP_RUNTIME_UI_CHOICE, 0, kMfLightingCount - 1, 1, kMfLightingNames,
     kMfLightingCount, nullptr},
};

std::string g_config_path;
bool g_loaded = false;
int g_mode = kMfLightingOff;
float g_fade = 0.0f;  // 0..1, eases lighting in and out of gameplay

// Moody: adaptive ambient light level (0-255, bluer in shadow), measured from
// each room's actual rendered BG luminance and GBA room-dim properties so well-lit
// areas stay bright while naturally dark areas deepen organically.
constexpr float kMoodyAmbientBright = 204.0f;
constexpr float kMoodyAmbientDark = 104.0f;
constexpr float kMoodySelfEmissive = 0.45f;
constexpr float kMoodyEmissive = 0.22f;
constexpr float kMoodyBloom = 0.14f, kSubtleBloom = 0.11f;
constexpr float kMoodyGlow = 0.60f, kSubtleGlow = 0.42f;
constexpr float kBloomThreshold = 0.76f;

// Measures natural room darkness in [0, 1] strictly from the live rendered
// non-HUD background pixels + GBA room dim properties / BLDY darken register.
// Zero hardcoded area or room IDs.
float measure_room_darkness(const uint8_t* frame_rgb, const uint8_t* obj_ids,
                            int vw, int vh, int ox, int oy,
                            uint8_t bg0_prop, const gba::GbaBus* b) {
    float prop_floor = 0.0f;
    // Naturally dim / shadow / nightmare rooms flagged in the room header.
    if (bg0_prop == 0x45u || bg0_prop == 0x41u || bg0_prop == 0x49u || bg0_prop == 0x44u) {
        prop_floor = 0.72f;
    }

    float bld_dark = 0.0f;
    if (b) {
        const uint8_t* io = b->io().raw();
        uint16_t bldcnt = 0;
        std::memcpy(&bldcnt, io + 0x50u, 2);
        const uint8_t mode = static_cast<uint8_t>((bldcnt >> 6) & 3u);
        const uint8_t bldy = static_cast<uint8_t>(io[0x54u] & 0x1Fu);
        if (mode == 3u && bldy > 0u && bldy < 14u) {
            bld_dark = std::clamp(static_cast<float>(bldy) / 14.0f, 0.0f, 1.0f);
        }
    }

    float luma_dark = 0.0f;
    if (frame_rgb && vw >= 240 && vh >= 160) {
        const int x0 = std::clamp(ox + 8, 0, vw);
        const int x1 = std::clamp(ox + 232, 0, vw);
        const int y0 = std::clamp(oy + 20, 0, vh);  // skip top HUD row
        const int y1 = std::clamp(oy + 156, 0, vh);
        double sum_luma = 0.0;
        int dark_px = 0;
        int count = 0;
        for (int y = y0; y < y1; y += 4) {
            const uint8_t* row = frame_rgb + static_cast<std::size_t>(y) * vw * 3u;
            const uint8_t* orow = obj_ids ? (obj_ids + static_cast<std::size_t>(y) * vw) : nullptr;
            for (int x = x0; x < x1; x += 4) {
                if (orow && orow[x] != 0xFFu) continue;  // background pixels only
                const float r = static_cast<float>(row[x * 3 + 0]) / 255.0f;
                const float g = static_cast<float>(row[x * 3 + 1]) / 255.0f;
                const float bl = static_cast<float>(row[x * 3 + 2]) / 255.0f;
                const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * bl;
                sum_luma += lum;
                if (lum < 0.14f) ++dark_px;
                ++count;
            }
        }
        if (count >= 32) {
            const float mean_luma = static_cast<float>(sum_luma / static_cast<double>(count));
            // Ignore mid-fade black frames so transitions don't spike darkness.
            if (mean_luma >= 0.02f) {
                const float dark_frac = static_cast<float>(dark_px) / static_cast<float>(count);
                // Normal well-lit rooms (SRX/TRO/PYR/AQA/ARC/Main Deck halls) sit
                // around mean_luma 0.22..0.48; naturally dark rooms sit <= 0.15
                // with >= 55% dark background pixels.
                const float t_luma = std::clamp((0.23f - mean_luma) / 0.12f, 0.0f, 1.0f);
                const float t_frac = std::clamp((dark_frac - 0.48f) / 0.34f, 0.0f, 1.0f);
                luma_dark = std::clamp(t_luma * 0.65f + t_frac * 0.35f, 0.0f, 1.0f);
            } else {
                return -1.0f;  // mid-transition black screen: keep previous value
            }
        }
    }

    return std::max({prop_floor, bld_dark, luma_dark});
}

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
    if (type <= 4) return 38;          // beams
    if (type <= 9) return 56;          // charged beams
    if (type <= 14) return 50;         // missiles
    if (type == 15) return 52;         // flare
    if (type == 16 || type == 17) return 32;  // bomb fuses
    if (type == 18) return 26;         // diffusion flake
    return 0;
}

// Same for a particle effect: hits, explosions, trails, absorbs.
float particle_reach(uint8_t effect) {
    switch (effect) {
    case 0x01: return 66;                                   // bomb explosion
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: return 36;  // beam hits
    case 0x08: case 0x0A: case 0x0B: return 64;             // missile explosions
    case 0x09: case 0x0C: case 0x0D: return 82;             // super / charged diffusion / no-shake super
    case 0x1A: case 0x1B: case 0x1C: case 0x1E: return 44;  // absorbing an X
    case 0x1D: return 66;                                   // absorbing a core X
    case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: return 56;  // explosions 1-6
    case 0x2B: return 46;                                   // fire
    case 0x2C: return 62;                                   // absorbing suit
    case 0x2D: case 0x2E: case 0x2F: case 0x30: case 0x32:
    case 0x34: case 0x3A: return 60;                        // explosions 7-10 & smoke/tail
    case 0x3B: case 0x3D: case 0x3E: case 0x3F: case 0x40: return 60;  // kills
    case 0x41: case 0x42: return 82;                        // getting a suit / beams
    case 0x43: case 0x44: case 0x45: return 30;             // charging
    default:
        if (effect >= 0x0E && effect <= 0x20) return 24;    // trails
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
    switch (id) {
    case 0x0E:                                              // Core-X target
    case 0x32: case 0x34: case 0x36: case 0x38: case 0x40:  // standard X parasites
    case 0x56: case 0x57: case 0x58: case 0x59:             // Charge/Wide/Plasma/Wave Core-X
    case 0xAF: case 0xB9: case 0xC2:                        // Varia-pre Core-X, Aqua X, Ice Core-X
        return true;
    default:
        return false;
    }
}

bool is_glowing_pad(uint8_t id) {
    // Navigation, Data, Save, and Energy/Ammo Recharge pads.
    return id == 0x19 || id == 0x1E || id == 0x1F || id == 0x28 || id == 0x29 || id == 0x2A;
}

constexpr std::size_t kMax = 96;
std::vector<OverlayLight> g_lights, g_glows;
std::vector<OverlayEmitter> g_emitters;
std::vector<uint8_t> g_hud_mask, g_object_mask, g_occ_grid;

OverlayColor scaled(OverlayColor c, float k) {
    c.a = static_cast<uint8_t>(std::clamp(c.a * k, 0.0f, 255.0f));
    return c;
}

void add_light(float x, float y, float radius, OverlayColor c, bool cast_shadows = false) {
    if (g_lights.size() < kMax) g_lights.push_back({x, y, radius, c, cast_shadows});
}
void add_glow(float x, float y, float radius, OverlayColor c) {
    if (g_glows.size() < kMax) g_glows.push_back({x, y, radius, c, false});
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

// Build HUD & non-Samus OBJ pixel masks directly from the PPU's latched
// winning OAM index map (zero duplicate OAM rasterization, 100% priority,
// mosaic, window, and VBlank accurate). Falls back to empty masks on the
// single frame before OBJ-ID capture has latched.
bool build_masks_from_ppu(const uint8_t* obj_ids, int vw, int vh) {
    const std::size_t px = static_cast<std::size_t>(vw) * vh;
    g_object_mask.assign(px, 0);
    gba::GbaBus* b = bus();
    if (!b || !obj_ids) return false;

    MfHudObj hud[8];
    const unsigned hud_n = mf_widescreen_hud_objs(b, hud, 8);
    const uint8_t* oam = b->oam_ptr();

    // 0 = ignored (Samus / BG), 1 = HUD, 2 = glowing sprite OBJ.
    std::array<uint8_t, 128> oam_kind{};
    for (unsigned i = 0; i < hud_n && i < 128u; ++i) oam_kind[i] = 1u;
    for (unsigned i = hud_n; i < 128u; ++i) {
        uint16_t a0 = 0, a2 = 0;
        std::memcpy(&a0, oam + i * 8u, 2);
        std::memcpy(&a2, oam + i * 8u + 4u, 2);
        if (!(a0 & 0x2000u) && (a2 >> 12) <= 1u) continue;  // Samus palette rows 0-1
        oam_kind[i] = 2u;
    }

    if (hud_n) g_hud_mask.assign(px, 0);
    uint8_t* const obj_dst = g_object_mask.data();
    uint8_t* const hud_dst = hud_n ? g_hud_mask.data() : nullptr;
    for (std::size_t i = 0; i < px; ++i) {
        const uint8_t id = obj_ids[i];
        if (id >= 128u) continue;
        const uint8_t k = oam_kind[id];
        if (k == 2u) obj_dst[i] = 1u;
        else if (k == 1u && hud_dst) hud_dst[i] = 1u;
    }
    return hud_n != 0;
}

// Extract the visible slice of the room's 16x16 clipdata collision grid for
// 2D polar shadow casting (~400 bytes, <2us).
OverlayOccluderGrid build_occluders(int vw, int vh, float ox, float oy,
                                    float camx_px, float camy_px) {
    OverlayOccluderGrid grid;
    const uint32_t clip_addr = r32(gBackgroundsData + 0x18u);
    const int clip_w = r16(gBackgroundsData + 0x1Cu);
    const int clip_h = r16(gBackgroundsData + 0x1Eu);
    const uint32_t col_addr = r32(gTilemapPointers + 4u);
    if (clip_w <= 0 || clip_h <= 0 || clip_w > 256 || clip_h > 256 || !col_addr) return grid;
    const uint8_t* clip = ptr(clip_addr, static_cast<uint32_t>(clip_w * clip_h * 2));
    if (!clip) return grid;

    // View pixel (vx, vy) maps to world pixel (vx - ox + camx_px, vy - oy + camy_px).
    const float world_left = -ox + camx_px - 16.0f;
    const float world_top = -oy + camy_px - 16.0f;
    const float world_right = static_cast<float>(vw) - ox + camx_px + 16.0f;
    const float world_bottom = static_cast<float>(vh) - oy + camy_px + 16.0f;
    const int bx0 = std::clamp(static_cast<int>(std::floor(world_left / 16.0f)), 0, clip_w - 1);
    const int by0 = std::clamp(static_cast<int>(std::floor(world_top / 16.0f)), 0, clip_h - 1);
    const int bx1 = std::clamp(static_cast<int>(std::ceil(world_right / 16.0f)), bx0 + 1, clip_w);
    const int by1 = std::clamp(static_cast<int>(std::ceil(world_bottom / 16.0f)), by0 + 1, clip_h);
    const int gw = bx1 - bx0;
    const int gh = by1 - by0;
    g_occ_grid.assign(static_cast<std::size_t>(gw) * gh, 0u);
    for (int by = by0; by < by1; ++by) {
        const uint8_t* row = clip + static_cast<std::size_t>(by) * clip_w * 2u;
        uint8_t* dst = g_occ_grid.data() + static_cast<std::size_t>(by - by0) * gw;
        for (int bx = bx0; bx < bx1; ++bx) {
            uint16_t val = 0;
            std::memcpy(&val, row + bx * 2u, 2);
            if (val == 0u || (val & 0x8000u)) continue;
            if (r8(col_addr + val) == 1u)  // CLIPDATA_TYPE_SOLID
                dst[bx - bx0] = 1u;
        }
    }
    grid.cells = g_occ_grid.data();
    grid.width = gw;
    grid.height = gh;
    grid.origin_x = static_cast<float>(bx0 * 16) - camx_px + ox;
    grid.origin_y = static_cast<float>(by0 * 16) - camy_px + oy;
    grid.cell_size = 16.0f;
    return grid;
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
    ov->request_obj_id_capture(g_mode != kMfLightingOff);

    static int shown_mode = kMfLightingOff;
    static bool first = true;
    static uint32_t tick = 0;

    // Interpolated frames reuse the GPU textures already built for the current
    // 60 Hz guest frame and do not advance fade or flicker clocks.
    if (ov->is_interpolated_present()) {
        if (g_fade > 0.0f && shown_mode != kMfLightingOff) {
            OverlayLighting cached;
            ov->lighting(cached);
        }
        return;
    }

    gba::GbaBus* b = bus();
    const bool in_room = mf_widescreen_is_live_gameplay(b);
    const bool gameplay = in_room && !banner_showing();

    if (gameplay) {
        shown_mode = g_mode;
    } else if (g_fade <= 0.0f) {
        shown_mode = g_mode;
    }
    const int mode = shown_mode;
    const float target = mode != kMfLightingOff && gameplay ? 1.0f : 0.0f;
    if (first) g_fade = target;  // a loaded game starts lit, not easing in
    first = false;
    ++tick;
    // Snap off immediately when leaving a live room (pause map, cutscenes,
    // loading — where an expanded view stretches 240x160), while easing
    // smoothly for in-room message banners. Ignore g_ws_pillarbox on a native
    // 240x160 view because mf_widescreen_frame does not run to clear it after
    // savestate loads.
    static uint8_t last_area = 0xFF, last_room = 0xFF;
    static float room_darkness = 0.0f;
    static bool room_darkness_locked = false;

    const bool expanded_view = ov->view_width() > 240 || ov->view_height() > 160;
    if (!in_room || (expanded_view && gba::g_ws_pillarbox)) {
        g_fade = 0.0f;
        room_darkness_locked = false;
    } else {
        g_fade += std::clamp(target - g_fade, -0.08f, 0.08f);
    }
    if (g_fade <= 0.0f || mode == kMfLightingOff) return;

    const int ivw = ov->view_width(), ivh = ov->view_height();
    const float vw = static_cast<float>(ivw), vh = static_cast<float>(ivh);
    const float ox = std::floor((vw - 240.0f) * 0.5f);
    const float oy = std::floor((vh - 160.0f) * 0.5f);

    // Include live BG1HOFS/VOFS screen-shake delta so lights, emitters and
    // 2D shadows stay locked to the room during explosions and boss stomps.
    const int camx = r16(gBg1XPosition), camy = r16(gBg1YPosition);
    int shake_x = 0, shake_y = 0;
    if (b) {
        const uint8_t* io = b->io().raw();
        uint16_t hofs = 0, vofs = 0;
        std::memcpy(&hofs, io + 0x14u, 2);
        std::memcpy(&vofs, io + 0x16u, 2);
        shake_x = wrap_delta(static_cast<int>(hofs & 511u) - ((camx >> 2) & 511), 512);
        shake_y = wrap_delta(static_cast<int>(vofs & 255u) - ((camy >> 2) & 255), 256);
    }
    const float camx_px = static_cast<float>(camx) * 0.25f + static_cast<float>(shake_x);
    const float camy_px = static_cast<float>(camy) * 0.25f + static_cast<float>(shake_y);
    auto to_view_x = [&](int x) { return static_cast<float>(x) * 0.25f - camx_px + ox; };
    auto to_view_y = [&](int y) { return static_cast<float>(y) * 0.25f - camy_px + oy; };
    auto on_screen = [&](float x, float y, float margin) {
        return x > -margin && x < vw + margin && y > -margin && y < vh + margin;
    };

    const bool retro = mode == kMfLightingRetro;
    const bool moody = mode == kMfLightingMoody || retro;
    // Naturally dark spotlight rooms (BG_PROP_DARK_ROOM = 0x43) already render
    // the game's built-in BG0 darkness veil + Samus spotlight. Never layer a
    // second competing darkness mask or Samus spotlight circle on top of it —
    // keep ambient neutral and apply only clean, clipped glows inside her ring.
    const uint8_t bg0_prop = r8(gCurrentRoomEntry + 1);
    const bool native_dark_room = bg0_prop == 0x43u;

    // Track per-room natural darkness smoothly (snapping on room entry once
    // door color-fading completes, ignoring Power Bomb flashes).
    const uint8_t cur_area = r8(gCurrentArea), cur_room = r8(gCurrentRoom);
    if (cur_area != last_area || cur_room != last_room) {
        last_area = cur_area;
        last_room = cur_room;
        room_darkness_locked = false;
    }
    if (!native_dark_room && r8(gCurrentPowerBomb) == 0 && r8(gColorFadingStage) == 0) {
        const float measured = measure_room_darkness(
            ov->frame_rgb(), ov->obj_ids(), ivw, ivh,
            static_cast<int>(ox), static_cast<int>(oy), bg0_prop, b);
        if (measured >= 0.0f) {
            if (!room_darkness_locked) {
                room_darkness = measured;
                room_darkness_locked = true;
            } else {
                room_darkness += (measured - room_darkness) * 0.08f;
            }
        }
    }

    g_lights.clear();
    g_glows.clear();
    g_emitters.clear();
    const float glow_k = moody ? kMoodyGlow : kSubtleGlow;
    const float samus_sx = to_view_x(r16(gSamusData + 0x16));
    const float samus_sy = to_view_y(r16(gSamusData + 0x18)) - 16.0f;
    auto in_dark_ring = [&](float x, float y, float pad) -> bool {
        if (!native_dark_room) return true;
        const float dx = x - samus_sx, dy = y - samus_sy;
        const float lim = 64.0f + pad;
        return dx * dx + dy * dy <= lim * lim;
    };

    // A box around (cx, cy) of half-size hw x hh whose bright pixels glow.
    auto emit = [&](float cx, float cy, float hw, float hh, float reach, uint8_t threshold,
                    float light, float glow_scale = 0.55f, uint8_t light_alpha = 155) -> OverlayEmitter& {
        OverlayEmitter& e = add_emitter(cx - hw, cy - hh, hw * 2.0f, hh * 2.0f);
        e.threshold = threshold;
        e.glow = in_dark_ring(cx, cy, 8.0f) ? (glow_k * glow_scale) : 0.0f;
        e.light = (!native_dark_room && in_dark_ring(cx, cy, 8.0f)) ? light : 0.0f;
        e.light_radius = (!native_dark_room && in_dark_ring(cx, cy, 8.0f)) ? reach : 0.0f;
        e.light_alpha = light_alpha;
        e.objects_only = true;
        return e;
    };

    // Samus carries a soft wall-occluded light (omitted in built-in BG0 dark
    // spotlight rooms so we never clash with the game's own spotlight circle).
    const float sx = to_view_x(r16(gSamusData + 0x16)), sy = to_view_y(r16(gSamusData + 0x18));
    if (on_screen(sx, sy, 96.0f)) {
        const uint8_t pose = r8(gSamusData + 0x01);
        const bool ball = pose == 0x0C || pose == 0x0D || pose == 0x0F || pose == 0x10 ||
                          pose == 0x12 || pose == 0x14 || pose == 0x1B || pose == 0x32 ||
                          pose == 0x33;
        const float cy = sy - (ball ? 7.0f : 18.0f);
        if (!native_dark_room) {
            const uint8_t outer_a = static_cast<uint8_t>(62.0f + 56.0f * room_darkness);
            const uint8_t inner_a = static_cast<uint8_t>(92.0f + 82.0f * room_darkness);
            add_light(sx, cy, 90.0f, rgb(255, 238, 214, outer_a), true);
            add_light(sx, cy, 46.0f, rgb(255, 244, 226, inner_a), true);
        }
        // Movement auras: shinespark gold, speed booster blue, screw attack green.
        const int xv = std::abs(s16(gSamusData + 0x1A));
        OverlayColor aura{0, 0, 0, 0};
        float reach = 0.0f;
        if (pose >= 0x23 && pose <= 0x25) aura = rgb(255, 228, 120, 175), reach = 64.0f;
        else if (xv > 112) aura = rgb(120, 215, 255, 165), reach = 56.0f;
        else if (pose == 0x1E) aura = rgb(130, 255, 140, 165), reach = 52.0f;
        if (reach > 0.0f) {
            if (!native_dark_room) add_light(sx, cy, reach, aura, true);
            add_glow(sx, cy, reach * 0.45f, scaled(aura, 0.28f * glow_k));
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
        emit(x, y, half, half, reach, 135, 1.25f, 0.55f, 155);
    }

    // Particles: hits, explosions, trails, absorbs.
    for (int i = 0; i < kParticleCount; ++i) {
        const uint32_t p = gParticleEffects + i * kParticleSize;
        const uint8_t st = r8(p);
        if ((st & 0x03) != 0x03 || (st & 0x08)) continue;  // exists + onscreen + drawn
        const float reach = particle_reach(r8(p + 0x02));
        if (reach <= 0.0f) continue;
        const bool abs_pos = (st & 0x40) != 0;
        const float x = abs_pos ? static_cast<float>(r16(p + 0x0A)) + ox
                                : to_view_x(r16(p + 0x0A));
        const float y = abs_pos ? static_cast<float>(r16(p + 0x08)) + oy
                                : to_view_y(r16(p + 0x08));
        if (!on_screen(x, y, 32.0f)) continue;
        const float half = std::max(8.0f, reach * 0.35f);
        emit(x, y, half, half, reach, 135, 1.05f, 0.50f, 145);
    }

    // X parasites, Core-X bosses, live wires, and glowing station pads.
    for (int i = 0; i < kSpriteCount; ++i) {
        const uint32_t p = gSpriteData + i * kSpriteSize;
        const uint16_t status = r16(p);
        if ((status & 0x03) != 0x03 || (status & 0x04)) continue;  // drawn on screen
        if (r8(p + 0x34) & 0x80) continue;                          // secondary sprite
        const uint8_t id = r8(p + 0x1D);
        const bool x_parasite = is_x_parasite(id);
        const bool wire = id == kSpriteWire;
        const bool pad = is_glowing_pad(id);
        if (!x_parasite && !wire && !pad) continue;
        const float x = to_view_x(r16(p + 0x04)), y = to_view_y(r16(p + 0x02));
        if (!on_screen(x, y, 48.0f)) continue;
        if (!in_dark_ring(x, y, 12.0f)) continue;
        const float pad_px = wire ? 6.0f : (pad ? 8.0f : 3.0f);
        const float top = s16(p + 0x0A) / 4.0f - pad_px, bottom = s16(p + 0x0C) / 4.0f + pad_px;
        const float left = s16(p + 0x0E) / 4.0f - pad_px, right = s16(p + 0x10) / 4.0f + pad_px;
        OverlayEmitter& e = add_emitter(x + left, y + top, std::max(4.0f, right - left),
                                        std::max(4.0f, bottom - top));
        e.objects_only = !pad;  // pads include BG console glow too
        if (wire) {
            const uint32_t n = (tick / 3u + static_cast<uint32_t>(i) * 7u) * 2654435761u;
            const float flicker = 0.8f + 0.2f * static_cast<float>((n >> 24) & 0xFF) / 255.0f;
            const float cx = x + (left + right) * 0.5f, cy = y;
            if (!native_dark_room) {
                add_light(cx, cy, 56.0f * flicker,
                          rgb(235, 242, 255, static_cast<uint8_t>(145 * flicker)), true);
            }
            add_glow(cx, cy, 20.0f, scaled(rgb(230, 240, 255), 0.30f * glow_k * flicker));
            e.threshold = 120;
            e.tint = rgb(255, 255, 255, 170);
            e.glow = glow_k * 0.65f;
            e.light = native_dark_room ? 0.0f : 1.35f;
            e.light_radius = native_dark_room ? 0.0f : 40.0f;
            e.light_alpha = 155;
        } else if (pad) {
            e.threshold = 135;
            e.min_saturation = 50;
            e.glow = glow_k * 0.40f;
            e.light = native_dark_room ? 0.0f : 0.90f;
            e.light_radius = native_dark_room ? 0.0f : 38.0f;
            e.light_alpha = 120;
        } else {
            // X parasites & Core-X: subtle, colourful highlight glow without blowing out.
            e.threshold = 145;
            e.glow = glow_k * 0.30f;
            e.light = native_dark_room ? 0.0f : 0.75f;
            e.light_radius = native_dark_room ? 0.0f : 24.0f;
            e.light_alpha = 105;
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
        if (!in_dark_ring(x + 8.0f, y + 32.0f, 16.0f)) continue;
        OverlayEmitter& e = add_emitter(x - 4.0f, y, 24.0f, 64.0f);
        e.glow = glow_k * 0.50f;
        e.light = native_dark_room ? 0.0f : 1.0f;
        e.light_radius = native_dark_room ? 0.0f : 40.0f;
        e.light_alpha = 135;
        if (lock_type == 0) {
            e.threshold = 180;  // white (level 0) hatches: only their brightest light
        } else {
            e.threshold = 110;
            e.min_saturation = 60;  // coloured cap, not the grey frame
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
            body.threshold = 70;
            body.min_saturation = 45;
            body.glow = glow_k * (acid ? 0.24f : 0.34f);
            body.light = native_dark_room ? 0.0f : (acid ? 0.85f : 1.15f);
            body.light_radius = 0.0f;
            if (!native_dark_room) {
                for (float x = 0.0f; x < vw; x += 48.0f) {
                    OverlayEmitter& e = add_emitter(x, from, 48.0f, 24.0f);
                    e.threshold = 70;
                    e.min_saturation = 45;
                    e.glow = 0.0f;
                    e.light = 0.0f;
                    e.light_radius = acid ? 46.0f : 58.0f;
                    e.light_alpha = acid ? 105 : 140;
                }
            }
        }
    }

    if (r8(gCurrentPowerBomb) != 0) {
        const float axis = static_cast<float>(r8(gCurrentPowerBomb + 2));
        const float x = to_view_x(r16(gCurrentPowerBomb + 4)), y = to_view_y(r16(gCurrentPowerBomb + 6));
        if (axis > 0.0f && on_screen(x, y, 160.0f))
            add_light(x, y, std::max(44.0f, axis * 1.5f), rgb(255, 228, 170, 210), false);
    }

    const bool have_hud = build_masks_from_ppu(ov->obj_ids(), ivw, ivh);
    OverlayLighting l;
    l.bloom_threshold = kBloomThreshold;
    l.object_mask = ov->obj_ids() ? g_object_mask.data() : nullptr;
    for (OverlayEmitter& e : g_emitters) e.glow *= g_fade;
    l.emitters = g_emitters.data();
    l.emitter_count = g_emitters.size();
    if (moody && !native_dark_room) {
        const float base_amb = kMoodyAmbientBright +
                               (kMoodyAmbientDark - kMoodyAmbientBright) * room_darkness;
        auto dim = [&](float dark) {
            const float c = std::clamp(dark, 0.0f, 255.0f);
            return static_cast<uint8_t>(255.0f + (c - 255.0f) * g_fade);
        };
        const float blue_lift = 10.0f + 16.0f * room_darkness;
        l.ambient = rgb(dim(base_amb), dim(base_amb + 4.0f), dim(base_amb + blue_lift));
        l.lights = g_lights.data();
        l.light_count = g_lights.size();
        if (have_hud) l.keep_lit_mask = g_hud_mask.data();
        l.self_emissive = kMoodySelfEmissive * g_fade;
        l.emissive = kMoodyEmissive * g_fade;
        l.bloom = kMoodyBloom * g_fade;
        l.occluders = build_occluders(ivw, ivh, ox, oy, camx_px, camy_px);
        l.shadow_wall_bleed = 10.0f;
        l.linear_shading = true;
        l.shadow_hue_shift = (0.20f + 0.30f * room_darkness) * g_fade;
        l.hdr_boost = 0.12f * g_fade;
        l.retro_bands = retro ? 6 : 0;
    } else {
        // Subtle mode, or built-in BG_PROP_DARK_ROOM (where GBA already owns
        // the room darkness — apply only clean bloom & clipped glows so there
        // is zero conflict with the built-in spotlight darkness).
        l.bloom = (native_dark_room ? kSubtleBloom * 0.75f : kSubtleBloom) * g_fade;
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
