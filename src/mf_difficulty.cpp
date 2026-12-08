// mf_difficulty.cpp - Easy / Normal / Hard from the Japanese release (see
// mf_difficulty.h).
//
// Every place the Japanese code reads its difficulty byte was matched to the
// US instruction where the behaviour differs. The US game is the Japanese
// Normal, so each site only acts on Easy or Hard, and its hook is enabled only
// while the game plays on a difficulty that uses it.
//
// A site's hook runs before its instruction and does one of:
//   Imm     run a mov/cmp/add/sub-immediate with a different immediate
//   LdrLit  load a different constant than the literal pool's
//   Ldrh    load a halfword and change it (boss health, chase target)
//   Store   store a different value
//   Jump    continue somewhere else (the Japanese code's branch)
//   Reg     change registers, then run the instruction itself as normal
//   Custom  anything else
// Every site's original instruction is checked first; a ROM that differs
// there (a randomizer that rewrote the code) keeps that site at Normal.

#include "mf_difficulty.h"

#include "mf_difficulty_select.h"

#include "gba_bus.h"
#include "mod_function_hooks.h"
#include "recomp_runtime_ui.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

namespace {

constexpr uint8_t kEasy = 1u << kMfEasy;
constexpr uint8_t kHard = 1u << kMfHard;

// IWRAM.
constexpr uint32_t gCurrentSprite = 0x030006BC;  // health +0x14, roomSlot +0x1E
constexpr uint32_t gMostRecentSaveFile = 0x03000B8D;
constexpr uint32_t gDemoState = 0x03001242;
// sSramEwramPointers: the EWRAM copy of each save slot (0x1200 bytes).
constexpr uint32_t kSlotPointers = 0x0858225C;
constexpr uint32_t kSlotCount = 4;
// sSramEwramHeader: the 16-byte text SramWrite_ToEwram puts at a slot's start.
constexpr uint32_t kSlotMagic = 0x08582200;
// The padding byte between the 0xD6 byte and the 0xD8 halfword of the
// SramWrite_ToEwram layout; it is in the slot's checksum range.
constexpr uint32_t kSlotDifficulty = 0xD7;
constexpr uint8_t kMarker = 0xA0;  // stored as 0xA0 + difficulty (+ 4 * SA-X kills)
constexpr int kMaxSaXKills = 15;
constexpr int kBoxCenter = 6;      // BOX_PART_CENTER == BOX_2_PART_CENTER

// SramWrite_ToEwram, after the last field and before the checksum (r4 = slot).
constexpr uint32_t kSaveWriteHook = 0x0807F6AA;
// Sram_CheckLoadSaveFile, where the new-file and load paths meet (r5 = 0 for
// a new file).
constexpr uint32_t kLoadHook = 0x080806E0;
// UpdateInput, once a frame in every game mode.
constexpr uint32_t kFrameHook = 0x08000A2C;

enum class Op : uint8_t { Imm, LdrLit, Ldrh, Store, Jump, Reg, Custom };
enum class Xf : uint8_t {
    None,
    DamageR3,           // r3 = damage
    DamageHi16,         // r0 = damage << 16
    BlueXDamage,        // r5 = damage: Easy / 2, Hard + 2
    Refill5,            // r0/r1/r2 = energy/missiles/power bombs, x5
    SetR1,
    SetR2,
    Halve,
    HalveIfCenter,      // Box / Box 2 CENTER part only
    Plus80,
    HalveSpriteHealth,  // gCurrentSprite.health /= 2
    CreditsPowerBombs,  // r2 = r0 (divide by 1), skip the /2
    ZazabiJump,         // work3 = 0, skip the random pick
    YakuzaJump,         // r0 = 4, r1 = &work3, to the store
};

struct Site {
    uint32_t addr;
    uint16_t insn;  // the US instruction, checked at init
    uint8_t mask;   // kEasy / kHard
    Op op;
    Xf xf;
    int32_t easy, hard;  // the value on that difficulty (Imm, LdrLit, Store, Set*)
    uint32_t target;     // Jump / Custom destination
};

// Generated from the US ROM; see the Japanese difficulty notes in the
// commit for where each site comes from.
const Site kSites[] = {
    // 1. Damage taken: Easy / 2, Hard x 1.5 (the Japanese DifficultyScaleDamage)
    {0x0800FEC8, 0x2B00, kEasy | kHard, Op::Reg, Xf::DamageR3, 0, 0, 0},     // SpriteUtilTakeDamageFromSprite
    {0x0800FF4C, 0x2B00, kEasy | kHard, Op::Reg, Xf::DamageR3, 0, 0, 0},     // ...FromSaXIceBeamWithoutVaria
    {0x0801007A, 0x0C02, kEasy | kHard, Op::Reg, Xf::DamageHi16, 0, 0, 0},   // ...FromOmegaMetroidSwiping (ice, no Varia)
    {0x080100DE, 0x0C02, kEasy | kHard, Op::Reg, Xf::DamageHi16, 0, 0, 0},   // ...FromYakuzaSlamming
    {0x08010138, 0x0C02, kEasy | kHard, Op::Reg, Xf::DamageHi16, 0, 0, 0},   // ...ConstantDamageFromYakuza
    {0x0800FFC6, 0x2407, kEasy, Op::Imm, Xf::None, 0xF, 0, 0},               // Zazabi: a tick every 16 frames
    {0x0800FFCE, 0x200F, kEasy, Op::Imm, Xf::None, 0x1F, 0, 0},              // Zazabi: hurt sound every 32
    {0x0800FFE8, 0x2A01, kHard, Op::Imm, Xf::None, 0, 2, 0},                 // Zazabi: 2 energy a tick (clamp)
    {0x0800FFEC, 0x1E50, kHard, Op::Imm, Xf::None, 0, 2, 0},                 // Zazabi: 2 energy a tick
    {0x0804150A, 0x4C08, kEasy | kHard, Op::Reg, Xf::BlueXDamage, 0, 0, 0},  // BlueXAbsorbed
    // 2. Refills
    {0x080123C4, 0xB530, kEasy, Op::Reg, Xf::Refill5, 0, 0, 0},              // SpriteUtilRefillSamus: X give 5x
    {0x08040FCE, 0x301E, kEasy, Op::Imm, Xf::None, 0x96, 0, 0},              // BlueXGetAbsorbed with Varia: +150
    // 3. Tanks: Hard 50 / 2 / 1, caps 1099 / 106 / 42
    {0x0806C3D6, 0x3005, kHard, Op::Imm, Xf::None, 0, 2, 0},                 // Missile Tank: max
    {0x0806C3D8, 0x28FF, kHard, Op::Imm, Xf::None, 0, 106, 0},               // missile cap
    {0x0806C3E0, 0x3005, kHard, Op::Imm, Xf::None, 0, 2, 0},                 // Missile Tank: current
    {0x0806C40A, 0x3164, kHard, Op::Imm, Xf::None, 0, 50, 0},                // Energy Tank
    {0x0806C40C, 0x4803, kHard, Op::LdrLit, Xf::None, 0, 1099, 0},           // energy cap
    {0x0806C428, 0x3002, kHard, Op::Imm, Xf::None, 0, 1, 0},                 // Power Bomb Tank: max
    {0x0806C42A, 0x28FE, kHard, Op::Imm, Xf::None, 0, 42, 0},                // power bomb cap
    {0x0806C432, 0x3002, kHard, Op::Imm, Xf::None, 0, 1, 0},                 // Power Bomb Tank: current
    {0x08075D4E, 0x2164, kHard, Op::Imm, Xf::None, 0, 50, 0},                // PauseScreenMapCountTanks: energy
    {0x08075D60, 0x2105, kHard, Op::Imm, Xf::None, 0, 2, 0},                 // ... missiles
    {0x08075D70, 0x0FC1, kHard, Op::Jump, Xf::None, 0, 0, 0x08075D76},       // ... power bombs / 1
    {0x080A207E, 0x2164, kHard, Op::Imm, Xf::None, 0, 50, 0},                // CreditsInit: energy
    {0x080A2090, 0x2105, kHard, Op::Imm, Xf::None, 0, 2, 0},                 // ... missiles
    {0x080A20A2, 0x0FC1, kHard, Op::Custom, Xf::CreditsPowerBombs, 0, 0, 0x080A20A8},  // ... power bombs
    // 4. Easy halves these bosses' health
    {0x0801A930, 0x4C0F, kEasy, Op::Custom, Xf::HalveSpriteHealth, 0, 0, 0}, // SaXBossInit, after SaXInit
    {0x0801AFD2, 0x8801, kEasy, Op::Ldrh, Xf::Halve, 0, 0, 0},               // SaXBossKnockbackInit
    {0x080242B4, 0x8800, kEasy, Op::Ldrh, Xf::Halve, 0, 0, 0},               // ArachnusInit
    {0x08036FD0, 0x8800, kEasy, Op::Ldrh, Xf::HalveIfCenter, 0, 0, 0},       // BoxPartInit (shared tail)
    {0x080371E8, 0x8805, kEasy, Op::Ldrh, Xf::Halve, 0, 0, 0},               // BoxPartCenter thresholds
    {0x08052D5E, 0x8800, kEasy, Op::Ldrh, Xf::HalveIfCenter, 0, 0, 0},       // Box2PartInit
    {0x0805319A, 0x8806, kEasy, Op::Ldrh, Xf::Halve, 0, 0, 0},               // Box2PartCenter thresholds
    {0x08059574, 0x8800, kEasy, Op::Ldrh, Xf::Halve, 0, 0, 0},               // RidleyUpdatePalette thresholds
    {0x0805A07C, 0x8800, kEasy, Op::Ldrh, Xf::Halve, 0, 0, 0},               // RidleyInit
    // 5. Easy boss behaviour
    {0x08023E3A, 0x201A, kEasy, Op::Jump, Xf::None, 0, 0, 0x08023E6C},       // ArachnusScreaming: always roll
    {0x080241BE, 0x28FF, kEasy, Op::Jump, Xf::None, 0, 0, 0x080241C6},       // ArachnusDetermineAttack: no slash after a bonk
    {0x080241D4, 0x8829, kEasy, Op::Jump, Xf::None, 0, 0, 0x080241FC},       // ... no hit-by-beam fire/roll
    {0x0802421A, 0xF7FF, kEasy, Op::Jump, Xf::None, 0, 0, 0x08024234},       // ... no slash at close range
    {0x0802622C, 0x20B4, kEasy, Op::Imm, Xf::None, 0x5A, 0, 0},              // CoreXShell: hit immunity 90
    {0x080583F0, 0x20B4, kEasy, Op::Imm, Xf::None, 0x5A, 0, 0},              // CoreXShellVaria: hit immunity 90
    {0x0802E5F6, 0x20A0, kEasy, Op::Imm, Xf::None, 0xDC, 0, 0},              // BeamCoreXEyeOpening: open 220
    {0x0803680E, 0x2003, kEasy, Op::Imm, Xf::None, 6, 0, 0},                 // BoxStoppingToFireBombInit
    {0x0805258A, 0x2003, kEasy, Op::Imm, Xf::None, 6, 0, 0},                 // Box2StoppingToFireMissilesInit
    {0x080430E0, 0xD81A, kEasy, Op::Jump, Xf::None, 0, 0, 0x08043118},       // GadoraOpeningEye: never shoots
    {0x080448CE, 0x2800, kEasy, Op::Jump, Xf::None, 0, 0, 0x0804492C},       // SamusEaterIdle: no spores
    {0x08044B52, 0x2C00, kEasy, Op::Jump, Xf::None, 0, 0, 0x08044B80},       // SamusEaterBudIdle: never shoots
    {0x08045A60, 0x4804, kEasy, Op::Custom, Xf::ZazabiJump, 0, 0, 0x08045A80},  // ZazabiCrawling
    {0x08048926, 0x4809, kEasy, Op::Reg, Xf::SetR2, 0x18, 0, 0},             // SerrisDeterminePattern: loop around
    {0x080489A8, 0x4802, kEasy, Op::Reg, Xf::SetR1, 2, 0, 0},                // SerrisDetermineSpeedboostingPattern: zig-zag
    {0x08048F86, 0x8008, kEasy, Op::Store, Xf::None, 225, 0, 0},             // Serris: gBossWork5 timer
    {0x08054084, 0x4288, kEasy, Op::Reg, Xf::SetR1, 200 << 16, 0, 0},        // OmegaMetroidUpdateHealthThreshold: 200
    {0x080577BC, 0x7FE2, kEasy, Op::Jump, Xf::None, 0, 0, 0x08057870},       // VariaSuitAbilitySpawning: no shields
    {0x0805BBA0, 0x2004, kEasy, Op::Imm, Xf::None, 1, 0, 0},                 // YakuzaPullingSamus: YakuzaYMovement(1)
    {0x0805C8CC, 0x4660, kEasy, Op::Jump, Xf::None, 0, 0, 0x0805C8F0},       // YakuzaPhase2: no projectile
    {0x0805CA44, 0x4807, kEasy, Op::Custom, Xf::YakuzaJump, 0, 0, 0x0805CA4E},  // YakuzaPhase2: work3 = 4
    {0x0805DE94, 0x7001, kEasy, Op::Store, Xf::None, 0xF0, 0, 0},            // NightmareInit: turret interval 240
    {0x0805E410, 0x80D8, kEasy, Op::Store, Xf::None, 200, 0, 0},             // NightmarePhase3FastMovementInit
    {0x0805E420, 0x28F0, kEasy, Op::Imm, Xf::None, 0x8C, 0, 0},              // NightmarePhase3FastMovement: 140
    {0x0805E446, 0x8AC9, kEasy, Op::Ldrh, Xf::Plus80, 0, 0, 0},              // ... chase Samus X + 0x80
    // Nightmare's parts hurt without the knock-push (SSC 2 instead of 0x18).
    {0x0805EBB4, 0x7008, kEasy, Op::Store, Xf::None, 2, 0, 0},               // right arm top
    {0x0805EC7C, 0x7008, kEasy, Op::Store, Xf::None, 2, 0, 0},               // right arm bottom
    {0x0805ED3E, 0x7002, kEasy, Op::Store, Xf::None, 2, 0, 0},               // right turret 1
    {0x0805EEE6, 0x7002, kEasy, Op::Store, Xf::None, 2, 0, 0},               // right turret 2
    {0x0805F08E, 0x7002, kEasy, Op::Store, Xf::None, 2, 0, 0},               // right turret 3
    {0x0805F232, 0x7002, kEasy, Op::Store, Xf::None, 2, 0, 0},               // left turret 1
    {0x0805F3DA, 0x7002, kEasy, Op::Store, Xf::None, 2, 0, 0},               // left turret 2
    {0x0805F582, 0x7002, kEasy, Op::Store, Xf::None, 2, 0, 0},               // left turret 3
    {0x08060076, 0x7008, kEasy, Op::Store, Xf::None, 2, 0, 0},               // generator
    {0x080603C8, 0x7010, kEasy, Op::Store, Xf::None, 2, 0, 0},               // beam
    {0x080600E0, 0x203C, kEasy, Op::Imm, Xf::None, 120, 0, 0},               // NightmarePartGenerator timer
    {0x08060270, 0x2064, kEasy, Op::Imm, Xf::None, 200, 0, 0},               // NightmarePartGenerator timer
};

constexpr const char* kEasyHookId = "mf-difficulty-easy";
constexpr const char* kHardHookId = "mf-difficulty-hard";
constexpr const char* kSaveHookId = "mf-difficulty-save";
constexpr const char* kMenuItem = "fusion.difficulty_current";
constexpr const char* const kChoices[] = {"Easy", "Normal", "Hard"};

const RecompRuntimeUiItem kMenuItems[] = {
    {kMenuItem, "General", "Difficulty",
     "The difficulty of the file you are playing. A file keeps the difficulty "
     "it was started on; the file select asks when an empty file is "
     "started (the arrow starts on the launcher's Difficulty setting).",
     RECOMP_RUNTIME_UI_CHOICE, 0, 2, 1, kChoices, 3, nullptr},
};

bool g_active = false;
bool g_site_ok[std::size(kSites)] = {};
uint32_t g_site_addr[std::size(kSites)] = {};  // where this ROM has the site
uint16_t g_site_insn[std::size(kSites)] = {};  // and its instruction there
uint32_t g_slot[kSlotCount] = {};
uint8_t g_magic[16] = {};
int g_new_file = kMfNormal;  // launcher setting
int g_file = kMfNormal;      // the loaded file's
int g_applied = -1;          // whose hooks are enabled
uint32_t g_pass_pc = 0;      // a Reg site that runs its own instruction next

gba::GbaBus* bus() { return gbarecomp::active_bus(); }
uint8_t r8(uint32_t a) { gba::GbaBus* b = bus(); return b ? b->read8(a) : 0; }
uint16_t r16(uint32_t a) { gba::GbaBus* b = bus(); return b ? b->read16(a) : 0; }
void w8(uint32_t a, uint8_t v) { if (gba::GbaBus* b = bus()) b->write8(a, v); }
void w16(uint32_t a, uint16_t v) { if (gba::GbaBus* b = bus()) b->write16(a, v); }

const uint8_t* rom_at(const uint8_t* rom, std::size_t size, uint32_t addr, std::size_t len) {
    const std::size_t off = addr - 0x08000000u;
    return rom && addr >= 0x08000000u && off + len <= size ? rom + off : nullptr;
}
uint32_t rom_u32(const uint8_t* rom, std::size_t size, uint32_t addr) {
    uint32_t v = 0;
    if (const uint8_t* p = rom_at(rom, size, addr, 4)) std::memcpy(&v, p, 4);
    return v;
}

int effective() {
    if (!g_active) return kMfNormal;
    return r8(gDemoState) != 0 ? kMfNormal : g_file;
}

void apply_hooks() {
    const int want = effective();
    if (want == g_applied) return;
    g_applied = want;
    gba_mod_set_function_hook_enabled(kEasyHookId, want == kMfEasy);
    gba_mod_set_function_hook_enabled(kHardHookId, want == kMfHard);
}

// --- Thumb helpers -------------------------------------------------------------
void set_nz(ArmCpuState* cpu, uint32_t r) {
    cpu->cpsr &= ~(CPSR_N_BIT | CPSR_Z_BIT);
    if (r & 0x80000000u) cpu->cpsr |= CPSR_N_BIT;
    if (r == 0) cpu->cpsr |= CPSR_Z_BIT;
}
void set_add_flags(ArmCpuState* cpu, uint32_t a, uint32_t b, uint32_t r) {
    set_nz(cpu, r);
    cpu->cpsr &= ~(CPSR_C_BIT | CPSR_V_BIT);
    if (r < a) cpu->cpsr |= CPSR_C_BIT;
    if (((a ^ r) & (b ^ r)) >> 31) cpu->cpsr |= CPSR_V_BIT;
}
void set_sub_flags(ArmCpuState* cpu, uint32_t a, uint32_t b, uint32_t r) {
    set_nz(cpu, r);
    cpu->cpsr &= ~(CPSR_C_BIT | CPSR_V_BIT);
    if (a >= b) cpu->cpsr |= CPSR_C_BIT;
    if (((a ^ b) & (a ^ r)) >> 31) cpu->cpsr |= CPSR_V_BIT;
}

// mov/cmp/add/sub Rd, #imm8 or add/sub Rd, Rn, #imm3, with a new immediate.
bool run_imm(ArmCpuState* cpu, uint16_t insn, uint32_t imm) {
    if ((insn & 0xE000) == 0x2000) {
        const unsigned rd = (insn >> 8) & 7;
        const uint32_t a = cpu->R[rd];
        switch ((insn >> 11) & 3) {
        case 0: cpu->R[rd] = imm; set_nz(cpu, imm); break;
        case 1: set_sub_flags(cpu, a, imm, a - imm); break;
        case 2: cpu->R[rd] = a + imm; set_add_flags(cpu, a, imm, a + imm); break;
        default: cpu->R[rd] = a - imm; set_sub_flags(cpu, a, imm, a - imm); break;
        }
        return true;
    }
    if ((insn & 0xFC00) == 0x1C00) {  // add/sub Rd, Rn, #imm3
        const unsigned rd = insn & 7, rn = (insn >> 3) & 7;
        const uint32_t a = cpu->R[rn];
        if (insn & 0x0200) { cpu->R[rd] = a - imm; set_sub_flags(cpu, a, imm, a - imm); }
        else { cpu->R[rd] = a + imm; set_add_flags(cpu, a, imm, a + imm); }
        return true;
    }
    return false;
}

uint32_t scale_damage(uint32_t d, int diff) {
    d &= 0xFFFF;
    if (diff == kMfEasy) return d >> 1;
    if (diff == kMfHard) return ((d * 3) << 15 >> 16) & 0xFFFF;
    return d;
}

uint16_t ldrh_transform(Xf xf, uint16_t v) {
    switch (xf) {
    case Xf::Halve: return v >> 1;
    case Xf::HalveIfCenter: return r8(gCurrentSprite + 0x1E) == kBoxCenter ? v >> 1 : v;
    case Xf::Plus80: return static_cast<uint16_t>(v + 0x80);
    default: return v;
    }
}

// Reg sites: false when nothing needs changing.
bool edit_registers(const Site& s, ArmCpuState* cpu, int diff) {
    switch (s.xf) {
    case Xf::DamageR3: cpu->R[3] = scale_damage(cpu->R[3], diff); return true;
    case Xf::DamageHi16: cpu->R[0] = scale_damage(cpu->R[0] >> 16, diff) << 16; return true;
    case Xf::BlueXDamage:
        cpu->R[5] = diff == kMfEasy ? (cpu->R[5] & 0xFFFF) >> 1 : (cpu->R[5] + 2) & 0xFFFF;
        return true;
    case Xf::Refill5:
        cpu->R[0] = (cpu->R[0] * 5) & 0xFFFF;
        cpu->R[1] = (cpu->R[1] * 5) & 0xFFFF;
        cpu->R[2] = (cpu->R[2] * 5) & 0xFF;
        return true;
    case Xf::SetR1: cpu->R[1] = static_cast<uint32_t>(diff == kMfEasy ? s.easy : s.hard); return true;
    case Xf::SetR2: cpu->R[2] = static_cast<uint32_t>(diff == kMfEasy ? s.easy : s.hard); return true;
    default: return false;
    }
}

int on_site(uint32_t pc, int thumb, ArmCpuState* cpu) {
    if (!g_active || !thumb || !cpu) return 0;
    const int diff = effective();
    if (diff == kMfNormal) return 0;
    const Site* s = nullptr;
    for (std::size_t i = 0; i < std::size(kSites); ++i)
        if (g_site_addr[i] == pc && g_site_ok[i]) { s = &kSites[i]; break; }
    if (!s || !(s->mask & (1u << diff))) return 0;
    const int32_t value = diff == kMfEasy ? s->easy : s->hard;
    const uint16_t insn = g_site_insn[s - kSites];
    switch (s->op) {
    case Op::Imm:
        if (!run_imm(cpu, insn, static_cast<uint32_t>(value))) return 0;
        cpu->R[15] = pc + 2;
        return 1;
    case Op::LdrLit:
        cpu->R[(insn >> 8) & 7] = static_cast<uint32_t>(value);
        cpu->R[15] = pc + 2;
        return 1;
    case Op::Ldrh: {
        const unsigned rd = insn & 7, rn = (insn >> 3) & 7;
        const uint32_t addr = cpu->R[rn] + ((insn >> 6) & 0x1F) * 2;
        cpu->R[rd] = ldrh_transform(s->xf, r16(addr));
        cpu->R[15] = pc + 2;
        return 1;
    }
    case Op::Store: {
        const unsigned rn = (insn >> 3) & 7;
        const uint32_t imm5 = (insn >> 6) & 0x1F;
        if ((insn & 0xF800) == 0x7000) w8(cpu->R[rn] + imm5, static_cast<uint8_t>(value));
        else if ((insn & 0xF800) == 0x8000) w16(cpu->R[rn] + imm5 * 2, static_cast<uint16_t>(value));
        else return 0;
        cpu->R[15] = pc + 2;
        return 1;
    }
    case Op::Jump:
        cpu->R[15] = s->target;
        return 1;
    case Op::Reg:
        if (g_pass_pc == pc) {  // second visit: run the instruction as normal
            g_pass_pc = 0;
            return 0;
        }
        if (!edit_registers(*s, cpu, diff)) return 0;
        g_pass_pc = pc;
        cpu->R[15] = pc;
        return 1;
    case Op::Custom:
        switch (s->xf) {
        case Xf::HalveSpriteHealth:
            w16(gCurrentSprite + 0x14, r16(gCurrentSprite + 0x14) >> 1);
            return 0;  // memory only; the instruction runs as normal
        case Xf::CreditsPowerBombs:
            cpu->R[2] = cpu->R[0];
            cpu->R[15] = s->target;
            return 1;
        case Xf::ZazabiJump:
            w8(cpu->R[4] + 0x30, 0);
            cpu->R[15] = s->target;
            return 1;
        case Xf::YakuzaJump:
            cpu->R[0] = 4;
            cpu->R[1] = cpu->R[2] + 0x30;
            cpu->R[15] = s->target;
            return 1;
        default:
            return 0;
        }
    }
    return 0;
}

// --- Per-file storage ------------------------------------------------------------
uint32_t current_slot() {
    const uint8_t index = r8(gMostRecentSaveFile);
    return index < kSlotCount ? g_slot[index] : 0;
}

// The slot holds a saved file (not an erased or unread one).
bool slot_has_file(uint32_t slot) {
    if (!slot) return false;
    for (uint32_t i = 0; i < sizeof(g_magic); ++i)
        if (r8(slot + i) != g_magic[i]) return false;
    return true;
}

// The byte is 0xA0 + difficulty + 4 * (roaming SA-X kills, 0-15).
bool marker_valid(uint8_t v) {
    return v >= kMarker && v <= kMarker + kMaxSaXKills * 4 + kMfHard &&
           ((v - kMarker) & 3) <= kMfHard;
}

int read_marker(uint32_t slot) {
    if (!slot) return -1;
    const uint8_t v = r8(slot + kSlotDifficulty);
    return marker_valid(v) ? (v - kMarker) & 3 : -1;
}

int read_kills(uint32_t slot) {
    if (!slot) return 0;
    const uint8_t v = r8(slot + kSlotDifficulty);
    return marker_valid(v) ? (v - kMarker) >> 2 : 0;
}

void write_marker(uint32_t slot, int diff, int kills) {
    if (!slot) return;
    kills = std::clamp(kills, 0, kMaxSaXKills);
    w8(slot + kSlotDifficulty, static_cast<uint8_t>(kMarker + diff + kills * 4));
}
void write_marker(uint32_t slot, int diff) { write_marker(slot, diff, read_kills(slot)); }

// SramWrite_ToEwram: the file keeps its difficulty (before the checksum).
int on_save_write(uint32_t, int, ArmCpuState* cpu) {
    if (!g_active || !cpu) return 0;
    const uint32_t slot = cpu->R[4];
    if (slot >= 0x02000000u && slot < 0x02040000u - 0x1200u) write_marker(slot, g_file);
    return 0;
}

// Sram_CheckLoadSaveFile: a new file takes the launcher's setting; a loaded
// one its own (Normal from before this existed).
int on_load(uint32_t, int, ArmCpuState* cpu) {
    if (!g_active || !cpu) return 0;
    const uint32_t slot = current_slot();
    if (cpu->R[5] == 0) {
        g_file = g_new_file;
        write_marker(slot, g_file, 0);
    } else {
        const int stored = read_marker(slot);
        g_file = stored >= 0 ? stored : kMfNormal;
    }
    std::fprintf(stderr, "difficulty: %s file %u plays on %s\n", cpu->R[5] == 0 ? "new" : "loaded",
                 static_cast<unsigned>(r8(gMostRecentSaveFile)), kChoices[g_file]);
    apply_hooks();
    return 0;
}

// Every frame: follow the file in memory (save states carry its slot copy;
// a saved file without the byte is from before, so Normal) and step aside
// during demos, which were recorded on Normal.
int on_frame(uint32_t, int, ArmCpuState*) {
    if (!g_active) return 0;
    const uint32_t slot = current_slot();
    const int stored = read_marker(slot);
    if (stored >= 0) g_file = stored;
    else if (slot_has_file(slot)) g_file = kMfNormal;
    apply_hooks();
    return 0;
}

// The literal a relocatable LdrLit site loads in the USA ROM.
struct StockLiteral { uint32_t addr, value; };
constexpr StockLiteral kStockLiterals[] = {{0x0806C40C, 0x833}};

// The parts of a site's instruction a relocated copy must keep: the operation
// and constant, any register. 0 = the site must be exactly where it is.
uint16_t relocation_mask(const Site& s) {
    if (s.op == Op::Imm && (s.insn & 0xE000) == 0x2000) return 0xF8FF;  // op Rd, #imm8
    if (s.op == Op::Imm && (s.insn & 0xFC00) == 0x1C00) return 0xFFC0;  // add/sub Rd, Rn, #imm3
    if (s.op == Op::LdrLit) return 0xF800;                               // ldr Rd, [pc, #x]
    return 0;
}

// Hacks of the USA game that add an instruction or two to a function shift
// the sites after it. A site that is not where the USA ROM has it is looked
// for within 0x40 bytes: the same operation and constant, after the previous
// site of the same function, at an address no other site uses.
uint32_t relocate(const uint8_t* rom, std::size_t size, std::size_t i, uint32_t after) {
    const Site& s = kSites[i];
    const uint16_t mask = relocation_mask(s);
    if (!mask) return 0;
    uint32_t stock_literal = 0;
    if (s.op == Op::LdrLit) {
        for (const StockLiteral& l : kStockLiterals)
            if (l.addr == s.addr) stock_literal = l.value;
        if (!stock_literal) return 0;
    }
    const uint32_t first = std::max(s.addr - 0x40, after + 2);
    for (uint32_t a = first; a <= s.addr + 0x40; a += 2) {
        const uint8_t* p = rom_at(rom, size, a, 2);
        if (!p) break;
        const uint16_t insn = static_cast<uint16_t>(p[0] | (p[1] << 8));
        if ((insn & mask) != (s.insn & mask)) continue;
        if (s.op == Op::LdrLit &&
            rom_u32(rom, size, ((a + 4) & ~3u) + (insn & 0xFFu) * 4) != stock_literal)
            continue;
        // Taken: an earlier site's found address, or a later site that is
        // exactly where the USA ROM has it.
        bool taken = false;
        for (std::size_t j = 0; j < std::size(kSites); ++j) {
            if (j < i && g_site_ok[j] && g_site_addr[j] == a) taken = true;
            if (j > i && kSites[j].addr == a && kSites[j].insn == insn) taken = true;
        }
        if (!taken) return a;
    }
    return 0;
}

// Hook addresses already registered (they differ between ROMs once sites
// move; a stale one never matches a site and declines).
std::vector<uint32_t> g_registered_easy, g_registered_hard;
bool registered = false;

void register_site(std::vector<uint32_t>& done, const char* id, uint32_t addr) {
    if (std::find(done.begin(), done.end(), addr) != done.end()) return;
    gba_mod_register_function_entry_plugin(id, addr, 1, &on_site);
    done.push_back(addr);
}

}  // namespace

