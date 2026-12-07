#include "mf_widescreen.h"
#include "mf_coop.h"
#include "mf_hooks.h"

#include "gba_bus.h"
#include "gba_ppu.h"
#include "runtime.h"
#include "runtime_bus_bridge.h"
#include "../gbarecomp/src/gba/sha1.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {

using gba::GbaBus;

constexpr std::uint32_t kIwramBase = 0x03000000u;
constexpr std::uint32_t kEwramBase = 0x02000000u;
constexpr std::size_t kIwramSize = 32u * 1024u;
constexpr std::size_t kEwramSize = 256u * 1024u;
constexpr std::size_t kVramSize = 96u * 1024u;

// Stock USA RAM layout. Every use is bounds-checked, and the provider also
// proves the mapping against native VRAM samples before authorizing a frame.
constexpr std::uint32_t kBackgroundsData = 0x03000084u;
constexpr std::uint32_t kCurrentRoomEntry = 0x030000A4u;
constexpr std::uint32_t kTilemapPointers = 0x03004DDCu;
constexpr std::uint32_t kBg0Position = 0x03001224u;
constexpr std::uint32_t kPauseScreenFlag = 0x03000B84u;
constexpr std::uint32_t kIsLoadingFile = 0x03000B8Bu;
constexpr std::uint32_t kCurrentCutscene = 0x03000BDCu;
constexpr std::uint32_t kMainGameMode = 0x03000BDEu;
constexpr std::uint32_t kSubGameMode = 0x03000BE0u;
constexpr std::uint32_t kCurrentArea = 0x0300002Cu;
constexpr std::uint32_t kColorFadingStage = 0x03004E59u;
constexpr std::array<std::uint32_t, 3> kExpectedMapAddresses{
    0x02029000u, 0x0202C000u, 0x0202F000u,
};

constexpr std::uint16_t kBgRle = 0x10u;
constexpr std::uint16_t kBgLz77 = 0x40u;
constexpr std::uint16_t kBlankEntry = 0x40u;
constexpr std::uint32_t kRoomTableLiteral = 0x080648ACu;
constexpr std::size_t kRoomEntryStride = 0x3Cu;
constexpr std::array<std::uint8_t, 7> kAreaRoomCounts{
    87, 54, 61, 39, 48, 52, 41,
};
constexpr std::uint32_t kBg3DecompAddress = 0x02032000u;
constexpr std::uint32_t kHudDrawOamOffset = 0x0719F8u;
constexpr std::size_t kHudDrawOamSize = 0x254u;
constexpr std::array<std::uint8_t, 20> kHudUsaSha1{
    0x50,0xdc,0x26,0xed,0xfd,0xd6,0x20,0x56,0x9e,0xec,
    0x1a,0xff,0xe5,0xfb,0x59,0x5a,0xb6,0xb8,0xf5,0x0a,
};
constexpr std::array<std::uint8_t, 20> kHudMarsSha1{
    0xb0,0xe4,0x70,0xe1,0xb6,0x40,0x32,0xf7,0x4f,0x93,
    0xce,0x5c,0x3b,0xc3,0xe3,0x22,0x5d,0xbc,0x84,0xe0,
};
constexpr std::size_t kCommonTilemapBytes = 0xE80u;
constexpr std::array<std::uint8_t, 20> kCommonTilemapSha1{
    0x24, 0x45, 0x9d, 0xe4, 0xe6, 0xf2, 0xd3, 0x6a, 0x34, 0x88,
    0x11, 0x20, 0xbd, 0x34, 0x5a, 0x7e, 0x82, 0x45, 0x2b, 0xcc,
};
constexpr std::array<std::uint8_t, 32> kCommonTilemapSignature{
    0x40, 0x00, 0x40, 0x00, 0x40, 0x00, 0x40, 0x00,
    0x80, 0x00, 0x81, 0x00, 0xa0, 0x00, 0xa1, 0x00,
    0x82, 0x00, 0x83, 0x00, 0xa2, 0x00, 0xa3, 0x00,
    0x84, 0x00, 0x85, 0x00, 0xa4, 0x00, 0xa5, 0x00,
};

struct RenderRange {
    std::uint32_t offset;
    std::size_t size;
    std::array<std::uint8_t, 20> sha1;
    // Literal-pool words that point into the ROM (tileset and palette
    // tables): hacks move that data, so they are hashed as zero.
    std::initializer_list<std::uint16_t> rom_pointers;
};

// The renderer, streaming, scroll and VBlank register path that the margins
// rely on. MARS and hacks built on the USA game change room/tile data but
// leave this code alone. These hashes are from the pinned USA ROM.
constexpr RenderRange kRenderRanges[] = {
    {0x0646E8u, 311u, {0xae,0x79,0x7f,0x8b,0x04,0x3b,0xd6,0x81,0x36,0xf9,0xbb,0x06,0xa7,0x00,0x53,0x31,0x63,0xa8,0x19,0xe2}, {0x34,0x44,0x48,0xF4,0xF8,0x100,0x114}},
    {0x065654u, 591u, {0xf4,0x9b,0x37,0x0a,0x38,0xec,0xc7,0xa0,0x33,0x75,0x08,0x06,0xd7,0xae,0x4d,0x07,0x45,0xbf,0x5d,0xe7}, {0x1A0}},
    {0x065D50u, 295u, {0xd9,0xd4,0xe6,0x95,0x95,0x58,0xaf,0x63,0x1b,0x3b,0xf2,0xe3,0x7a,0x86,0x6d,0x81,0xe0,0x1a,0x0b,0x18}, {}},
    {0x0672A8u, 2811u, {0xbf,0x9e,0x8c,0xb8,0xb5,0x73,0xea,0x86,0x7f,0x80,0x92,0x39,0x31,0x0a,0x34,0x13,0x8a,0xff,0xe0,0x7f}, {0x178}},
    {0x067DA4u, 795u, {0x44,0x73,0xeb,0x78,0x25,0x4c,0xa9,0x54,0xf9,0x26,0xa1,0x94,0x5d,0x38,0x4a,0x76,0x64,0x41,0x53,0xbf}, {}},
    {0x0626F4u, 1427u, {0x89,0xf6,0x56,0x23,0x35,0x2b,0x99,0xbe,0xc9,0x11,0x6d,0xd6,0xf8,0x4a,0x96,0x4b,0x50,0xbc,0x61,0x13}, {0x124,0x29C}},
    {0x00E2E8u, 299u, {0xf1,0xdc,0x2f,0x62,0xc6,0xfb,0x72,0x6a,0x2b,0x55,0xcc,0x66,0x66,0x45,0x66,0x16,0x4a,0xb0,0x2d,0x52}, {}},
    {0x069B68u, 243u, {0x0b,0x71,0x23,0x7b,0xb5,0x4d,0x81,0xdf,0xd3,0xa1,0x1b,0x69,0x9f,0x80,0xed,0x37,0xa3,0x36,0xb7,0xfc}, {}},
    {0x069C5Cu, 63u, {0xc3,0x4b,0x5b,0x14,0x99,0xcd,0x29,0x31,0x4a,0xba,0xdd,0x2d,0xb9,0x83,0x34,0x35,0x7c,0x1a,0x66,0xa4}, {}},
    {0x069D50u, 383u, {0x1a,0x1a,0x5e,0xb3,0xf3,0x0e,0x3f,0x1e,0xfe,0x72,0x28,0x75,0x5e,0xa9,0x3f,0x52,0xef,0x69,0x14,0x0e}, {}},
    {0x069ED0u, 235u, {0xd5,0x96,0x7f,0x8c,0xeb,0xa0,0xa2,0x27,0x60,0x78,0xe3,0x52,0xc9,0x14,0x66,0x64,0xbf,0x02,0x51,0x80}, {}},
    {0x06A058u, 131u, {0x5b,0x98,0xa7,0x6f,0x61,0xe7,0x70,0xe5,0x1d,0x04,0x68,0xbb,0x3d,0x8b,0xc4,0x13,0x25,0xf5,0x27,0xf4}, {}},
};

const std::uint8_t* g_rom = nullptr;
std::size_t g_rom_size = 0;
std::size_t g_common_tilemap_offset = 0;
bool g_common_tilemap_found = false;
bool g_hud_layout_verified = false;
bool g_margin_fill = true;  // continue walls into black margin cells (MF_WIDESCREEN_NO_FILL=1 turns off)

extern "C" unsigned long long g_runtime_state_epoch;

std::uint16_t read16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (std::uint16_t(p[1]) << 8));
}
std::uint32_t read32(const std::uint8_t* p) {
    return read16(p) | (std::uint32_t(read16(p + 2)) << 16);
}

// --- Power bomb blast ---------------------------------------------------------
// Haze_PowerBombExpanding / Haze_PowerBombRetracting (run from IWRAM) write one
// WIN1H per scanline: the blast ellipse's row from
// sHaze_PowerBomb_WindowValuesPointers[size] about the bomb's screen position,
// clamped to [0, 240]. Inside and outside the blast differ by window masks and
// colour effects, so margins left at WINOUT look untouched. The same rows are
// rebuilt unclamped from the power bomb's state and used only when their
// clamped form equals the whole table the game is showing this frame.
constexpr std::uint32_t kPbTableLiteral = 0x06FA9Cu;       // Haze_PowerBombExpanding's pool word
constexpr std::uint32_t kCurrentHazeValue = 0x03000043u;   // 8 expanding, 9 retracting
constexpr std::uint32_t kCurrentPowerBomb = 0x03000110u;   // semiMinorAxis +2, x +4, y +6
constexpr std::uint32_t kBg1Position = 0x03001228u;        // x, y (sub-pixels)
constexpr std::uint32_t kHazeTables[] = {0x02024000u, 0x02024A00u};  // gHazeValues, gPreviousHazeValues
constexpr int kPbRows = 160;
constexpr int kPbLastRow = 159;   // the haze code's 53 * 3
constexpr int kScreenW = 240;

