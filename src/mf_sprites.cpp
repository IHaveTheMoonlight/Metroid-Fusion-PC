// mf_sprites.cpp - launcher-side custom Samus sprite packs.
//
// The runtime already loads a compiled `samus.mfs` next to the EXE. This module
// gives the launcher four ways to create one:
//   * install an existing MFS1/MFS2/MFS3 pack,
//   * compile a traditional tile-atlas image (BMP/PNG) + palettes.txt,
//   * start from a 2x atlas decoded from the cartridge graphics, or
//   * generate a blank 2x atlas and a palette template for editing.
// It deliberately does not reinterpret the clean reference PNGs in
// samus_sprites/ directly: those are art references, while the game's editable
// sheet is the tile atlas produced by tools/samus/samus_sheets.py.

#include "mf_sprites.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "common/launcher_gl.h"
#include "recomp_launcher.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__linux__)
#include <limits.h>
#include <unistd.h>
#endif

namespace {

constexpr std::size_t kMaxPackBytes = 4u * 1024u * 1024u;
constexpr int kBaseWidth = 512;
constexpr int kTile = 8;
constexpr std::uint8_t kMagenta[3] = {255, 0, 255};

// Exact cartridge palette banks (BGR555 expanded to 8-bit RGB). These are the
// default Fusion, Varia, Gravity and SA-X suit banks at 0x28dd7c..0x28dddc.
constexpr const char* kFusionPalette[16] = {
    "989898", "989898", "48F8A0", "00A0E0", "3850A8", "401880",
    "F8F8F8", "F8F800", "B02000", "E82800", "701800", "00F870",
    "A8A800", "90C8B0", "407860", "302850"};
constexpr const char* kVariaPalette[16] = {
    "989898", "000000", "E0F800", "70C018", "6050C0", "500040",
    "F8F8F8", "F0B000", "B02000", "E82800", "701800", "00F870",
    "B80078", "90C8B0", "509078", "305030"};
constexpr const char* kGravityPalette[16] = {
    "989898", "000000", "D8A0B8", "803888", "401878", "300048",
    "F8F8F8", "60F800", "B02000", "E82800", "701800", "00F870",
    "00A8B0", "90C8B0", "509078", "000000"};
constexpr const char* kSaXPalette[16] = {
    "989898", "000000", "F8B800", "F06800", "983000", "300048",
    "F8F8F8", "788000", "B02000", "E82800", "701800", "00F870",
    "404000", "90C8B0", "407860", "302850"};

struct GraphicsPart {
    std::uint32_t offset = 0;
    std::uint32_t count = 0;
    std::string name;
};
struct PalettePart {
    std::uint32_t offset = 0;
    std::uint32_t count = 0;
    std::string name;
};
struct Layout {
    std::vector<GraphicsPart> graphics;
    std::vector<PalettePart> palettes;
};

std::filesystem::path exe_dir() {
#if defined(_WIN32)
    char path[MAX_PATH * 4] = {};
    const DWORD n = GetModuleFileNameA(nullptr, path, sizeof(path));
    if (n > 0 && n < sizeof(path)) {
        const std::filesystem::path p(path);
        if (p.has_parent_path()) return p.parent_path();
    }
#elif defined(__linux__)
    char path[PATH_MAX] = {};
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n > 0) {
        path[n] = '\0';
        const std::filesystem::path p(path);
        if (p.has_parent_path()) return p.parent_path();
    }
#endif
    std::error_code ec;
    return std::filesystem::current_path(ec);
}

std::filesystem::path pack_path() { return exe_dir() / "samus.mfs"; }

std::filesystem::path find_resource(const char* relative) {
    std::error_code ec;
    std::filesystem::path p = exe_dir() / relative;
    if (std::filesystem::exists(p, ec)) return p;
    p = std::filesystem::current_path(ec) / relative;
    if (std::filesystem::exists(p, ec)) return p;
    return {};
}

