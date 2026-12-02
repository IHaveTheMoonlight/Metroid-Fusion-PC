#include "mf_skin.h"

#include "gba_bus.h"
#include "gba_ppu.h"
#include "mf_coop.h"
#include "mf_hooks.h"
#include "mf_skin_pack.h"
#include "runtime_bus_bridge.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <unordered_map>

namespace {
using Byte = std::uint8_t;
constexpr unsigned rom_base = 0x08000000;
constexpr unsigned samus_obj_base = 0x10000;
constexpr unsigned gfx_first = 0x2b505a;
constexpr unsigned gfx_end = 0x2e4650;
constexpr unsigned palette_first = 0x28dd7c;
constexpr unsigned palette_end = 0x28f93c;

std::uint64_t hash_tile32(const Byte* p) {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned i = 0; i < 32; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

bool tile32_nonzero(const Byte* p) {
    for (unsigned i = 0; i < 32; ++i)
        if (p[i] != 0) return true;
    return false;
}

struct LocalFrame {
    MfSamusTiles tiles;
    std::vector<Byte> hires_tiles;
    unsigned hires_scale = 1;
    std::array<Byte, 96> palettes;
    MfSamusTiles original_tiles;
    std::array<Byte, 96> original_palettes;
    std::array<Byte, 0x3a> graphics;
    // Sticky per-VRAM-slot ROM offset cache: when Metroid Fusion updates
    // gSamusGraphicsInfo mid-frame (before VBlank DMA updates VRAM), VRAM still
    // holds Frame N's tiles. Remembering each slot's last matched ROM offset
    // prevents stock-Samus flashes on every animation frame transition!
    std::array<unsigned, 128> prev_slot_offset{};
    // Content-hash index of all pack tile offsets in the active ROM (fallback
    // for cold starts / arm-cannon length=0 / cutscene tiles still in VRAM).
    std::unordered_multimap<std::uint64_t, unsigned> rom_tile_index;
    const Byte* indexed_rom = nullptr;
    std::size_t indexed_rom_size = 0;
    bool rom_tile_index_built = false;
    unsigned rom_index_builds = 0;
    unsigned prev_body_oam_offset = 0;
    unsigned banks = 0;
    bool valid = false;
};
LocalFrame local;

void ensure_rom_tile_index(const gba::GbaBus& bus, const MfSkinPack& pack) {
    if (local.rom_tile_index_built && local.indexed_rom == bus.rom_ptr() &&
        local.indexed_rom_size == bus.rom_size())
        return;
    local.rom_tile_index.clear();
    local.indexed_rom = bus.rom_ptr();
    local.indexed_rom_size = bus.rom_size();
    local.rom_tile_index_built = true;
    ++local.rom_index_builds;
    if (!bus.rom_ptr() || bus.rom_size() < gfx_end || pack.empty()) return;
    local.rom_tile_index.reserve(6000);
    // Index every graphics tile present in the loaded pack by its 32-byte ROM content.
    for (unsigned off = gfx_first; off + 32u <= gfx_end; off += 2u) {
        if (!pack.find(off)) continue;
        const Byte* tile = bus.rom_ptr() + off;
        if (!tile32_nonzero(tile)) continue;
        local.rom_tile_index.emplace(hash_tile32(tile), off);
    }
}

unsigned find_rom_offset_by_content(const gba::GbaBus& bus, const MfSkinPack& pack,
                                    const Byte* live_tile, unsigned hint_offset = 0) {
    if (!tile32_nonzero(live_tile)) return 0;
    ensure_rom_tile_index(bus, pack);
    if (local.rom_tile_index.empty()) return 0;
    const auto range = local.rom_tile_index.equal_range(hash_tile32(live_tile));
    unsigned best = 0;
    unsigned best_dist = 0xFFFFFFFFu;
    for (auto it = range.first; it != range.second; ++it) {
        if (std::memcmp(bus.rom_ptr() + it->second, live_tile, 32) != 0)
            continue;
        if (!hint_offset) return it->second;
        const unsigned dist = it->second > hint_offset
            ? (it->second - hint_offset) : (hint_offset - it->second);
        if (dist < best_dist || (dist == best_dist && it->second < best)) {
            best_dist = dist;
            best = it->second;
        }
    }
    return best;
}

unsigned read16(const Byte* bytes) {
    return bytes[0] | unsigned(bytes[1]) << 8;
}

void upscale_1x_tile_nearest(const Byte* src, unsigned scale, Byte* dst) {
    const std::size_t dst_row_stride = 4u * scale;
    std::memset(dst, 0, 32u * scale * scale);
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 8; ++x) {
            const unsigned sb = src[y * 4u + (x >> 1)];
            const unsigned idx = (x & 1u) ? (sb >> 4) : (sb & 0x0Fu);
            if (!idx) continue;
            for (unsigned dy = 0; dy < scale; ++dy) {
                Byte* drow = dst + (y * scale + dy) * dst_row_stride;
                for (unsigned dx = 0; dx < scale; ++dx) {
                    const unsigned hx = x * scale + dx;
                    Byte& db = drow[hx >> 1];
                    if ((hx & 1u) == 0) db = static_cast<Byte>((db & 0xF0u) | idx);
                    else db = static_cast<Byte>((db & 0x0Fu) | (idx << 4));
                }
            }
        }
    }
}

