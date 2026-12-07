// mf_hd_pack.cpp - see mf_hd_pack.h.
//
// The PPU (gbarecomp gba_ppu.cpp, gba::g_hires_tile_pack) caches lookups per
// VRAM tile slot and calls resolve() only when a slot's contents change, so
// the hash and map lookup here run per new tile, not per pixel. Pack PNGs are
// indexed when the pack loads and decoded by a background thread; a tile the
// game needs before that thread reaches it is decoded on the spot.
#include "mf_hd_pack.h"

#include "gba_ppu.h"
#include "lodepng.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;

namespace {

// Decoded replacement tiles never exceed this (65536 tiles at 4x).
constexpr std::size_t kMaxDecodedBytes = 64u << 20;

struct PackTile {
    fs::path path;
    std::atomic<int> state{0};  // 0 pending, 1 decoding, 2 ready, 3 unusable
    std::unique_ptr<std::uint8_t[]> pixels;
};

struct DumpJob {
    std::uint64_t hash = 0;
    bool color256 = false;
    std::uint8_t raw[64] = {};
    std::uint8_t palette[512] = {};
};

struct HdPack {
    // Pack (immutable after init apart from per-tile decode state).
    unsigned scale = 0;
    std::string name;
    std::unordered_map<std::uint64_t, std::size_t> index;
    std::vector<std::unique_ptr<PackTile>> tiles;
    std::atomic<std::size_t> decoded_bytes{0};
    std::atomic<unsigned> bad_files{0};
    std::atomic<bool> over_budget{false};
    std::thread preload;

    // Dump.
    bool dump = false;
    fs::path dump_dir;
    std::mutex dump_mutex;
    std::condition_variable dump_cv;
    std::unordered_set<std::uint64_t> dumped;
    std::deque<DumpJob> dump_queue;
    std::thread dump_thread;

    std::atomic<bool> stop{false};

    ~HdPack() {
        stop = true;
        dump_cv.notify_all();
        if (preload.joinable()) preload.join();
        if (dump_thread.joinable()) dump_thread.join();
        gba::g_hires_tile_pack = {};
    }
};

HdPack* g_pack = nullptr;

std::string trim(std::string s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

// Reads `key` from an ini file, optionally inside [section] only.
std::string ini_value(const fs::path& path, const char* section, const char* key) {
    std::ifstream file(path);
    std::string line;
    bool in_section = section == nullptr;
    while (std::getline(file, line)) {
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) line.erase(0, 3);
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            if (section) in_section = line == std::string("[") + section + "]";
            continue;
        }
        if (!in_section) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (trim(line.substr(0, eq)) == key) return trim(line.substr(eq + 1));
    }
    return {};
}

bool parse_hash(const std::string& stem, std::uint64_t* out) {
    if (stem.size() != 16) return false;
    std::uint64_t v = 0;
    for (char c : stem) {
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<std::uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint64_t>(c - 'A' + 10);
        else return false;
    }
    *out = v;
    return true;
}

std::string hash_name(std::uint64_t hash) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(hash));
    return buf;
}

// Decodes one pack PNG to 8S x 8S palette indices. Indexed and greyscale
// PNGs of any bit depth up to 8 keep their raw values.
bool decode_tile(HdPack& pack, PackTile& tile) {
    const unsigned side = 8u * pack.scale;
    const std::size_t bytes = static_cast<std::size_t>(side) * side;
    if (pack.decoded_bytes.load() + bytes > kMaxDecodedBytes) {
        pack.over_budget = true;
        return false;
    }
    std::vector<unsigned char> file;
    if (lodepng::load_file(file, tile.path.string()) != 0) return false;
    lodepng::State state;
    state.decoder.color_convert = 0;
    std::vector<unsigned char> raw;
    unsigned w = 0, h = 0;
    if (lodepng::decode(raw, w, h, state, file) != 0 || w != side || h != side)
        return false;
    const auto& color = state.info_png.color;
    if ((color.colortype != LCT_PALETTE && color.colortype != LCT_GREY) || color.bitdepth > 8)
        return false;
    const unsigned bd = color.bitdepth;
    const std::size_t row_bytes = (static_cast<std::size_t>(side) * bd + 7u) / 8u;
    if (raw.size() < row_bytes * side) return false;
    auto pixels = std::make_unique<std::uint8_t[]>(bytes);
    const unsigned mask = (1u << bd) - 1u;
    for (unsigned y = 0; y < side; ++y) {
        const unsigned char* row = raw.data() + y * row_bytes;
        for (unsigned x = 0; x < side; ++x) {
            const unsigned bit = x * bd;
            const unsigned shift = 8u - bd - (bit & 7u);
            pixels[static_cast<std::size_t>(y) * side + x] =
                static_cast<std::uint8_t>((row[bit >> 3] >> shift) & mask);
        }
    }
    tile.pixels = std::move(pixels);
    pack.decoded_bytes += bytes;
    return true;
}

