#include "launcher_seam.h"
#include "launcher_ini.h"
#include "mf_options.h"

void game_write_launcher_setting(const char* path, const char* key,
                                 const char* value) {
    launcher_ini_kv_write(path, "Launcher", key, value);
}

int game_launcher_preboot(std::vector<std::string>& args,
                         const gbarecomp::RunOptions& options) {
    mf_options_init(args.empty() ? nullptr : args[0].c_str());
    int option_count = 0;
    const RecompLauncherCGameOption* game_options = mf_game_options(&option_count);
    gbarecomp_seam::set_launcher_game_options(game_options, option_count);
    int volume_count = 0;
    const RecompLauncherCGameVolume* volumes = mf_game_volumes(&volume_count);
    gbarecomp_seam::set_launcher_game_volumes(volumes, volume_count);
    int cheat_count = 0;
    const RecompLauncherCGameOption* cheats = mf_game_cheats(&cheat_count);
    gbarecomp_seam::set_launcher_game_cheats(cheats, cheat_count);
    gbarecomp_seam::set_launcher_compatibility_label(mf_compatibility_rom_label);
    return gbarecomp_launcher_preboot(args, options);
}