std::size_t g_pb_table = 0;  // file offset of the 161 per-size row pointers
// Rows above/below the picture (vertical margins), unclamped.
constexpr int kPbExtTop = 96;
constexpr int kPbExtRows = kPbExtTop + kPbRows + 96;
struct PbBlast {
    bool valid = false;
    std::int16_t left[kPbRows] = {}, right[kPbRows] = {};
    std::int16_t ext_left[kPbExtRows] = {}, ext_right[kPbExtRows] = {};
} g_pb;

const std::uint8_t* ewram_at(const GbaBus& bus, std::uint32_t address,
                             std::size_t bytes) {
    if (address < kEwramBase) return nullptr;
    const std::size_t offset = address - kEwramBase;
    if (offset > kEwramSize || bytes > kEwramSize - offset) return nullptr;
    return bus.ewram_ptr() + offset;
}

bool memory_view(const GbaBus& bus, std::uint32_t address,
                 const std::uint8_t*& data, std::size_t& bytes) {
    if (address >= kEwramBase && address < kEwramBase + kEwramSize) {
        const std::size_t offset = address - kEwramBase;
        data = bus.ewram_ptr() + offset;
        bytes = kEwramSize - offset;
        return true;
    }
    if (address >= 0x08000000u && address < 0x08000000u + bus.rom_size()) {
        const std::size_t offset = address - 0x08000000u;
        data = bus.rom_ptr() + offset;
        bytes = bus.rom_size() - offset;
        return true;
    }
    return false;
}

const std::uint8_t* rom_at(std::uint32_t address, std::size_t bytes) {
    if (address < 0x08000000u || !g_rom) return nullptr;
    const std::size_t offset = address - 0x08000000u;
    if (offset > g_rom_size || bytes > g_rom_size - offset) return nullptr;
    return g_rom + offset;
}

const std::uint8_t* current_room_entry(std::uint8_t area, std::uint8_t room) {
    if (area >= kAreaRoomCounts.size() || room >= kAreaRoomCounts[area])
        return nullptr;
    const auto* literal = rom_at(kRoomTableLiteral, 4);
    if (!literal) return nullptr;
    const std::uint32_t table = read32(literal);
    const auto* area_pointer = rom_at(table + std::uint32_t(area) * 4u, 4);
    if (!area_pointer) return nullptr;
    const std::uint32_t entries = read32(area_pointer);
    const std::uint64_t offset = std::uint64_t(entries) - 0x08000000u +
        std::uint64_t(room) * kRoomEntryStride;
    if (entries < 0x08000000u || offset > g_rom_size ||
        kRoomEntryStride > g_rom_size - offset)
        return nullptr;
    return g_rom + offset;
}

bool decode_lz77_map(const std::uint8_t* source, std::size_t source_size,
                     std::size_t expected_size,
                     std::array<std::uint8_t, 0x1000>& output) {
    if (!source || source_size < 4 || expected_size > output.size())
        return false;
    const std::uint32_t header = read32(source);
    if (((header >> 4) & 0xFu) != 1u || (header >> 8) != expected_size)
        return false;
    std::size_t src = 4, out = 0;
    while (out < expected_size) {
        if (src >= source_size) return false;
        // Fusion's stock map assets use 0 for literals and 1 for references,
        // MSB first. The real fog/empty-map SHA-1 fixtures pin this convention.
        const std::uint8_t flags = source[src++];
        for (unsigned bit = 0; bit < 8 && out < expected_size; ++bit) {
            if (flags & (0x80u >> bit)) {
                if (source_size - src < 2) return false;
                const std::uint8_t a = source[src++];
                const std::uint8_t b = source[src++];
                const unsigned length = (a >> 4) + 3u;
                const unsigned distance = ((unsigned(a & 0xFu) << 8) | b) + 1u;
                if (distance > out || length > expected_size - out) return false;
                for (unsigned i = 0; i < length; ++i)
                    output[out] = output[out - distance], ++out;
            } else {
                if (src >= source_size) return false;
                output[out++] = source[src++];
            }
        }
    }
    return out == expected_size;
}

int wrap_delta(int value, int modulus) {
    value %= modulus;
    if (value < 0) value += modulus;
    if (value > modulus / 2) value -= modulus;
    return value;
}

int floor_div(int value, int divisor) {
    return value >= 0 ? value / divisor : -((-value + divisor - 1) / divisor);
}

enum class BgKind {
    kDisabled,
    kBlank,
    kRoomMap,
    kHardwareWrapped,
    kUnavailable,
};

struct BgState {
    bool enabled = false;
    bool authenticated = false;
    BgKind kind = BgKind::kDisabled;
    const std::uint8_t* map = nullptr;
    const std::uint8_t* tilemap = nullptr;
    std::size_t tilemap_bytes = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    int base_x = 0;
    int base_y = 0;
    std::uint16_t hofs = 0;
    std::uint16_t vofs = 0;
};

bool build_wrapped_background(const GbaBus& bus, int bg_index, BgState& out) {
    const auto* iwram = bus.iwram_ptr();
    const std::uint8_t area = iwram[kCurrentArea - kIwramBase];
    const std::uint8_t room = iwram[kCurrentArea - kIwramBase + 1u];
    const auto* entry = current_room_entry(area, room);
    if (!entry) return false;
    const std::uint32_t pointer_offset = bg_index == 3 ? 24u : 8u + bg_index * 4u;
    const std::uint32_t descriptor_address = read32(entry + pointer_offset);
    const auto* descriptor = rom_at(descriptor_address, 4);
    if (!descriptor) return false;
    const std::uint32_t size_code = read32(descriptor);
    if (size_code > 2u) return false;
    const std::size_t map_bytes = size_code == 0 ? 0x800u : 0x1000u;
    const std::uint32_t payload_address = descriptor_address + 4u;
    const auto* payload = rom_at(payload_address, 4);
    if (!payload) return false;
    const std::size_t payload_size = g_rom_size - (payload_address - 0x08000000u);
    std::array<std::uint8_t, 0x1000> decoded{};
    if (!decode_lz77_map(payload, payload_size, map_bytes, decoded)) return false;

    const auto* io = bus.io().raw();
    const std::uint16_t bgcnt = read16(io + 0x08u + bg_index * 2u);
    const std::uint32_t live_size = (bgcnt >> 14) & 3u;
    // BG3's ring must match its room asset exactly. Stock water/fog BG0 can
    // deliberately show a 256x256 window of a 512x512 asset; accept only that
    // strictly-smaller ring, never a different same-size layout.
    constexpr std::array<std::size_t, 4> kRingBytes{
        0x800u, 0x1000u, 0x1000u, 0x2000u,
    };
    const std::size_t ring_bytes = kRingBytes[live_size];
    if (bg_index == 3 && live_size != size_code) return false;
    if (ring_bytes > map_bytes) return false;
    if (bg_index == 0 && live_size != size_code && ring_bytes >= map_bytes)
        return false;
    const std::size_t shown_bytes = bg_index == 0 ? ring_bytes : map_bytes;
    const std::uint32_t screen_base = ((bgcnt >> 8) & 0x1fu) * 0x800u;
    if (bg_index == 0) {
        if (screen_base != 0) return false;
    } else if (bg_index == 3) {
        // Priority is not part of the identity: stock rooms give BG3 the
        // normal back-most priority 3 (BG3CNT 0x060B / 0x460B).
        if (screen_base != 0x3000u || ((bgcnt >> 2) & 0xFu) != 2u)
            return false;
        const auto* ewram = ewram_at(bus, kBg3DecompAddress, map_bytes);
        if (!ewram || std::memcmp(ewram, decoded.data(), map_bytes) != 0)
            return false;
    } else {
        return false;
    }
    if (screen_base > kVramSize || shown_bytes > kVramSize - screen_base ||
        std::memcmp(bus.vram_ptr() + screen_base, decoded.data(), shown_bytes) != 0)
        return false;
    out.kind = BgKind::kHardwareWrapped;
    out.authenticated = true;
    return true;
}

struct HudEntry {
    std::uint16_t attr0 = 0;
    std::uint16_t attr1 = 0;
    std::uint16_t attr2 = 0;
    int x = 0;
    int y = 0;
};

struct Scene {
    GbaBus* bus = nullptr;
    std::uint64_t epoch = std::numeric_limits<std::uint64_t>::max();
    std::array<BgState, 4> backgrounds{};
    std::array<HudEntry, 7> hud{};
    unsigned hud_count = 0;
    int minimap_x = 214;
    bool valid = false;
    bool global_epoch = true;
};

Scene g_scene;
std::array<GbaBus*, 4> g_registered_buses{};
// HUD docking is kept stable while a room is loading. Gameplay recomputes the
// side availability; transitions reuse that result until the new room settles.
GbaBus* g_hud_side_bus = nullptr;
std::uint64_t g_hud_side_epoch = std::numeric_limits<std::uint64_t>::max();
bool g_hud_side_left = true;
bool g_hud_side_right = true;
int g_last_trace_status = -1;
std::string g_last_trace_reason;
std::uint64_t g_last_mode_key = ~std::uint64_t{0};

// The room-map position a hardware pixel of `bg` shows.
void layer_world(const BgState& bg, int hardware_x, int screen_y, std::uint16_t hofs,
                 std::uint16_t vofs, int& world_x, int& world_y) {
    const int x_delta = wrap_delta(int(hofs) - (bg.base_x & 511), 512);
    const int y_delta = wrap_delta(int(vofs) - (bg.base_y & 255), 256);
    world_x = bg.base_x + x_delta + hardware_x;
    world_y = bg.base_y + y_delta + screen_y;
}