// Claims and decodes a pending tile, or waits for the thread decoding it.
const std::uint8_t* ready_tile(HdPack& pack, PackTile& tile) {
    int s = tile.state.load(std::memory_order_acquire);
    if (s == 0) {
        int expected = 0;
        if (tile.state.compare_exchange_strong(expected, 1)) {
            const bool ok = decode_tile(pack, tile);
            if (!ok && !pack.over_budget) ++pack.bad_files;
            tile.state.store(ok ? 2 : 3, std::memory_order_release);
            return ok ? tile.pixels.get() : nullptr;
        }
        s = expected;
    }
    while (s == 1) {
        std::this_thread::yield();
        s = tile.state.load(std::memory_order_acquire);
    }
    return s == 2 ? tile.pixels.get() : nullptr;
}

void preload_main(HdPack* pack) {
    for (auto& tile : pack->tiles) {
        if (pack->stop || pack->over_budget) break;
        int expected = 0;
        if (!tile->state.compare_exchange_strong(expected, 1)) continue;
        const bool ok = decode_tile(*pack, *tile);
        if (!ok && !pack->over_budget) ++pack->bad_files;
        tile->state.store(ok ? 2 : 3, std::memory_order_release);
    }
    if (pack->bad_files || pack->over_budget) {
        std::fprintf(stderr, "hd_pack: %u unusable tile file(s)%s\n", pack->bad_files.load(),
                     pack->over_budget.load() ? "; memory cap reached, remaining tiles skipped" : "");
    }
}

bool write_dump_png(const fs::path& dir, const DumpJob& job) {
    const unsigned colors = job.color256 ? 256u : 16u;
    lodepng::State state;
    state.encoder.auto_convert = 0;
    for (LodePNGColorMode* mode : {&state.info_raw, &state.info_png.color}) {
        mode->colortype = LCT_PALETTE;
        mode->bitdepth = 8;
        for (unsigned i = 0; i < colors; ++i) {
            const unsigned c = job.palette[i * 2u] | (job.palette[i * 2u + 1u] << 8);
            const auto expand = [](unsigned v) {
                return static_cast<unsigned char>((v << 3) | (v >> 2));
            };
            lodepng_palette_add(mode, expand(c & 31u), expand((c >> 5) & 31u),
                                expand((c >> 10) & 31u), i == 0 ? 0 : 255);
        }
    }
    std::vector<unsigned char> pixels(64);
    for (unsigned i = 0; i < 64; ++i) {
        pixels[i] = job.color256 ? job.raw[i]
                                 : static_cast<unsigned char>((job.raw[i >> 1] >> ((i & 1u) * 4u)) & 15u);
    }
    std::vector<unsigned char> png;
    if (lodepng::encode(png, pixels, 8, 8, state) != 0) return false;
    const fs::path out = dir / (hash_name(job.hash) + ".png");
    const fs::path tmp = dir / (hash_name(job.hash) + ".tmp");
    if (lodepng::save_file(png, tmp.string()) != 0) return false;
    std::error_code error;
    fs::rename(tmp, out, error);
    return !error;
}

void dump_main(HdPack* pack) {
    unsigned failures = 0;
    for (;;) {
        DumpJob job;
        {
            std::unique_lock lock(pack->dump_mutex);
            pack->dump_cv.wait(lock, [&] { return pack->stop || !pack->dump_queue.empty(); });
            if (pack->dump_queue.empty()) break;  // stop requested and drained
            job = pack->dump_queue.front();
            pack->dump_queue.pop_front();
        }
        if (!write_dump_png(pack->dump_dir, job) && failures++ == 0)
            std::fprintf(stderr, "hd_pack: could not write to %s\n", pack->dump_dir.string().c_str());
    }
}

