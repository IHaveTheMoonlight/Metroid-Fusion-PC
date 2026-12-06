// mf_sax.h - optional "Roaming SA-X" for solo play.
//
// When enabled, the game's own Sector 5 (ARC) SA-X roams the sector map and
// is met when you walk into the room it has reached. Entering its room plays
// the SA-X appearance theme; once it spots you it chases you from room to room
// through doors, and you lose it by putting enough distance (or rooms) between
// you. It never shows up on its own in boss, save, recharge or Navigation
// rooms, but it can follow you into one. An optional heart monitor on the HUD
// shows how close it is.
#pragma once

#include <cstddef>
#include <cstdint>

// Checks the ROM layout and installs the hooks when `roaming` is on.
// `frequency`: 0 rare, 1 normal, 2 frequent, 3 relentless. `monitor` draws the
// heart monitor next to the minimap.
// Solo only: the netplay runner never calls this, so co-op is unaffected.
void mf_sax_init(const std::uint8_t* rom, std::size_t size, bool roaming,
                 int frequency = 1, bool monitor = true);