// The four tilemap entries of the metatile at a block of a room map.
const std::uint8_t* metatile_entries(const BgState& bg, int block_x, int block_y) {
    if (block_x < 0 || block_y < 0 || block_x >= int(bg.width) || block_y >= int(bg.height))
        return nullptr;
    const std::size_t map_index = std::size_t(block_y) * bg.width + std::size_t(block_x);
    const std::uint16_t metatile = read16(bg.map + map_index * 2u);
    const bool common = (metatile & 0x8000u) != 0;
    const std::uint32_t tilemap_index = common ? (metatile & 0x7fffu) : metatile;
    const std::size_t entry_offset = std::size_t(tilemap_index) * 8u;
    if (common) {
        if (!g_common_tilemap_found || entry_offset + 8u > kCommonTilemapBytes) return nullptr;
        return g_rom + g_common_tilemap_offset + entry_offset;
    }
    if (entry_offset + 8u > bg.tilemap_bytes) return nullptr;
    return bg.tilemap + entry_offset;
}

// False when a room-map layer has no row at this screen pixel (above or
// below the room, which only a view taller than 160 lines reaches).
bool room_row_exists(const BgState& bg, int hardware_x, int screen_y, std::uint16_t hofs,
                     std::uint16_t vofs) {
    int world_x = 0, world_y = 0;
    layer_world(bg, hardware_x, screen_y, hofs, vofs, world_x, world_y);
    const int block_y = floor_div(world_y, 16);
    return block_y >= 0 && block_y < int(bg.height);
}

std::optional<std::uint16_t> expected_entry(const BgState& bg,
                                            int hardware_x, int screen_y,
                                            std::uint16_t hofs, std::uint16_t vofs,
                                            unsigned* columns = nullptr) {
    if (!bg.enabled || !bg.authenticated) return std::nullopt;
    if (bg.kind == BgKind::kBlank) return kBlankEntry;
    if (bg.kind != BgKind::kRoomMap) return std::nullopt;
    if (!bg.map || !bg.tilemap || !bg.width || !bg.height) return std::nullopt;

    int world_x = 0, world_y = 0;
    layer_world(bg, hardware_x, screen_y, hofs, vofs, world_x, world_y);
    const int block_y = floor_div(world_y, 16);
    if (block_y < 0 || block_y >= int(bg.height)) return std::nullopt;
    // At a known room's left/right boundary, continue the edge metatile into
    // the margin instead of exposing the backdrop through an unavailable
    // layer. Vertical bounds remain fail-closed.
    const int last_x = int(bg.width) * 16 - 1;
    const int bounded_x = std::clamp(world_x, 0, last_x);
    if (columns && world_x < last_x)
        *columns = 8u - (static_cast<unsigned>(bounded_x) & 7u);
    const int block_x = bounded_x / 16;
    const std::uint8_t* entries = metatile_entries(bg, block_x, block_y);
    if (!entries) return std::nullopt;
    const int sub_x = (bounded_x - block_x * 16) / 8;
    const int sub_y = (world_y - block_y * 16) / 8;
    return read16(entries + std::size_t(sub_y * 2 + sub_x) * 2u);
}

std::optional<std::uint16_t> expected_entry(const BgState& bg,
                                            int hardware_x, int screen_y) {
    return expected_entry(bg, hardware_x, screen_y, bg.hofs, bg.vofs);
}

std::optional<std::uint16_t> native_vram_entry(const GbaBus& bus, int bg_index,
                                               int hardware_x, int screen_y) {
    const auto* io = bus.io().raw();
    const auto* vram = bus.vram_ptr();
    const std::uint16_t bgcnt = read16(io + 0x08u + bg_index * 2u);
    const std::uint32_t screen_base = ((bgcnt >> 8) & 0x1fu) * 0x800u;
    const std::uint32_t width = (bgcnt & 0x4000u) ? 512u : 256u;
    const std::uint32_t height = (bgcnt & 0x8000u) ? 512u : 256u;
    const std::uint16_t hofs = read16(io + 0x10u + bg_index * 4u);
    const std::uint16_t vofs = read16(io + 0x12u + bg_index * 4u);
    const std::uint32_t tex_x = static_cast<std::uint32_t>(hardware_x + hofs) &
                                (width - 1u);
    const std::uint32_t tex_y = static_cast<std::uint32_t>(screen_y + vofs) &
                                (height - 1u);
    const std::uint32_t tile_x = tex_x >> 3;
    const std::uint32_t tile_y = tex_y >> 3;
    const std::uint32_t block_cols = width / 256u;
    const std::uint32_t block = (tile_x >> 5) + (tile_y >> 5) * block_cols;
    const std::size_t offset = screen_base + block * 0x800u +
        ((tile_y & 31u) * 32u + (tile_x & 31u)) * 2u;
    if (offset + 2u > kVramSize) return std::nullopt;
    return read16(vram + offset);
}

// --- Margin fill ---------------------------------------------------------------
// Rooms fill space the GBA camera never shows with empty or black blocks. The
// wider view exposes some of it as black bars beside walls. Where a margin
// cell shows nothing on every layer but the wall at the edge of the native
// picture does, the margin shows the wall again from one or two blocks
// further in (whole metatiles, so patterns keep their phase).

bool near_black(const std::uint8_t* pal, unsigned index) {
    const std::uint16_t c = read16(pal + index * 2u);
    return (c & 0x1Fu) <= 2u && ((c >> 5) & 0x1Fu) <= 2u && ((c >> 10) & 0x1Fu) <= 2u;
}

// What a BG tile draws: nothing, some black pixels over transparency, a solid
// black square, or real colour.
enum class TileLook { kClear, kBlackPartial, kBlackSolid, kColour };

TileLook tile_look(const GbaBus& bus, int bg, std::uint16_t entry) {
    const auto* io = bus.io().raw();
    const std::uint16_t bgcnt = read16(io + 0x08u + std::size_t(bg) * 2u);
    const bool eight = (bgcnt & 0x80u) != 0;
    const std::size_t bytes = eight ? 64u : 32u;
    const std::size_t address = ((bgcnt >> 2) & 3u) * 0x4000u + (entry & 0x3FFu) * bytes;
    if (address + bytes > 0x10000u) return TileLook::kClear;  // past BG tile memory
    const std::uint8_t* pixels = bus.vram_ptr() + address;
    const std::uint8_t* pal = bus.pal_ptr();
    const unsigned bank = eight ? 0u : (entry >> 12) * 16u;
    unsigned opaque = 0;
    for (std::size_t i = 0; i < bytes; ++i) {
        const std::uint8_t b = pixels[i];
        const unsigned lo = eight ? b : (b & 0xFu), hi = eight ? 0u : (b >> 4);
        for (const unsigned index : {lo, hi}) {
            if (!index) continue;
            if (!near_black(pal, bank + index)) return TileLook::kColour;
            ++opaque;
        }
    }
    if (!opaque) return TileLook::kClear;
    return opaque == 64u ? TileLook::kBlackSolid : TileLook::kBlackPartial;
}

// tile_look per layer and tilemap entry, kept for the frame (the fill asks
// about the same few tiles thousands of times). A BGCNT change starts over.
struct TileLookCache {
    std::vector<std::uint32_t> stamp;
    std::vector<std::uint8_t> look;
    std::uint32_t gen = 0;
    std::uint32_t frame = ~0u;
    std::uint16_t bgcnt = 0;
};
std::array<TileLookCache, 4> g_look_cache;
extern std::uint32_t g_fill_frame;

TileLook cached_tile_look(const GbaBus& bus, int bg, std::uint16_t entry) {
    auto& cache = g_look_cache[std::size_t(bg) & 3u];
    const std::uint16_t bgcnt = read16(bus.io().raw() + 0x08u + std::size_t(bg) * 2u);
    if (cache.stamp.empty()) {
        cache.stamp.assign(0x10000u, 0u);
        cache.look.assign(0x10000u, 0u);
    }
    if (cache.frame != g_fill_frame || cache.bgcnt != bgcnt) {
        cache.frame = g_fill_frame;
        cache.bgcnt = bgcnt;
        if (++cache.gen == 0) {
            std::fill(cache.stamp.begin(), cache.stamp.end(), 0u);
            cache.gen = 1;
        }
    }
    if (cache.stamp[entry] != cache.gen) {
        cache.stamp[entry] = cache.gen;
        cache.look[entry] = static_cast<std::uint8_t>(tile_look(bus, bg, entry));
    }
    return static_cast<TileLook>(cache.look[entry]);
}

// The live hardware tilemap entry of a text BG at a screen pixel.
std::uint16_t hardware_entry(const GbaBus& bus, int bg, int hardware_x, int screen_y) {
    const auto* io = bus.io().raw();
    const std::uint16_t bgcnt = read16(io + 0x08u + std::size_t(bg) * 2u);
    const unsigned size = (bgcnt >> 14) & 3u;
    const int width = (size & 1u) ? 512 : 256, height = (size & 2u) ? 512 : 256;
    const int px = (hardware_x + read16(io + 0x10u + std::size_t(bg) * 4u)) & (width - 1);
    const int py = (screen_y + read16(io + 0x12u + std::size_t(bg) * 4u)) & (height - 1);
    const int tx = px / 8, ty = py / 8;
    int block = 0;
    if (size == 1u) block = tx / 32;
    else if (size == 2u) block = ty / 32;
    else if (size == 3u) block = tx / 32 + (ty / 32) * 2;
    const std::size_t address = ((bgcnt >> 8) & 0x1Fu) * 0x800u + std::size_t(block) * 0x800u +
                                std::size_t((ty % 32) * 32 + tx % 32) * 2u;
    if (address + 2u > kVramSize) return 0;
    return read16(bus.vram_ptr() + address);
}

