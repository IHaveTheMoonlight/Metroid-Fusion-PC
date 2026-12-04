// mf_beta_hud.h - optional "Beta life bar" for solo play.
//
// Replaces the energy counter and tanks in the top-left of the HUD with the
// life bar seen in prerelease footage of Metroid Fusion: a white-outlined green
// bar that empties in proportion to the energy left, over a dark box reading
// "current/max". It is drawn at presentation time into the OBJ tiles of the
// game's own two 32x16 energy sprites (tiles 0x50-0x57 and 0x70-0x77, 2D
// mapping, palette 3), so it keeps the HUD's position, priority, widescreen
// docking and fades. No guest code or memory is changed: save states, rewind
// and the game's low-health logic are exactly stock.
#pragma once

#include <cstddef>
#include <cstdint>

namespace gba { class GbaBus; }

void mf_beta_hud_set_enabled(bool enabled);
bool mf_beta_hud_enabled();

// True when the bar should be drawn this frame: the option is on, the game is
// in normal gameplay and OAM slots 0/1 are the stock energy sprites. `key`
// identifies what is drawn (energy and max energy) for caching.
bool mf_beta_hud_frame(const gba::GbaBus& bus, std::uint32_t& key);

// The 16 OBJ tiles the energy sprites use.
inline constexpr unsigned mf_beta_hud_tile_count = 16;
unsigned mf_beta_hud_tile(unsigned i);

// Draws the bar for `key` over those tiles in a 128-tile 4bpp buffer
// (tile i at tiles + i * 32).
void mf_beta_hud_draw(std::uint32_t key, std::uint8_t* tiles);