bool load_layout(const std::filesystem::path& path, Layout& layout,
                 std::string& error) {
    std::ifstream f(path);
    if (!f) {
        error = "tools/samus/layout.tsv was not found";
        return false;
    }
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::istringstream in(line);
        std::string kind, address, count, name;
        if (!(in >> kind >> address >> count)) continue;
        std::getline(in, name);
        if (!name.empty() && name.front() == ' ') name.erase(0, 1);
        const unsigned long offset = std::strtoul(address.c_str(), nullptr, 16);
        const unsigned long n = std::strtoul(count.c_str(), nullptr, 10);
        if (kind == "graphics")
            layout.graphics.push_back({static_cast<std::uint32_t>(offset),
                                       static_cast<std::uint32_t>(n), name});
        else if (kind == "palettes")
            layout.palettes.push_back({static_cast<std::uint32_t>(offset),
                                       static_cast<std::uint32_t>(n), name});
    }
    if (layout.graphics.empty()) {
        error = "layout.tsv contains no graphics entries";
        return false;
    }
    return true;
}

std::uint32_t tile_count(const Layout& layout) {
    std::uint32_t n = 0;
    for (const auto& part : layout.graphics) n += part.count;
    return n;
}

int base_height(const Layout& layout) {
    const std::uint32_t cols = kBaseWidth / kTile;
    return static_cast<int>((tile_count(layout) + cols - 1) / cols) * kTile;
}

struct Bitmap {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgb;
};

bool read_image(const std::filesystem::path& path, Bitmap& out,
                std::string& error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        error = "could not open the sprite sheet";
        return false;
    }
    std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(f)),
                                   std::istreambuf_iterator<char>());
    const bool is_bmp = data.size() >= 2 && data[0] == 'B' && data[1] == 'M';
    const bool is_png = data.size() >= 8 && data[0] == 0x89 &&
                        data[1] == 'P' && data[2] == 'N' && data[3] == 'G';
    const bool is_jpeg = data.size() >= 2 && data[0] == 0xFF &&
                         data[1] == 0xD8;

    if (is_png || is_jpeg) {
        int width = 0;
        int height = 0;
        unsigned char* pixels = launcher_image_load_rgba(path.string().c_str(),
                                                         &width, &height);
        if (!pixels || width <= 0 || height <= 0 || width > 4096 ||
            height > 4096) {
            if (pixels) launcher_image_free(pixels);
            error = "could not read the sprite sheet image";
            return false;
        }
        out.width = width;
        out.height = height;
        out.rgb.resize(static_cast<std::size_t>(width) * height * 3u);
        for (int i = 0; i < width * height; ++i) {
            const std::uint8_t a = pixels[i * 4 + 3];
            out.rgb[i * 3 + 0] = a ? pixels[i * 4 + 0] : 0;
            out.rgb[i * 3 + 1] = a ? pixels[i * 4 + 1] : 0;
            out.rgb[i * 3 + 2] = a ? pixels[i * 4 + 2] : 0;
        }
        launcher_image_free(pixels);
        return true;
    }

    if (!is_bmp) {
        error = "the sprite sheet must be a BMP, PNG or JPEG image";
        return false;
    }
    if (data.size() < 54) {
        error = "the sprite sheet must be an uncompressed 24-bit BMP";
        return false;
    }
    auto u16 = [&](std::size_t at) {
        return static_cast<std::uint16_t>(data[at] | data[at + 1] << 8);
    };
    auto u32 = [&](std::size_t at) {
        return static_cast<std::uint32_t>(data[at] | data[at + 1] << 8 |
                                          data[at + 2] << 16 |
                                          data[at + 3] << 24);
    };
    const std::uint32_t start = u32(10);
    const std::uint32_t header = u32(14);
    const int width = static_cast<int>(u32(18));
    const int raw_height = static_cast<int>(u32(22));
    const int height = raw_height < 0 ? -raw_height : raw_height;
    const int planes = u16(26);
    const int depth = u16(28);
    const std::uint32_t compression = u32(30);
    const std::size_t stride = (static_cast<std::size_t>(width) * 3u + 3u) & ~3u;
    if (header < 40 || width <= 0 || height <= 0 || width > 4096 ||
        height > 4096 || planes != 1 || depth != 24 || compression != 0 ||
        start + stride * static_cast<std::size_t>(height) > data.size()) {
        error = "the sprite sheet must be an uncompressed 24-bit BMP";
        return false;
    }
    out.width = width;
    out.height = height;
    out.rgb.resize(static_cast<std::size_t>(width) * height * 3u);
    for (int y = 0; y < height; ++y) {
        const int source_y = raw_height > 0 ? height - 1 - y : y;
        const std::size_t source = start + static_cast<std::size_t>(source_y) * stride;
        const std::size_t target = static_cast<std::size_t>(y) * width * 3u;
        for (int x = 0; x < width; ++x) {
            out.rgb[target + x * 3 + 0] = data[source + x * 3 + 2];
            out.rgb[target + x * 3 + 1] = data[source + x * 3 + 1];
            out.rgb[target + x * 3 + 2] = data[source + x * 3 + 0];
        }
    }
    return true;
}

