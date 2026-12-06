// mf_language.cpp - the game's text language (see mf_language.h).
//
// gLanguage (US 0x03000011) picks every text table: 0 Japanese (kanji),
// 1 Japanese (hiragana), 2 English, 3 German, 4 French, 5 Italian, 6 Spanish.
// The US boot code resets anything outside 2-6 to English, and the save file
// header stores the byte, so it is written once a frame from UpdateInput,
// English included. Hiragana is left out: the US ROM's hiragana pause-screen
// table is three entries short, so its Objectives would be off by three.

#include "mf_language.h"

#include "gba_bus.h"
#include "launcher_ini.h"
#include "mod_function_hooks.h"
#include "recomp_runtime_ui.h"
#include "runtime_arm_types.h"
#include "runtime_bus_bridge.h"

#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

const char* const kMfLanguageNames[kMfLangCount] = {
    "English", "Japanese", "German", "French", "Italian", "Spanish"};

namespace {

constexpr uint32_t gLanguage = 0x03000011;
constexpr uint32_t kUpdateInput = 0x08000A2C;
constexpr uint8_t kGameLanguage[kMfLangCount] = {2, 0, 3, 4, 5, 6};
constexpr const char* kHookId = "mf-language-frame";
constexpr const char* kMenuItem = "fusion.language";

const RecompRuntimeUiItem kMenuItems[] = {
    {kMenuItem, "General", "Language",
     "Language of the game's text: messages, Navigation conversations and the "
     "story scenes. The title screen, file select and pause-screen labels are "
     "pictures and stay in English. Also on the launcher's Q.O.L/Extras page.",
     RECOMP_RUNTIME_UI_CHOICE, 0, kMfLangCount - 1, 1, kMfLanguageNames, kMfLangCount, nullptr},
};

bool g_active = false;
bool g_registered = false;
int g_choice = kMfLangEnglish;
std::string g_config_path;

int on_frame(uint32_t, int, ArmCpuState*) {
    if (!g_active) return 0;
    gba::GbaBus* bus = gbarecomp::active_bus();
    if (bus && bus->read8(gLanguage) != kGameLanguage[g_choice])
        bus->write8(gLanguage, kGameLanguage[g_choice]);
    return 0;
}

}  // namespace

void mf_language_init(const std::uint8_t* rom, std::size_t size, const char* config_path,
                      int choice) {
    g_active = false;
    gba_mod_set_function_hook_enabled(kHookId, 0);
    g_config_path = config_path ? config_path : "";
    g_choice = choice >= 0 && choice < kMfLangCount ? choice : kMfLangEnglish;
    // UpdateInput starts push {r4, lr}; ldr r0, =REG_KEYINPUT.
    const std::size_t off = kUpdateInput - 0x08000000u;
    if (!rom || off + 4 > size || rom[off] != 0x10 || rom[off + 1] != 0xB5 ||
        rom[off + 2] != 0x08 || rom[off + 3] != 0x48) {
        std::fprintf(stderr, "language: ROM layout not recognized; English only\n");
        return;
    }
    if (!g_registered) {
        gba_mod_register_function_entry_plugin(kHookId, kUpdateInput, 1, &on_frame);
        g_registered = true;
    }
    gba_mod_set_function_hook_enabled(kHookId, 1);
    g_active = true;
    std::fprintf(stderr, "language: %s\n", kMfLanguageNames[g_choice]);
}

const void* mf_language_menu_items(std::size_t* count) {
    if (count) *count = std::size(kMenuItems);
    return kMenuItems;
}

int mf_language_ui_get(const char* key, int* value_out) {
    if (!key || std::strcmp(key, kMenuItem) != 0) return 0;
    if (value_out) *value_out = g_choice;
    return 1;
}

int mf_language_ui_set(const char* key, int value) {
    if (!key || std::strcmp(key, kMenuItem) != 0) return 0;
    if (value < 0 || value >= kMfLangCount) return 1;
    g_choice = value;
    if (!g_config_path.empty())
        launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion", "language",
                              std::to_string(value).c_str());
    return 1;
}

int mf_language_ui_enabled(const char* key) {
    if (!key || std::strcmp(key, kMenuItem) != 0) return 1;
    return g_active ? 1 : 0;
}
