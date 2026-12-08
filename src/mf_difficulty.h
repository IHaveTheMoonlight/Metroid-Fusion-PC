// mf_difficulty.h - Easy / Normal / Hard, ported from the Japanese release.
//
// The US game always plays like the Japanese Normal. Easy halves damage
// taken, makes X pickups give five times as much, halves the health of the
// SA-X, Arachnus, Box (both fights) and Ridley and makes several bosses
// gentler. Hard takes half again as much damage and tanks give half as much
// (50 energy, 2 missiles, 1 power bomb). Each change is a hook on the US
// instruction where the Japanese code differs; no ROM bytes change.
//
// Like the Japanese game, the difficulty belongs to the save file: starting an
// empty file asks for it (mf_difficulty_select.cpp, the Japanese file select's
// window; the arrow starts on the launcher's Difficulty setting) and the file
// remembers it (in a padding byte
// of the save slot that the game's checksum, copy and erase already cover);
// loading a file plays it on the difficulty it was started on. Files made
// before this existed play on Normal. Single player only.
#pragma once

#include <cstddef>
#include <cstdint>

enum MfDifficulty { kMfEasy = 0, kMfNormal = 1, kMfHard = 2 };

// Called from mf_solo_rom_init. new_file_difficulty is config.ini
// `difficulty` (0 Easy, 1 Normal, 2 Hard).
void mf_difficulty_init(const std::uint8_t* rom, std::size_t size, int new_file_difficulty);

// The difficulty the running game plays on.
int mf_difficulty_current();

// Roaming SA-X kills kept with the save file, in the same padding byte as its
// difficulty (0xA0 + difficulty + 4 * kills; files without kills read the
// same as before). -1 when the file layout is not recognized. Setting writes
// the slot's copy in memory; the game's next save stores it.
int mf_file_sax_kills();
void mf_file_set_sax_kills(int kills);

// In-game menu: General > Difficulty (shows the loaded file's; read-only).
const void* mf_difficulty_menu_items(std::size_t* count);
int mf_difficulty_ui_get(const char* key, int* value_out);
int mf_difficulty_ui_set(const char* key, int value);
int mf_difficulty_ui_enabled(const char* key);