int detect_scale(const Bitmap& bmp, const Layout& layout, std::string& error) {
    for (int scale = 1; scale <= 4; ++scale) {
        if (bmp.width == kBaseWidth * scale &&
            bmp.height == base_height(layout) * scale)
            return scale;
    }
    char message[192];
    std::snprintf(message, sizeof(message),
                  "sheet is %dx%d; expected a 1x-4x atlas of %dx%d, %dx%d, "
                  "%dx%d, or %dx%d",
                  bmp.width, bmp.height, kBaseWidth, base_height(layout),
                  kBaseWidth * 2, base_height(layout) * 2, kBaseWidth * 3,
                  base_height(layout) * 3, kBaseWidth * 4,
                  base_height(layout) * 4);
    error = message;
    return 0;
}

bool parse_hex_color(const std::string& text, std::uint8_t& r,
                     std::uint8_t& g, std::uint8_t& b) {
    std::string s = text;
    if (!s.empty() && s[0] == '#') s.erase(0, 1);
    if (s.size() != 6) return false;
    char* end = nullptr;
    const unsigned long value = std::strtoul(s.c_str(), &end, 16);
    if (end == s.c_str() || *end != '\0' || value > 0xFFFFFFul) return false;
    r = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    g = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    b = static_cast<std::uint8_t>(value & 0xFF);
    return true;
}

bool load_palettes(const std::filesystem::path& path, const Layout& layout,
                   std::map<std::uint32_t, std::array<std::uint8_t, 32>>& out,
                   std::string& error) {
    std::ifstream f(path);
    if (!f) {
        error = "could not open the palette file";
        return false;
    }
    std::map<std::uint32_t, bool> valid;
    for (const auto& part : layout.palettes)
        for (std::uint32_t bank = 0; bank < part.count; ++bank)
            valid[part.offset + 32u * bank] = true;

    std::string line;
    std::size_t number = 0;
    while (std::getline(f, line)) {
        ++number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) line.erase(comment);
        std::istringstream in(line);
        std::string offset_text;
        if (!(in >> offset_text)) continue;
        char* end = nullptr;
        const unsigned long offset = std::strtoul(offset_text.c_str(), &end, 16);
        if (end == offset_text.c_str() || *end != '\0' || !valid[offset]) {
            error = "invalid palette row " + std::to_string(number);
            return false;
        }
        std::array<std::uint8_t, 32> payload{};
        for (int i = 0; i < 16; ++i) {
            std::string color;
            if (!(in >> color)) {
                error = "palette row " + std::to_string(number) +
                        " needs 16 colours";
                return false;
            }
            std::uint8_t r = 0, g = 0, b = 0;
            if (!parse_hex_color(color, r, g, b)) {
                error = "invalid colour on palette row " +
                        std::to_string(number);
                return false;
            }
            const std::uint16_t word = static_cast<std::uint16_t>(
                (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10));
            payload[i * 2] = static_cast<std::uint8_t>(word & 0xFF);
            payload[i * 2 + 1] = static_cast<std::uint8_t>(word >> 8);
        }
        out[offset] = payload;
    }
    return true;
}

