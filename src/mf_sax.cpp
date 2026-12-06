// mf_sax.cpp - optional "Roaming SA-X" for solo play (see mf_sax.h).
//
// The SA-X is the game's own Sector 5 (ARC) SA-X sprite. Nothing is
// reimplemented: five function-entry hooks steer stock code.
//
//   * SpriteLoadRoomSprites (room load): decides whether the SA-X is in the
//     room being entered, makes graphics room for it and spawns the sprite
//     (the same field writes SpriteSpawnPrimary performs).
//   * SaXArc (its AI, every frame): finishes setup on its second frame (moves
//     a wandering SA-X to its spot and drops it in), holds a following SA-X in
//     the doorway for the computed delay, and records where it is.
//   * EventCheckOn_PowerBombsDownloaded / EventCheckOn_EngagedSaXArc: answered
//     for this sprite only (caller must be the ARC SA-X code), so SaXArcInit
//     takes its "walk in" or "chase through the door" branch.
//   * SpriteUpdate (every in-game frame): timers, and the music calls, made by
//     running the game's own fade-to-track routine (unk_372c) with a return
//     trap back into SpriteUpdate.
//
// Graphics: the SA-X body is streamed into OBJ gfx row 0 and its projectiles
// live in row 1 (palette rows 8-9). Room sprites using rows 0-1 are moved to
// free rows (VRAM + palette copy and a new spriteset slot); sprites that
// cannot be moved are removed, unless they matter (bosses, pads, items...), in
// which case the SA-X does not enter.
//
// Between encounters the SA-X walks the sector map one screen at a time,
// drifting towards Samus (how fast and how hard it homes in depends on the
// frequency setting). It turns up when Samus enters the room it is in, and it
// never steps into the room she is standing in, so it is always met at a door.
//
// Radar (mf_radar.cpp): the heart monitor next to the minimap reports how close
// it is: green while it is far off or resting, through yellow to red as it gets
// closer, red while it is in the room or chasing.
//
// State lives in unused EWRAM, so save states and rewind keep it consistent
// with the game. The netplay runner never calls mf_sax_init.

#include "mf_sax.h"

#include "mf_radar.h"
#include "mf_sprite_rows.h"

#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>