// True when this cell shows only black: the front-most layer with anything
// to draw there is black (or nothing is drawn over a black backdrop). The HUD
// is OBJ, so it doesn't count.
bool cell_void(const GbaBus& bus, int hardware_x, int screen_y) {
    const auto* io = bus.io().raw();
    const std::uint16_t dispcnt = read16(io);
    if (!near_black(bus.pal_ptr(), 0)) return false;  // a coloured backdrop is scenery
    // Front to back by BGCNT priority, ties by layer number (insertion sort:
    // stable and allocation-free).
    std::array<int, 4> order{0, 1, 2, 3};
    std::array<unsigned, 4> priority{};
    for (int i = 0; i < 4; ++i) priority[i] = read16(io + 0x08u + std::size_t(i) * 2u) & 3u;
    for (int i = 1; i < 4; ++i)
        for (int j = i; j > 0 && priority[order[j]] < priority[order[j - 1]]; --j)
            std::swap(order[j], order[j - 1]);
    for (const int bg : order) {
        if (!(dispcnt & (0x100u << bg))) continue;
        const auto& layer = g_scene.backgrounds[bg];
        if (!layer.enabled || layer.kind == BgKind::kBlank) continue;
        std::uint16_t entry = 0;
        if (layer.kind == BgKind::kRoomMap) {
            const auto* scroll = io + 0x10u + std::size_t(bg) * 4u;
            // Above/below the room (tall views): nothing on this layer.
            if (!room_row_exists(layer, hardware_x, screen_y, read16(scroll), read16(scroll + 2)))
                continue;
            const auto expected = expected_entry(layer, hardware_x, screen_y, read16(scroll),
                                                 read16(scroll + 2));
            if (!expected) return false;
            entry = *expected;
        } else if (layer.kind == BgKind::kHardwareWrapped) {
            entry = hardware_entry(bus, bg, hardware_x, screen_y);
        } else {
            return false;
        }
        switch (cached_tile_look(bus, bg, entry)) {
        case TileLook::kColour: return false;
        case TileLook::kBlackSolid: return true;
        default: break;
        }
    }
    return true;
}

// True when a room-map layer shows one of the common metatiles here: items,
// breakable blocks, hatches and the like. Those are never copied.
bool cell_special(int hardware_x, int screen_y) {
    const auto* io = g_scene.bus->io().raw();
    for (int bg = 0; bg <= 2; ++bg) {
        const auto& layer = g_scene.backgrounds[bg];
        if (!layer.enabled || layer.kind != BgKind::kRoomMap || !layer.map) continue;
        const auto* scroll = io + 0x10u + std::size_t(bg) * 4u;
        int world_x = 0, world_y = 0;
        layer_world(layer, hardware_x, screen_y, read16(scroll), read16(scroll + 2), world_x,
                    world_y);
        const int block_x = std::clamp(world_x, 0, int(layer.width) * 16 - 1) / 16;
        const int block_y = floor_div(world_y, 16);
        if (block_y < 0 || block_y >= int(layer.height)) continue;
        const std::size_t index = std::size_t(block_y) * layer.width + std::size_t(block_x);
        if (read16(layer.map + index * 2u) & 0x8000u) return true;
    }
    // Any block with a behaviour (tanks, breakable or shot blocks, doors,
    // ladders...) per the clipdata, which follows BG1's coordinates.
    const auto& main = g_scene.backgrounds[1];
    if (main.kind != BgKind::kRoomMap) return false;
    const auto& bus = *g_scene.bus;
    const auto* iwram = bus.iwram_ptr();
    const std::uint32_t clip_address = read32(iwram + (kBackgroundsData - kIwramBase) + 0x18u);
    const int clip_w = read16(iwram + (kBackgroundsData - kIwramBase) + 0x1Cu);
    const int clip_h = read16(iwram + (kBackgroundsData - kIwramBase) + 0x1Eu);
    const std::uint32_t behaviors = read32(iwram + (kTilemapPointers - kIwramBase) + 8u);
    if (clip_w <= 0 || clip_h <= 0) return false;
    int world_x = 0, world_y = 0;
    const auto* scroll = io + 0x14u;
    layer_world(main, hardware_x, screen_y, read16(scroll), read16(scroll + 2), world_x, world_y);
    const int block_x = std::clamp(world_x, 0, clip_w * 16 - 1) / 16;
    const int block_y = floor_div(world_y, 16);
    if (block_y < 0 || block_y >= clip_h) return false;
    const std::uint8_t* clip = ewram_at(bus, clip_address, std::size_t(clip_w) * clip_h * 2u);
    if (!clip) return false;
    const std::uint16_t value = read16(clip + (std::size_t(block_y) * clip_w + block_x) * 2u);
    const std::uint8_t* table = nullptr;
    std::size_t table_bytes = 0;
    if (!memory_view(bus, behaviors + value * 2u, table, table_bytes) || table_bytes < 2u)
        return false;
    return read16(table) != 0;
}

// The horizontal shift (a whole number of blocks toward the native picture)
// whose content fills the margin cell at hardware_x, or 0 to leave it.
// Each layer asks about the same pixels, so answers are kept per scanline.
std::uint32_t g_fill_frame = 0;
constexpr int kFillCacheMin = -128, kFillCacheMax = 368;
constexpr std::size_t kFillCacheSize = kFillCacheMax - kFillCacheMin;
std::array<std::uint32_t, kFillCacheSize> g_fill_stamp{};
std::array<std::int8_t, kFillCacheSize> g_fill_shift{};
std::array<std::uint32_t, 2> g_edge_stamp{};
std::array<bool, 2> g_edge_void{};

int compute_fill_shift(const GbaBus& bus, int hardware_x, int screen_y, std::uint32_t stamp) {
    const int dir = hardware_x < 0 ? 1 : -1;
    if (!cell_void(bus, hardware_x, screen_y)) return 0;
    // Only continue a wall the native picture shows at its edge.
    const int side = dir > 0 ? 0 : 1;
    if (g_edge_stamp[side] != stamp) {
        g_edge_stamp[side] = stamp;
        g_edge_void[side] = cell_void(bus, dir > 0 ? 0 : 239, screen_y);
    }
    if (g_edge_void[side]) return 0;
    for (const int blocks : {2, 1, 4, 3}) {
        const int shift = dir * blocks * 16;
        if (cell_special(hardware_x + shift, screen_y)) continue;
        if (!cell_void(bus, hardware_x + shift, screen_y)) return shift;
    }
    return 0;
}

std::uint32_t fill_stamp(int screen_y) {
    return (g_fill_frame << 8 | std::uint32_t(screen_y & 0xFF)) + 1u;
}

int margin_fill_shift(const GbaBus& bus, int hardware_x, int screen_y) {
    if (hardware_x >= 0 && hardware_x < 240) return 0;
    const std::uint32_t stamp = fill_stamp(screen_y);
    if (hardware_x < kFillCacheMin || hardware_x >= kFillCacheMax)
        return compute_fill_shift(bus, hardware_x, screen_y, stamp);
    const std::size_t slot = std::size_t(hardware_x - kFillCacheMin);
    if (g_fill_stamp[slot] != stamp) {
        g_fill_stamp[slot] = stamp;
        g_fill_shift[slot] = static_cast<std::int8_t>(
            compute_fill_shift(bus, hardware_x, screen_y, stamp));
    }
    return g_fill_shift[slot];
}

// --- Vertical margins (camera zoom-out) ------------------------------------------
// Rows above line 0 and below line 159 follow the same rules: a void cell under
// (or over) a wall the native picture shows at its top (bottom) edge shows the
// wall again from whole blocks further in. Side-margin columns first take the
// horizontal shift the nearest native edge row uses, so corners continue the
// side fill. Rows above are drawn with line 0's registers and rows below with
// line 159's, so the edge rows are evaluated under the same scroll values.
struct FillShift {
    int dx = 0, dy = 0;
};

// The edge row's horizontal fill shift per column, once per frame.
std::array<std::array<std::uint32_t, kFillCacheSize>, 2> g_edge_dx_stamp{};
std::array<std::array<std::int8_t, kFillCacheSize>, 2> g_edge_dx{};
std::array<std::uint32_t, kFillCacheSize> g_vfill_stamp{};
std::array<FillShift, kFillCacheSize> g_vfill{};

int edge_row_hshift(const GbaBus& bus, int hardware_x, int edge_row) {
    if (hardware_x >= 0 && hardware_x < 240) return 0;
    const std::uint32_t stamp = fill_stamp(edge_row);
    if (hardware_x < kFillCacheMin || hardware_x >= kFillCacheMax)
        return compute_fill_shift(bus, hardware_x, edge_row, stamp);
    const int side = edge_row ? 1 : 0;
    const std::size_t slot = std::size_t(hardware_x - kFillCacheMin);
    if (g_edge_dx_stamp[side][slot] != stamp) {
        g_edge_dx_stamp[side][slot] = stamp;
        g_edge_dx[side][slot] = static_cast<std::int8_t>(
            compute_fill_shift(bus, hardware_x, edge_row, stamp));
    }
    return g_edge_dx[side][slot];
}

// True in the two-block border the native camera never shows (or past the
// room's top/bottom) when no room-map layer draws colour there. Rooms often
// leave those blocks empty, so the backdrop layer behind shows through like a
// window in the wall; it is not scenery to keep.
bool cell_border_empty(const GbaBus& bus, int hardware_x, int screen_y) {
    const auto& main = g_scene.backgrounds[1];
    if (main.kind != BgKind::kRoomMap || !main.enabled) return false;
    const auto* io = bus.io().raw();
    int world_x = 0, world_y = 0;
    layer_world(main, hardware_x, screen_y, read16(io + 0x14u), read16(io + 0x16u), world_x,
                world_y);
    const int block_y = floor_div(world_y, 16);
    if (block_y >= 2 && block_y < int(main.height) - 2) return false;
    for (int bg = 0; bg <= 2; ++bg) {
        const auto& layer = g_scene.backgrounds[bg];
        if (!layer.enabled || layer.kind != BgKind::kRoomMap) continue;
        const auto* scroll = io + 0x10u + std::size_t(bg) * 4u;
        if (!room_row_exists(layer, hardware_x, screen_y, read16(scroll), read16(scroll + 2)))
            continue;
        const auto entry = expected_entry(layer, hardware_x, screen_y, read16(scroll),
                                          read16(scroll + 2));
        if (!entry || cached_tile_look(bus, bg, *entry) == TileLook::kColour) return false;
    }
    return true;
}

bool cell_void_vertical(const GbaBus& bus, int hardware_x, int screen_y) {
    return cell_void(bus, hardware_x, screen_y) || cell_border_empty(bus, hardware_x, screen_y);
}

