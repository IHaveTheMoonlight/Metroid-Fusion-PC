// mf_infection.cpp - optional "Infection" mode for solo play (see mf_infection.h).
//
// Function-entry hooks steer stock code; nothing is reimplemented.
//
// "Chasers" are X that come out of a destroyed enemy; they hunt Samus. X on
// their way to form a monster (waiting in a room, from a continual spawner,
// from a Core-X or stabilizer) keep their stock movement. Absorbing any X
// infects, and no X refills: only Core-X cores (and the SA-X's core in the
// ending) still give anything, through their own code.
//
//   * XParasiteInit: each X is tagged in its unused work0 (kTag), chasers
//     with kChaserBit as well. X forming a boss are left alone.
//   * InGameHandler / XParasite: every tagged X gets a random colour once:
//     yellow, green or red (OAM table and matching Samus-collision type), or
//     one of six extra tints of the yellow X (blue, purple, pink, orange,
//     cyan, white). An X uses 11 of a palette's 16 colours, so each tint
//     takes a whole OBJ palette row: rows 10-14 belong to enemy gfx slots 2-6,
//     and the ones the room's spriteset (and every live sprite) leaves unused
//     are written with the tints each frame. A tint whose row is not free
//     right now falls back to plain yellow. Rows 8-9 (where the Roaming SA-X
//     loads) and 15 (the radar) are never used.
//   * XParasiteFlyingMovement (chasers): while it runs, the X ignores the
//     enemies it would fly off to re-form (SP_CAN_ABSORB_X is cleared on
//     them, then put back by a return trap) and its target point is Samus's
//     centre, without the zig-zag offset. Its fly-off timer is kept topped
//     up. XParasiteMove gets higher speed caps on the harder settings.
//   * XParasite (AI, every frame, chasers): X that started to fly away turn
//     back and idle X set off after a short pause. Chasers also stop
//     ignoring projectiles, so shots reach them.
//   * SetSpriteFlashTimer_* (what the game does when a shot meets an X, a
//     leftover that only sets a timer nothing reads): the chaser is frozen
//     instead, 2 s for a shot or bomb, 4 s for a charged shot. The freeze
//     timer lives in numberOfXToForm, which X never use. A frozen X keeps
//     the power-bomb stun bit, so its AI skips movement but still lets Samus
//     absorb it on touch; it shows the frozen-sprite palette, stops
//     animating, and blinks just before it thaws.
//   * SpriteUtilRefillSamus, called from SamusAbsorbX: skipped, so green X
//     give no missiles and red X no refill. The absorbed X adds to the
//     infection meter instead; a full meter sets
//     energy to 0, which the game's own hazard check turns into a death.
//     Core-X absorption still refills, as it calls from elsewhere.
//   * InGameHandler (every in-game frame): the meter drains once Samus has
//     gone a while without absorbing an X, and the Charge Beam is kept on.
//     ProjectileCallLoadGraphicsAndClearProjectiles turns it on before the
//     beam graphics load, so the first room already has the right ones.
//   * ProjectileGetSpriteWeakness: Core-X shells that take missiles also
//     take charged shots (WEAKNESS_CHARGE_BEAM, added by a return trap).
//
// The meter lives in unused EWRAM next to the Roaming SA-X state, so save
// states and rewind keep it in step with the game. The netplay runner never
// calls mf_infection_init.

#include "mf_infection.h"

#include "mf_radar.h"
#include "mf_sprite_rows.h"

#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

// --- Guest layout (Metroid Fusion USA, decomp 419e87c; same in MARS) ---------
constexpr uint32_t kXParasite = 0x0801561C;               // XParasite AI
constexpr uint32_t kXParasiteFlyingMovement = 0x08061DB0;
constexpr uint32_t kXParasiteMove = 0x080610D8;
constexpr uint32_t kRefillSamus = 0x080123C4;             // SpriteUtilRefillSamus
constexpr uint32_t kAbsorbXRefillCall = 0x08061654;       // BL in SamusAbsorbX
constexpr uint32_t kGetSpriteWeakness = 0x08083044;       // ProjectileGetSpriteWeakness
constexpr uint32_t kLoadProjectileGfx = 0x080820EC;       // ProjectileCallLoadGraphicsAndClearProjectiles
constexpr uint32_t kInGameHandler = 0x0800DD24;
constexpr uint32_t kXParasiteInit = 0x08061938;
// What ProjectileCheckHittingSprite calls when a shot meets a sprite in an X
// pose (beams and bombs / charge beam / missiles); identical bodies.
constexpr uint32_t kXShotBeams = 0x08084CAC, kXShotCharge = 0x08084CC8, kXShotMissiles = 0x08084CE4;
// Return traps inside the cartridge header logo, which the game never executes.
constexpr uint32_t kFlyTrap = 0x08000050;
constexpr uint32_t kWeaknessTrap = 0x08000060;