bool write_pack(const Layout& layout, const Bitmap& bmp, int scale,
                const std::map<std::uint32_t, std::array<std::uint8_t, 32>>&
                    palettes,
                const std::filesystem::path& output, std::string& error) {
    std::map<std::uint32_t, std::vector<std::uint8_t>> records;
    const int tile_px = kTile * scale;
    std::uint32_t tile_number = 0;
    for (const auto& part : layout.graphics) {
        for (std::uint32_t number = 0; number < part.count; ++number) {
            const int origin_x = static_cast<int>(tile_number % 64u) * tile_px;
            const int origin_y = static_cast<int>(tile_number / 64u) * tile_px;
            ++tile_number;

            bool all_magenta = true;
            for (int y = 0; y < tile_px && all_magenta; ++y) {
                for (int x = 0; x < tile_px; ++x) {
                    const std::size_t at =
                        (static_cast<std::size_t>(origin_y + y) * bmp.width +
                         origin_x + x) * 3u;
                    if (bmp.rgb[at] != kMagenta[0] ||
                        bmp.rgb[at + 1] != kMagenta[1] ||
                        bmp.rgb[at + 2] != kMagenta[2]) {
                        all_magenta = false;
                        break;
                    }
                }
            }
            if (all_magenta) continue;

            std::vector<std::uint8_t> pixels(
                static_cast<std::size_t>(tile_px) * tile_px);
            for (int y = 0; y < tile_px; ++y) {
                for (int x = 0; x < tile_px; ++x) {
                    const std::size_t at =
                        (static_cast<std::size_t>(origin_y + y) * bmp.width +
                         origin_x + x) * 3u;
                    const std::uint8_t r = bmp.rgb[at];
                    const std::uint8_t g = bmp.rgb[at + 1];
                    const std::uint8_t b = bmp.rgb[at + 2];
                    if (r == kMagenta[0] && g == kMagenta[1] &&
                        b == kMagenta[2]) {
                        pixels[static_cast<std::size_t>(y) * tile_px + x] = 0;
                        continue;
                    }
                    if (r != g || g != b || (r % 17) != 0) {
                        char message[192];
                        std::snprintf(message, sizeof(message),
                                      "%s tile %u must use grayscale indices "
                                      "(0-15 * 17) or magenta for transparency",
                                      part.name.c_str(),
                                      static_cast<unsigned>(number));
                        error = message;
                        return false;
                    }
                    pixels[static_cast<std::size_t>(y) * tile_px + x] = r / 17;
                }
            }
            std::vector<std::uint8_t> payload(
                static_cast<std::size_t>(tile_px) * tile_px / 2u);
            for (std::size_t i = 0; i < pixels.size(); i += 2)
                payload[i / 2] = static_cast<std::uint8_t>(
                    pixels[i] | (pixels[i + 1] << 4));
            records[part.offset + 32u * number] = std::move(payload);
        }
    }
    for (const auto& palette : palettes) {
        std::vector<std::uint8_t> payload(palette.second.begin(),
                                          palette.second.end());
        records[0x80000000u | palette.first] = std::move(payload);
    }
    if (records.empty()) {
        error = "the sheet contains no edited tiles or palettes";
        return false;
    }

    std::size_t bytes = scale == 1 ? 4u : 8u;
    for (const auto& record : records) bytes += 4u + record.second.size();
    if (bytes > kMaxPackBytes) {
        error = "the compiled pack would exceed the 4 MiB limit";
        return false;
    }

    std::ofstream f(output, std::ios::binary | std::ios::trunc);
    if (!f) {
        error = "could not write samus.mfs";
        return false;
    }
    if (scale == 1) {
        f.write("MFS1", 4);
    } else {
        const std::uint8_t header[8] = {'M', 'F', 'S', '2',
                                        static_cast<std::uint8_t>(scale),
                                        0, 0, 0};
        f.write(reinterpret_cast<const char*>(header), sizeof(header));
    }
    for (const auto& record : records) {
        const std::uint8_t key[4] = {
            static_cast<std::uint8_t>(record.first),
            static_cast<std::uint8_t>(record.first >> 8),
            static_cast<std::uint8_t>(record.first >> 16),
            static_cast<std::uint8_t>(record.first >> 24)};
        f.write(reinterpret_cast<const char*>(key), sizeof(key));
        f.write(reinterpret_cast<const char*>(record.second.data()),
                static_cast<std::streamsize>(record.second.size()));
    }
    return static_cast<bool>(f);
}