// cell_void_vertical per pixel, once per frame. Rows above the picture are
// drawn with line 0's registers and rows below with line 159's, so each side
// keeps its own grid (rows -96..63 and 96..255) and never mixes scroll values.
constexpr int kVoidRows = 160;
struct VoidCache {
    std::vector<std::uint32_t> stamp;
    std::vector<std::uint8_t> value;
};
std::array<VoidCache, 2> g_void_cache;

bool void_vertical(const GbaBus& bus, int hardware_x, int screen_y, int side) {
    const int first_row = side ? 96 : -96;
    if (hardware_x < kFillCacheMin || hardware_x >= kFillCacheMax || screen_y < first_row ||
        screen_y >= first_row + kVoidRows)
        return cell_void_vertical(bus, hardware_x, screen_y);
    auto& cache = g_void_cache[std::size_t(side)];
    if (cache.stamp.empty()) {
        cache.stamp.assign(kFillCacheSize * kVoidRows, 0u);
        cache.value.assign(kFillCacheSize * kVoidRows, 0u);
    }
    const std::size_t slot = std::size_t(screen_y - first_row) * kFillCacheSize +
                             std::size_t(hardware_x - kFillCacheMin);
    const std::uint32_t stamp = g_fill_frame + 1u;
    if (cache.stamp[slot] != stamp) {
        cache.stamp[slot] = stamp;
        cache.value[slot] = cell_void_vertical(bus, hardware_x, screen_y) ? 1u : 0u;
    }
    return cache.value[slot] != 0;
}

FillShift compute_vertical_fill(const GbaBus& bus, int hardware_x, int screen_y) {
    const int edge_row = screen_y < 0 ? 0 : 159;
    const int dir = screen_y < 0 ? 1 : -1;
    FillShift shift;
    shift.dx = edge_row_hshift(bus, hardware_x, edge_row);
    const int x = hardware_x + shift.dx;
    const int side = screen_y < 0 ? 0 : 1;
    if (!void_vertical(bus, x, screen_y, side)) return shift;
    // Only continue a wall the native picture shows at its edge.
    if (void_vertical(bus, x, edge_row, side)) return shift;
    for (const int blocks : {2, 1, 4, 3}) {
        const int dy = dir * blocks * 16;
        if (cell_special(x, screen_y + dy)) continue;
        if (!void_vertical(bus, x, screen_y + dy, side)) {
            shift.dy = dy;
            return shift;
        }
    }
    return shift;
}

FillShift vertical_fill(const GbaBus& bus, int hardware_x, int screen_y) {
    if (hardware_x < kFillCacheMin || hardware_x >= kFillCacheMax)
        return compute_vertical_fill(bus, hardware_x, screen_y);
    const std::uint32_t stamp = fill_stamp(screen_y);
    const std::size_t slot = std::size_t(hardware_x - kFillCacheMin);
    if (g_vfill_stamp[slot] != stamp) {
        g_vfill_stamp[slot] = stamp;
        g_vfill[slot] = compute_vertical_fill(bus, hardware_x, screen_y);
    }
    return g_vfill[slot];
}

// The fill shift for any margin pixel (side columns or rows above/below).
FillShift fill_shift(const GbaBus& bus, int hardware_x, int screen_y) {
    if (screen_y >= 0 && screen_y < 160) return {margin_fill_shift(bus, hardware_x, screen_y), 0};
    return vertical_fill(bus, hardware_x, screen_y);
}

bool build_background(const GbaBus& bus, int bg_index, std::uint16_t dispcnt,
                      BgState& out) {
    out = {};
    if ((dispcnt & (0x100u << bg_index)) == 0) return true;
    out.enabled = true;
    const auto* iwram = bus.iwram_ptr();
    const std::uint8_t properties = iwram[kCurrentRoomEntry - kIwramBase + 1u + bg_index];
    // BG3 is always an LZ77 tiled map, including its nominal empty asset.
    if (bg_index == 3) return build_wrapped_background(bus, bg_index, out);
    if (properties == 0) {
        out.kind = BgKind::kBlank;
        out.authenticated = true;
        return true;
    }
    if (bg_index == 0 && !(properties & kBgRle) && (properties & kBgLz77))
        return build_wrapped_background(bus, bg_index, out);
    // BG1/BG2 normally use a decompressed room map. When that map is not part
    // of the verified loader contract (raw/scrolling/moving backgrounds), let
    // the PPU keep sampling the hardware-wrapped tilemap in the margins rather
    // than leaving the extra space black.
    const auto hardware_fallback = [&out]() {
        out = {};
        out.enabled = true;
        out.authenticated = true;
        out.kind = BgKind::kHardwareWrapped;
        return true;
    };
    if ((properties & kBgRle) == 0) return hardware_fallback();

    const auto* descriptor = iwram + (kBackgroundsData - kIwramBase) +
                             std::size_t(bg_index) * 8u;
    const std::uint32_t map_address = read32(descriptor);
    out.width = read16(descriptor + 4);
    out.height = read16(descriptor + 6);
    if (!out.width || !out.height || out.width > 128 || out.height > 128 ||
        std::size_t(out.width) * out.height > 0x1800u ||
        map_address != kExpectedMapAddresses[bg_index])
        return hardware_fallback();
    const std::size_t map_bytes = std::size_t(out.width) * out.height * 2u;
    out.map = ewram_at(bus, map_address, map_bytes);
    if (!out.map) return hardware_fallback();

    const std::uint32_t tilemap_address = read32(iwram + (kTilemapPointers - kIwramBase));
    if ((tilemap_address & 1u) || tilemap_address < 2u) return hardware_fallback();
    const std::uint8_t* tilemap_header = nullptr;
    std::size_t tilemap_region_bytes = 0;
    if (!memory_view(bus, tilemap_address - 2u, tilemap_header, tilemap_region_bytes) ||
        tilemap_region_bytes < 2u)
        return hardware_fallback();
    // RoomLoadTileset stores pTilemap one u16 past the header without reading
    // it. Byte 0 is the metatile width (always 2). Stock tilesets leave byte 1
    // zero, but tilesets saved by newer editors (e.g. Data Pirate Station)
    // store a row count there, so only byte 0 identifies the format.
    if (tilemap_header[0] != 2u) return hardware_fallback();
    out.tilemap = tilemap_header + 2u;
    out.tilemap_bytes = tilemap_region_bytes - 2u;

    const auto* position = iwram + (kBg0Position - kIwramBase) +
                           std::size_t(bg_index) * 4u;
    out.base_x = read16(position) / 4;
    out.base_y = read16(position + 2) / 4;
    const auto* io = bus.io().raw();
    out.hofs = read16(io + 0x10u + bg_index * 4u);
    out.vofs = read16(io + 0x12u + bg_index * 4u);
    out.kind = BgKind::kRoomMap;
    out.authenticated = true;
    return true;
}

bool layer_matches_native(const GbaBus& bus, int bg, const BgState& background) {
    if (!background.enabled || background.kind == BgKind::kHardwareWrapped ||
        background.kind == BgKind::kUnavailable) return true;
    int valid = 0;
    int matching = 0;
    for (int y = 0; y < 160; y += 32) {
        for (int x = 0; x < 240; x += 32) {
            const auto expected = expected_entry(background, x, y);
            if (!expected) continue;
            const auto actual = native_vram_entry(bus, bg, x, y);
            if (!actual) return false;
            ++valid;
            if (*expected == *actual) ++matching;
        }
    }
    return valid >= 3 && matching == valid;
}

enum class ScenePhase { kNoRoom, kPlay, kTransition };

// Derived only from this frame's guest state. A save-state load or rollback
// therefore rebuilds correct margins on its first complete frame.
ScenePhase scene_phase(const std::uint8_t* iwram) {
    const auto at = [&](std::uint32_t address) {
        return iwram + (address - kIwramBase);
    };
    const std::uint16_t mode = read16(at(kMainGameMode));
    const std::uint16_t sub = read16(at(kSubGameMode));
    if (mode != 1 || *at(kCurrentArea) >= 7 || *at(kIsLoadingFile) != 0 ||
        read32(at(kBackgroundsData) + 0x18u) != 0x02026000u)
        return ScenePhase::kNoRoom;
    const bool overlay = *at(kPauseScreenFlag) != 0 ||
                         read16(at(kCurrentCutscene)) != 0;
    if (sub == 2 && *at(kColorFadingStage) == 0)
        return overlay ? ScenePhase::kNoRoom : ScenePhase::kPlay;
    // 0 load, 1 fade-in, 3 fade-out, 4 SA-X elevator, 5 dying. Above 5 is
    // debug/unknown. Sub mode 3 may legitimately carry the pause/cutscene flag
    // while the old room is still on screen; elsewhere a set flag is a menu.
    if (sub > 5) return ScenePhase::kNoRoom;
    if (overlay && sub != 3) return ScenePhase::kNoRoom;
    return ScenePhase::kTransition;
}

// Fade-out, load, door tunnel and fade-in. Describe every layer independently
// of the frame-start DISPCNT; the PPU gates each scanline itself. A layer that
// cannot be proven against native VRAM stays unavailable instead of borrowing
// the previous room's description.
void build_transition_background(const GbaBus& bus, int bg, BgState& out) {
    const auto* iwram = bus.iwram_ptr();
    const std::uint8_t bg0 = iwram[kCurrentRoomEntry - kIwramBase + 1u];
    const bool back_layer = bg == 3 &&
        ((read16(bus.io().raw() + 0x0Eu) >> 8) & 0x1Fu) == 6u;
    const bool fog_layer = bg == 0 && (bg0 & (kBgRle | kBgLz77)) == kBgLz77;
    if (back_layer || fog_layer) {
        out = {};
        out.enabled = out.authenticated = true;
        out.kind = BgKind::kHardwareWrapped;
        return;
    }
    if (!build_background(bus, bg, 0x0F00u, out) ||
        !layer_matches_native(bus, bg, out)) {
        out.kind = BgKind::kUnavailable;
        out.authenticated = false;
    }
}

