#include "mf_fast_load.h"
#include "mf_hooks.h"
#include "mf_music.h"
#include "mf_sax.h"
#include "mf_skin.h"
#include "mf_widescreen.h"

#include "runtime_arm.h"
#include "../gbarecomp/src/gba/sha1.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

namespace {
constexpr uint32_t intro_compare = 0x08087770;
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
bool no_item_freeze = false;
bool roaming_sax = false;
bool fast_save_loading = false;
bool beta_life_bar = false;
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

bool mf_is_usa_debug_rom(const uint8_t* rom, std::size_t size) {
    return mf_has_usa_coop_layout(rom, size) &&
           rom[usa_coop_debug_offset] == usa_debug_patch_byte;
}

void mf_solo_rom_init(const uint8_t* rom, std::size_t size, bool, bool, const char* executable) {
    mf_widescreen_set_rom(rom, size);
    mf_skin_begin_rom(rom, size);
    mf_music_reset_overlay();
    mf_music_reload();
    config_path = (std::filesystem::path(executable).parent_path() / "config.ini").string();
    skip_intro = false;
    no_item_freeze = false;
    roaming_sax = false;
    fast_save_loading = false;
    beta_life_bar = false;
    bool in_section = false;
    std::ifstream config(config_path);
    std::string line;
    while (std::getline(config, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);
        if (line.starts_with('[')) in_section = line == "[MetroidFusion]";
        if (in_section && line == "skip_new_game_intro = 1") skip_intro = true;
        if (in_section && line == "no_item_freeze = 1") no_item_freeze = true;
        if (in_section && line == "roaming_sax = 1") roaming_sax = true;
        if (in_section && line == "fast_save_loading = 1") fast_save_loading = true;
        if (in_section && line == "beta_life_bar = 1") beta_life_bar = true;
    }
    intro_supported = size >= 0x8777E &&
        gba::sha1(rom + 0x87760, 0x8777E - 0x87760).hex() == intro_sha1;
    mf_sax_init(rom, size, roaming_sax);
    mf_fast_load_init(rom, size, fast_save_loading);
    mf_skin_set_beta_hud(beta_life_bar);
    g_runtime_before_solo_instruction =
        intro_supported && skip_intro ? mf_before_solo_instruction : nullptr;
    g_runtime_before_solo_instruction_pc = intro_compare;
}

void mf_before_solo_instruction(uint32_t pc, int thumb) {
    // Feed the existing branch after NewFileIntroInit. No guest save flags
    // are written, and the game's own transition still runs.
    if (pc == intro_compare && thumb && intro_supported && skip_intro)
        g_cpu.R[0] = 1;
}

bool mf_solo_no_item_freeze() {
    return no_item_freeze;
}

