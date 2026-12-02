#include "runtime.h"
#include "mf_hooks.h"
#include "mf_skin_pack.h"
#include "mf_quit.h"
#include "mf_widescreen.h"
#include <filesystem>
#include <string>
#include <vector>
#if defined(GBAGAME_NETPLAY)
#include "mf_coop.h"
#include "multiplayer_launch.h"
#include "gba_netplay_build_identity.h"
namespace gbarecomp_seam { void mf_download_peer_skins(); }
#endif
int game_launcher_preboot(std::vector<std::string>&, const gbarecomp::RunOptions&);
#if defined(MF_DEV_TOOLS)
int mf_dev_tcp_command(const char*, void (*)(void*, const char*, std::size_t), void*);
#endif
void game_write_launcher_setting(const char*, const char*, const char*);
int main(int argc, char** argv) {
    std::error_code skin_path_error;
    const auto executable = std::filesystem::absolute(argv[0], skin_path_error);
    if (!skin_path_error)
        mf_load_local_skin(executable.parent_path() / "samus.mfs");
    gbarecomp::RunOptions options;
    options.builtin_game_name = "Metroid Fusion";
    options.builtin_rom_sha1 = "ca33f4348c2c05dd330d37b97e2c5a69531dfe87";
    options.builtin_rom_crc32 = 0x2FAE9C45u;
    options.launcher_region = "USA";
    options.launcher_game_config = "game.toml";
    // 284x160 is the fixed 16:9 logical surface: 22 authentic room pixels per
    // side. Guest state stays native; only authorized HUD OAM is relocated.
    options.max_view_width = 284;
    options.launcher_expose_widescreen = true;
    options.widescreen_view_width = 284;
    // Adaptive is a separate authorization: it follows the live window aspect
    // up to 304px, the widest view every room can fill without repeating an
    // edge. Unknown scenes still fail closed.
    options.max_resize_view_width = 304;
    options.resize_driven_view = true;
    options.launcher_expose_adaptive_view = true;
    options.extended_view_init = mf_widescreen_init;
    options.extended_view_frame = mf_widescreen_frame;
#if defined(MF_DEV_TOOLS)
    options.tcp_command = mf_dev_tcp_command;
#endif
    options.freely_resizable_window = true;
    options.launcher_expose_internal_resolution = false;
    options.launcher_default_hires = 1;
    options.launcher_default_frame_interp_fps = 0;
    options.allow_compatibility_roms = true;
    options.force_interpreter = true;
    // Stock pause-menu Sleep -> Quit (no-op unless the stock option is present).
    options.patch_rom = [](std::uint8_t* rom, std::size_t size) {
        mf_apply_quit_patch(rom, size, false);
    };
    options.quit_requested = mf_quit_requested;
    options.solo_rom_init = mf_solo_rom_init;
    options.ui_extra_items = mf_solo_settings;
    options.ui_extra_item_count = 1;
    options.ui_get = mf_solo_get;
    options.ui_set = mf_solo_set;
    options.ui_enabled = mf_solo_ui_enabled;
    options.write_launcher_setting = game_write_launcher_setting;
    options.launcher_save_path = "saves/metroid_fusion_usa.sav";
    std::vector<std::string> args(argv, argv + argc);
#if defined(GBAGAME_NETPLAY)
    // Two-player co-op sessions. The launcher supplies the room's relay
    // endpoint and seat; direct --netplay-* arguments remain available for
    // diagnostics and LAN testing.
    options.netplay = gbarecomp::make_gba_netplay_launch(
        "metroid-fusion-usa", GBARECOMP_NETPLAY_BUILD_ID,
        "a56ce3d7f8f3f4f4d0468d421fff5dd3ee3aec99a58244377e43aae769dc3fe8");
    mf_configure_coop(*options.netplay);
    try {
        gbarecomp::parse_gba_netplay_arguments(args, *options.netplay);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "netplay: %s\n", e.what());
        return 1;
    }
#endif
    const bool player_launch = argc == 1 || (argc == 2 && std::string(argv[1]) == "--launcher");
    if (player_launch) {
        // The portable launcher/settings/assets live beside the EXE.
        std::error_code error;
        auto exe = std::filesystem::absolute(argv[0], error);
        if (!error) std::filesystem::current_path(exe.parent_path(), error);
    }
    if (game_launcher_preboot(args, options)) return 0;
#if defined(GBAGAME_NETPLAY)
    // The site relay keeps a running room alive from UDP traffic. Synchronous
    // launcher status requests belong on the lobby screen, outside gameplay.
    if (options.netplay->launcher_session) {
        options.netplay->pump_lobby = {};
        gbarecomp_seam::mf_download_peer_skins();
    }
#endif
    if (player_launch) {
        args.emplace_back("--save");
        args.emplace_back(options.launcher_save_path);
        args.emplace_back("--window");
    }
    std::vector<char*> native_args;
    for (auto& arg : args) native_args.push_back(arg.data());
    return gbarecomp::run_game(static_cast<int>(native_args.size()), native_args.data(), options);
}