constexpr uint32_t gXTargetY = 0x030006A0;  // gXParasiteTargetYPosition
constexpr uint32_t gXTargetX = 0x030006A2;
constexpr uint32_t gSpriteData = 0x03000140;
constexpr uint32_t gProjectileData = 0x03000960;
constexpr int kProjectileSize = 0x20, kMaxProjectiles = 16, kProjectileType = 0x0F;
constexpr uint32_t gCurrentSprite = 0x030006BC;
constexpr uint32_t gIsLoadingFile = 0x03000B8B;
constexpr uint32_t gFirstRoomLoaded = 0x03000BE3;
constexpr uint32_t gDemoState = 0x03001242;
constexpr uint32_t gFrameCounter16 = 0x03000002;
constexpr uint32_t gSamusData = 0x03001244;
constexpr uint32_t kSamusX = gSamusData + 0x16, kSamusY = gSamusData + 0x18;
constexpr uint32_t kSamusDrawTop = gSamusData + 0x26;  // s16, negative
constexpr uint32_t gEquipment = 0x03001310;
constexpr uint32_t kEnergy = gEquipment + 0x00;
constexpr uint32_t kBeamStatus = gEquipment + 0x0A;
constexpr uint8_t kChargeBeam = 1u << 0;
constexpr uint32_t kMarsPermanentBeams = 0x0300003B;  // MARS: upgrades collected

constexpr int kSpriteSize = 0x38, kMaxSprites = 24;
constexpr int kStatus = 0x00, kWorkY = 0x06, kWorkX = 0x08, kAnimFrame = 0x16, kOam = 0x18,
              kAnimCounter = 0x1C, kSpriteId = 0x1D, kRoomSlot = 0x1E, kGfxSlot = 0x1F,
              kPaletteRow = 0x20, kPose = 0x24, kSamusCollision = 0x25, kIsft = 0x2C, kWork0 = 0x2D,
              kWork1 = 0x2E, kWork2 = 0x2F, kWork3 = 0x30, kWork4 = 0x31, kProperties = 0x34,
              kStun = 0x36;  // numberOfXToForm: only read on sprites that can absorb X
constexpr uint16_t kStatusExists = 1u << 0, kStatusMosaic = 1u << 5, kStatusIgnoreProjectiles = 1u << 15;
constexpr uint8_t kCanAbsorbX = 1u << 1, kSecondary = 1u << 7;
constexpr uint8_t kIsftPowerBombStun = 0x80;
constexpr uint8_t kPoseIdle = 0x5C, kPoseFlying = 0x5D, kPoseFlyingAway = 0x61;
constexpr uint16_t kFlyTime = 300;  // XParasiteFlyingInit's timer
constexpr uint16_t kIdleFrames = 20;

// Primary sprite ids of the X that XParasiteInit sets up.
constexpr uint8_t kIdXCoreXOrParasite = 0x32, kIdXInRoom = 0x34, kIdXInRoomProximity = 0x36,
                  kIdX = 0x38, kIdXCoreXFormation = 0x40, kIdXAquaZebesian = 0xB9;

// Freezing a chaser.
constexpr uint8_t kStunShot = 120, kStunCharged = 240, kThawBlink = 32;
constexpr uint8_t kFrozenRow = 7;  // OBJ_PAL_ROW_FROZEN_SPRITE

// sXParasiteOam_Yellow / _Green / _Red and their Samus-collision types.
constexpr uint32_t kXOam[3] = {0x083BE250, 0x083BE288, 0x083BE2C0};
constexpr uint8_t kSscYellowRoomLoad = 0x0F, kSscGreen = 0x10, kSscRed = 0x11, kSscYellow = 0x12;
// work0 of an X: kTag, | kChaserBit for a chaser, | kColoured | colour once
// it has its random colour (0-2 yellow/green/red, 3+ an extra tint).
constexpr uint8_t kTag = 0xC0, kChaserBit = 0x20, kColoured = 0x10, kColourMask = 0x0F;

// Extra tints of the yellow X, by hue (degrees; < 0 keeps it) and
// saturation/brightness factors.
struct Tint {
    float hue, sat, val;
};
constexpr Tint kTints[] = {
    {225, 1.0f, 1.0f},     // blue
    {280, 1.0f, 1.0f},     // purple
    {325, 0.85f, 1.05f},   // pink
    {36, 1.1f, 1.05f},     // orange
    {185, 1.0f, 1.0f},     // cyan
    {-1, 0.12f, 1.15f},    // white
};
constexpr int kExtraColours = static_cast<int>(sizeof(kTints) / sizeof(kTints[0]));
constexpr int kBaseColours = 3;
constexpr uint32_t kObjPal = 0x05000200;
constexpr int kYellowRow = 4, kFirstTintRow = 10, kLastTintRow = 14;
constexpr uint32_t gSpritesetSpriteIds = 0x03000680, gSpritesetSpriteGfxSlots = 0x0300068F;
constexpr int kSpritesetEntries = 15;
constexpr uint8_t kSspMask = 0xF0, kSspUnabsorbable = 0x30;
constexpr int kSspOffset = 0x2A;