namespace {

// --- Guest layout (Metroid Fusion USA, decomp 419e87c) -----------------------
constexpr uint32_t kSpriteLoadRoomSprites = 0x0800F96C;
constexpr uint32_t kSpriteUpdate = 0x0800E7E8;
constexpr uint32_t kSaXArc = 0x080199A8;
constexpr uint32_t kSaXArcCodeBegin = 0x08018F50;  // src/sprites_AI/sa_x_arc.c
constexpr uint32_t kSaXArcCodeEnd = 0x08019C28;
constexpr uint32_t kEventPowerBombsDownloaded = 0x08060CC0;
constexpr uint32_t kEventEngagedSaXArc = 0x08060CA8;
constexpr uint32_t kFadeToTrack = 0x0800372C;  // unk_372c(timer, track, priority)
// Return trap for host-initiated guest calls: an address inside the cartridge
// header logo, which the game never executes.
constexpr uint32_t kReturnTrap = 0x08000010;

constexpr uint32_t gCurrentArea = 0x0300002C;
constexpr uint32_t gCurrentRoom = 0x0300002D;
constexpr uint32_t gCurrentRoomEntry = 0x030000A4;  // struct RoomEntry
constexpr uint32_t gSaXSpawnPosition = 0x030000DC;  // {u16 x, u16 y}
constexpr uint32_t gSpriteData = 0x03000140;        // [24] x 0x38
constexpr uint32_t gSpritesetSpriteIds = 0x03000680;
constexpr uint32_t gSpritesetSpriteGfxSlots = 0x0300068F;
constexpr uint32_t gCurrentSprite = 0x030006BC;
constexpr uint32_t gEscapeStatus = 0x030008D7;
constexpr uint32_t gIsLoadingFile = 0x03000B8B;
// 0 until the first room since entering gameplay (file load, new game, game
// over) has loaded; gIsLoadingFile is already clear by then on a file load.
constexpr uint32_t gFirstRoomLoaded = 0x03000BE3;
constexpr uint32_t gFrameCounter16 = 0x03000002;
constexpr uint32_t gMinimapX = 0x03000031;
constexpr uint32_t gMinimapY = 0x03000032;
constexpr uint32_t gOamData = 0x03000DE8;
constexpr uint32_t gNextOamSlot = 0x030011EE;
constexpr uint32_t gMinimapData = 0x02034800;  // this sector's whole map
constexpr uint32_t gDemoState = 0x03001242;
constexpr uint32_t gSamusData = 0x03001244;
constexpr uint32_t kSamusX = gSamusData + 0x16;
constexpr uint32_t kSamusY = gSamusData + 0x18;

constexpr uint32_t kRoomEnemyData = gCurrentRoomEntry + 0x08;  // const u8*
constexpr uint32_t kRoomMusicTrack = gCurrentRoomEntry + 0x16;
constexpr uint32_t kRoomMapX = gCurrentRoomEntry + 0x0E;
constexpr uint32_t kRoomMapY = gCurrentRoomEntry + 0x0F;

// struct SpriteData field offsets.
constexpr int kSpriteSize = 0x38;
constexpr int kMaxSprites = 24;
constexpr int kStatus = 0x00, kY = 0x02, kX = 0x04, kSpriteId = 0x1D,
              kRoomSlot = 0x1E, kGfxSlot = 0x1F, kBgPriority = 0x21,
              kDrawOrder = 0x22, kRamSlot = 0x23, kPose = 0x24,
              kSamusCollision = 0x25, kIgnoreSamusTimer = 0x26, kWork1 = 0x2E,
              kProperties = 0x34, kNumberOfX = 0x36;
constexpr uint8_t kSecondarySprite = 1u << 7;  // kProperties
constexpr uint16_t kStatusExists = 1u << 0, kStatusOnScreen = 1u << 1,
                   kStatusNotDrawn = 1u << 2, kStatusDetected = 1u << 10,
                   kStatusHidden = 1u << 13;
constexpr uint8_t kSscHurtsSamus = 2;
constexpr uint8_t kPoseFallingInit = 0x15;
constexpr uint8_t kPoseWaitingInDoor = 0x19;        // PB branch of SaXArcInit
constexpr uint8_t kPoseWaitingInDoorChase = 0x1B;   // engaged branch
constexpr uint8_t kPoseOpeningDoorChase = 0x1C;

constexpr uint8_t kSaXArcId = 0xA0;
constexpr uint8_t kUnusedSpriteId = 0x10;  // empty spriteset entry
constexpr uint8_t kMarker = 0xEE;          // roomSlot of our SA-X
constexpr int kSpritesetEntries = 15;

constexpr uint32_t kSaXGfx = 0x082E6D60;   // sSpritesGraphicsPointers[ARC]
constexpr uint32_t kSaXPal = 0x082E7D60;   // sSpritesPalettePointers[ARC]
constexpr uint32_t kObjGfxRows = 0x06014000;  // VRAM_OBJ + 0x4000, 2 KB/row
constexpr uint32_t kObjPalRows = 0x05000300;  // PALRAM_OBJ + 0x100, 32 B/row
constexpr int kRowBytes = 2048, kPalRowBytes = 32, kRows = 8, kSaXRows = 2;

constexpr uint16_t kMusicSaXAppearance = 21;

// Sprites whose presence in a room's enemy list makes it off-limits for a
// wandering SA-X: bosses and their doors, save / recharge / Navigation / data
// / security / control pads, abilities, story props and events, and every
// scripted SA-X. (It can still follow you into these rooms.)
bool blocks_wandering(uint8_t id) {
    switch (id) {
    case 0x0E:                                     // Core-X target
    case 0x11:                                     // SA-X elevator
    case 0x19: case 0x1A: case 0x1C: case 0x1E:    // nav, gunship, security, data
    case 0x1F:                                     // save
    case 0x20:                                     // Box ceiling debris
    case 0x28: case 0x29: case 0x2A:               // recharge
    case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F: case 0x30:  // stabilizers
    case 0x3A:                                     // Arachnus
    case 0x3F: case 0x40:                          // morph ball, Core-X formation
    case 0x44: case 0x45: case 0x46: case 0x47: case 0x48: case 0x49:  // abilities
    case 0x4B: case 0x4C: case 0x4D:               // Zazabi, Omega husk, ice ability
    case 0x51: case 0x52: case 0x53: case 0x54: case 0x55:  // Yakuza, statue, scientist, Nettori, Box 2
    case 0x56: case 0x57: case 0x58: case 0x59:    // beam Core-X
    case 0x62:                                     // Box
    case 0x65: case 0x66: case 0x67: case 0x68: case 0x69:  // control pads
    case 0x77:                                     // Box debris
    case 0x8C: case 0x8D:                          // SA-X (TRO 1, NOC)
    case 0x8E:                                     // pre-destroyed data pad
    case 0x9F:                                     // shake trigger (events)
    case 0xA0:                                     // SA-X (ARC)
    case 0xA6:                                     // Serris
    case 0xAF:                                     // Core-X before Varia core
    case 0xB2:                                     // destroyed data pad
    case 0xBA: case 0xBB: case 0xBC:               // Metroid, lab debris, SA-X lab
    case 0xC0: case 0xC1: case 0xC2: case 0xC3: case 0xC4:  // SA-X boss/monster, ice Core-X, Omega, gunship end
    case 0xC6: case 0xC7: case 0xC8: case 0xC9: case 0xCA:  // frozen Ridley, door locks, cutscene, husk
    case 0xCB: case 0xCD: case 0xCE:               // Ridley, SA-X (TRO 2), Nightmare
        return true;
    default:
        return id >= 0x8F && id <= 0x9E;           // Gadora (boss doors)
    }
}

// Sprites that are never removed to free graphics rows for the SA-X: all of
// the above plus anything that is part of the room rather than an enemy
// (barriers, gates, platforms, hatches, hazards, banners, animals).
bool is_protected_sprite(uint8_t id) {
    if (blocks_wandering(id)) return true;
    switch (id) {
    case 0x14: case 0x16: case 0x17:               // Zebesian wall, gate, platform
    case 0x1D: case 0x21:                          // area / message banner
    case 0x23: case 0x24: case 0x25:               // electric water, wire
    case 0x35:                                     // toxic gas
    case 0x41: case 0x42: case 0x43:               // Geron (missile)
    case 0x4A: case 0x4E: case 0x4F: case 0x50:    // movable platforms
    case 0x5F:                                     // lava plume
    case 0x75:                                     // missile hatch
    case 0x89: case 0x8A:                          // Zoro cocoon / husk
    case 0xA1:                                     // elevator pad
    case 0xA7:                                     // pillar
    case 0xAA: case 0xAB: case 0xAC:               // bubbles, water drop
    case 0xB0: case 0xB1:                          // escape timer digits
    case 0xB6: case 0xB7: case 0xB8:               // Etecoon, tire swing, Dachora
    case 0xBF:                                     // continual X spawner
    case 0xC5:                                     // electric water (Box 2)
    case 0xCC:                                     // pre-spawn
        return true;
    default:
        return id >= 0x78 && id <= 0x87;           // Geron (super missile, power bomb)
    }
}

// --- Tuning (frames at 60 Hz) -------------------------------------------------
// Per frequency setting: rare, normal, frequent, relentless.
struct Pace {
    uint32_t grace;               // no SA-X right after loading
    uint32_t cool_min, cool_max;  // after it loses you
    uint32_t rest_min, rest_max;  // after it wanders off unnoticed
    uint32_t step;                // frames per map screen it walks
    uint32_t bias;                // % of steps taken towards Samus
    int place_min;                // screens away it starts hunting from
};
constexpr Pace kPaces[4] = {
    {90 * 60, 240 * 60, 360 * 60, 180 * 60, 300 * 60, 6 * 60, 30, 10},
    {45 * 60, 90 * 60, 180 * 60, 60 * 60, 120 * 60, 4 * 60, 45, 8},
    {30 * 60, 45 * 60, 90 * 60, 30 * 60, 60 * 60, 150, 60, 7},
    {15 * 60, 20 * 60, 40 * 60, 15 * 60, 30 * 60, 90, 80, 6},
};
const Pace* g_pace = &kPaces[1];
constexpr uint32_t kLinger = 60 * 60;           // it stays in its room this long
constexpr uint32_t kDoorDelay = 45;             // reach the door, open it
constexpr uint32_t kUnitsPerFrame = 10;         // ~2.5 px/frame while running
constexpr uint32_t kLoseGap = 5 * 60;           // more than this behind: lost
constexpr uint8_t kLoseRooms = 2;               // left this many rooms first: lost
constexpr int kMinSpawnBlocks = 6;              // from Samus

// --- Persistent state (guest EWRAM, unused padding before gNeverReformBlocks) -
constexpr uint32_t kStateAddr = 0x02035E40;
constexpr uint32_t kMagic = 0x32584153;  // "SAX2"

enum Mode : uint8_t { kNone = 0, kLingering = 1, kChasing = 2 };
enum Spawn : uint8_t { kNoSpawn = 0, kWander = 1, kWanderQuiet = 2, kFollow = 3 };

#pragma pack(push, 1)
struct State {
    uint32_t magic;
    uint32_t rng;
    uint32_t timer;        // kNone: cooldown. kLingering: time left away from it.
    uint16_t follow_wait;  // frames a following SA-X stays in the doorway
    uint16_t spawn_x, spawn_y;
    uint16_t sax_x, sax_y, samus_x, samus_y;  // last observed positions
    uint8_t mode;
    uint8_t area, room;    // where the SA-X is
    uint8_t rooms_ahead;   // rooms left before it caught up
    uint8_t prev_area, prev_room;
    uint8_t spawn;         // Spawn waiting for its second-frame setup
    uint8_t present;       // our SA-X exists in the current room
    uint8_t waiting;       // it was still hidden in its doorway
    uint8_t music;         // we changed the music and owe a restore
    uint8_t kill;          // remove sprites that still use rows 0-1
    uint8_t hunting;       // hunt_* holds where it is on the map
    uint8_t hunt_area, hunt_x, hunt_y;
    uint16_t hunt_step;    // frames to its next step
};
#pragma pack(pop)
static_assert(sizeof(State) <= 0x80, "state must fit the free EWRAM gap");

bool g_enabled = false;
bool g_roaming = false;  // random rooms (the "Roaming SA-X" option)
// MF_SAX_DEBUG=1: no grace or cooldown, every eligible room, decisions logged.
bool g_debug = false;

// --- Guest memory -------------------------------------------------------------
uint8_t* ptr(uint32_t addr, uint32_t len = 1) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus) return nullptr;
    auto in = [&](uint32_t base, uint32_t size) {
        return addr >= base && addr - base + len <= size;
    };
    if (in(0x03000000u, 0x8000u)) return bus->iwram_ptr() + (addr - 0x03000000u);
    if (in(0x02000000u, 0x40000u)) return bus->ewram_ptr() + (addr - 0x02000000u);
    if (in(0x06000000u, 0x18000u)) return bus->vram_ptr() + (addr - 0x06000000u);
    if (in(0x05000000u, 0x400u)) return bus->pal_ptr() + (addr - 0x05000000u);
    return nullptr;
}

