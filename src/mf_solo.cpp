#include "mf_hooks.h"
#include "mf_skin.h"
#include "mf_widescreen.h"

#include "launcher_ini.h"
#include "recomp_runtime_ui.h"
#include "runtime_arm.h"
#include "../gbarecomp/src/gba/sha1.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace {
constexpr uint32_t intro_compare = 0x08087770;
constexpr const char* skip_key = "fusion.skip_new_game_intro";
struct CoopRomRegion { uint32_t first, end; const char* digest; };

constexpr char intro_sha1[] = "bf475af1307c1ddd15bbeb96dee33bc4a3907998";
constexpr uint32_t usa_coop_debug_offset = 485934;
constexpr uint32_t usa_coop_rom_size = 8388608;
constexpr CoopRomRegion usa_coop_regions[] = {
    {0, 160, "0314f33ffa0b05fa65086ce8efa2065a8c2c4254"},
    {172, 189, "5dcb88be2fb7f7320d8c3b628e2d5c9538d17bbc"},
    {190, 485934, "af459f83611ed00bb26b55501772214476b01ee8"},
    {485935, 8388608, "91d07cb8d1c91c38c9e5a462c6fc9eaae68bd657"},
};

constexpr uint8_t usa_original_debug_byte = 0xA5;
constexpr uint8_t usa_debug_patch_byte = 0xA3;
bool intro_supported = false;
bool skip_intro = false;
std::string config_path;
}

bool mf_has_usa_coop_layout(const uint8_t* rom, std::size_t size) {
    if (size < usa_coop_rom_size || size > 32 * 1024 * 1024 ||
        (rom[usa_coop_debug_offset] != usa_original_debug_byte &&
         rom[usa_coop_debug_offset] != usa_debug_patch_byte))
        return false;
    if (size > usa_coop_rom_size) {
        const auto padding = rom[usa_coop_rom_size];
        if ((padding != 0 && padding != 0xFF) ||
            !std::all_of(rom + usa_coop_rom_size, rom + size, [padding](uint8_t byte) { return byte == padding; }))
            return false;
    }
    return std::all_of(std::begin(usa_coop_regions), std::end(usa_coop_regions),
        [rom](const CoopRomRegion& region) {
            return gba::sha1(rom + region.first, region.end - region.first).hex() == region.digest;
        });
}

void mf_solo_rom_init(const uint8_t* rom, std::size_t size, bool, bool, const char* executable) {
    mf_widescreen_set_rom(rom, size);
    mf_skin_begin_rom(rom, size);
    config_path = (std::filesystem::path(executable).parent_path() / "config.ini").string();
    skip_intro = false;
    bool in_section = false;
    std::ifstream config(config_path);
    std::string line;
    while (std::getline(config, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with('[')) in_section = line == "[MetroidFusion]";
        if (in_section && line == "skip_new_game_intro = 1") skip_intro = true;
    }
    intro_supported = size >= 0x8777E &&
        gba::sha1(rom + 0x87760, 0x8777E - 0x87760).hex() == intro_sha1;
    g_runtime_before_solo_instruction =
        intro_supported && skip_intro ? mf_before_solo_instruction : nullptr;
}

void mf_before_solo_instruction(uint32_t pc, int thumb) {
    // Feed the existing branch after NewFileIntroInit. No guest save flags
    // are written, and the game's own transition still runs.
    if (pc == intro_compare && thumb && intro_supported && skip_intro)
        g_cpu.R[0] = 1;
}

int mf_solo_get(const char* key, int* value) {
    if (std::strcmp(key, skip_key)) return 0;
    *value = skip_intro;
    return 1;
}

int mf_solo_set(const char* key, int value) {
    if (std::strcmp(key, skip_key) || !intro_supported) return 0;
    skip_intro = value != 0;
    g_runtime_before_solo_instruction = skip_intro ? mf_before_solo_instruction : nullptr;
    launcher_ini_kv_write(config_path.c_str(), "MetroidFusion",
                          "skip_new_game_intro", skip_intro ? "1" : "0");
    return 1;
}

int mf_solo_ui_enabled(const char* key) {
    return std::strcmp(key, skip_key) || intro_supported;
}

const RecompRuntimeUiItem mf_solo_settings[] = {
    {skip_key, "System", "Skip new-game intro",
     "Skip the story cutscene when starting a new file.", RECOMP_RUNTIME_UI_BOOL,
     0, 1, 1, nullptr, 0, nullptr},
};