// WEAKNESS_* bits.
constexpr uint32_t kWeakCharge = 1u << 0, kWeakSuper = 1u << 2, kWeakMissiles = 1u << 3;

// Secondary sprite ids of the Core-X shells (include/constants/sprite.h).
bool is_core_x_shell(uint8_t id) {
    switch (id) {
    case 0x1B:                                      // morph ball
    case 0x28: case 0x54: case 0x56: case 0x58:     // charge, wide, plasma, wave
    case 0x5D: case 0x5E: case 0x5F: case 0x60:     // before varia, hi-jump, speed, varia
    case 0x61: case 0x62: case 0x63:                // space jump, gravity, screw attack
    case 0x75:                                      // ice
        return true;
    default:
        return false;
    }
}

// --- Settings ----------------------------------------------------------------------
constexpr uint32_t kFull = 1000000;
struct Tuning {
    uint32_t per_x;     // meter added per X absorbed
    uint32_t drain;     // meter drained per frame once calm
    uint16_t calm;      // frames without an X before it drains
    uint8_t speed_pct;  // X speed caps
    const char* name;
};
constexpr Tuning kTunings[4] = {
    {100000, 1000, 60, 100, "mild"},     // 10th X kills; 6%/s after 1 s
    {170000, 667, 120, 100, "normal"},   // 6th X; 4%/s after 2 s
    {250000, 500, 180, 120, "severe"},   // 4th X; 3%/s after 3 s, faster X
    {340000, 333, 240, 140, "lethal"},   // 3rd X; 2%/s after 4 s, faster X
};

// --- Persistent state (guest EWRAM, after the Roaming SA-X state) ---------------
constexpr uint32_t kStateAddr = 0x02035EA0;
constexpr uint32_t kMagic = 0x31464E49;  // "INF1"
#pragma pack(push, 1)
struct State {
    uint32_t magic;
    uint32_t meter;  // 0 .. kFull
    uint16_t calm;   // frames since the last X
    uint8_t dying;   // a full meter emptied her energy
    uint8_t pad;
};
#pragma pack(pop)
static_assert(sizeof(State) <= 0x20, "state must fit the free EWRAM gap");

bool g_enabled = false;
bool g_mars = false;
const uint8_t* g_rom = nullptr;
std::size_t g_size = 0;
// OBJ palette row holding each extra tint this frame (-1: none free).
int g_tint_row[kExtraColours] = {-1, -1, -1, -1, -1, -1};
int g_tints_free = 0;
const Tuning* g_tuning = &kTunings[1];
uint32_t g_rng = 0x9E3779B9u;

bool g_fly_active = false, g_fly_redispatch = false;
uint32_t g_fly_return = 0, g_absorb_mask = 0;
uint16_t g_saved_target_y = 0, g_saved_target_x = 0;
bool g_move_redispatch = false;
bool g_weak_active = false, g_weak_redispatch = false;
uint32_t g_weak_return = 0;

