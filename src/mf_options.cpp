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

bool read_option_default(const char* key, bool default_value) {
    if (g_config_path.empty()) return default_value;
    std::ifstream file(g_config_path);
    if (!file) return default_value;
    bool in_section = false;
    bool found = false;
    bool result = default_value;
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
        if (trim(line.substr(0, eq)) == key) {
            const std::string val = trim(line.substr(eq + 1));
            found = true;
            result = (val == "1");
        }
    }
    return found ? result : default_value;
}

bool read_option(const char* key) {
    return read_option_default(key, false);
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
int get_roaming_sax() { return read_option("roaming_sax") ? 1 : 0; }
void set_roaming_sax(int value) { write_option("roaming_sax", value); }
int get_fast_save_loading() { return read_option("fast_save_loading") ? 1 : 0; }
void set_fast_save_loading(int value) { write_option("fast_save_loading", value); }
int get_beta_life_bar() { return read_option("beta_life_bar") ? 1 : 0; }
void set_beta_life_bar(int value) { write_option("beta_life_bar", value); }
int get_coop_pickup_alerts() {
    return read_option_default("coop_pickup_notifications", true) ? 1 : 0;
}
void set_coop_pickup_alerts(int value) {
    write_option("coop_pickup_notifications", value);
}

const RecompLauncherCGameOption kOptions[] = {
    {
        "fusion.no_item_freeze",
        "No item/event freeze",
        "Item and event banners no longer stop Samus; the jingle still plays. "
        "Your ROM file is never modified.",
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
    {
        "fusion.fast_save_loading",
        "Fast save loading",
        "Move almost as soon as you spawn: skips the save-load glow, the "
        "ship's beam-down and the facing-the-screen pause. Your first button "
        "press takes control. Single player only.",
        get_fast_save_loading,
        set_fast_save_loading,
    },
    {
        "fusion.beta_life_bar",
        "Beta life bar",
        "Replaces the energy counter and tanks with the life bar from the "
        "game's prerelease footage: a green bar that empties as you lose "
        "energy, with your current and maximum energy under it. Single "
        "player only.",
        get_beta_life_bar,
        set_beta_life_bar,
    },
    {
        "fusion.roaming_sax",
        "Roaming SA-X",
        "The SA-X wanders the station and turns up in random rooms. If it "
        "spots you it chases you through doors; get far enough ahead, or a "
        "couple of rooms away, to lose it. It never appears on its own in "
        "boss, save, recharge or Navigation rooms, and your docking bay is "
        "always safe. Made for randomizer runs. Single player only.",
        get_roaming_sax,
        set_roaming_sax,
    },
    {
        "fusion.coop_pickup_notifications",
        "Co-op pickup alerts",
        "Shows a banner on screen when a teammate picks up an item, upgrade, "
        "tank, security lock or map in multiplayer. On by default.",
        get_coop_pickup_alerts,
        set_coop_pickup_alerts,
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

bool mf_coop_pickup_alerts_enabled() {
    return read_option_default("coop_pickup_notifications", true);
}