int signed_9bit(unsigned v) {
    v &= 0x1FFu;
    return (v & 0x100u) ? static_cast<int>(v) - 0x200 : static_cast<int>(v);
}

int signed_8bit_hw_y(unsigned v) {
    v &= 0xFFu;
    return v >= 192u ? static_cast<int>(v) - 256 : static_cast<int>(v);
}

// Fusion emits each body as a contiguous copy of its ROM OAM list. Only
// position and priority change. The booster echo repeats that list later.
bool match_body_oam(const gba::GbaBus& bus, unsigned oam_off, unsigned first_slot,
                    gba::ObjFullSpriteOverride& out, unsigned& next_slot) {
    if (!bus.rom_ptr() || !bus.oam_ptr() || oam_off + 2u > bus.rom_size()) return false;
    const Byte* frame = bus.rom_ptr() + oam_off;
    const unsigned count = read16(frame);
    if (!count || count > 32 || oam_off + 2 + count * 6 > bus.rom_size()) return false;
    for (unsigned slot = first_slot; slot + count <= 128; ++slot) {
        const Byte* obj = bus.oam_ptr() + slot * 8;
        const Byte* part = frame + 2;
        const int ax = signed_9bit(read16(obj + 2) - read16(part + 2));
        const int ay = signed_8bit_hw_y(read16(obj) - read16(part));
        unsigned i = 0;
        for (; i < count; ++i) {
            const Byte* e = obj + i * 8;
            const Byte* p = part + i * 6;
            if (read16(e) != ((read16(p) & 0xff00u) | ((read16(p) + ay) & 255u)) ||
                read16(e + 2) != ((read16(p + 2) & 0xfe00u) | ((read16(p + 2) + ax) & 511u)) ||
                ((read16(e + 4) ^ read16(p + 4)) & 0xf3ffu)) break;
        }
        if (i != count) continue;
        const unsigned a0 = read16(obj), a2 = read16(obj + 4);
        const auto mosaic = bus.io().raw()[0x4d];
        out.anchor_x = ax;
        out.anchor_y = ay;
        out.key = ((a2 >> 10) & 3u) * 256 + slot;
        out.palette_bank = a2 >> 12;
        out.obj_mode = (a0 >> 10) & 3u;
        out.mosaic_w = (a0 & 0x1000) ? (mosaic & 15) + 1 : 1;
        out.mosaic_h = (a0 & 0x1000) ? (mosaic >> 4) + 1 : 1;
        next_slot = slot + count;
        return true;
    }
    return false;
}