// The file select's Difficulty window picked this for the file being started.
static void on_window_choice(int difficulty) {
    if (difficulty >= kMfEasy && difficulty <= kMfHard) g_new_file = difficulty;
}

void mf_difficulty_init(const std::uint8_t* rom, std::size_t size, int new_file_difficulty) {
    mf_difficulty_select_disable();
    g_active = false;
    g_applied = -1;
    g_pass_pc = 0;
    gba_mod_set_function_hook_enabled(kEasyHookId, 0);
    gba_mod_set_function_hook_enabled(kHardHookId, 0);
    gba_mod_set_function_hook_enabled(kSaveHookId, 0);
    g_new_file = new_file_difficulty >= kMfEasy && new_file_difficulty <= kMfHard
                     ? new_file_difficulty : kMfNormal;
    g_file = kMfNormal;

    // The save hooks must all match, or there is nowhere to keep the setting.
    struct Expect { uint32_t addr; uint16_t insn; };
    const Expect needed[] = {{kSaveWriteHook, 0x4918}, {kLoadHook, 0x480D}, {kFrameHook, 0xB510}};
    for (const Expect& e : needed) {
        const uint8_t* p = rom_at(rom, size, e.addr, 2);
        if (!p || (p[0] | (p[1] << 8)) != e.insn) {
            std::fprintf(stderr, "difficulty: ROM layout not recognized (0x%08X); Normal only\n",
                         static_cast<unsigned>(e.addr));
            return;
        }
    }
    for (uint32_t i = 0; i < kSlotCount; ++i) {
        g_slot[i] = rom_u32(rom, size, kSlotPointers + i * 4);
        if (g_slot[i] < 0x02038000u || g_slot[i] > 0x02040000u - 0x1200u) {
            std::fprintf(stderr, "difficulty: save slot table not recognized; Normal only\n");
            return;
        }
    }
    const uint8_t* magic = rom_at(rom, size, kSlotMagic, sizeof(g_magic));
    if (!magic) return;
    std::memcpy(g_magic, magic, sizeof(g_magic));
    int missing = 0, moved = 0;
    for (std::size_t i = 0; i < std::size(kSites); ++i) {
        const Site& s = kSites[i];
        const uint8_t* p = rom_at(rom, size, s.addr, 2);
        g_site_addr[i] = s.addr;
        g_site_ok[i] = p && (p[0] | (p[1] << 8)) == s.insn;
        if (!g_site_ok[i]) {
            // The previous site, if it is in the same function, bounds the search.
            const bool same_function = i > 0 && g_site_ok[i - 1] && kSites[i - 1].addr < s.addr &&
                                       s.addr - kSites[i - 1].addr < 0x80;
            if (const uint32_t at = relocate(rom, size, i, same_function ? g_site_addr[i - 1] : 0)) {
                g_site_addr[i] = at;
                g_site_ok[i] = true;
                ++moved;
                std::fprintf(stderr, "difficulty: 0x%08X is at 0x%08X in this ROM\n",
                             static_cast<unsigned>(s.addr), static_cast<unsigned>(at));
            }
        }
        if (g_site_ok[i]) {
            const uint8_t* q = rom_at(rom, size, g_site_addr[i], 2);
            g_site_insn[i] = static_cast<uint16_t>(q[0] | (q[1] << 8));
            if (s.mask & kEasy) register_site(g_registered_easy, kEasyHookId, g_site_addr[i]);
            if (s.mask & kHard) register_site(g_registered_hard, kHardHookId, g_site_addr[i]);
        } else {
            ++missing;
            std::fprintf(stderr, "difficulty: 0x%08X not found in this ROM; that change is skipped\n",
                         static_cast<unsigned>(s.addr));
        }
    }
    if (!registered) {
        gba_mod_register_function_entry_plugin(kSaveHookId, kSaveWriteHook, 1, &on_save_write);
        gba_mod_register_function_entry_plugin(kSaveHookId, kLoadHook, 1, &on_load);
        gba_mod_register_function_entry_plugin(kSaveHookId, kFrameHook, 1, &on_frame);
        registered = true;
    }
    gba_mod_set_function_hook_enabled(kSaveHookId, 1);
    g_active = true;
    mf_difficulty_select_init(rom, size, g_new_file, &on_window_choice);
    std::fprintf(stderr, "difficulty: new files %s (%d of %zu sites matched, %d moved)\n",
                 kChoices[g_new_file], static_cast<int>(std::size(kSites)) - missing,
                 std::size(kSites), moved);
}

int mf_difficulty_current() { return effective(); }

int mf_file_sax_kills() {
    if (!g_active) return -1;
    const uint32_t slot = current_slot();
    if (!slot) return -1;
    return read_kills(slot);
}

void mf_file_set_sax_kills(int kills) {
    if (!g_active) return;
    const uint32_t slot = current_slot();
    if (slot) write_marker(slot, g_file, kills);
}

const void* mf_difficulty_menu_items(std::size_t* count) {
    if (count) *count = std::size(kMenuItems);
    return kMenuItems;
}

int mf_difficulty_ui_get(const char* key, int* value_out) {
    if (!key || std::strcmp(key, kMenuItem) != 0) return 0;
    if (value_out) *value_out = g_active ? g_file : kMfNormal;
    return 1;
}

int mf_difficulty_ui_set(const char* key, int) {
    return key && std::strcmp(key, kMenuItem) == 0 ? 1 : 0;  // read-only
}

int mf_difficulty_ui_enabled(const char* key) {
    return key && std::strcmp(key, kMenuItem) == 0 ? 0 : 1;
}