void backup_existing_pack() {
    std::error_code ec;
    const auto path = pack_path();
    if (!std::filesystem::exists(path, ec)) return;
    std::filesystem::copy_file(path, path.string() + ".bak",
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
}

bool install_pack_file(const std::filesystem::path& source,
                       std::string& error) {
    std::error_code ec;
    if (!std::filesystem::exists(source, ec)) {
        error = "the selected pack does not exist";
        return false;
    }
    const auto size = std::filesystem::file_size(source, ec);
    if (ec || size < 4 || size > kMaxPackBytes) {
        error = "the selected pack is empty or larger than 4 MiB";
        return false;
    }
    std::ifstream f(source, std::ios::binary);
    char magic[4] = {};
    f.read(magic, sizeof(magic));
    if (std::memcmp(magic, "MFS1", 4) != 0 &&
        std::memcmp(magic, "MFS2", 4) != 0 &&
        std::memcmp(magic, "MFS3", 4) != 0) {
        error = "the selected file is not an MFS1/MFS2/MFS3 pack";
        return false;
    }
    backup_existing_pack();
    std::filesystem::copy_file(source, pack_path(),
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
        error = "could not write samus.mfs next to the EXE";
        return false;
    }
    return true;
}

bool write_bmp_rgb(const std::filesystem::path& path, int width, int height,
                   const std::vector<std::uint8_t>& rgb, std::string& error) {
    const std::size_t image_bytes =
        static_cast<std::size_t>(width) * height * 3u;
    if (rgb.size() != image_bytes) {
        error = "internal error: bad atlas image size";
        return false;
    }
    std::ofstream bmp(path, std::ios::binary | std::ios::trunc);
    if (!bmp) {
        error = "could not write samus.bmp";
        return false;
    }
    auto u16 = [&](std::uint16_t value) {
        bmp.put(static_cast<char>(value & 0xFF));
        bmp.put(static_cast<char>(value >> 8));
    };
    auto u32 = [&](std::uint32_t value) {
        for (int i = 0; i < 4; ++i)
            bmp.put(static_cast<char>((value >> (i * 8)) & 0xFF));
    };
    bmp.put('B'); bmp.put('M');
    u32(static_cast<std::uint32_t>(54 + image_bytes));
    u16(0); u16(0); u32(54);
    u32(40); u32(static_cast<std::uint32_t>(width));
    u32(static_cast<std::uint32_t>(height));
    u16(1); u16(24); u32(0); u32(static_cast<std::uint32_t>(image_bytes));
    u32(2835); u32(2835); u32(0); u32(0);
    // Positive-height BMP rows are stored bottom-up.
    for (int y = height - 1; y >= 0; --y)
        for (int x = 0; x < width; ++x) {
            const std::size_t at =
                (static_cast<std::size_t>(y) * width + x) * 3u;
            bmp.put(static_cast<char>(rgb[at + 2]));
            bmp.put(static_cast<char>(rgb[at + 1]));
            bmp.put(static_cast<char>(rgb[at + 0]));
        }
    bmp.close();
    if (!bmp) {
        error = "could not write samus.bmp";
        return false;
    }
    return true;
}

void write_palette_row(std::ostream& out, std::uint32_t offset,
                       const char* const* colors) {
    out << std::hex << offset << std::dec << " ";
    for (int i = 0; i < 16; ++i)
        out << colors[i] << (i == 15 ? "\n" : " ");
}

bool write_palette_template(const std::filesystem::path& directory,
                            const Layout& layout, std::string& error) {
    std::ofstream pal(directory / "palettes.txt", std::ios::trunc);
    if (!pal) {
        error = "could not write palettes.txt";
        return false;
    }
    pal << "# Editable Samus palette banks. Index 0 is transparent for OBJ art.\n";
    pal << "# The Fusion, Varia, Gravity and SA-X suit banks are prefilled with\n";
    pal << "# the cartridge colours. See samus_sprites/samus_palettes.txt for\n";
    pal << "# the reference swatches and effect colours.\n";
    for (const auto& part : layout.palettes) {
        for (std::uint32_t bank = 0; bank < part.count; ++bank) {
            const std::uint32_t offset = part.offset + 32u * bank;
            pal << "# " << part.name << ", bank " << bank << "\n";
            if (offset == 0x28dd7c)
                write_palette_row(pal, offset, kFusionPalette);
            else if (offset == 0x28dd9c)
                write_palette_row(pal, offset, kVariaPalette);
            else if (offset == 0x28ddbc)
                write_palette_row(pal, offset, kGravityPalette);
            else if (offset == 0x28dddc)
                write_palette_row(pal, offset, kSaXPalette);
            else {
                pal << "# " << std::hex << offset << std::dec << " ";
                for (int i = 0; i < 16; ++i)
                    pal << "000000" << (i == 15 ? "\n" : " ");
            }
        }
    }
    pal.close();
    if (!pal) {
        error = "could not write palettes.txt";
        return false;
    }
    return true;
}

bool write_tiles_guide(const std::filesystem::path& directory,
                       const Layout& layout, int scale, std::string& error) {
    std::ofstream guide(directory / "tiles.txt", std::ios::trunc);
    if (!guide) {
        error = "could not write tiles.txt";
        return false;
    }
    const int tile_px = kTile * scale;
    guide << "# Scale: " << scale << "x (" << tile_px
          << "x" << tile_px << " pixels per tile). Rows wrap at x="
          << kBaseWidth * scale << ".\n";
    guide << "# First pixel (x, y), tile count, part.\n";
    std::uint32_t tile_number = 0;
    for (const auto& part : layout.graphics) {
        const int x = static_cast<int>(tile_number % 64u) * tile_px;
        const int y = static_cast<int>(tile_number / 64u) * tile_px;
        guide << x << " " << y << " " << part.count << " " << part.name
              << "\n";
        tile_number += part.count;
    }
    guide.close();
    if (!guide) {
        error = "could not write tiles.txt";
        return false;
    }
    return true;
}

bool make_atlas(const std::filesystem::path& directory, int scale,
                const std::filesystem::path& rom, std::string& error) {
    Layout layout;
    const auto layout_path = find_resource("tools/samus/layout.tsv");
    if (layout_path.empty() || !load_layout(layout_path, layout, error))
        return false;

    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        error = "could not create the template folder";
        return false;
    }

    const int width = kBaseWidth * scale;
    const int height = base_height(layout) * scale;
    std::vector<std::uint8_t> rgb(
        static_cast<std::size_t>(width) * height * 3u);
    for (std::size_t i = 0; i < rgb.size(); i += 3) {
        rgb[i + 0] = kMagenta[0];
        rgb[i + 1] = kMagenta[1];
        rgb[i + 2] = kMagenta[2];
    }

    if (!rom.empty()) {
        std::ifstream f(rom, std::ios::binary | std::ios::ate);
        if (!f) {
            error = "could not open the selected ROM";
            return false;
        }
        const auto size = f.tellg();
        if (size <= 0) {
            error = "the selected ROM is empty";
            return false;
        }
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        f.seekg(0);
        if (!f.read(reinterpret_cast<char*>(bytes.data()), size)) {
            error = "could not read the selected ROM";
            return false;
        }
        std::uint32_t tile_number = 0;
        for (const auto& part : layout.graphics) {
            if (static_cast<std::size_t>(part.offset) +
                    static_cast<std::size_t>(part.count) * 32u >
                bytes.size()) {
                error = "the selected ROM does not match this game layout";
                return false;
            }
            for (std::uint32_t number = 0; number < part.count; ++number) {
                const int origin_x =
                    static_cast<int>(tile_number % 64u) * kTile * scale;
                const int origin_y =
                    static_cast<int>(tile_number / 64u) * kTile * scale;
                ++tile_number;
                for (int y = 0; y < kTile; ++y) {
                    for (int x = 0; x < kTile; ++x) {
                        const std::uint8_t byte =
                            bytes[part.offset + number * 32u + y * 4u + x / 2u];
                        const std::uint8_t index =
                            (x & 1) ? (byte >> 4) : (byte & 0x0F);
                        if (!index) continue;
                        const std::uint8_t value =
                            static_cast<std::uint8_t>(index * 17u);
                        for (int sy = 0; sy < scale; ++sy) {
                            for (int sx = 0; sx < scale; ++sx) {
                                const std::size_t at =
                                    (static_cast<std::size_t>(
                                         origin_y + y * scale + sy) *
                                         width +
                                     origin_x + x * scale + sx) *
                                    3u;
                                rgb[at + 0] = value;
                                rgb[at + 1] = value;
                                rgb[at + 2] = value;
                            }
                        }
                    }
                }
            }
        }
    }

    if (!write_bmp_rgb(directory / "samus.bmp", width, height, rgb, error))
        return false;
    if (!write_palette_template(directory, layout, error)) return false;
    return write_tiles_guide(directory, layout, scale, error);
}

