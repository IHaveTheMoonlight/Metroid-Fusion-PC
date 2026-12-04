#include "mf_sprites.h"
#include "recomp_launcher.h"

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

// MfSkinPack::load clears the in-game skin cache (src/mf_skin.cpp), which
// this launcher-only test does not link.
void mf_skin_invalidate_cache() {}

namespace {

std::string read_text(const std::filesystem::path& path) {
    std::ifstream f(path);
    return std::string(std::istreambuf_iterator<char>(f),
                       std::istreambuf_iterator<char>());
}

int build_from_folder(const RecompLauncherCSprites* p,
                      const std::filesystem::path& dir,
                      const std::filesystem::path& pack, const char* rom,
                      const char* label, std::uintmax_t min_size) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    char msg[512] = {};
    const int made =
        rom ? p->make_rom_template(p->ctx, rom, dir.string().c_str(), msg,
                                   sizeof(msg))
            : p->make_template(p->ctx, dir.string().c_str(), msg, sizeof(msg));
    std::printf("%s template=%d\n", label, made);
    std::printf("%s template: %s\n", label, msg);
    if (!made) return 1;

    const auto bmp = (dir / "samus.bmp").string();
    const auto pal = (dir / "palettes.txt").string();
    const int built = p->build_from_sheet(p->ctx, bmp.c_str(), pal.c_str(), msg,
                                          sizeof(msg));
    std::printf("%s build=%d\n", label, built);
    std::printf("%s build: %s\n", label, msg);
    if (!built) return 1;

    const auto pack_file = pack;
    const auto size = std::filesystem::file_size(pack_file, ec);
    std::printf("%s pack_bytes=%llu\n", label,
                static_cast<unsigned long long>(ec ? 0 : size));
    if (ec || size < min_size) return 1;

    const std::string palette_text = read_text(dir / "palettes.txt");
    for (const char* row : {"28dd7c", "28dd9c", "28ddbc", "28dddc"}) {
        const std::string active = std::string("\n") + row + " ";
        if (palette_text.find(active) == std::string::npos) {
            std::printf("%s missing active palette row %s\n", label, row);
            return 1;
        }
    }
    if (!std::getenv("MF_TEST_KEEP"))
        std::filesystem::remove(pack, ec);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const auto* p =
        static_cast<const RecompLauncherCSprites*>(mf_sprites_launcher_provider());
    if (!p || !p->status || !p->make_template || !p->build_from_sheet ||
        !p->make_rom_template)
        return 2;

    std::error_code ec;
    const auto exe =
        std::filesystem::absolute(argc > 0 ? argv[0] : "mf_sprites_test.exe",
                                  ec);
    const auto pack = exe.parent_path() / "samus.mfs";
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "mf_sprite_test";
    const std::filesystem::path rom_dir =
        std::filesystem::temp_directory_path() / "mf_sprite_test_rom";
    std::filesystem::remove(pack, ec);
    char msg[512] = {};
    std::printf("status=%d\n", p->status(p->ctx, msg, sizeof(msg)));
    std::printf("status: %s\n", msg);

    int failed = build_from_folder(p, dir, pack, nullptr, "blank", 100);

    const char* rom = std::getenv("MF_TEST_ROM");
    if (rom && rom[0]) {
        if (failed) return 1;
        failed = build_from_folder(p, rom_dir, pack, rom, "rom", 10000);
    }

    if (std::getenv("MF_TEST_KEEP")) return failed ? 1 : 0;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::remove_all(rom_dir, ec);
    return failed ? 1 : 0;
}
