// mf_language.h - play the game's text in another of the languages the US
// cartridge carries (Japanese, German, French, Italian or Spanish).
//
// The US ROM keeps every language's messages, Navigation conversations and
// story text, plus the Japanese font, from the European release; only the
// boot code limits it to English. This sets the game's language byte every
// frame. The title screen, file select, pause-screen labels and other text
// drawn as pictures stay in English. Single player only.
#pragma once

#include <cstddef>
#include <cstdint>

// Choices, in launcher / config.ini order (`language` = index).
enum MfLanguageChoice {
    kMfLangEnglish, kMfLangJapanese, kMfLangGerman, kMfLangFrench, kMfLangItalian,
    kMfLangSpanish, kMfLangCount
};
extern const char* const kMfLanguageNames[kMfLangCount];

// Called from mf_solo_rom_init with config.ini `language`.
void mf_language_init(const std::uint8_t* rom, std::size_t size, const char* config_path, int choice);

// In-game menu: General > Language (applies at once, saved to config.ini).
const void* mf_language_menu_items(std::size_t* count);
int mf_language_ui_get(const char* key, int* value_out);
int mf_language_ui_set(const char* key, int value);
int mf_language_ui_enabled(const char* key);
