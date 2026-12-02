#include "mf_skin_pack.h"
#include "mf_skin.h"

#include <algorithm>
#include <cstdio>
#include <fstream>

namespace {
constexpr std::string_view magic_v1 = "MFS1";
constexpr std::string_view magic_v2 = "MFS2";
constexpr std::string_view magic_v3 = "MFS3";
constexpr std::uint32_t oam_offset_min = 0x280000u;
constexpr std::uint32_t oam_offset_max = 0x320000u;
constexpr std::size_t palette_bytes = 32;
MfSkinPack local_skin;
std::string local_bytes;
std::array<MfSkinPack, 4> peers;

std::uint16_t read_u16_le(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<unsigned>(p[1]) << 8));
}

std::int16_t read_s16_le(const std::uint8_t* p) {
    return static_cast<std::int16_t>(read_u16_le(p));
}

std::uint32_t read_u32_le(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

void downsample_tile_to_1x(const std::uint8_t* src, unsigned scale, std::uint8_t* dst) {
    const std::size_t row_stride = 4u * scale;
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 8; ++x) {
            std::array<unsigned, 16> counts{};
            unsigned best_color = 0;
            unsigned best_count = 0;
            for (unsigned dy = 0; dy < scale; ++dy) {
                const unsigned sy = y * scale + dy;
                const auto* row = src + sy * row_stride;
                for (unsigned dx = 0; dx < scale; ++dx) {
                    const unsigned sx = x * scale + dx;
                    const unsigned byte = row[sx >> 1];
                    const unsigned idx = (sx & 1u) ? (byte >> 4) : (byte & 0x0Fu);
                    if (!idx) continue;
                    const unsigned c = ++counts[idx];
                    if (c > best_count) {
                        best_count = c;
                        best_color = idx;
                    }
                }
            }
            // Keep pixel opaque if at least half of subpixels are opaque.
            const unsigned total_opaque = [&] {
                unsigned sum = 0;
                for (unsigned i = 1; i < 16; ++i) sum += counts[i];
                return sum;
            }();
            const unsigned out_idx = (total_opaque * 2 >= scale * scale) ? best_color : 0u;
            auto& out_byte = dst[y * 4u + (x >> 1)];
            if ((x & 1u) == 0) out_byte = static_cast<std::uint8_t>(out_idx & 0x0Fu);
            else out_byte = static_cast<std::uint8_t>(out_byte | ((out_idx & 0x0Fu) << 4));
        }
    }
}
}  // namespace

bool MfSkinPack::load(std::string_view bytes) {
    if (bytes.size() < 4 || bytes.size() > max_bytes) return false;
    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());

    unsigned parsed_scale = 1;
    std::size_t pos = 0;
    std::vector<FullSprite> parsed_sprites;
    std::vector<std::uint8_t> parsed_sprite_blob;
    std::vector<FrameBinding> parsed_bindings;

    if (std::equal(magic_v1.begin(), magic_v1.end(), bytes.begin())) {
        if ((bytes.size() - magic_v1.size()) % 36u != 0) return false;
        parsed_scale = 1;
        pos = magic_v1.size();
    } else if (std::equal(magic_v2.begin(), magic_v2.end(), bytes.begin())) {
        if (bytes.size() < 8) return false;
        parsed_scale = data[4];
        if (parsed_scale < 1 || parsed_scale > max_scale ||
            data[5] != 0 || data[6] != 0 || data[7] != 0)
            return false;
        pos = 8;
    } else if (std::equal(magic_v3.begin(), magic_v3.end(), bytes.begin())) {
        if (bytes.size() < 8) return false;
        parsed_scale = data[4];
        if (parsed_scale < 1 || parsed_scale > max_scale || data[5] != 0)
            return false;
        const std::uint16_t sprite_count = read_u16_le(data + 6);
        if (sprite_count > max_sprites) return false;
        pos = 8;
        parsed_sprites.reserve(sprite_count);
        for (unsigned i = 0; i < sprite_count; ++i) {
            if (bytes.size() - pos < 4) return false;
            const std::uint16_t w = read_u16_le(data + pos);
            const std::uint16_t h = read_u16_le(data + pos + 2);
            pos += 4;
            if (w == 0 || w > max_sprite_dim || h == 0 || h > max_sprite_dim) return false;
            const std::size_t row_stride = (static_cast<std::size_t>(w) + 1u) / 2u;
            const std::size_t pix_bytes = row_stride * static_cast<std::size_t>(h);
            if (bytes.size() - pos < pix_bytes) return false;
            FullSprite sp{};
            sp.width = w;
            sp.height = h;
            sp.data_offset = parsed_sprite_blob.size();
            parsed_sprite_blob.insert(parsed_sprite_blob.end(), data + pos, data + pos + pix_bytes);
            parsed_sprites.push_back(sp);
            pos += pix_bytes;
        }
        if (bytes.size() - pos < 4) return false;
        const std::uint32_t binding_count = read_u32_le(data + pos);
        pos += 4;
        if (binding_count > max_bindings) return false;
        if (bytes.size() - pos < static_cast<std::size_t>(binding_count) * 12u) return false;
        parsed_bindings.reserve(binding_count);
        for (std::uint32_t i = 0; i < binding_count; ++i) {
            FrameBinding b{};
            b.oam_offset = read_u32_le(data + pos);
            b.sprite_id = read_u16_le(data + pos + 4);
            b.offset_x = read_s16_le(data + pos + 6);
            b.offset_y = read_s16_le(data + pos + 8);
            b.flags = data[pos + 10];
            b.replace_tile_end = data[pos + 11];
            pos += 12;
            if (b.oam_offset < oam_offset_min || b.oam_offset >= oam_offset_max ||
                (b.oam_offset & 1u) != 0 ||
                b.sprite_id >= sprite_count ||
                b.offset_x < -512 || b.offset_x > 512 ||
                b.offset_y < -512 || b.offset_y > 512 ||
                (b.flags & ~3u) != 0 ||
                b.replace_tile_end == 0 || b.replace_tile_end > 128 ||
                (!parsed_bindings.empty() && parsed_bindings.back().oam_offset >= b.oam_offset))
                return false;
            parsed_bindings.push_back(b);
        }
    } else {
        return false;
    }

    const std::size_t tile_size = 32u * parsed_scale * parsed_scale;
    std::vector<Record> parsed;
    std::vector<std::uint8_t> parsed_blob;
    std::vector<std::uint8_t> parsed_1x;
    parsed_blob.reserve(bytes.size() - pos);

    while (pos < bytes.size()) {
        if (bytes.size() - pos < 4) return false;
        const auto key = std::uint32_t(data[pos]) | std::uint32_t(data[pos + 1]) << 8 |
                         std::uint32_t(data[pos + 2]) << 16 | std::uint32_t(data[pos + 3]) << 24;
        pos += 4;
        const auto offset = key & ~palette_key;
        const bool palette = (key & palette_key) != 0;
        if ((!palette && (offset < 0x2b505a || offset > 0x2e4650 - 32 || (offset & 1))) ||
            (palette && (offset < 0x28dd7c || offset > 0x28f93c - 32 ||
                        (offset - 0x28dd7c) % 32)) ||
            (!parsed.empty() && parsed.back().key >= key))
            return false;

        const std::size_t payload_size = palette ? palette_bytes : tile_size;
        if (bytes.size() - pos < payload_size) return false;
        if (palette) {
            for (std::size_t i = 1; i < payload_size; i += 2)
                if (data[pos + i] & 0x80u) return false;
        }

        Record record{};
        record.key = key;
        record.data_offset = parsed_blob.size();
        record.data_size = payload_size;
        parsed_blob.insert(parsed_blob.end(), data + pos, data + pos + payload_size);

        if (!palette && parsed_scale > 1) {
            record.fallback_1x_offset = parsed_1x.size();
            parsed_1x.resize(parsed_1x.size() + 32u, 0);
            downsample_tile_to_1x(data + pos, parsed_scale,
                                  parsed_1x.data() + record.fallback_1x_offset);
        }
        parsed.push_back(record);
        pos += payload_size;
    }

    scale_ = parsed_scale;
    records_ = std::move(parsed);
    blob_ = std::move(parsed_blob);
    fallback_1x_ = std::move(parsed_1x);
    sprites_ = std::move(parsed_sprites);
    sprite_blob_ = std::move(parsed_sprite_blob);
    bindings_ = std::move(parsed_bindings);
    return true;
}

