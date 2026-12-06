// mf_difficulty_select.h - the Japanese file select's Difficulty window, on
// the US file select (and the hacks built on it).
//
// Starting an empty file opens a window beside START/COPY/ERASE, as in the
// Japanese release: Difficulty, then Easy / Normal / Hard. A/START picks one
// and the file starts as normal; B goes back to the panel. The arrow starts
// on the launcher's Difficulty setting (then on the last choice). Drawn with
// the game's own window sprites, BG0 text layer and font; no ROM bytes change.
#pragma once

#include <cstddef>
#include <cstdint>

using MfDifficultyChosen = void (*)(int difficulty);

// Called by mf_difficulty_init once its save hooks are in place.
// default_choice: 0 Easy, 1 Normal, 2 Hard. chosen: told the pick.
void mf_difficulty_select_init(const std::uint8_t* rom, std::size_t size, int default_choice,
                               MfDifficultyChosen chosen);
void mf_difficulty_select_disable();