const uint8_t* rom(uint32_t addr, uint32_t len) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus || !bus->rom_ptr() || addr < 0x08000000u) return nullptr;
    const std::size_t offset = addr - 0x08000000u;
    if (offset + len > bus->rom_size()) return nullptr;
    return bus->rom_ptr() + offset;
}

uint8_t r8(uint32_t a) { const uint8_t* p = ptr(a); return p ? *p : 0; }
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
void w8(uint32_t a, uint8_t v) { if (uint8_t* p = ptr(a)) *p = v; }
void w16(uint32_t a, uint16_t v) { if (uint8_t* p = ptr(a, 2)) std::memcpy(p, &v, 2); }

bool load(State& s) {
    const uint8_t* p = ptr(kStateAddr, sizeof(State));
    if (!p) return false;
    std::memcpy(&s, p, sizeof(State));
    return s.magic == kMagic;
}
void save(const State& s) {
    if (uint8_t* p = ptr(kStateAddr, sizeof(State))) std::memcpy(p, &s, sizeof(State));
}

uint32_t next_random(State& s) {
    uint32_t x = s.rng ? s.rng : 0x9E3779B9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    s.rng = x;
    return x;
}
uint32_t random_between(State& s, uint32_t lo, uint32_t hi) {
    return lo + next_random(s) % (hi - lo + 1);
}

void reset(State& s, uint32_t cooldown) {
    const uint32_t seed = s.magic == kMagic ? s.rng : 0;
    std::memset(&s, 0, sizeof(s));
    s.magic = kMagic;
    s.rng = seed ^ (static_cast<uint32_t>(r16(gFrameCounter16)) * 0x45D9F3Bu) ^ 0xA5A5u;
    s.timer = cooldown;
}

void lose(State& s) {
    s.mode = kNone;
    s.rooms_ahead = 0;
    s.timer = g_debug ? 0 : random_between(s, g_pace->cool_min, g_pace->cool_max);
    s.hunting = 0;  // it starts again from far away
}