gba::ObjFullSpriteOverride resolve_local_full_sprite(const gba::GbaBus& bus,
                                                     const MfSkinPack& skin,
                                                     const Byte* graphics,
                                                     gba::ObjFullSpriteOverride& echo) {
    if (!skin.has_frames()) return {};
    const unsigned oam_addr = read16(graphics) | (read16(graphics + 2) << 16);
    const unsigned cur_oam = (oam_addr >= rom_base) ? (oam_addr - rom_base) : 0u;

    auto try_oam = [&](unsigned oam_off, bool& matched_hw) -> gba::ObjFullSpriteOverride {
        matched_hw = false;
        if (!oam_off) return {};
        MfSkinPack::ResolvedFrame rf{};
        const bool bound = skin.find_frame(oam_off, rf);
        gba::ObjFullSpriteOverride out{};
        unsigned next_slot = 0;
        if (!match_body_oam(bus, oam_off, 0, out, next_slot)) return {};
        matched_hw = true;
        if (!bound) return {};
        out.pixels_4bpp = rf.pixels_4bpp;
        out.width = rf.width;
        out.height = rf.height;
        out.offset_x = rf.offset_x;
        out.offset_y = rf.offset_y;
        out.replace_tile_end = rf.replace_tile_end;
        out.hflip = rf.hflip;
        out.vflip = rf.vflip;
        if (bus.iwram_ptr()[0x12e4]) {  // gSamusEcho.active
            auto copy = out;
            if (match_body_oam(bus, oam_off, next_slot, copy, next_slot)) echo = copy;
        }
        return out;
    };

    bool matched_cur = false;
    auto ov = try_oam(cur_oam, matched_cur);
    if (matched_cur) {
        local.prev_body_oam_offset = cur_oam;
        return ov;
    }
    if (local.prev_body_oam_offset && local.prev_body_oam_offset != cur_oam) {
        bool matched_prev = false;
        auto prev_ov = try_oam(local.prev_body_oam_offset, matched_prev);
        if (matched_prev) return prev_ov;
    }
    return {};
}

gba::ObjPresentationView samus_obj_view(const Byte* vram, const Byte* pal) {
    const auto* bus = gbarecomp::active_bus();
    if (!bus || bus->vram_ptr() != vram) return {};
    const auto* ram = bus->iwram_ptr();
    if (read16(ram + 0xbde) != 1 || ram[0x134a]) return {};
    const auto* tiles = vram + samus_obj_base;
    const auto* palettes = pal + 0x200;
    const auto* graphics = ram + mf_samus_graphics_offset;
    const unsigned banks = std::max(2u, std::min(read16(ram + 0x4d88) / 32, 3u));
    const auto& skin = mf_local_skin();
    if (!local.valid || local.hires_scale != skin.scale() ||
        std::memcmp(graphics, local.graphics.data(), local.graphics.size()) ||
        std::memcmp(tiles, local.original_tiles.data(), local.original_tiles.size())) {
        mf_samus_tiles(*bus, local.tiles, skin, tiles);
        local.hires_scale = skin.scale();
        if (local.hires_scale > 1)
            mf_samus_hires_tiles(*bus, local.hires_tiles, skin, tiles);
        else
            local.hires_tiles.clear();
        std::copy_n(tiles, local.original_tiles.size(), local.original_tiles.data());
        std::copy_n(graphics, local.graphics.size(), local.graphics.data());
    }
    if (!local.valid || local.banks != banks ||
        std::memcmp(palettes, local.original_palettes.data(), banks * 32)) {
        mf_samus_palettes(*bus, skin, palettes, local.palettes.data(), banks);
        std::copy_n(palettes, banks * 32, local.original_palettes.data());
        local.banks = banks;
    }
    local.valid = true;
    gba::ObjFullSpriteOverride echo{};
    const auto full_sprite = resolve_local_full_sprite(*bus, skin, graphics, echo);
    return {
        local.tiles.data(),
        local.tiles.size(),
        local.palettes.data(),
        banks,
        local.hires_scale > 1 ? local.hires_tiles.data() : nullptr,
        local.hires_scale,
        full_sprite, echo,
    };
}
}  // namespace

