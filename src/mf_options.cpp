// mf_options.cpp - launcher GAME-card Options menu for Metroid Fusion.
//
// The launcher owns the checkbox UI; this host owns the values and persists
// them in config.ini [MetroidFusion]. The runtime reads the same file at boot
// (mf_solo_rom_init), so changes apply when the game starts. No ROM file is
// modified.

#include "mf_options.h"

#include "launcher_ini.h"

#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

std::string g_config_path;

std::string trim(std::string s) {
    std::size_t first = 0;
    while (first < s.size() && std::isspace(static_cast<unsigned char>(s[first])))
        ++first;
    std::size_t last = s.size();
    while (last > first && std::isspace(static_cast<unsigned char>(s[last - 1])))
        --last;
    return s.substr(first, last - first);
}

bool read_option(const char* key) {
    if (g_config_path.empty()) return false;
    std::ifstream file(g_config_path);
    if (!file) return false;
    bool in_section = false;
    std::string line;
    while (std::getline(file, line)) {
        line = trim(line);
        // Older configs (and PowerShell writes) may carry a UTF-8 BOM.
        if (line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            const auto end = line.find(']');
            in_section = end != std::string::npos &&
                         trim(line.substr(1, end - 1)) == "MetroidFusion";
            continue;
        }
        if (!in_section) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (trim(line.substr(0, eq)) == key && trim(line.substr(eq + 1)) == "1")
            return true;
    }
    return false;
}

void write_option(const char* key, int value) {
    if (g_config_path.empty()) return;
    launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", key,
                          value ? "1" : "0");
}

int get_no_freeze() { return read_option("no_item_freeze") ? 1 : 0; }
void set_no_freeze(int value) { write_option("no_item_freeze", value); }
int get_skip_intro() { return read_option("skip_new_game_intro") ? 1 : 0; }
void set_skip_intro(int value) { write_option("skip_new_game_intro", value); }

const RecompLauncherCGameOption kOptions[] = {
    {
        "fusion.no_item_freeze",
        "No item/event freeze",
        "Item and event banners no longer stop Samus. The audio jingle still "
        "plays. Applied when the game starts; your ROM file is never modified.",
        get_no_freeze,
        set_no_freeze,
    },
    {
        "fusion.skip_new_game_intro",
        "Skip new-game intro",
        "Skip the story cutscene when starting a new file.",
        get_skip_intro,
        set_skip_intro,
    },
};

}  // namespace

void mf_options_init(const char* executable) {
    std::filesystem::path base =
        executable && executable[0]
            ? std::filesystem::path(executable).parent_path()
            : std::filesystem::current_path();
    g_config_path = (base / "config.ini").string();
}

const RecompLauncherCGameOption* mf_game_options(int* count) {
    if (count) *count = static_cast<int>(std::size(kOptions));
    return kOptions;
}