// --- Host-initiated guest calls -------------------------------------------------
struct GuestCall { uint32_t fn, a0, a1, a2; };
std::deque<GuestCall> g_calls;
ArmCpuState g_saved{};
bool g_in_call = false;
bool g_skip_frame_hook = false;

void queue_fade_to_track(uint16_t timer, uint16_t track, uint8_t priority) {
    if (g_calls.size() < 4) g_calls.push_back({kFadeToTrack, timer, track, priority});
}

// --- Room inspection -------------------------------------------------------------
uint8_t enemy_sprite_id(uint8_t slot) {
    slot &= 0x7F;
    if (slot > 0x10) return r8(gSpritesetSpriteIds + ((slot - 1) % 16));
    return static_cast<uint8_t>(slot - 1);
}

template <typename F> void for_each_room_enemy(F&& f) {
    const uint32_t list = r32(kRoomEnemyData);
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint8_t* e = rom(list + i * 3u, 3);
        if (!e) e = ptr(list + i * 3u, 3);
        if (!e || e[0] == 0xFF) break;
        f(e[0], e[1], e[2]);
    }
}

// Spritesets are shared between rooms, so only the room's own enemy list
// says what is actually in it.
bool room_blocks_wandering() {
    bool blocked = false;
    for_each_room_enemy([&](uint8_t, uint8_t, uint8_t slot) {
        if (blocks_wandering(enemy_sprite_id(slot))) blocked = true;
    });
    return blocked;
}

// The game keeps one global SA-X state, so ours cannot share a room with a
// scripted SA-X encounter.
bool room_has_scripted_sax() {
    bool found = false;
    for_each_room_enemy([&](uint8_t, uint8_t, uint8_t slot) {
        switch (enemy_sprite_id(slot)) {
        case 0x11: case 0x8C: case 0x8D: case 0xA0: case 0xBC:
        case 0xC0: case 0xC1: case 0xC9: case 0xCD:
            found = true;
            break;
        default:
            break;
        }
    });
    return found;
}

// Collision type of a clipdata block (CLIPDATA_TYPE_*), 0xFF if unknown.
constexpr uint32_t gClipDecomp = 0x0300009C;      // gBackgroundsData.pClipDecomp
constexpr uint32_t gClipWidth = 0x030000A0;
constexpr uint32_t gClipHeight = 0x030000A2;
constexpr uint32_t gClipCollisions = 0x03004DE0;  // gTilemapAndClipPointers.pClipCollisions
constexpr uint8_t kClipAir = 0, kClipSolid = 1, kClipLastSlope = 7, kClipPlatform = 12;

struct ClipMap {
    uint32_t map = 0, collisions = 0;
    int w = 0, h = 0;
    uint8_t at(int x, int y) const {
        if (x < 0 || x >= w || y < 0) return kClipSolid;
        if (y >= h) return kClipAir;
        const uint16_t v = r16(map + 2u * static_cast<uint32_t>(y * w + x));
        if (v & 0x8000u) return 0xFF;
        const uint8_t* t = rom(collisions + v, 1);
        return t ? *t : 0xFF;
    }
    bool air(int x, int y) const { return at(x, y) == kClipAir; }
    bool floor(int x, int y) const {
        const uint8_t t = at(x, y);
        return (t >= kClipSolid && t <= kClipLastSlope) || t == kClipPlatform;
    }
};

// Picks a spot on solid floor with room for the SA-X to stand and walk, away
// from Samus and preferably at her height (so it is on a path she can use).
bool pick_spawn(State& s) {
    ClipMap m;
    m.map = r32(gClipDecomp);
    m.collisions = r32(gClipCollisions);
    m.w = r16(gClipWidth);
    m.h = r16(gClipHeight);
    if (!ptr(m.map, 2) || !rom(m.collisions, 1) || m.w < 8 || m.h < 6 || m.w * m.h > 0x3000)
        return false;
    const int samus_bx = r16(kSamusX) / 64, samus_by = r16(kSamusY) / 64;
    int best = -1, bx = 0, by = 0;
    for (int x = 2; x < m.w - 2; ++x) {
        for (int y = 3; y < m.h - 1; ++y) {
            if (!m.floor(x, y + 1)) continue;
            bool clear = true;
            for (int dx = -1; dx <= 1 && clear; ++dx)
                for (int dy = 0; dy < 3 && clear; ++dy)
                    clear = m.air(x + dx, y - dy);
            if (!clear) continue;
            const int dxb = std::abs(x - samus_bx), dyb = std::abs(y - samus_by);
            if (dxb < kMinSpawnBlocks && dyb < kMinSpawnBlocks) continue;
            const int score = dxb * 4 - dyb * 6 + static_cast<int>(next_random(s) % 12);
            if (score > best) { best = score; bx = x; by = y; }
        }
    }
    if (best < 0) return false;
    s.spawn_x = static_cast<uint16_t>(bx * 64 + 32);
    s.spawn_y = static_cast<uint16_t>(by * 64 + 64);
    return true;
}

