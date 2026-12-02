#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

class MfSkinPack {
public:
    static constexpr std::size_t max_bytes = 4 * 1024 * 1024;
    static constexpr std::uint32_t palette_key = 0x80000000u;
    static constexpr unsigned max_scale = 4;
    static constexpr unsigned max_sprites = 512;
    static constexpr unsigned max_sprite_dim = 256;
    static constexpr unsigned max_bindings = 4096;

    struct ResolvedFrame {
        const std::uint8_t* pixels_4bpp = nullptr;
        std::uint16_t width = 0;
        std::uint16_t height = 0;
        std::int16_t offset_x = 0;
        std::int16_t offset_y = 0;
        bool hflip = false;
        bool vflip = false;
        std::uint8_t replace_tile_end = 64;
    };

    bool load(std::string_view bytes);
    const std::uint8_t* find(std::uint32_t key) const;
    const std::uint8_t* find_1x(std::uint32_t key) const;
    bool find_frame(std::uint32_t oam_offset, ResolvedFrame& out) const;
    unsigned scale() const { return scale_; }
    std::size_t tile_byte_size() const { return 32u * scale_ * scale_; }
    bool has_frames() const { return !bindings_.empty(); }
    bool empty() const { return records_.empty() && bindings_.empty(); }

private:
    struct Record {
        std::uint32_t key = 0;
        std::size_t data_offset = 0;
        std::size_t data_size = 0;
        std::size_t fallback_1x_offset = 0; // valid for non-palette records when scale_ > 1
    };
    struct FullSprite {
        std::uint16_t width = 0;
        std::uint16_t height = 0;
        std::size_t data_offset = 0;
    };
    struct FrameBinding {
        std::uint32_t oam_offset = 0;
        std::uint16_t sprite_id = 0;
        std::int16_t offset_x = 0;
        std::int16_t offset_y = 0;
        std::uint8_t flags = 0;
        std::uint8_t replace_tile_end = 64;
    };
    unsigned scale_ = 1;
    std::vector<Record> records_;
    std::vector<std::uint8_t> blob_;
    std::vector<std::uint8_t> fallback_1x_;
    std::vector<FullSprite> sprites_;
    std::vector<std::uint8_t> sprite_blob_;
    std::vector<FrameBinding> bindings_;
};

void mf_load_local_skin(const std::filesystem::path& path);
const std::string& mf_local_skin_bytes();
const MfSkinPack& mf_local_skin();
const MfSkinPack& mf_peer_skin(unsigned seat);
void mf_set_peer_skin(unsigned seat, MfSkinPack pack);
void mf_clear_peer_skins();