// ScreenShakeUpdateHorizontal adds at most 2px to BGxHOFS, one frame at a
// time; the camera itself does not move. At the widest adaptive view (304px,
// 32px margins) a camera resting against a room's two-block border leaves
// zero slack, so without this allowance every shake frame flipped that side
// of the HUD back to its native 4:3 position.
constexpr int kScreenShakeSlack = 2;

bool room_sides_available(const std::array<BgState, 4>& backgrounds,
                          std::uint32_t extra_left, std::uint32_t extra_right,
                          bool& left_ok, bool& right_ok) {
    left_ok = right_ok = true;
    bool have_map = false;
    for (const auto& bg : backgrounds) {
        if (bg.kind != BgKind::kRoomMap) continue;
        have_map = true;
        const int x_delta = wrap_delta(int(bg.hofs) - (bg.base_x & 511), 512);
        const int left_world = bg.base_x + x_delta - int(extra_left);
        const int right_world = bg.base_x + x_delta + 239 + int(extra_right);
        if (left_world < -kScreenShakeSlack) left_ok = false;
        if (right_world >= int(bg.width) * 16 + kScreenShakeSlack) right_ok = false;
    }
    if (!have_map) left_ok = right_ok = true;
    return true;
}

// The HUD's OAM slots this frame (they always start at slot 0): how many,
// and which slot is the minimap's icon. 0 when the layout doesn't match.
unsigned hud_layout(const GbaBus& bus, unsigned* out_icon_slot) {
    if (!g_hud_layout_verified) return 0;
    const auto* oam = bus.oam_ptr();
    const auto attr = [&](unsigned slot, unsigned field) {
        return read16(oam + slot * 8u + field * 2u);
    };
    const auto matches = [&](unsigned slot, std::uint16_t a0,
                             std::uint16_t a1, std::uint16_t a2) {
        return attr(slot, 0) == a0 && attr(slot, 1) == a1 && attr(slot, 2) == a2;
    };
    if (!matches(0, 0x4002, 0x8000, 0x3050) ||
        !matches(1, 0x4002, 0x8020, 0x3054))
        return 0;
    unsigned slot = 2;
    if (matches(slot, 0x0002, 0x4044, 0x3058)) ++slot;
    if (matches(slot, 0x0002, 0x4054, 0x305A)) ++slot;
    const unsigned icon_slot = slot;
    if (!matches(slot, 0x000A, 0x00DE, 0x60C5) &&
        !matches(slot, 0x000A, 0x00DE, 0x60C6))
        return 0;
    ++slot;
    if (!matches(slot, 0x00FA, 0x80D6, 0x60DC)) return 0;
    unsigned count = slot + 1;
    // Roaming SA-X heart monitor (mf_sax.cpp), docked with the minimap.
    if (matches(count, 0x0004, 0x40C4, 0xF3DE)) ++count;
    if (count > g_scene.hud.size()) return 0;
    *out_icon_slot = icon_slot;
    return count;
}

bool cache_hud(const GbaBus& bus, std::uint32_t extra_left,
               std::uint32_t extra_right, bool left_ok, bool right_ok,
               std::uint32_t extra_top = 0) {
    g_scene.hud = {};
    g_scene.hud_count = 0;
    g_scene.minimap_x = 214;
    unsigned icon_slot = 0;
    const unsigned count = hud_layout(bus, &icon_slot);
    if (!count) return false;
    const unsigned slot = icon_slot + 1;  // the minimap
    const auto* oam = bus.oam_ptr();
    const auto attr = [&](unsigned s, unsigned field) {
        return read16(oam + s * 8u + field * 2u);
    };

    const int left_shift = left_ok && extra_left >= 4 ? int(extra_left - 4) : 0;
    const int right_shift = right_ok && extra_right >= 10 ? int(extra_right - 10) : 0;
    for (unsigned i = 0; i < count; ++i) {
        auto& entry = g_scene.hud[i];
        entry.attr0 = attr(i, 0);
        entry.attr1 = attr(i, 1);
        entry.attr2 = attr(i, 2);
        const int native_x = int(entry.attr1 & 0x1FFu);
        entry.x = native_x + (i < icon_slot ? -left_shift : right_shift);
        // A taller view (camera zoom-out) keeps the HUD at its top edge.
        int native_y = int(entry.attr0 & 0xFFu);
        if (native_y >= 160) native_y -= 256;
        entry.y = native_y - int(extra_top);
    }
    g_scene.hud_count = count;
    g_scene.minimap_x = g_scene.hud[slot].x;
    return true;
}

// The haze code's rows for one blast: unclamped left/right per scanline.
void pb_rows(int size, int cx, int cy, std::int16_t* left, std::int16_t* right) {
    std::fill_n(left, kPbRows, std::int16_t{0});
    std::fill_n(right, kPbRows, std::int16_t{0});
    const std::size_t src = read32(g_rom + g_pb_table + size * 4u) - 0x08000000u;
    const int end = std::clamp(cy + size + 1, 0, kPbLastRow);
    int i = cy - size, sub = 0;
    if (i < 0) { sub = -i; i = 0; }
    else if (i > kPbLastRow) i = kPbLastRow;
    for (; i < end && sub <= 2 * size + 1; ++i, ++sub) {
        const auto outer = static_cast<std::int16_t>(read16(g_rom + src + sub * 4u));
        const auto inner = static_cast<std::int16_t>(read16(g_rom + src + sub * 4u + 2u));
        left[i] = static_cast<std::int16_t>(cx + inner * 2);
        right[i] = static_cast<std::int16_t>(cx + outer * 2);
    }
}

// The same blast's rows above and below the picture (no clamping).
void pb_rows_ext(int size, int cx, int cy) {
    std::fill_n(g_pb.ext_left, kPbExtRows, std::int16_t{0});
    std::fill_n(g_pb.ext_right, kPbExtRows, std::int16_t{0});
    const std::size_t src = read32(g_rom + g_pb_table + size * 4u) - 0x08000000u;
    for (int sub = 0; sub <= 2 * size + 1; ++sub) {
        const int row = cy - size + sub + kPbExtTop;
        if (row < 0 || row >= kPbExtRows) continue;
        const auto outer = static_cast<std::int16_t>(read16(g_rom + src + sub * 4u));
        const auto inner = static_cast<std::int16_t>(read16(g_rom + src + sub * 4u + 2u));
        g_pb.ext_left[row] = static_cast<std::int16_t>(cx + inner * 2);
        g_pb.ext_right[row] = static_cast<std::int16_t>(cx + outer * 2);
    }
}

// A row as WIN1H holds it (X1 high byte, X2 low byte).
std::uint16_t pb_clamped(int left, int right) {
    return static_cast<std::uint16_t>(std::clamp(left, 0, kScreenW) << 8 |
                                      std::clamp(right, 0, kScreenW));
}

// Which blast the game's WIN1H table shows this frame, if any.
void pb_update(const GbaBus& bus) {
    g_pb.valid = false;
    if (!g_pb_table) return;
    const auto* iwram = bus.iwram_ptr();
    const std::uint8_t haze = iwram[kCurrentHazeValue - kIwramBase];
    if (haze != 8 && haze != 9) return;
    const auto* pb = iwram + (kCurrentPowerBomb - kIwramBase);
    const int size = pb[2];
    const int step = haze == 8 ? 3 : -3;  // the table was made before this frame's step
    const int px = read16(pb + 4), py = read16(pb + 6);
    const int bx = read16(iwram + (kBg1Position - kIwramBase));
    const int by = read16(iwram + (kBg1Position - kIwramBase) + 2u);
    const int cx = static_cast<std::int16_t>((px - bx) >> 2);
    const int cy = static_cast<std::int16_t>((py - by) >> 2);
    const std::uint8_t* tables[2];
    for (int t = 0; t < 2; ++t) tables[t] = ewram_at(bus, kHazeTables[t], kPbRows * 2u);
    const int sizes[3] = {size - step, size, size + step};
    std::int16_t left[kPbRows], right[kPbRows];
    for (const int s : sizes) {
        if (s < 4 || s > kPbLastRow) continue;
        for (int radius = 0; radius <= 4; ++radius)
            for (int dy = -radius; dy <= radius; ++dy)
                for (int dx = -radius; dx <= radius; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != radius) continue;
                    pb_rows(s, cx + dx, cy + dy, left, right);
                    for (const std::uint8_t* table : tables) {
                        if (!table) continue;
                        bool match = true;
                        for (int row = 0; match && row < kPbRows; ++row)
                            match = read16(table + row * 2u) == pb_clamped(left[row], right[row]);
                        if (!match) continue;
                        std::copy_n(left, kPbRows, g_pb.left);
                        std::copy_n(right, kPbRows, g_pb.right);
                        pb_rows_ext(s, cx + dx, cy + dy);
                        g_pb.valid = true;
                        return;
                    }
                }
    }
    if (std::getenv("MF_WIDESCREEN_TRACE"))
        std::fprintf(stderr, "mf_widescreen: power bomb rows unmatched (size %d)\n", size);
}

// gba::g_ws_window_h_provider: WIN1 rows of the blast, unclamped.
int pb_window_provider(int window, int screen_y, int native_start, int native_end,
                       int* start, int* end) {
    if (window != 1 || !g_pb.valid) return 0;
    if (screen_y < 0 || screen_y >= kPbRows) {
        // Rows above/below the picture (native_start/end = -1).
        const int row = screen_y + kPbExtTop;
        if (native_start != -1 || row < 0 || row >= kPbExtRows) return 0;
        const int left = g_pb.ext_left[row], right = g_pb.ext_right[row];
        if (left >= right) return 0;
        *start = left;
        *end = right;
        return 1;
    }
    for (const int d : {0, -1, 1}) {  // HBlank DMA may run a line apart
        const int row = screen_y + d;
        if (row < 0 || row >= kPbRows) continue;
        const int left = g_pb.left[row], right = g_pb.right[row];
        const int x1 = std::clamp(left, 0, kScreenW), x2 = std::clamp(right, 0, kScreenW);
        if (x1 != native_start || (x1 > x2 ? kScreenW : x2) != native_end) continue;
        if (left >= right) return 0;
        *start = left;
        *end = right;
        return 1;
    }
    return 0;
}

