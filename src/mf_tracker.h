// mf_tracker.h - optional item tracker window for solo play.
//
// A separate, resizable window that shows what Samus has collected: beams,
// missiles, bombs, suits and movement, security levels, energy/missile/power
// bomb capacity and, on randomizer (MARS) ROMs, Infant Metroids against the
// seed's goal. It only reads guest memory between frames; nothing in the game
// changes. On MARS ROMs items come from the randomizer's "collected" record,
// so an item switched off in the pause screen still shows as found.
//
// The window is turned on by the launcher option (config.ini
// [MetroidFusion] item_tracker) or the in-game menu. Closing the window turns
// the option off. Its position, size and "always on top" are remembered.
#pragma once

#include <cstddef>
#include <cstdint>

// Called from mf_solo_rom_init (solo play only). `enabled` is the saved option.
void mf_tracker_rom_init(const std::uint8_t* rom, std::size_t size,
                         const char* config_path, bool enabled);

// RunOptions::aux_window_event / aux_window_tick.
void mf_tracker_window_event(const void* sdl_event);
void mf_tracker_tick();

// In-game menu entry (RunOptions::ui_extra_items and the ui_* callbacks).
const void* mf_tracker_menu_items(std::size_t* count);
int mf_tracker_ui_get(const char* key, int* value_out);
int mf_tracker_ui_set(const char* key, int value);
int mf_tracker_ui_enabled(const char* key);
