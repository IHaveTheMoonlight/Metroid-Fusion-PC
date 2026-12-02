#include "launcher_seam.h"
#include "launcher_model.h"
#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 6) return 2; // valid ROM, valid BIOS, invalid ROM, invalid BIOS, scratch dir
    auto require = [](bool ok, const char* message) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
    };
    RecompLauncherCGameInfo game{};
    launcher_profile_apply("gba", &game);
    game.num_players = 4;
    const char* sha[] = {"ca33f4348c2c05dd330d37b97e2c5a69531dfe87"};
    game.known_sha1_hex = sha;
    game.num_known_sha1 = 1;
    game.bios_verify = &gbarecomp_seam::verify_retail_gba_bios;
    game.widescreen_supported = 1;
    game.adaptive_view_supported = 1;
    RecompLauncherCSettings settings{};
    settings.window_scale = 3;
    settings.volume = 73;
    std::snprintf(settings.bios_path, sizeof(settings.bios_path), "%s", argv[2]);
    auto model = std::make_unique<LauncherModel>();
    launcher_model_init(model.get(), &settings, &game, argv[1]);
    require(model->netplay_max_players == 4 && model->netplay_host_max_players == 4,
            "GBA link play must offer four lobby seats");
    require(launcher_model_visible_player_count(model.get()) == 1,
            "GBA must show one local controller");
    require(launcher_model_rom_verified(model.get()), "valid USA ROM must verify");
    require(model->setup_bios_ok, "valid retail BIOS must verify");
    require(launcher_model_can_launch(model.get()), "valid inputs must enable launch");
    require(std::strcmp(launcher_model_view_mode_label(model.get()), "Native") == 0,
            "view cycle must start native");
    launcher_model_cycle_view_mode(model.get());
    require(std::strcmp(launcher_model_view_mode_label(model.get()), "16:9 fixed") == 0,
            "view cycle must offer fixed 16:9");
    launcher_model_cycle_view_mode(model.get());
    require(std::strcmp(launcher_model_view_mode_label(model.get()), "Adaptive") == 0,
            "view cycle must offer adaptive window-fill");
    launcher_model_cycle_view_mode(model.get());
    require(std::strcmp(launcher_model_view_mode_label(model.get()), "Native") == 0,
            "view cycle must wrap to native");
    gbarecomp::RunOptions view_options;
    view_options.widescreen_view_width = 284;
    view_options.resize_driven_view = true;
    view_options.max_resize_view_width = 576;
    view_options.launcher_expose_widescreen = true;
    view_options.launcher_expose_adaptive_view = true;
    gbarecomp_seam::SeamConfig view_config{};
    view_config.widescreen = 1;
    std::vector<std::string> fixed_args;
    gbarecomp_seam::seam_append_setting_args(fixed_args, view_config, view_options);
    require(std::find(fixed_args.begin(), fixed_args.end(), "--view-width") != fixed_args.end() &&
            std::find(fixed_args.begin(), fixed_args.end(), "284") != fixed_args.end() &&
            std::find(fixed_args.begin(), fixed_args.end(), "--resize-view") == fixed_args.end(),
            "fixed 16:9 must not be remapped to adaptive mode");
    view_config.adaptive_view = 1;
    std::vector<std::string> adaptive_args;
    gbarecomp_seam::seam_append_setting_args(adaptive_args, view_config, view_options);
    require(std::find(adaptive_args.begin(), adaptive_args.end(), "--resize-view") != adaptive_args.end() &&
            std::find(adaptive_args.begin(), adaptive_args.end(), "--view-width") != adaptive_args.end() &&
            std::find(adaptive_args.begin(), adaptive_args.end(), "284") != adaptive_args.end(),
            "adaptive selection must follow live window aspect from the fixed seed");
    view_options.launcher_expose_internal_resolution = false;
    view_config.hires = 3;
    std::vector<std::string> hires_args;
    gbarecomp_seam::seam_append_setting_args(hires_args, view_config, view_options);
    const auto hires_it = std::find(hires_args.begin(), hires_args.end(), "--hires");
    require(hires_it != hires_args.end() && hires_it + 1 != hires_args.end() && *(hires_it + 1) == "1",
            "hiding internal resolution must lock --hires to 1");
    launcher_model_set_rom(model.get(), argv[3]);
    require(!launcher_model_rom_verified(model.get()), "wrong ROM must reject");
    require(!launcher_model_can_launch(model.get()), "wrong ROM must block launch");
    launcher_model_set_rom(model.get(), argv[1]);
    launcher_model_set_bios_path(model.get(), argv[4]);
    require(!model->setup_bios_ok, "wrong BIOS must reject");
    require(!launcher_model_can_launch(model.get()), "wrong BIOS must block launch");
    launcher_model_set_bios_path(model.get(), "");
    require(!model->setup_bios_ok, "missing retail BIOS must reject");
    launcher_model_set_bios_path(model.get(), argv[2]);
    require(launcher_model_can_launch(model.get()), "valid replacement must recover");
    launcher_model_commit(model.get(), &settings);
    require(settings.volume == 73 && settings.window_scale == 3, "settings must survive commit");
    const std::filesystem::path scratch(argv[5]);
    std::filesystem::create_directories(scratch);
    const auto rom_cache = (scratch / "rom.cfg").string();
    const auto bios_cache = (scratch / "bios.cfg").string();
    gbarecomp_seam::write_single_line(rom_cache, argv[1]);
    gbarecomp_seam::write_single_line(bios_cache, settings.bios_path);
    require(gbarecomp_seam::read_single_line(rom_cache) == argv[1], "ROM cache roundtrip");
    require(std::filesystem::equivalent(gbarecomp_seam::read_single_line(bios_cache), argv[2]), "BIOS cache roundtrip");
    const auto config = (scratch / "config.ini").string();
    std::ofstream(config) << "[Video]\ncustom = preserve\n";
    gbarecomp_seam::SeamConfig saved;
    saved.volume = 73;
    saved.scale = 3;
    gbarecomp_seam::seam_config_save(config, saved);
    gbarecomp_seam::SeamConfig restored;
    gbarecomp_seam::seam_config_load(config, &restored);
    require(restored.volume == 73 && restored.scale == 3, "settings persistence");
    std::ifstream input(config);
    std::string contents((std::istreambuf_iterator<char>(input)), {});
    require(contents.find("custom = preserve") != std::string::npos, "preserve unrelated settings");
    std::puts("PASS: launcher ROM/BIOS gates, recovery, caches and settings persistence");
}