// --- Guest memory -------------------------------------------------------------
uint8_t* ptr(uint32_t addr, uint32_t len = 1) {
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (!bus) return nullptr;
    auto in = [&](uint32_t base, uint32_t size) { return addr >= base && addr - base + len <= size; };
    if (in(0x03000000u, 0x8000u)) return bus->iwram_ptr() + (addr - 0x03000000u);
    if (in(0x02000000u, 0x40000u)) return bus->ewram_ptr() + (addr - 0x02000000u);
    if (in(0x05000000u, 0x400u)) return bus->pal_ptr() + (addr - 0x05000000u);
    return nullptr;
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
void w32(uint32_t a, uint32_t v) { if (uint8_t* p = ptr(a, 4)) std::memcpy(p, &v, 4); }

State load() {
    State s{};
    if (const uint8_t* p = ptr(kStateAddr, sizeof(State))) std::memcpy(&s, p, sizeof(State));
    if (s.magic != kMagic || s.meter > kFull) s = State{kMagic, 0, 0xFFFF, 0, 0};
    return s;
}
void save(const State& s) {
    if (uint8_t* p = ptr(kStateAddr, sizeof(State))) std::memcpy(p, &s, sizeof(State));
}

const uint8_t* rom_at(const uint8_t* rom, std::size_t size, uint32_t addr, std::size_t len) {
    const std::size_t off = addr - 0x08000000u;
    return rom && addr >= 0x08000000u && off + len <= size ? rom + off : nullptr;
}

uint32_t next_random() {
    uint32_t x = g_rng ^ r16(gFrameCounter16);
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return g_rng = x;
}

bool in_file() { return !r8(gDemoState) && !r8(gIsLoadingFile) && r8(gFirstRoomLoaded); }

void give_charge_beam() {
    const uint8_t beams = r8(kBeamStatus);
    if (!(beams & kChargeBeam)) w8(kBeamStatus, beams | kChargeBeam);
    if (g_mars) {
        const uint8_t permanent = r8(kMarsPermanentBeams);
        if (!(permanent & kChargeBeam)) w8(kMarsPermanentBeams, permanent | kChargeBeam);
    }
}

bool is_tagged(uint32_t sprite) { return (r8(sprite + kWork0) & kTag) == kTag; }
bool is_chaser(uint32_t sprite) { return is_tagged(sprite) && (r8(sprite + kWork0) & kChaserBit); }
int colour_of(uint32_t sprite) {
    const uint8_t mark = r8(sprite + kWork0);
    return is_tagged(sprite) && (mark & kColoured) ? (mark & kColourMask) : -1;
}

// paletteRow showing an X's colour: its tint's row, or 0 (the OAM's own).
uint8_t colour_palette_row(uint32_t sprite) {
    const int colour = colour_of(sprite);
    if (colour < kBaseColours) return 0;
    const int row = g_tint_row[colour - kBaseColours];
    if (row < 0) return 0;  // no free row for it here: plain yellow
    return static_cast<uint8_t>((row - kYellowRow - r8(sprite + kGfxSlot)) & 0x0F);
}

// Gives a tagged X a random colour once, from the three stock colours plus
// the tints that have a free palette row right now.
void recolour(uint32_t sprite = gCurrentSprite) {
    if (!is_tagged(sprite)) return;
    const uint32_t oam = r32(sprite + kOam);
    int now = -1;
    for (int i = 0; i < 3; ++i)
        if (oam == kXOam[i]) now = i;
    const uint8_t ssc = r8(sprite + kSamusCollision);
    if (now < 0 || ssc < kSscYellowRoomLoad || ssc > kSscYellow) return;
    const uint8_t mark = r8(sprite + kWork0);
    if (mark & kColoured) {
        const int had = mark & kColourMask;
        if ((had < kBaseColours ? had : 0) == now) return;
    }
    int choices = kBaseColours;
    for (int i = 0; i < kExtraColours; ++i)
        if (g_tint_row[i] >= 0) ++choices;
    int pick = static_cast<int>(next_random() % static_cast<uint32_t>(choices));
    int colour = pick;
    if (pick >= kBaseColours) {
        pick -= kBaseColours;
        for (int i = 0; i < kExtraColours; ++i)
            if (g_tint_row[i] >= 0 && pick-- == 0) colour = kBaseColours + i;
    }
    const int table = colour < kBaseColours ? colour : 0;  // tints start from yellow
    w32(sprite + kOam, kXOam[table]);
    if (table == 1) w8(sprite + kSamusCollision, kSscGreen);
    else if (table == 2) w8(sprite + kSamusCollision, kSscRed);
    else if (ssc != kSscYellow) w8(sprite + kSamusCollision, kSscYellowRoomLoad);
    w8(sprite + kWork0, static_cast<uint8_t>((mark & (kTag | kChaserBit)) | kColoured | colour));
    if ((r8(sprite + kSspOffset) & kSspMask) != kSspUnabsorbable) w8(sprite + kPaletteRow, colour_palette_row(sprite));
}

// The yellow X's colours turned to another hue (hue rotated so its shading
// keeps its spread) or washed out to white.
uint16_t tint_colour(uint16_t c, const Tint& t) {
    float r = (c & 31) / 31.0f, g = ((c >> 5) & 31) / 31.0f, b = ((c >> 10) & 31) / 31.0f;
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    float h = 0;
    if (d > 0) {
        if (mx == r) h = 60.0f * std::fmod((g - b) / d + 6.0f, 6.0f);
        else if (mx == g) h = 60.0f * ((b - r) / d + 2.0f);
        else h = 60.0f * ((r - g) / d + 4.0f);
    }
    float sat = mx > 0 ? d / mx : 0, val = mx;
    if (t.hue >= 0 && sat > 0.15f) h = std::fmod(h + (t.hue - 55.0f) + 720.0f, 360.0f);
    sat = std::min(1.0f, sat * t.sat);
    val = std::min(1.0f, val * t.val);
    const float cc = val * sat, x = cc * (1 - std::fabs(std::fmod(h / 60.0f, 2.0f) - 1)), m = val - cc;
    float rr = 0, gg = 0, bb = 0;
    if (h < 60) { rr = cc; gg = x; } else if (h < 120) { rr = x; gg = cc; } else if (h < 180) { gg = cc; bb = x; }
    else if (h < 240) { gg = x; bb = cc; } else if (h < 300) { rr = x; bb = cc; } else { rr = cc; bb = x; }
    auto q = [](float v) { return static_cast<uint16_t>(std::clamp(v, 0.0f, 1.0f) * 31.0f + 0.5f); };
    return static_cast<uint16_t>(q(rr + m) | q(gg + m) << 5 | q(bb + m) << 10);
}

// Picks this frame's rows for the tints and writes the ones X are wearing.
void update_tints() {
    bool used[16] = {};
    const uint8_t* ids = ptr(gSpritesetSpriteIds, kSpritesetEntries);
    const uint8_t* slots = ptr(gSpritesetSpriteGfxSlots, kSpritesetEntries);
    auto mark = [&](int slot, uint8_t id) {
        const int n = id < sizeof(kSpriteRows) && kSpriteRows[id] ? kSpriteRows[id] : 1;
        for (int r = 8 + slot; r < 8 + slot + n && r < 16; ++r) used[r] = true;
    };
    if (ids && slots)
        for (int i = 0; i < kSpritesetEntries; ++i)
            if (ids[i] > 0x10) mark(slots[i] & 7, ids[i]);
    bool wanted[kExtraColours] = {};
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if (!(r16(base + kStatus) & kStatusExists)) continue;
        const int colour = colour_of(base);
        if (colour >= kBaseColours) wanted[colour - kBaseColours] = true;
        if (is_tagged(base)) continue;
        const uint8_t id = r8(base + kSpriteId);
        mark(r8(base + kGfxSlot) & 7, (r8(base + kProperties) & kSecondary) ? 0 : id);
        const uint8_t row = static_cast<uint8_t>(8 + (r8(base + kGfxSlot) & 7) + r8(base + kPaletteRow));
        if (row < 16) used[row] = true;
    }
    // Rooms seldom have a row for every tint, so each room's spriteset picks
    // which tint comes first; across rooms all of them turn up.
    int first = 0;
    if (ids)
        for (int i = 0; i < kSpritesetEntries; ++i) first += ids[i] * (i + 1);
    first %= kExtraColours;
    int next = kFirstTintRow;
    for (int k = 0; k < kExtraColours; ++k) {
        const int i = (first + k) % kExtraColours;
        while (next <= kLastTintRow && used[next]) ++next;
        g_tint_row[i] = next <= kLastTintRow ? next++ : -1;
    }
    uint8_t* pal = ptr(kObjPal, 0x200);
    if (!pal) return;
    uint16_t yellow[16];
    std::memcpy(yellow, pal + kYellowRow * 32, 32);
    for (int i = 0; i < kExtraColours; ++i) {
        if (!wanted[i] || g_tint_row[i] < 0) continue;
        uint16_t row[16];
        row[0] = yellow[0];
        for (int k = 1; k < 16; ++k) row[k] = tint_colour(yellow[k], kTints[i]);
        std::memcpy(pal + g_tint_row[i] * 32, row, 32);
    }
}