void fail_closed() {
    g_pb.valid = false;
    g_scene.valid = false;
    g_scene.hud_count = 0;
    g_scene.minimap_x = 214;
    g_hud_side_bus = nullptr;
    g_hud_side_epoch = std::numeric_limits<std::uint64_t>::max();
    gba::g_ws_authored_margin_layers = 0;
    gba::g_ws_pillarbox = 1;
    gba::g_ws_pillarbox_left = 0;
    gba::g_ws_pillarbox_right = 0;
    gba::g_ws_obj_native_clip = 1;
    gba::g_ws_obj_margin_window_passthrough = 0;
}

int tilemap_run_provider(int bg, int hardware_x, int screen_y, std::uint16_t* out_entry,
                        unsigned* columns) {
    if (columns) *columns = 8;
    if (!g_scene.valid || !g_scene.bus || bg < 0 || bg > 3 ||
        (g_scene.global_epoch && g_runtime_state_epoch != g_scene.epoch))
        return gba::kWsTilemapUnavailable;
    const auto& background = g_scene.backgrounds[bg];
    if (!background.enabled || !background.authenticated ||
        background.kind == BgKind::kUnavailable)
        return gba::kWsTilemapUnavailable;
    if (background.kind == BgKind::kHardwareWrapped) {
        // Hardware-wrapped layers (BG3 backdrops, scrolling layers) fill
        // the same way, from their own live tilemap.
        if (g_margin_fill && out_entry) {
            const FillShift shift = fill_shift(*g_scene.bus, hardware_x, screen_y);
            if (shift.dx || shift.dy) {
                const auto* io = g_scene.bus->io().raw();
                const int fine = (hardware_x + read16(io + 0x10u + std::size_t(bg) * 4u)) & 7;
                *out_entry = hardware_entry(*g_scene.bus, bg, hardware_x + shift.dx,
                                            screen_y + shift.dy);
                if (columns) *columns = 8u - static_cast<unsigned>(fine);
                return gba::kWsTilemapReplace;
            }
        }
        return gba::kWsTilemapKeepWrapped;
    }
    if (!out_entry) return gba::kWsTilemapUnavailable;
    // Haze/water rooms vary BGxHOFS/VOFS per scanline. The PPU takes the fine
    // pixel position from live IO, so choose the tile from the same values.
    const auto* io = g_scene.bus->io().raw();
    const auto* scroll = io + 0x10u + std::size_t(bg) * 4u;
    auto entry = expected_entry(background, hardware_x, screen_y,
                                read16(scroll), read16(scroll + 2), columns);
    if (g_margin_fill) {
        const FillShift shift = fill_shift(*g_scene.bus, hardware_x, screen_y);
        if (shift.dx || shift.dy) {
            if (const auto filled = expected_entry(background, hardware_x + shift.dx,
                                                   screen_y + shift.dy, read16(scroll),
                                                   read16(scroll + 2)))
                entry = filled;
        }
    }
    if (!entry) return gba::kWsTilemapUnavailable;
    *out_entry = *entry;
    return gba::kWsTilemapReplace;
}

int tilemap_provider(int bg, int hardware_x, int screen_y, std::uint16_t* out_entry) {
    return tilemap_run_provider(bg, hardware_x, screen_y, out_entry, nullptr);
}

int wide_obj_x_provider(int raw_x, int* out_x) {
    if (!g_scene.valid || !out_x) return 0;
    // 9-bit OAM cannot express +256..+287: native hardware decodes those raw
    // values as negative and treats them as far off-screen left. Fusion's
    // sprite writer uses exactly that gap for objects whose left edge is just
    // past the native 240px viewport, so in authorized gameplay margins read
    // the same raw values as positive right-margin columns instead.
    if (raw_x >= 0x100 && raw_x < 0x120) {
        *out_x = raw_x;
        return 1;
    }
    return 0;
}

int hud_obj_x_provider(int oam_index, std::uint16_t attr0,
                       std::uint16_t attr1, std::uint16_t attr2, int* out_x) {
    if (!g_scene.valid || !g_scene.bus || !out_x || oam_index < 0 ||
        unsigned(oam_index) >= g_scene.hud_count ||
        (g_scene.global_epoch && g_runtime_state_epoch != g_scene.epoch))
        return 0;
    const auto& entry = g_scene.hud[unsigned(oam_index)];
    if (entry.attr0 != attr0 || entry.attr1 != attr1 || entry.attr2 != attr2)
        return 0;
    *out_x = entry.x;
    return 1;
}

int hud_obj_y_provider(int oam_index, std::uint16_t attr0,
                       std::uint16_t attr1, std::uint16_t attr2, int* out_y) {
    if (!g_scene.valid || !g_scene.bus || !out_y || oam_index < 0 ||
        unsigned(oam_index) >= g_scene.hud_count ||
        (g_scene.global_epoch && g_runtime_state_epoch != g_scene.epoch))
        return 0;
    const auto& entry = g_scene.hud[unsigned(oam_index)];
    if (entry.attr0 != attr0 || entry.attr1 != attr1 || entry.attr2 != attr2)
        return 0;
    *out_y = entry.y;
    return 1;
}

void trace_status(int status, std::uint8_t area, std::uint8_t room,
                  const char* reason) {
    if (!std::getenv("MF_WIDESCREEN_TRACE")) return;
    const std::string next_reason = reason ? reason : "scene policy";
    if (status == g_last_trace_status && next_reason == g_last_trace_reason) return;
    g_last_trace_status = status;
    g_last_trace_reason = next_reason;
    std::fprintf(stderr, "mf_widescreen: %s area=%u room=%u (%s)\n",
                 status ? "gameplay margins authorized" : "margins pillarboxed",
                 area, room, next_reason.c_str());
}

} // namespace

void mf_widescreen_set_rom(const std::uint8_t* rom, std::size_t size) {
    if (const char* off = std::getenv("MF_WIDESCREEN_NO_FILL")) g_margin_fill = *off == '0';
    g_rom = rom;
    g_rom_size = size;
    g_common_tilemap_offset = 0;
    g_common_tilemap_found = false;
    g_hud_layout_verified = false;
    g_scene = {};
    g_registered_buses = {};
    g_hud_side_bus = nullptr;
    g_hud_side_epoch = std::numeric_limits<std::uint64_t>::max();
    g_last_trace_status = -1;
    g_last_trace_reason.clear();
    g_last_mode_key = ~std::uint64_t{0};
    g_pb_table = 0;
    g_pb.valid = false;
    if (!rom || size < kCommonTilemapBytes) return;
    if (kPbTableLiteral + 4u <= size) {
        const std::uint32_t table = read32(rom + kPbTableLiteral);
        const std::size_t at = table - 0x08000000u;
        bool ok = table >= 0x08000000u && at + 161u * 4u <= size;
        for (std::size_t i = 0; ok && i < 161u; ++i) {
            const std::uint32_t rows = read32(rom + at + i * 4u);
            ok = rows >= 0x08000000u && rows - 0x08000000u + (2u * i + 2u) * 4u <= size;
        }
        if (ok) g_pb_table = at;
    }

    const bool usa_layout = mf_has_usa_coop_layout(rom, size);
    // MARS seeds and romhacks of the USA game (game code AMTE): the render
    // path must be the stock one.
    bool mars_layout = false;
    if (!usa_layout && size >= 0xB0 && std::memcmp(rom + 0xAC, "AMTE", 4) == 0) {
        mars_layout = true;
        for (const auto& range : kRenderRanges) {
            if (range.offset + range.size > size) { mars_layout = false; break; }
            std::vector<std::uint8_t> code(rom + range.offset, rom + range.offset + range.size);
            for (const std::uint16_t at : range.rom_pointers)
                if (at + 4u <= code.size()) std::fill_n(code.begin() + at, 4, std::uint8_t{0});
            if (gba::sha1(code.data(), code.size()).bytes != range.sha1) {
                mars_layout = false;
                break;
            }
        }
    }
    if (!usa_layout && !mars_layout) {
        std::fprintf(stderr, "mf_widescreen: unverified ROM layout; margins will pillarbox\n");
        return;
    }
    if (kHudDrawOamOffset + kHudDrawOamSize <= size) {
        const auto hud_sha1 = gba::sha1(rom + kHudDrawOamOffset, kHudDrawOamSize).bytes;
        g_hud_layout_verified = hud_sha1 == kHudUsaSha1 || hud_sha1 == kHudMarsSha1;
    }

    std::size_t matches = 0;
    std::size_t matched_offset = 0;
    const auto* found = std::search(rom, rom + size,
        kCommonTilemapSignature.begin(), kCommonTilemapSignature.end());
    while (found != rom + size) {
        const std::size_t offset = static_cast<std::size_t>(found - rom);
        if (offset + kCommonTilemapBytes <= size &&
            std::memcmp(rom + offset, kCommonTilemapSignature.data(),
                        kCommonTilemapSignature.size()) == 0 &&
            gba::sha1(rom + offset, kCommonTilemapBytes).bytes == kCommonTilemapSha1) {
            ++matches;
            matched_offset = offset;
        }
        found = std::search(found + 1, rom + size,
            kCommonTilemapSignature.begin(), kCommonTilemapSignature.end());
    }
    if (matches == 1) {
        g_common_tilemap_offset = matched_offset;
        g_common_tilemap_found = true;
    }
    std::fprintf(stderr, "mf_widescreen: %s layout, common tilemap %s\n",
                 !mars_layout ? "USA/Debug" : mf_is_mars_rom(rom, size) ? "MARS" : "USA-based hack",
                 g_common_tilemap_found ? "verified" : "unavailable");
}