bool make_template(const std::filesystem::path& directory, std::string& error) {
    return make_atlas(directory, 2, {}, error);
}

bool make_rom_template(const std::filesystem::path& rom,
                       const std::filesystem::path& directory,
                       std::string& error) {
    if (rom.empty()) {
        error = "choose a ROM on the dashboard first";
        return false;
    }
    return make_atlas(directory, 2, rom, error);
}

int pack_status(char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    std::error_code ec;
    const auto path = pack_path();
    if (!std::filesystem::exists(path, ec)) {
        std::snprintf(out, cap, "Cartridge sprites (no samus.mfs)");
        return 0;
    }
    char magic[4] = {};
    int scale = 1;
    {
        std::ifstream f(path, std::ios::binary);
        f.read(magic, sizeof(magic));
        if (std::memcmp(magic, "MFS2", 4) == 0 ||
            std::memcmp(magic, "MFS3", 4) == 0) {
            unsigned char s = 0;
            f.read(reinterpret_cast<char*>(&s), 1);
            if (s >= 1 && s <= 4) scale = s;
        }
    }
    const auto size = std::filesystem::file_size(path, ec);
    std::snprintf(out, cap, "samus.mfs · %s · %dx · %.0f KB",
                  std::memcmp(magic, "MFS3", 4) == 0
                      ? "full-body"
                      : (std::memcmp(magic, "MFS2", 4) == 0 ? "tile atlas"
                                                             : "tile atlas"),
                  scale, size / 1024.0);
    return 1;
}