// paletteRow that puts the X's OAM (palette 2-4 by colour) on the frozen row.
uint8_t frozen_palette_row(uint32_t sprite) {
    uint8_t pal = 4;
    const uint32_t frame = r32(sprite + kOam) + r16(sprite + kAnimFrame) * 8u;
    if (const uint8_t* f = rom_at(g_rom, g_size, frame, 4)) {
        const uint32_t parts = static_cast<uint32_t>(f[0] | f[1] << 8 | f[2] << 16 | f[3] << 24);
        if (const uint8_t* a = rom_at(g_rom, g_size, parts + 6, 2)) pal = a[1] >> 4;  // first attr2
    }
    return static_cast<uint8_t>((kFrozenRow - pal - r8(sprite + kGfxSlot)) & 0x0F);
}

// Runs the current chaser's freeze before its AI.
void update_freeze() {
    const uint32_t s = gCurrentSprite;
    const uint8_t pose = r8(s + kPose);
    uint16_t status = r16(s + kStatus);
    const bool hunting = pose == kPoseFlying || (pose == kPoseIdle && !(status & kStatusMosaic));
    if (hunting && (status & kStatusIgnoreProjectiles)) {
        status &= ~kStatusIgnoreProjectiles;
        w16(s + kStatus, status);
    }
    uint8_t stun = r8(s + kStun);
    if (!stun) return;
    stun = hunting ? static_cast<uint8_t>(stun - 1) : 0;  // absorbed: thaw at once
    w8(s + kStun, stun);
    const uint8_t isft = r8(s + kIsft);
    if (stun) {
        w8(s + kIsft, isft | kIsftPowerBombStun);  // XParasiteFlying clears it again each frame
        w8(s + kAnimCounter, 0);
        const bool frozen = stun > kThawBlink || (stun & 4);
        w8(s + kPaletteRow, frozen ? frozen_palette_row(s) : colour_palette_row(s));
    } else {
        w8(s + kIsft, isft & ~kIsftPowerBombStun);
        w8(s + kPaletteRow, colour_palette_row(s));
    }
}