void mf_skin_invalidate_cache() {
    local.valid = false;
    local.prev_slot_offset.fill(0);
    local.prev_body_oam_offset = 0;
    local.rom_tile_index.clear();
    local.indexed_rom = nullptr;
    local.indexed_rom_size = 0;
    local.rom_tile_index_built = false;
}

unsigned mf_skin_rom_index_build_count() {
    return local.rom_index_builds;
}

void mf_skin_begin_rom(const Byte* rom, std::size_t size) {
    mf_skin_invalidate_cache();
    gba::clear_hires_obj_presentation();
    const bool enabled = !mf_local_skin().empty() &&
        (mf_has_usa_coop_layout(rom, size) || mf_is_mars_rom(rom, size));
    gba::g_obj_presentation_provider = enabled ? samus_obj_view : nullptr;
}

void mf_samus_tiles(const gba::GbaBus& bus, MfSamusTiles& tiles,
                    const MfSkinPack& pack, const Byte* live_tiles) {
    if (live_tiles) std::copy_n(live_tiles, tiles.size(), tiles.begin());
    else tiles.fill(0);
    std::array<bool, 128> matched{};
    std::array<unsigned, 128> slot_hint{};
    constexpr struct Part { unsigned pointer, length, tile; } parts[] = {
        {0x04, 0x08, 0}, {0x0c, 0x10, 32}, {0x14, 0x18, 20},
        {0x1c, 0x20, 52}, {0x2c, 0x30, 64}, {0x34, 0x38, 96},
    };
    const auto* graphics = bus.iwram_ptr() + mf_samus_graphics_offset;
    for (const auto& part : parts) {
        const auto* pointer = graphics + part.pointer;
        const unsigned address = read16(pointer) | read16(pointer + 2) << 16;
        if (address < rom_base) continue;
        const unsigned offset = address - rom_base;
        const unsigned destination = part.tile * 32;
        const auto size = std::min<std::size_t>(read16(graphics + part.length), tiles.size() - destination);
        if (offset > bus.rom_size() || size > bus.rom_size() - offset) continue;
        const auto* source = bus.rom_ptr() + offset;
        if (!live_tiles) std::copy_n(source, size, tiles.data() + destination);
        if (pack.empty()) continue;
        for (unsigned tile = 0; tile + 32 <= size; tile += 32) {
            const unsigned slot = part.tile + tile / 32;
            slot_hint[slot] = offset + tile;
            const auto* replacement = pack.find_1x(offset + tile);
            if (replacement && (!live_tiles ||
                std::memcmp(source + tile, live_tiles + destination + tile, 32) == 0)) {
                std::copy_n(replacement, 32, tiles.data() + destination + tile);
                matched[slot] = true;
                if (live_tiles) local.prev_slot_offset[slot] = offset + tile;
            }
        }
    }
    if (!live_tiles || pack.empty() || !bus.rom_ptr()) return;
    // Fallback for tiles still in VRAM while gSamusGraphicsInfo already advanced
    // to the next frame before VBlank DMA (or arm cannon length reset to 0).
    for (unsigned slot = 0; slot < 128u; ++slot) {
        if (matched[slot]) continue;
        const Byte* live = live_tiles + slot * 32u;
        if (!tile32_nonzero(live)) continue;
        unsigned resolved = 0;
        const unsigned prev = local.prev_slot_offset[slot];
        if (prev >= gfx_first && prev + 32u <= bus.rom_size() &&
            std::memcmp(bus.rom_ptr() + prev, live, 32) == 0 && pack.find_1x(prev)) {
            resolved = prev;
        } else {
            resolved = find_rom_offset_by_content(bus, pack, live, slot_hint[slot]);
        }
        if (resolved) {
            if (const auto* replacement = pack.find_1x(resolved)) {
                std::copy_n(replacement, 32, tiles.data() + slot * 32u);
                local.prev_slot_offset[slot] = resolved;
            }
        }
    }
}