void mf_widescreen_register_bus(GbaBus* bus) {
    if (!bus) return;
    for (auto*& registered : g_registered_buses) {
        if (registered == bus) return;
        if (!registered) { registered = bus; return; }
    }
}

#if defined(MF_DEV_TOOLS)
std::string mf_widescreen_debug_json() {
    char buf[256];
    std::snprintf(buf, sizeof(buf),
        "{\"ok\":true,\"valid\":%d,\"pillarbox\":%d,\"authored\":%d,\"obj_clip\":%d,"
        "\"hud\":%u,\"hud0_x\":%d,\"minimap_x\":%d,\"bg\":[",
        g_scene.valid ? 1 : 0, gba::g_ws_pillarbox,
        gba::g_ws_authored_margin_layers, gba::g_ws_obj_native_clip,
        g_scene.hud_count, g_scene.hud_count ? g_scene.hud[0].x : 0,
        g_scene.minimap_x);
    std::string out = buf;
    for (int i = 0; i < 4; ++i) {
        const auto& bg = g_scene.backgrounds[i];
        std::snprintf(buf, sizeof(buf),
            "%s{\"enabled\":%d,\"auth\":%d,\"kind\":%d,\"w\":%u,\"h\":%u,\"base_x\":%d,\"base_y\":%d,\"hofs\":%u,\"vofs\":%u}",
            i ? "," : "", bg.enabled ? 1 : 0, bg.authenticated ? 1 : 0,
            static_cast<int>(bg.kind), bg.width, bg.height, bg.base_x, bg.base_y,
            bg.hofs, bg.vofs);
        out += buf;
    }
    return out + "]}";
}
#endif

unsigned mf_widescreen_hud_objs(const GbaBus* bus, MfHudObj* out, unsigned max) {
    if (!bus || !out) return 0;
    if (g_scene.valid && g_scene.bus == bus && g_scene.hud_count &&
        !(g_scene.global_epoch && g_runtime_state_epoch != g_scene.epoch)) {
        const unsigned n = std::min(max, g_scene.hud_count);
        for (unsigned i = 0; i < n; ++i)
            out[i] = {g_scene.hud[i].attr0, g_scene.hud[i].attr1, g_scene.hud[i].attr2,
                      g_scene.hud[i].x, g_scene.hud[i].y};
        return n;
    }
    // Margins off (pillarboxed): the HUD is where the game put it.
    unsigned icon_slot = 0;
    const unsigned n = std::min(max, hud_layout(*bus, &icon_slot));
    const auto* oam = bus->oam_ptr();
    for (unsigned i = 0; i < n; ++i) {
        const std::uint16_t a0 = read16(oam + i * 8u), a1 = read16(oam + i * 8u + 2u);
        const int y = int(a0 & 0xFFu);
        out[i] = {a0, a1, read16(oam + i * 8u + 4u), int(a1 & 0x1FFu), y >= 160 ? y - 256 : y};
    }
    return n;
}

bool mf_widescreen_minimap_x(const GbaBus* bus, int* out_x) {
    if (!bus || !out_x || !g_scene.valid || g_scene.bus != bus || !g_scene.hud_count)
        return false;
    *out_x = g_scene.minimap_x;
    return true;
}

void mf_widescreen_init(std::uint32_t, std::uint32_t) {
    gba::g_ws_tilemap_provider = &tilemap_provider;
    gba::g_ws_tilemap_run = {&tilemap_provider, &tilemap_run_provider};
    gba::g_ws_obj_attr_x_provider = &hud_obj_x_provider;
    gba::g_ws_obj_attr_y_provider = &hud_obj_y_provider;
    gba::g_ws_obj_x_provider = &wide_obj_x_provider;
    gba::g_ws_window_h_provider = &pb_window_provider;
    fail_closed();
}

void mf_widescreen_frame(const gbarecomp::ExtendedViewFrameInfo* frame) {
    g_fill_frame = (g_fill_frame + 1u) & 0xFFFFFFu;
    if (!frame) { fail_closed(); return; }
    GbaBus* bus = nullptr;
    bool registry_scene = false;
    for (auto* candidate : g_registered_buses) {
        if (candidate && candidate->io().raw() == frame->io) {
            bus = candidate;
            registry_scene = true;
            break;
        }
    }
    if (!bus) {
        bus = gbarecomp::active_bus();
        if (bus && bus->io().raw() == frame->io) {
            // Netplay binds the current presentation instance while devices
            // render. This remains authoritative after rollback even though
            // the startup registry still contains the previous instances.
            registry_scene = true;
        } else {
            bus = nullptr;
        }
    }
    g_scene.bus = bus;
    g_scene.epoch = frame->state_epoch;
    g_scene.global_epoch = !registry_scene;
    if (!bus || !g_common_tilemap_found || bus->rom_ptr() != g_rom ||
        bus->rom_size() != g_rom_size || frame->extra_left + frame->extra_right == 0 ||
        !frame->io || frame->io_size < 0x60u) {
        fail_closed();
        return;
    }

    const auto* iwram = bus->iwram_ptr();
    const std::uint8_t area = iwram[kCurrentArea - kIwramBase];
    const std::uint8_t room = iwram[kCurrentArea - kIwramBase + 1u];
    const std::uint16_t mode = read16(iwram + (kMainGameMode - kIwramBase));
    const std::uint16_t phase = read16(iwram + (kSubGameMode - kIwramBase));
    const std::uint64_t mode_key = std::uint64_t(mode) << 32 |
                                   std::uint64_t(phase) << 16 |
                                   std::uint64_t(area);
    if (std::getenv("MF_WIDESCREEN_TRACE") && mode_key != g_last_mode_key) {
        g_last_mode_key = mode_key;
        std::fprintf(stderr, "mf_widescreen: frame=%llu state mode=%u phase=%u area=%u room=%u "
                             "pause=%u pause_phase=%u pause_tab=%u loading=%u cutscene=%u fade=%u\n",
                     static_cast<unsigned long long>(frame->frame_count),
                     mode, phase, area, room,
                     iwram[kPauseScreenFlag - kIwramBase],
                     iwram[0x03000B85u - kIwramBase],
                     iwram[0x03001484u + 0x28u - kIwramBase],
                     iwram[kIsLoadingFile - kIwramBase],
                     read16(iwram + (kCurrentCutscene - kIwramBase)),
                     iwram[kColorFadingStage - kIwramBase]);
    }
    const ScenePhase scene = scene_phase(iwram);
    const std::uint16_t dispcnt = read16(frame->io);
    if (scene == ScenePhase::kNoRoom || (dispcnt & 0x7u) != 0) {
        fail_closed();
        trace_status(0, area, room, "menu/layout gate");
        return;
    }

    g_scene.backgrounds = {};
    g_scene.valid = false;
    bool left_ok = true, right_ok = true;
    if (scene == ScenePhase::kTransition) {
        for (int bg = 0; bg < 4; ++bg)
            build_transition_background(*bus, bg, g_scene.backgrounds[bg]);
        if (g_hud_side_bus == bus && g_hud_side_epoch == frame->state_epoch) {
            left_ok = g_hud_side_left;
            right_ok = g_hud_side_right;
        }
    } else {
        bool have_authenticated_layer = false;
        for (int bg = 0; bg < 4; ++bg) {
            auto& background = g_scene.backgrounds[bg];
            if (!build_background(*bus, bg, dispcnt, background)) {
                background.kind = BgKind::kUnavailable;
                background.authenticated = false;
            }
            if (background.enabled && background.authenticated)
                have_authenticated_layer = true;
        }
        if (!have_authenticated_layer) {
            fail_closed();
            trace_status(0, area, room, "no authenticated background");
            return;
        }
        // Scrolling/animated backgrounds can legitimately diverge from the
        // room-map snapshot between samples. The hardware tilemap is still the
        // native source of truth for such a layer, so it keeps sampling it
        // wrapped in the margins instead of pillarboxing the whole frame. Only
        // the layer that diverged is demoted: past the native view the ring
        // holds columns the game has not streamed yet, so a verified room map
        // must keep supplying its margins.
        unsigned demoted = 0;
        for (int bg = 0; bg < 4; ++bg) {
            auto& background = g_scene.backgrounds[bg];
            if (layer_matches_native(*bus, bg, background)) continue;
            background.kind = BgKind::kHardwareWrapped;
            background.authenticated = true;
            demoted |= 1u << bg;
        }
        if (demoted && std::getenv("MF_WIDESCREEN_TRACE"))
            std::fprintf(stderr,
                "mf_widescreen: tile parity fallback to hardware wrap area=%u room=%u "
                "layers=0x%x\n", area, room, demoted);
        room_sides_available(g_scene.backgrounds, frame->extra_left,
                             frame->extra_right, left_ok, right_ok);
        g_hud_side_bus = bus;
        g_hud_side_epoch = frame->state_epoch;
        g_hud_side_left = left_ok;
        g_hud_side_right = right_ok;
    }
    g_scene.valid = true;
    gba::g_ws_authored_margin_layers = 1;
    gba::g_ws_pillarbox = 0;
    // Known room-map edges are continued into the margins by the provider.
    // Side availability still controls HUD docking, not black bars.
    gba::g_ws_pillarbox_left = 0;
    gba::g_ws_pillarbox_right = 0;
    // During authorized gameplay, the stock signed OAM X path is the correct
    // way to reveal enemies/projectiles that are just beyond the native edge.
    // Unsupported scenes remain clipped and pillarboxed.
    gba::g_ws_obj_native_clip = 0;
    // Fusion's normal room window enables OBJ only inside native X [0,240).
    // Authorized margins are real room space, so ordinary guest OAM must not
    // be discarded by that native WINOUT mask. Unsupported scenes reset this.
    gba::g_ws_obj_margin_window_passthrough = 1;
    cache_hud(*bus, frame->extra_left, frame->extra_right, left_ok,
              right_ok, frame->extra_top);
    pb_update(*bus);
    trace_status(1, area, room, scene == ScenePhase::kPlay
                                    ? "native tile parity"
                                    : "room transition");
}