// --- Hooks ------------------------------------------------------------------------
int on_x_init(uint32_t, int, ArmCpuState*) {
    if (!g_enabled || (r8(gCurrentSprite + kProperties) & kSecondary)) return 0;
    bool chaser;
    switch (r8(gCurrentSprite + kSpriteId)) {
    case kIdXCoreXFormation:  // forming a boss: not ours
        w8(gCurrentSprite + kWork0, 0);
        return 0;
    case kIdXCoreXOrParasite: case kIdXInRoom: case kIdXInRoomProximity: case kIdXAquaZebesian:
        chaser = false;
        break;
    case kIdX:  // spawned: by an enemy (part number = its id) or a continual spawner (0)
        chaser = r8(gCurrentSprite + kRoomSlot) != 0;
        break;
    default:  // an enemy turning into its X
        chaser = true;
        break;
    }
    w8(gCurrentSprite + kWork0, chaser ? kTag | kChaserBit : kTag);
    w8(gCurrentSprite + kStun, 0);  // numberOfXToForm: unused on an X
    return 0;
}

int on_x_parasite(uint32_t, int, ArmCpuState*) {
    if (!g_enabled) return 0;
    const uint8_t pose = r8(gCurrentSprite + kPose);
    if (pose == 0) return 0;
    recolour();
    if (!is_chaser(gCurrentSprite)) return 0;
    if (pose == kPoseFlyingAway) {
        // XParasiteFlyingInit: turn back.
        w8(gCurrentSprite + kPose, kPoseFlying);
        w16(gCurrentSprite + kWorkY, kFlyTime);
        w16(gCurrentSprite + kWorkX, 0);
        w8(gCurrentSprite + kWork2, 0);
        w8(gCurrentSprite + kWork3, 1);
        w8(gCurrentSprite + kWork1, 0);
        w8(gCurrentSprite + kWork4, 1);
    } else if (pose == kPoseIdle && !(r16(gCurrentSprite + kStatus) & kStatusMosaic) &&
               r16(gCurrentSprite + kWorkY) > kIdleFrames) {
        w16(gCurrentSprite + kWorkY, kIdleFrames);
    }
    update_freeze();
    return 0;
}

int on_x_shot(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu) return 0;
    const uint32_t slot = cpu->R[0] & 0xFF, projectile = cpu->R[1] & 0xFF;
    if (slot >= kMaxSprites || projectile >= kMaxProjectiles) return 0;
    const uint32_t base = gSpriteData + slot * kSpriteSize;
    if (!is_chaser(base)) return 0;
    const uint8_t type = r8(gProjectileData + projectile * kProjectileSize + kProjectileType);
    const bool charged = (type >= 5 && type <= 9) || type == 14;  // PROJ_TYPE_CHARGED_*
    const uint8_t frames = charged ? kStunCharged : kStunShot;
    if (r8(base + kStun) < frames) w8(base + kStun, frames);
    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

int on_flying_movement(uint32_t addr, int, ArmCpuState* cpu) {
    if (g_fly_redispatch) {
        g_fly_redispatch = false;
        return 0;
    }
    if (!g_enabled || !cpu || g_fly_active || !is_chaser(gCurrentSprite)) return 0;
    recolour();
    g_absorb_mask = 0;
    for (int i = 0; i < kMaxSprites; ++i) {
        const uint32_t base = gSpriteData + i * kSpriteSize;
        const uint8_t props = r8(base + kProperties);
        if ((r16(base + kStatus) & kStatusExists) && (props & kCanAbsorbX)) {
            g_absorb_mask |= 1u << i;
            w8(base + kProperties, props & ~kCanAbsorbX);
        }
    }
    g_saved_target_y = r16(gXTargetY);
    g_saved_target_x = r16(gXTargetX);
    const int16_t top = static_cast<int16_t>(r16(kSamusDrawTop));
    w16(gXTargetY, static_cast<uint16_t>(r16(kSamusY) + top / 2));
    w16(gXTargetX, r16(kSamusX));
    if (r8(gCurrentSprite + kPose) == kPoseFlying) {
        w16(gCurrentSprite + kWorkY, kFlyTime);
        w16(gCurrentSprite + kWorkX, r16(gCurrentSprite + kWorkX) & ~1u);  // no zig-zag
    }
    g_fly_active = true;
    g_fly_redispatch = true;
    g_fly_return = cpu->R[14];
    cpu->R[14] = kFlyTrap | 1u;
    cpu->R[15] = addr;
    return 1;
}

int on_fly_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || !g_fly_active) return 0;
    for (int i = 0; i < kMaxSprites; ++i) {
        if (!(g_absorb_mask & (1u << i))) continue;
        const uint32_t base = gSpriteData + i * kSpriteSize;
        w8(base + kProperties, r8(base + kProperties) | kCanAbsorbX);
    }
    w16(gXTargetY, g_saved_target_y);
    w16(gXTargetX, g_saved_target_x);
    g_fly_active = false;
    cpu->R[15] = g_fly_return & ~1u;
    return 1;
}