const std::uint8_t* resolve(void* ctx, const std::uint8_t* raw, bool color256,
                            const std::uint8_t* palette) {
    auto& pack = *static_cast<HdPack*>(ctx);
    const std::size_t size = color256 ? 64u : 32u;
    if (std::all_of(raw, raw + size, [](std::uint8_t b) { return b == 0; })) return nullptr;
    const std::uint64_t hash = mf_hd_tile_hash(raw, size);
    if (pack.dump) {
        std::lock_guard lock(pack.dump_mutex);
        if (pack.dumped.insert(hash).second) {
            DumpJob job;
            job.hash = hash;
            job.color256 = color256;
            std::memcpy(job.raw, raw, size);
            std::memcpy(job.palette, palette, color256 ? 512u : 32u);
            pack.dump_queue.push_back(job);
            pack.dump_cv.notify_one();
        }
    }
    if (!pack.scale) return nullptr;
    const auto it = pack.index.find(hash);
    if (it == pack.index.end()) return nullptr;
    return ready_tile(pack, *pack.tiles[it->second]);
}

}  // namespace

std::uint64_t mf_hd_tile_hash(const std::uint8_t* raw, std::size_t size) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= raw[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

void mf_hd_pack_init(const fs::path& exe_dir) {
    if (g_pack) return;
    const fs::path config = exe_dir / "config.ini";
    const std::string pack_name = ini_value(config, "MetroidFusion", "hd_pack");
    const std::string dump_value = ini_value(config, "MetroidFusion", "hd_dump");
    const bool dump = !dump_value.empty() && dump_value != "0";
    if (pack_name.empty() && !dump) return;

    static HdPack pack;  // destroyed at exit: joins the worker threads
    std::error_code error;
    std::string summary;

    if (!pack_name.empty()) {
        const fs::path dir = exe_dir / "hd_packs" / pack_name;
        const std::string scale_text = ini_value(dir / "pack.ini", nullptr, "scale");
        const int scale = scale_text.size() == 1 ? scale_text[0] - '0' : 0;
        if (!fs::is_directory(dir, error)) {
            summary = "pack \"" + pack_name + "\" not found in hd_packs";
        } else if (scale < 2 || scale > 4) {
            summary = "pack \"" + pack_name + "\" needs pack.ini with scale=2, 3 or 4";
        } else {
            for (fs::directory_iterator it(dir, error), end; !error && it != end; it.increment(error)) {
                if (!it->is_regular_file(error)) continue;
                const fs::path& p = it->path();
                std::string ext = p.extension().string();
                std::transform(ext.begin(), ext.end(), ext.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                std::uint64_t hash = 0;
                if (ext != ".png" || !parse_hash(p.stem().string(), &hash)) continue;
                if (pack.index.count(hash)) continue;
                pack.index.emplace(hash, pack.tiles.size());
                auto tile = std::make_unique<PackTile>();
                tile->path = p;
                pack.tiles.push_back(std::move(tile));
            }
            pack.scale = pack.tiles.empty() ? 0u : static_cast<unsigned>(scale);
            pack.name = pack_name;
            summary = "pack \"" + pack_name + "\" " + std::to_string(scale) + "x, " +
                      std::to_string(pack.tiles.size()) + " tiles";
        }
    }

    if (dump) {
        pack.dump_dir = exe_dir / "hd_dump";
        fs::create_directories(pack.dump_dir, error);
        std::size_t existing = 0;
        for (fs::directory_iterator it(pack.dump_dir, error), end; !error && it != end;
             it.increment(error)) {
            std::uint64_t hash = 0;
            if (it->path().extension() == ".png" && parse_hash(it->path().stem().string(), &hash)) {
                pack.dumped.insert(hash);
                ++existing;
            }
        }
        pack.dump = true;
        if (!summary.empty()) summary += "; ";
        summary += "dumping new tiles to hd_dump (" + std::to_string(existing) + " already there)";
    }

    std::fprintf(stderr, "hd_pack: %s\n", summary.c_str());
    if (!pack.scale && !pack.dump) return;
    g_pack = &pack;
    if (pack.scale && !pack.tiles.empty()) pack.preload = std::thread(preload_main, &pack);
    if (pack.dump) pack.dump_thread = std::thread(dump_main, &pack);
    gba::HiresTilePack view;
    view.scale = pack.scale;
    view.resolve = resolve;
    view.ctx = &pack;
    gba::g_hires_tile_pack = view;
}