// Frees OBJ gfx rows 0-1 (and palette rows 8-9) for the SA-X and loads its
// sheet there. Returns false if the room cannot host it.
bool make_room_for_sax(bool* kill) {
    *kill = false;
    const uint8_t* sax_gfx = rom(kSaXGfx, kSaXRows * kRowBytes);
    const uint8_t* sax_pal = rom(kSaXPal, kSaXRows * kPalRowBytes);
    uint8_t* vram = ptr(kObjGfxRows, kRows * kRowBytes);
    uint8_t* pal = ptr(kObjPalRows, kRows * kPalRowBytes);
    uint8_t* slots = ptr(gSpritesetSpriteGfxSlots, kSpritesetEntries);
    const uint8_t* ids = ptr(gSpritesetSpriteIds, kSpritesetEntries);
    if (!sax_gfx || !sax_pal || !vram || !pal || !slots || !ids) return false;

    auto rows_of = [&](int i) {
        const uint8_t id = ids[i];
        const int n = id < sizeof(kSpriteRows) ? kSpriteRows[id] : 1;
        return n ? n : 1;
    };
    auto used = [&](int i) { return ids[i] != kUnusedSpriteId && ids[i] > 0x10; };

    bool occupied[kRows] = {};
    for (int i = 0; i < kSpritesetEntries; ++i) {
        if (!used(i) || slots[i] < kSaXRows) continue;
        for (int r = slots[i]; r < slots[i] + rows_of(i) && r < kRows; ++r) occupied[r] = true;
    }

    // Groups of entries sharing a gfx slot in rows 0-1.
    for (int g = 0; g < kSaXRows; ++g) {
        int n = 0;
        bool keep = false;
        for (int i = 0; i < kSpritesetEntries; ++i) {
            if (!used(i) || slots[i] != g) continue;
            if (rows_of(i) > n) n = rows_of(i);
            keep = keep || is_protected_sprite(ids[i]);
        }
        if (n == 0) continue;
        int target = -1;
        for (int r = kSaXRows; r + n <= kRows && target < 0; ++r) {
            bool free = true;
            for (int k = r; k < r + n; ++k) free = free && !occupied[k];
            if (free) target = r;
        }
        if (target < 0) {
            if (keep) return false;
            *kill = true;  // remove them on the SA-X's first frame
            continue;
        }
        uint8_t tmp_gfx[kRows * kRowBytes];
        uint8_t tmp_pal[kRows * kPalRowBytes];
        std::memcpy(tmp_gfx, vram + g * kRowBytes, n * kRowBytes);
        std::memcpy(tmp_pal, pal + g * kPalRowBytes, n * kPalRowBytes);
        std::memcpy(vram + target * kRowBytes, tmp_gfx, n * kRowBytes);
        std::memcpy(pal + target * kPalRowBytes, tmp_pal, n * kPalRowBytes);
        for (int k = target; k < target + n; ++k) occupied[k] = true;
        if (g_debug) std::fprintf(stderr, "[sax] moved gfx row %d (%d rows) to %d\n", g, n, target);
        for (int i = 0; i < kSpritesetEntries; ++i)
            if (used(i) && slots[i] == g) slots[i] = static_cast<uint8_t>(target);
    }

    std::memcpy(vram, sax_gfx, kSaXRows * kRowBytes);
    std::memcpy(pal, sax_pal, kSaXRows * kPalRowBytes);
    return true;
}

void kill_conflicting_sprites() {
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if (!(r16(base + kStatus) & kStatusExists)) continue;
        if (r8(base + kRoomSlot) == kMarker) continue;
        if (r8(base + kSpriteId) <= 0x10 || r8(base + kGfxSlot) >= kSaXRows) continue;
        if (is_protected_sprite(r8(base + kSpriteId))) continue;
        w16(base + kStatus, 0);
    }
}

// Same field writes as SpriteSpawnPrimary, into the first free slot. Room
// sprites have not been loaded yet, so this is normally slot 0.
bool spawn_sprite() {
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if (r16(base + kStatus) & kStatusExists) continue;
        uint8_t* p = ptr(base, kSpriteSize);
        if (!p) return false;
        std::memset(p, 0, kSpriteSize);
        w16(base + kStatus, kStatusExists | kStatusOnScreen | kStatusNotDrawn);
        w16(base + kY, r16(kSamusY));
        w16(base + kX, r16(kSamusX));
        w8(base + kSpriteId, kSaXArcId);
        w8(base + kRoomSlot, kMarker);
        w8(base + kGfxSlot, 0);
        w8(base + kBgPriority, 2);
        w8(base + kDrawOrder, 4);
        w8(base + kRamSlot, static_cast<uint8_t>(i));
        w8(base + kIgnoreSamusTimer, 1);
        w8(base + kNumberOfX, 1);
        return true;
    }
    return false;
}

// Room loads through a door store Samus's entry point (half a block back into
// the door) in gSaXSpawnPosition. Her height is adjusted afterwards to keep her
// relative position in a tall door, so allow a few blocks of slack. Elevator
// rides change the area and do not count.
bool entered_through_door(uint8_t area, uint8_t prev_area) {
    if (area != prev_area) return false;
    const int32_t x = r16(gSaXSpawnPosition), y = r16(gSaXSpawnPosition + 2);
    return std::abs(x - static_cast<int32_t>(r16(kSamusX))) <= 64 &&
           std::abs(y - static_cast<int32_t>(r16(kSamusY))) <= 4 * 64;
}

// --- The SA-X on the map -----------------------------------------------------------
// Minimap tiles are one screen (15x10 blocks) each; rooms are rectangles of
// them starting at the room entry's map position.
constexpr int kMapDim = 32;

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

Rect room_rect() {
    Rect r;
    r.x = r8(kRoomMapX);
    r.y = r8(kRoomMapY);
    const int cw = r16(gClipWidth), ch = r16(gClipHeight);
    r.w = cw > 5 ? (cw - 5) / 15 + 1 : 1;
    r.h = ch > 5 ? (ch - 5) / 10 + 1 : 1;
    return r;
}

// The map screen an object at (x, y) (sub-pixels) in this room is on.
void map_tile_of(uint16_t x, uint16_t y, uint8_t* tx, uint8_t* ty) {
    const Rect r = room_rect();
    const int bx = std::max(0, x / 64 - 2), by = std::max(0, y / 64 - 2);
    *tx = static_cast<uint8_t>(std::clamp(r.x + std::min(bx / 15, r.w - 1), 0, kMapDim - 1));
    *ty = static_cast<uint8_t>(std::clamp(r.y + std::min(by / 10, r.h - 1), 0, kMapDim - 1));
}