int on_x_move(uint32_t addr, int, ArmCpuState* cpu) {
    if (g_move_redispatch) {
        g_move_redispatch = false;
        return 0;
    }
    if (!g_enabled || !cpu || !g_fly_active || g_tuning->speed_pct == 100) return 0;
    // XParasiteMove(dstY, dstX, ySpeedCap, xSpeedCap, divisor): raise the caps.
    cpu->R[2] = std::min<uint32_t>(255, (cpu->R[2] & 0xFF) * g_tuning->speed_pct / 100);
    cpu->R[3] = std::min<uint32_t>(255, (cpu->R[3] & 0xFF) * g_tuning->speed_pct / 100);
    g_move_redispatch = true;
    cpu->R[15] = addr;
    return 1;
}

int on_refill(uint32_t, int, ArmCpuState* cpu) {
    if (!g_enabled || !cpu || (cpu->R[14] & ~1u) != kAbsorbXRefillCall + 4) return 0;
    State s = load();
    s.meter = std::min(kFull, s.meter + g_tuning->per_x);
    s.calm = 0;
    if (s.meter >= kFull && !s.dying && r16(kEnergy) != 0) {
        w16(kEnergy, 0);
        s.dying = 1;
    }
    save(s);
    cpu->R[15] = cpu->R[14] & ~1u;  // no refill
    return 1;
}

int on_in_game(uint32_t, int, ArmCpuState*) {
    if (!g_enabled || r8(gDemoState)) return 0;
    State s = load();
    if (!in_file()) {
        s = State{kMagic, 0, 0xFFFF, 0, 0};  // a file (re)loading starts clean
        save(s);
        return 0;
    }
    give_charge_beam();
    update_tints();
    for (int i = 0; i < kMaxSprites; ++i) {  // X in other AIs (waiting in a room, ...)
        const uint32_t base = gSpriteData + i * kSpriteSize;
        if (!(r16(base + kStatus) & kStatusExists) || r8(base + kPose) == 0 || !is_tagged(base)) continue;
        recolour(base);
        // Keep a tinted X on its tint's row (it may have moved, or gone).
        if (colour_of(base) >= kBaseColours && !r8(base + kStun) &&
            (r8(base + kSspOffset) & kSspMask) != kSspUnabsorbable)
            w8(base + kPaletteRow, colour_palette_row(base));
    }
    // Alive again after a full meter: the file was reloaded after the game
    // over, or Infinite health refilled her. Start clean either way.
    if (s.dying && r16(kEnergy) != 0) s = State{kMagic, 0, 0xFFFF, 0, 0};
    if (!s.dying) {
        if (s.calm < 0xFFFF) ++s.calm;
        if (s.calm >= g_tuning->calm) s.meter -= std::min(s.meter, g_tuning->drain);
    }
    save(s);
    return 0;
}

int on_load_projectile_gfx(uint32_t, int, ArmCpuState*) {
    if (g_enabled && !r8(gDemoState)) give_charge_beam();
    return 0;
}

int on_weakness(uint32_t addr, int, ArmCpuState* cpu) {
    if (g_weak_redispatch) {
        g_weak_redispatch = false;
        return 0;
    }
    if (!g_enabled || !cpu || g_weak_active) return 0;
    const uint32_t slot = cpu->R[0] & 0xFF;
    if (slot >= kMaxSprites) return 0;
    const uint32_t base = gSpriteData + slot * kSpriteSize;
    if (!(r8(base + kProperties) & kSecondary) || !is_core_x_shell(r8(base + kSpriteId))) return 0;
    g_weak_active = true;
    g_weak_redispatch = true;
    g_weak_return = cpu->R[14];
    cpu->R[14] = kWeaknessTrap | 1u;
    cpu->R[15] = addr;
    return 1;
}

int on_weakness_trap(uint32_t, int, ArmCpuState* cpu) {
    if (!cpu || !g_weak_active) return 0;
    g_weak_active = false;
    if (cpu->R[0] & (kWeakMissiles | kWeakSuper)) cpu->R[0] |= kWeakCharge;
    cpu->R[15] = g_weak_return & ~1u;
    return 1;
}

float infection_level() {
    if (r8(gDemoState)) return 0;
    return static_cast<float>(load().meter) / kFull;
}