void mf_samus_hires_tiles(const gba::GbaBus& bus, std::vector<Byte>& hires_tiles,
                          const MfSkinPack& pack, const Byte* live_tiles) {
    const unsigned scale = pack.scale();
    if (scale <= 1 || pack.empty()) {
        hires_tiles.clear();
        return;
    }
    const std::size_t tile_bytes = 32u * scale * scale;
    hires_tiles.assign(128u * tile_bytes, 0);
    if (live_tiles) {
        for (unsigned t = 0; t < 128u; ++t) {
            upscale_1x_tile_nearest(live_tiles + t * 32u, scale, hires_tiles.data() + t * tile_bytes);
        }
    }
    std::array<bool, 128> matched{};
    std::array<unsigned, 128> slot_hint{};
    constexpr struct Part { unsigned pointer, length, tile; } parts[] = {
        {0x04, 0x08, 0}, {0x0c, 0x10, 32}, {0x14, 0x18, 20},
        {0x1c, 0x20, 52}, {0x2c, 0x30, 64}, {0x34, 0x38, 96},
    };
    const auto* graphics = bus.iwram_ptr() + mf_samus_graphics_offset;
    for (const auto& part : parts) {
        const auto* pointer = graphics + part.pointer;
        const unsigned address = read16(pointer) | read16(pointer + 2) << 16;
        if (address < rom_base) continue;
        const unsigned offset = address - rom_base;
        const unsigned destination = part.tile * 32u;
        const auto size = std::min<std::size_t>(read16(graphics + part.length), 128u * 32u - destination);
        if (offset > bus.rom_size() || size > bus.rom_size() - offset) continue;
        const auto* source = bus.rom_ptr() + offset;
        for (unsigned tile = 0; tile + 32u <= size; tile += 32u) {
            const unsigned tile_idx = part.tile + tile / 32u;
            slot_hint[tile_idx] = offset + tile;
            const auto* replacement = pack.find(offset + tile);
            if (replacement && (!live_tiles ||
                std::memcmp(source + tile, live_tiles + destination + tile, 32) == 0)) {
                std::copy_n(replacement, tile_bytes, hires_tiles.data() + tile_idx * tile_bytes);
                matched[tile_idx] = true;
                if (live_tiles) local.prev_slot_offset[tile_idx] = offset + tile;
            } else if (!live_tiles) {
                upscale_1x_tile_nearest(source + tile, scale, hires_tiles.data() + tile_idx * tile_bytes);
            }
        }
    }
    if (!live_tiles || !bus.rom_ptr()) return;
    // Sticky previous-slot + ROM content-hash fallback: prevents stock Samus frames
    // from flashing when gSamusGraphicsInfo updates mid-frame before VBlank DMA!
    for (unsigned slot = 0; slot < 128u; ++slot) {
        if (matched[slot]) continue;
        const Byte* live = live_tiles + slot * 32u;
        if (!tile32_nonzero(live)) continue;
        unsigned resolved = 0;
        const unsigned prev = local.prev_slot_offset[slot];
        if (prev >= gfx_first && prev + 32u <= bus.rom_size() &&
            std::memcmp(bus.rom_ptr() + prev, live, 32) == 0 && pack.find(prev)) {
            resolved = prev;
        } else {
            resolved = find_rom_offset_by_content(bus, pack, live, slot_hint[slot]);
        }
        if (resolved) {
            if (const auto* replacement = pack.find(resolved)) {
                std::copy_n(replacement, tile_bytes, hires_tiles.data() + slot * tile_bytes);
                local.prev_slot_offset[slot] = resolved;
            }
        }
    }
}

void mf_samus_palettes(const gba::GbaBus& bus, const MfSkinPack& pack,
                       const Byte* source, Byte* output, unsigned banks) {
    std::copy_n(source, banks * 32, output);
    if (pack.empty() || bus.rom_size() < palette_end) return;
    for (unsigned bank = 0; bank < banks; ++bank) {
        for (unsigned offset = palette_first; offset < palette_end; offset += 32) {
            if (std::memcmp(bus.rom_ptr() + offset, source + bank * 32, 32) != 0) continue;
            if (const auto* replacement = pack.find(MfSkinPack::palette_key | offset)) {
                std::copy_n(replacement, 32, output + bank * 32);
                break;
            }
        }
    }
}