bool is_room_tile(int x, int y) {
    if (x < 0 || y < 0 || x >= kMapDim || y >= kMapDim) return false;
    return (r16(gMinimapData + 2u * static_cast<uint32_t>(y * kMapDim + x)) & 0x3FF) != 0xA0;
}

bool samus_tile(int* x, int* y) {
    *x = r8(gMinimapX);
    *y = r8(gMinimapY);
    return *x < kMapDim && *y < kMapDim;
}

int map_distance(const State& s) {
    int sx, sy;
    if (!samus_tile(&sx, &sy)) return -1;
    return std::abs(sx - s.hunt_x) + std::abs(sy - s.hunt_y);
}

// Starts it on a random screen of this sector at least place_min screens from
// Samus (the farthest one in a small sector).
void place_hunter(State& s) {
    int sx, sy;
    if (!samus_tile(&sx, &sy)) return;
    const Rect here = room_rect();
    int far_x = -1, far_y = -1, far_d = -1, n = 0, px = -1, py = -1;
    for (int y = 0; y < kMapDim; ++y) {
        for (int x = 0; x < kMapDim; ++x) {
            if (!is_room_tile(x, y) || here.contains(x, y)) continue;
            const int d = std::abs(x - sx) + std::abs(y - sy);
            if (d > far_d) { far_d = d; far_x = x; far_y = y; }
            if (d >= g_pace->place_min && next_random(s) % static_cast<uint32_t>(++n) == 0) {
                px = x;
                py = y;
            }
        }
    }
    if (px < 0) { px = far_x; py = far_y; }
    if (px < 0) return;
    s.hunting = 1;
    s.hunt_area = r8(gCurrentArea);
    s.hunt_x = static_cast<uint8_t>(px);
    s.hunt_y = static_cast<uint8_t>(py);
    s.hunt_step = static_cast<uint16_t>(g_pace->step);
    if (g_debug) std::fprintf(stderr, "[sax] hunting from %d,%d (samus %d,%d)\n", px, py, sx, sy);
}

// One screen in any direction along the map, mostly towards Samus, but never
// into the room she is in: she meets it when she walks into its room.
void step_hunter(State& s) {
    int sx, sy;
    if (!samus_tile(&sx, &sy)) return;
    const Rect here = room_rect();
    static constexpr int kDirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    int options[4], count = 0, best = -1, best_d = 1 << 20;
    const uint32_t tie = next_random(s);
    for (int i = 0; i < 4; ++i) {
        const int k = static_cast<int>((i + tie) & 3);
        const int x = s.hunt_x + kDirs[k][0], y = s.hunt_y + kDirs[k][1];
        if (!is_room_tile(x, y) || here.contains(x, y)) continue;
        options[count++] = k;
        const int d = std::abs(x - sx) + std::abs(y - sy);
        if (d < best_d) { best_d = d; best = k; }
    }
    if (!count) return;
    const int k = next_random(s) % 100 < g_pace->bias ? best : options[next_random(s) % count];
    s.hunt_x = static_cast<uint8_t>(s.hunt_x + kDirs[k][0]);
    s.hunt_y = static_cast<uint8_t>(s.hunt_y + kDirs[k][1]);
}

// Once a frame while the SA-X is between encounters.
void tick_hunter(State& s) {
    if (!g_roaming || s.mode != kNone || s.timer || r8(gEscapeStatus)) return;
    const uint8_t area = r8(gCurrentArea);
    if (!s.hunting || s.hunt_area != area) {
        place_hunter(s);
        return;
    }
    if (s.hunt_step > 1) {
        --s.hunt_step;
        return;
    }
    s.hunt_step = static_cast<uint16_t>(g_pace->step);
    step_hunter(s);
}

