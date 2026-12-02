#include "launcher_seam.h"
#include "launcher_ini.h"

void game_write_launcher_setting(const char* path, const char* key,
                                 const char* value) {
    launcher_ini_kv_write(path, "Launcher", key, value);
}

int game_launcher_preboot(std::vector<std::string>& args,
                         const gbarecomp::RunOptions& options) {
    return gbarecomp_launcher_preboot(args, options);
}
