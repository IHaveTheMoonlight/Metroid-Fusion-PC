// mf_fast_load.cpp - optional "Fast save loading" for solo play (see
// mf_fast_load.h).
//
// Nothing is reimplemented; four function-entry hooks nudge stock code while
// a "just loaded" flag is set:
//
//   * SpriteLoadRoomSprites: sets the flag for the first room after entering
//     gameplay (loading a file, a new game, continuing after a game over) and
//     clears it on any other room load.
//   * Gunship AI: while the flag is set, the ship's beam-down wait is cut to
//     one frame and Samus is put straight on the floor instead of being
//     lowered over a second.
//   * SamusLoadingSaveGfx: ends the save-load glow at once.
//   * SamusFacingForeground: drops the short turn lock and, on the first
//     button press, hands control back (pose STANDING, facing the way you
//     pressed). That clears the flag, so later saves and data rooms are stock.
//
// The flag lives in unused EWRAM, so save states and rewind carry it.

#include "mf_fast_load.h"

#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <cstdio>
#include <cstring>

namespace {

// --- Guest layout (Metroid Fusion USA, decomp 419e87c) -----------------------
constexpr uint32_t kSpriteLoadRoomSprites = 0x0800F96C;
constexpr uint32_t kSamusFacingForeground = 0x08008B78;
constexpr uint32_t kSamusLoadingSaveGfx = 0x08008C90;
constexpr uint32_t kGunship = 0x08020284;

constexpr uint32_t gCurrentSprite = 0x030006BC;
// gUnk_3000be3: 0 until InitAndLoadGenerics has loaded the first room since
// entering gameplay. (gIsLoadingFile is already clear by then: a file load
// goes through the map screen first.)
constexpr uint32_t gFirstRoomLoaded = 0x03000BE3;
constexpr uint32_t gButtonInput = 0x030011E8;
constexpr uint32_t gDemoState = 0x03001242;
constexpr uint32_t gSamusData = 0x03001244;
constexpr uint32_t kSamusLastWallTouchedMidAir = gSamusData + 0x10;  // turn lock timer here
constexpr uint32_t kSamusDirection = gSamusData + 0x12;
constexpr uint32_t kSamusY = gSamusData + 0x18;

constexpr int kSpritePose = 0x24, kSpriteWork1 = 0x2E, kSpriteWork2 = 0x2F;
constexpr uint8_t kGunshipNavigation = 0x18;   // counts work2 up to 24 (beam)
constexpr uint8_t kGunshipReleasing = 0x45;    // lowers Samus 1 px a frame for work1 frames
constexpr uint8_t kGunshipBeamFrames = 24;
constexpr uint16_t kPixel = 4;                 // sub-pixels

constexpr uint8_t kPoseStanding = 0x00;
constexpr uint8_t kPoseFacingForeground = 0x39;

constexpr uint16_t kKeyRight = 0x10, kKeyLeft = 0x20;
// A, B, d-pad, L and R; Start and Select open menus and are left alone.
constexpr uint16_t kPlayKeys = 0x3F3;

// Unused EWRAM after the Roaming SA-X state (mf_sax.cpp, 0x02035E40).
constexpr uint32_t kFlagAddr = 0x02035EC0;
constexpr uint32_t kArmed = 0x314C5346;  // "FSL1"

bool g_enabled = false;

// --- Guest memory -------------------------------------------------------------
uint8_t* ptr(uint32_t addr, uint32_t len) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus) return nullptr;
    if (addr >= 0x03000000u && addr - 0x03000000u + len <= 0x8000u)
        return bus->iwram_ptr() + (addr - 0x03000000u);
    if (addr >= 0x02000000u && addr - 0x02000000u + len <= 0x40000u)
        return bus->ewram_ptr() + (addr - 0x02000000u);
    return nullptr;
}
uint8_t r8(uint32_t a) { const uint8_t* p = ptr(a, 1); return p ? *p : 0; }
uint16_t r16(uint32_t a) {
    uint16_t v = 0;
    if (const uint8_t* p = ptr(a, 2)) std::memcpy(&v, p, 2);
    return v;
}
void w8(uint32_t a, uint8_t v) { if (uint8_t* p = ptr(a, 1)) *p = v; }
void w16(uint32_t a, uint16_t v) { if (uint8_t* p = ptr(a, 2)) std::memcpy(p, &v, 2); }