bool MfSkinPack::find_frame(std::uint32_t oam_offset, ResolvedFrame& out) const {
    const auto it = std::lower_bound(bindings_.begin(), bindings_.end(), oam_offset,
        [](const FrameBinding& b, std::uint32_t target) { return b.oam_offset < target; });
    if (it == bindings_.end() || it->oam_offset != oam_offset) return false;
    const auto& sp = sprites_[it->sprite_id];
    out.pixels_4bpp = sprite_blob_.data() + sp.data_offset;
    out.width = sp.width;
    out.height = sp.height;
    out.offset_x = it->offset_x;
    out.offset_y = it->offset_y;
    out.hflip = (it->flags & 1u) != 0;
    out.vflip = (it->flags & 2u) != 0;
    out.replace_tile_end = it->replace_tile_end;
    return true;
}

const std::uint8_t* MfSkinPack::find(std::uint32_t key) const {
    const auto it = std::lower_bound(records_.begin(), records_.end(), key,
        [](const Record& record, std::uint32_t target) { return record.key < target; });
    return it != records_.end() && it->key == key ? (blob_.data() + it->data_offset) : nullptr;
}

const std::uint8_t* MfSkinPack::find_1x(std::uint32_t key) const {
    const auto it = std::lower_bound(records_.begin(), records_.end(), key,
        [](const Record& record, std::uint32_t target) { return record.key < target; });
    if (it == records_.end() || it->key != key) return nullptr;
    if (scale_ == 1 || (key & palette_key) != 0) return blob_.data() + it->data_offset;
    return fallback_1x_.data() + it->fallback_1x_offset;
}

void mf_load_local_skin(const std::filesystem::path& path) {
    local_skin = {};
    local_bytes.clear();
    mf_skin_invalidate_cache();
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return;
    const auto size = file.tellg();
    if (size > 0 && size <= static_cast<std::streamoff>(MfSkinPack::max_bytes)) {
        std::string bytes(static_cast<std::size_t>(size), '\0');
        file.seekg(0);
        if (file.read(bytes.data(), size) && local_skin.load(bytes)) {
            if (!local_skin.empty()) local_bytes = std::move(bytes);
            return;
        }
    }
    std::fprintf(stderr, "[mf] invalid samus.mfs, using cartridge sprites\n");
}

const std::string& mf_local_skin_bytes() { return local_bytes; }
const MfSkinPack& mf_local_skin() { return local_skin; }
const MfSkinPack& mf_peer_skin(unsigned seat) { return peers.at(seat); }
void mf_set_peer_skin(unsigned seat, MfSkinPack pack) { peers.at(seat) = std::move(pack); }
void mf_clear_peer_skins() { peers = {}; }