// --- Hooks ------------------------------------------------------------------------
int on_room_load(uint32_t, int, ArmCpuState*) {
    if (!g_enabled) return 0;
    State s{};
    const bool valid = load(s);
    const uint8_t area = r8(gCurrentArea), room = r8(gCurrentRoom);
    const bool was_present = valid && s.present;

    if (r8(gIsLoadingFile) || !r8(gFirstRoomLoaded) || r8(gDemoState)) {
        reset(s, g_debug ? 0 : g_pace->grace);
        s.prev_area = area;
        s.prev_room = room;
        save(s);
        return 0;
    }
    if (!valid) {
        // First room since the option was turned on (or an old save state).
        reset(s, g_debug ? 0 : g_pace->grace);
        s.prev_area = 0xFF;
        s.prev_room = 0xFF;
    }

    s.present = 0;
    s.spawn = kNoSpawn;
    s.kill = 0;
    const bool escape = r8(gEscapeStatus) != 0;
    const bool same_room = area == s.prev_area && room == s.prev_room;
    uint8_t plan = kNoSpawn;
    s.rng ^= static_cast<uint32_t>(area) << 8 ^ room ^ static_cast<uint32_t>(r16(gFrameCounter16)) << 16;

    if (same_room) {
        // Reloaded in place (returning from a cutscene or menu): put it back.
        if (was_present && !escape) plan = kWanderQuiet;
    } else if (s.mode == kChasing) {
        const uint32_t dx = static_cast<uint32_t>(std::abs(s.sax_x - s.samus_x));
        const uint32_t dy = static_cast<uint32_t>(std::abs(s.sax_y - s.samus_y));
        const uint32_t gap = kDoorDelay + (dx + 2 * dy) / kUnitsPerFrame +
                             (s.waiting ? s.follow_wait : 0u);
        s.rooms_ahead = s.waiting ? static_cast<uint8_t>(s.rooms_ahead + 1) : 0;
        const bool door = entered_through_door(area, s.prev_area);
        if (!door || escape || room_has_scripted_sax() || gap > kLoseGap || s.rooms_ahead >= kLoseRooms) {
            if (g_debug)
                std::fprintf(stderr, "[sax] lost: door=%d spawn=(%u,%u) samus=(%u,%u) gap=%u ahead=%u\n",
                             door ? 1 : 0, r16(gSaXSpawnPosition),
                             r16(gSaXSpawnPosition + 2), r16(kSamusX), r16(kSamusY),
                             static_cast<unsigned>(gap), s.rooms_ahead);
            lose(s);
        } else {
            plan = kFollow;
            s.follow_wait = static_cast<uint16_t>(gap);
        }
    } else if (s.mode == kLingering) {
        if (s.area == area && s.room == room && !escape && !room_blocks_wandering()) plan = kWander;
    } else if (g_roaming && s.timer == 0 && !escape && !room_blocks_wandering() &&
               (g_debug || (s.hunting && s.hunt_area == area &&
                            room_rect().contains(s.hunt_x, s.hunt_y)))) {
        plan = kWander;
    }

    if (plan != kNoSpawn && plan != kFollow && !pick_spawn(s))
        plan = kNoSpawn;
    bool kill = false;
    if (plan != kNoSpawn && (!make_room_for_sax(&kill) || !spawn_sprite())) {
        if (g_debug) std::fprintf(stderr, "[sax] no room for it here\n");
        if (plan == kFollow) lose(s);
        plan = kNoSpawn;
    }

    if (plan != kNoSpawn) {
        s.present = 1;
        s.spawn = plan;
        s.kill = kill ? 1 : 0;
        s.area = area;
        s.room = room;
        if (plan == kFollow) {
            s.mode = kChasing;
            s.waiting = 1;
        } else {
            s.waiting = 0;
            if (s.mode != kLingering || plan == kWander) s.timer = kLinger;
            s.mode = kLingering;
        }
    } else {
        s.waiting = 0;
        if (s.music) {
            // It is not here: fade back to this room's own music.
            queue_fade_to_track(30, r16(kRoomMusicTrack), 0);
            s.music = 0;
        }
    }
    if (g_debug)
        std::fprintf(stderr, "[sax] room %u-%u plan=%u mode=%u timer=%u wait=%u ahead=%u kill=%u\n",
                     area, room, plan, s.mode, static_cast<unsigned>(s.timer), s.follow_wait,
                     s.rooms_ahead, s.kill);
    s.prev_area = area;
    s.prev_room = room;
    save(s);
    return 0;
}

int on_sax_ai(uint32_t, int, ArmCpuState*) {
    if (!g_enabled || r8(gCurrentSprite + kRoomSlot) != kMarker) return 0;
    State s{};
    if (!load(s)) return 0;
    const uint8_t pose = r8(gCurrentSprite + kPose);
    uint16_t status = r16(gCurrentSprite + kStatus);

    if (s.kill) {
        kill_conflicting_sprites();
        s.kill = 0;
    }
    if ((s.spawn == kWander || s.spawn == kWanderQuiet) && pose == kPoseWaitingInDoor) {
        // SaXArcInit parked it hidden in the entry door; drop it in at its spot.
        w16(gCurrentSprite + kY, s.spawn_y);
        w16(gCurrentSprite + kX, s.spawn_x);
        status &= static_cast<uint16_t>(~kStatusHidden);
        w16(gCurrentSprite + kStatus, status);
        w8(gCurrentSprite + kSamusCollision, kSscHurtsSamus);
        w8(gCurrentSprite + kPose, kPoseFallingInit);
        if (s.spawn == kWander) {
            queue_fade_to_track(10, kMusicSaXAppearance, 8);
            s.music = 1;
        }
        s.spawn = kNoSpawn;
    }

    s.waiting = 0;
    if (pose == kPoseWaitingInDoorChase) {
        // Hold it in the doorway until it has "caught up".
        if (s.follow_wait > 1) {
            --s.follow_wait;
            w8(gCurrentSprite + kWork1, 2);
        } else {
            s.follow_wait = 0;
            w8(gCurrentSprite + kWork1, 1);
        }
        s.waiting = 1;
        s.spawn = kNoSpawn;
    } else if (pose == kPoseOpeningDoorChase) {
        s.follow_wait = r8(gCurrentSprite + kWork1);
        s.waiting = 1;
    }

    if (s.waiting || (status & kStatusDetected)) {
        s.mode = kChasing;
        s.music = 1;
    }
    s.sax_x = r16(gCurrentSprite + kX);
    s.sax_y = r16(gCurrentSprite + kY);
    s.samus_x = r16(kSamusX);
    s.samus_y = r16(kSamusY);
    map_tile_of(s.sax_x, s.sax_y, &s.hunt_x, &s.hunt_y);
    s.hunt_area = r8(gCurrentArea);
    s.hunting = 1;
    save(s);
    return 0;
}

int answer_event(ArmCpuState* cpu, bool power_bombs_downloaded) {
    if (!g_enabled || !cpu) return 0;
    const uint32_t lr = cpu->R[14] & ~1u;
    if (lr < kSaXArcCodeBegin || lr >= kSaXArcCodeEnd) return 0;
    if (r8(gCurrentSprite + kRoomSlot) != kMarker) return 0;
    State s{};
    if (!load(s)) return 0;
    const bool follow = s.spawn == kFollow;
    cpu->R[0] = (power_bombs_downloaded ? !follow : follow) ? 1u : 0u;
    cpu->R[15] = lr;
    return 1;
}
int on_event_power_bombs(uint32_t, int, ArmCpuState* cpu) { return answer_event(cpu, true); }
int on_event_engaged_arc(uint32_t, int, ArmCpuState* cpu) { return answer_event(cpu, false); }