int status_cb(void*, char* out, size_t cap) {
    return pack_status(out, cap);
}

int install_cb(void*, const char* path) {
    if (!path || !path[0]) return 0;
    std::string error;
    return install_pack_file(path, error) ? 1 : 0;
}

void clear_cb(void*) {
    backup_existing_pack();
    std::error_code ec;
    std::filesystem::remove(pack_path(), ec);
}

int build_cb(void*, const char* sheet, const char* palettes, char* out,
             size_t cap) {
    std::string error;
    if (!sheet || !sheet[0]) {
        std::snprintf(out, cap, "Choose a 24-bit BMP sprite atlas first.");
        return 0;
    }
    Layout layout;
    const auto layout_path = find_resource("tools/samus/layout.tsv");
    if (layout_path.empty() || !load_layout(layout_path, layout, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    Bitmap bmp;
    if (!read_image(sheet, bmp, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    const int scale = detect_scale(bmp, layout, error);
    if (!scale) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    std::map<std::uint32_t, std::array<std::uint8_t, 32>> palette_records;
    if (palettes && palettes[0] &&
        !load_palettes(palettes, layout, palette_records, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    if (palette_records.empty()) {
        std::snprintf(out, cap,
                      "Choose a palettes.txt file so the suit banks are applied.");
        return 0;
    }
    const auto temp = pack_path().string() + ".tmp";
    if (!write_pack(layout, bmp, scale, palette_records, temp, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    backup_existing_pack();
    std::error_code ec;
    std::filesystem::rename(temp, pack_path(), ec);
    if (ec) {
        std::filesystem::remove(pack_path(), ec);
        ec.clear();
        std::filesystem::rename(temp, pack_path(), ec);
    }
    if (ec) {
        std::snprintf(out, cap, "Could not replace samus.mfs.");
        return 0;
    }
    std::snprintf(out, cap, "Built samus.mfs (%dx, %zu palette banks).", scale,
                  palette_records.size());
    return 1;
}

int template_cb(void*, const char* directory, char* out, size_t cap) {
    if (!directory || !directory[0]) {
        std::snprintf(out, cap, "Choose a folder for the template.");
        return 0;
    }
    std::string error;
    if (!make_template(directory, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    std::snprintf(out, cap,
                  "Created samus.bmp (2x), palettes.txt and tiles.txt. The "
                  "Fusion, Varia, Gravity and SA-X suit banks are prefilled.");
    return 1;
}

int rom_template_cb(void*, const char* rom, const char* directory, char* out,
                    size_t cap) {
    if (!directory || !directory[0]) {
        std::snprintf(out, cap, "Choose a folder for the atlas.");
        return 0;
    }
    std::string error;
    if (!make_rom_template(rom ? rom : "", directory, error)) {
        std::snprintf(out, cap, "%s", error.c_str());
        return 0;
    }
    std::snprintf(out, cap,
                  "Created samus.bmp (2x) from the cartridge graphics, plus "
                  "palettes.txt and tiles.txt. Recolour the tiles you want to "
                  "change, then Build samus.mfs.");
    return 1;
}

}  // namespace

extern "C" const void* mf_sprites_launcher_provider(void) {
    static const RecompLauncherCSprites provider = {
        nullptr,
        status_cb,
        install_cb,
        clear_cb,
        build_cb,
        template_cb,
        rom_template_cb,
    };
    return &provider;
}

extern "C" int mf_sprites_pack_status(char* out, size_t cap) {
    return pack_status(out, cap);
}