bool armed() {
    uint32_t v = 0;
    if (const uint8_t* p = ptr(kFlagAddr, 4)) std::memcpy(&v, p, 4);
    return v == kArmed;
}
void set_armed(bool on) {
    const uint32_t v = on ? kArmed : 0u;
    if (uint8_t* p = ptr(kFlagAddr, 4)) std::memcpy(p, &v, 4);
}

// Owns the call: the guest function returns `value` to its caller.
int return_from_guest(ArmCpuState* cpu, uint32_t value) {
    cpu->R[0] = value;
    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

// --- Hooks ------------------------------------------------------------------------
int on_room_load(uint32_t, int, ArmCpuState*) {
    if (!g_enabled) return 0;
    set_armed(r8(gFirstRoomLoaded) == 0 && r8(gDemoState) == 0);
    return 0;
}

int on_gunship(uint32_t, int, ArmCpuState*) {
    if (!g_enabled || !armed()) return 0;
    const uint8_t pose = r8(gCurrentSprite + kSpritePose);

    if (pose == kGunshipNavigation) {
        // Let the first frame run (it re-enables drawing Samus), then skip
        // the rest of the wait and the beam it spawns.
        const uint8_t t = r8(gCurrentSprite + kSpriteWork2);
        if (t >= 1 && t < kGunshipBeamFrames) w8(gCurrentSprite + kSpriteWork2, kGunshipBeamFrames);
    } else if (pose == kGunshipReleasing) {
        // Do the remaining descent in one step; this frame then releases her.
        const uint8_t left = r8(gCurrentSprite + kSpriteWork1);
        if (left > 1) {
            w16(kSamusY, static_cast<uint16_t>(r16(kSamusY) + (left - 1) * kPixel));
            w8(gCurrentSprite + kSpriteWork1, 1);
        }
    }
    return 0;
}

int on_loading_save_gfx(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu || !armed()) return 0;
    return return_from_guest(cpu, kPoseFacingForeground);
}

int on_facing_foreground(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu || !armed()) return 0;
    w16(kSamusLastWallTouchedMidAir, 0);  // kept even when we decline
    const uint16_t input = r16(gButtonInput);
    if (!(input & kPlayKeys)) return 0;  // keep facing the camera until you play
    if (const uint16_t dir = input & (kKeyRight | kKeyLeft)) w16(kSamusDirection, dir);
    set_armed(false);
    return return_from_guest(cpu, kPoseStanding);
}

bool is_thumb_push(const std::uint8_t* rom_bytes, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    if (off + 2 > size) return false;
    return (rom_bytes[off + 1] & 0xFE) == 0xB4;  // push {..} / push {.., lr}
}

constexpr const char* kHookIds[] = {"mf-fastload-room-load", "mf-fastload-gunship",
                                    "mf-fastload-loading-save", "mf-fastload-foreground"};

}  // namespace

void mf_fast_load_init(const std::uint8_t* rom_bytes, std::size_t size, bool enabled) {
    g_enabled = false;
    for (const char* id : kHookIds) gba_mod_set_function_hook_enabled(id, 0);
    if (!enabled) return;
    for (uint32_t addr : {kSpriteLoadRoomSprites, kSamusFacingForeground, kSamusLoadingSaveGfx, kGunship}) {
        if (!rom_bytes || !is_thumb_push(rom_bytes, size, addr)) {
            std::fprintf(stderr, "fast save loading: ROM layout not recognized (0x%08X); disabled\n",
                         static_cast<unsigned>(addr));
            return;
        }
    }
    gba_mod_register_function_entry_plugin(kHookIds[0], kSpriteLoadRoomSprites, 1, &on_room_load);
    gba_mod_register_function_entry_plugin(kHookIds[1], kGunship, 1, &on_gunship);
    gba_mod_register_function_entry_plugin(kHookIds[2], kSamusLoadingSaveGfx, 1, &on_loading_save_gfx);
    gba_mod_register_function_entry_plugin(kHookIds[3], kSamusFacingForeground, 1, &on_facing_foreground);
    for (const char* id : kHookIds) gba_mod_set_function_hook_enabled(id, 1);
    g_enabled = true;
    std::fprintf(stderr, "fast save loading: enabled\n");
}