int on_sprite_update(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu) return 0;
    if (g_skip_frame_hook) {
        g_skip_frame_hook = false;
        return 0;
    }
    State s{};
    if (!load(s) && !r8(gIsLoadingFile) && !r8(gDemoState)) {
        // Enabled mid-room (or an old save state): start the clock here.
        reset(s, g_debug ? 0 : g_pace->grace);
        s.prev_area = r8(gCurrentArea);
        s.prev_room = r8(gCurrentRoom);
    }
    if (s.magic == kMagic) {
        if (s.mode == kNone && s.timer) {
            --s.timer;
        } else if (s.mode == kLingering && !s.present) {
            if (s.timer) --s.timer;
            if (!s.timer) {
                s.mode = kNone;
                s.timer = random_between(s, g_pace->rest_min, g_pace->rest_max);
            }
        }
        tick_hunter(s);
        save(s);
    }
    if (g_calls.empty() || g_in_call) return 0;
    const GuestCall call = g_calls.front();
    g_calls.pop_front();
    g_saved = *cpu;
    g_in_call = true;
    cpu->R[0] = call.a0;
    cpu->R[1] = call.a1;
    cpu->R[2] = call.a2;
    cpu->R[14] = kReturnTrap | 1u;
    cpu->R[15] = call.fn;
    return 1;
}

int on_return_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!g_in_call || !cpu) return 0;
    // Resume SpriteUpdate exactly as it was entered.
    std::memcpy(cpu->R, g_saved.R, sizeof(cpu->R));
    cpu->cpsr = g_saved.cpsr;
    g_in_call = false;
    g_skip_frame_hook = true;
    return 1;
}

// --- Radar source -----------------------------------------------------------------
// Our SA-X's sprite in this room, if any.
int sax_sprite() {
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if ((r16(base + kStatus) & kStatusExists) && r8(base + kRoomSlot) == kMarker) return i;
    }
    return -1;
}

float danger_now(float held);
float g_last_danger = 0;
float danger() { return g_last_danger = danger_now(g_last_danger); }

float danger_now(float held) {
    State s{};
    if (!load(s) || r8(gEscapeStatus)) return 0;
    if (s.present) {
        const int i = sax_sprite();
        if (i >= 0) {
            const uint32_t base = gSpriteData + i * kSpriteSize;
            if (s.mode == kChasing || s.waiting || (r16(base + kStatus) & kStatusDetected)) return 1;
            const int dx = std::abs(r16(base + kX) - r16(kSamusX)) / 64;
            const int dy = std::abs(r16(base + kY) - r16(kSamusY)) / 64;
            return 0.82f + 0.18f * std::clamp(1.0f - std::max(dx, dy) / 20.0f, 0.0f, 1.0f);
        }
    }
    if (s.mode == kChasing) return 1;
    const bool located = s.mode == kLingering || (g_roaming && s.mode == kNone && !s.timer);
    if (!located || !s.hunting || s.hunt_area != r8(gCurrentArea)) return 0;
    const int d = map_distance(s);
    if (d < 0) return held;  // Samus is off the map for a moment
    return 0.78f * std::clamp(1.0f - (d - 1) / 11.0f, 0.0f, 1.0f);
}

bool is_thumb_push(const std::uint8_t* rom_bytes, std::size_t size, uint32_t addr) {
    const std::size_t off = addr - 0x08000000u;
    if (off + 2 > size) return false;
    return (rom_bytes[off + 1] & 0xFE) == 0xB4;  // push {..} / push {.., lr}
}

}  // namespace

void mf_sax_init(const std::uint8_t* rom_bytes, std::size_t size, bool roaming,
                 int frequency, bool monitor) {
    g_enabled = false;
    g_roaming = roaming;
    g_pace = &kPaces[std::clamp(frequency, 0, 3)];
    g_last_danger = 0;
    g_calls.clear();
    g_in_call = false;
    g_skip_frame_hook = false;
    if (!roaming) return;
    if (const char* d = std::getenv("MF_SAX_DEBUG")) g_debug = d[0] == '1';
    const uint32_t entries[] = {kSpriteLoadRoomSprites, kSpriteUpdate, kSaXArc,
                                kEventPowerBombsDownloaded, kEventEngagedSaXArc,
                                kFadeToTrack};
    for (uint32_t addr : entries) {
        if (!rom_bytes || !is_thumb_push(rom_bytes, size, addr)) {
            std::fprintf(stderr, "roaming SA-X: ROM layout not recognized (0x%08X); disabled\n",
                         static_cast<unsigned>(addr));
            return;
        }
    }
    if (size < kSaXPal + kSaXRows * kPalRowBytes - 0x08000000u) return;
    gba_mod_register_function_entry_plugin("mf-sax-room-load", kSpriteLoadRoomSprites, 1, &on_room_load);
    gba_mod_register_function_entry_plugin("mf-sax-frame", kSpriteUpdate, 1, &on_sprite_update);
    gba_mod_register_function_entry_plugin("mf-sax-ai", kSaXArc, 1, &on_sax_ai);
    gba_mod_register_function_entry_plugin("mf-sax-event-pb", kEventPowerBombsDownloaded, 1, &on_event_power_bombs);
    gba_mod_register_function_entry_plugin("mf-sax-event-arc", kEventEngagedSaXArc, 1, &on_event_engaged_arc);
    gba_mod_register_function_entry_plugin("mf-sax-return", kReturnTrap, 1, &on_return_trap);
    for (const char* id : {"mf-sax-room-load", "mf-sax-frame", "mf-sax-ai", "mf-sax-event-pb",
                           "mf-sax-event-arc", "mf-sax-return"})
        gba_mod_set_function_hook_enabled(id, 1);
    mf_radar_set_source(kMfRadarSaX, monitor ? &danger : nullptr);
    g_enabled = true;
    static const char* const kNames[4] = {"rare", "normal", "frequent", "relentless"};
    std::fprintf(stderr, "roaming SA-X: enabled (%s, heart monitor %s)\n",
                 kNames[std::clamp(frequency, 0, 3)], monitor ? "on" : "off");
}