// --- ROM checks ---------------------------------------------------------------------
bool is_thumb_push(const uint8_t* rom, std::size_t size, uint32_t addr) {
    const uint8_t* p = rom_at(rom, size, addr, 2);
    return p && (p[1] & 0xFE) == 0xB4;  // push {..} / push {.., lr}
}
bool bl_targets(const uint8_t* rom, std::size_t size, uint32_t pc, uint32_t target) {
    const uint8_t* p = rom_at(rom, size, pc, 4);
    if (!p) return false;
    const uint16_t hi = static_cast<uint16_t>(p[0] | p[1] << 8), lo = static_cast<uint16_t>(p[2] | p[3] << 8);
    if ((hi >> 11) != 0x1E || (lo >> 11) != 0x1F) return false;
    int32_t off = static_cast<int32_t>((hi & 0x7FFu) << 12 | (lo & 0x7FFu) << 1);
    if (off & 0x400000) off -= 0x800000;
    return pc + 4 + off == target;
}
bool is_mars(const uint8_t* rom, std::size_t size) {
    // MARS keeps a table of patcher pointers at 0x7FF000 (0xFF in the retail ROM).
    for (uint32_t at : {0x7FF000u, 0x7FF008u, 0x7FF00Cu, 0x7FF010u}) {
        const uint8_t* p = rom_at(rom, size, 0x08000000u + at, 4);
        if (!p) return false;
        const uint32_t v = static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24);
        if (v < 0x08000000u || v >= 0x08000000u + size) return false;
    }
    return true;
}

struct Hook {
    const char* id;
    uint32_t addr;
    GBAModFunctionEntryCallback fn;
};
constexpr Hook kHooks[] = {
    {"mf-infection-x-init", kXParasiteInit, &on_x_init},
    {"mf-infection-x", kXParasite, &on_x_parasite},
    {"mf-infection-shot-beams", kXShotBeams, &on_x_shot},
    {"mf-infection-shot-charge", kXShotCharge, &on_x_shot},
    {"mf-infection-shot-missiles", kXShotMissiles, &on_x_shot},
    {"mf-infection-fly", kXParasiteFlyingMovement, &on_flying_movement},
    {"mf-infection-fly-trap", kFlyTrap, &on_fly_trap},
    {"mf-infection-move", kXParasiteMove, &on_x_move},
    {"mf-infection-refill", kRefillSamus, &on_refill},
    {"mf-infection-frame", kInGameHandler, &on_in_game},
    {"mf-infection-gfx", kLoadProjectileGfx, &on_load_projectile_gfx},
    {"mf-infection-weakness", kGetSpriteWeakness, &on_weakness},
    {"mf-infection-weakness-trap", kWeaknessTrap, &on_weakness_trap},
};

}  // namespace

void mf_infection_init(const std::uint8_t* rom, std::size_t size, int level, bool radar) {
    g_enabled = false;
    for (const Hook& h : kHooks) gba_mod_set_function_hook_enabled(h.id, 0);
    g_fly_active = g_fly_redispatch = g_move_redispatch = false;
    g_weak_active = g_weak_redispatch = false;
    if (level <= 0) return;
    g_tuning = &kTunings[std::clamp(level, 1, 4) - 1];
    for (uint32_t addr : {kXParasite, kXParasiteFlyingMovement, kXParasiteMove, kRefillSamus,
                          kGetSpriteWeakness, kLoadProjectileGfx, kInGameHandler, kXParasiteInit}) {
        if (!is_thumb_push(rom, size, addr)) {
            std::fprintf(stderr, "infection: ROM layout not recognized (0x%08X); disabled\n",
                         static_cast<unsigned>(addr));
            return;
        }
    }
    if (!bl_targets(rom, size, kAbsorbXRefillCall, kRefillSamus) || !rom_at(rom, size, kXOam[2], 8)) {
        std::fprintf(stderr, "infection: ROM layout not recognized (SamusAbsorbX); disabled\n");
        return;
    }
    // The three shot handlers are the same 0x1C-byte function ending in bx lr.
    const uint8_t* shot = rom_at(rom, size, kXShotBeams, 0x1C);
    bool shots_ok = shot && shot[0x14] == 0x70 && shot[0x15] == 0x47;
    for (uint32_t addr : {kXShotCharge, kXShotMissiles}) {
        const uint8_t* other = rom_at(rom, size, addr, 0x1C);
        shots_ok = shots_ok && other && std::memcmp(shot, other, 0x16) == 0;
    }
    if (!shots_ok) {
        std::fprintf(stderr, "infection: ROM layout not recognized (shot handlers); disabled\n");
        return;
    }
    g_rom = rom;
    g_size = size;
    g_mars = is_mars(rom, size);
    g_rng ^= static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    if (!g_rng) g_rng = 1;
    for (const Hook& h : kHooks) {
        if (!gba_mod_register_function_entry_plugin(h.id, h.addr, 1, h.fn))
            std::fprintf(stderr, "infection: could not hook 0x%08X (%s)\n", static_cast<unsigned>(h.addr), h.id);
        gba_mod_set_function_hook_enabled(h.id, 1);
    }
    g_enabled = true;
    if (radar) mf_radar_set_source(kMfRadarInfection, &infection_level, true);
    std::fprintf(stderr, "infection: enabled (%s, radar %s)\n", g_tuning->name, radar ? "on" : "off");
}
