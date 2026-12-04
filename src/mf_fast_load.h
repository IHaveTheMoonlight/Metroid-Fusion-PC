// mf_fast_load.h - optional "Fast save loading" for solo play.
//
// After a file loads (or a new game starts), Samus normally stands still for
// a moment: the save-load glow, the ship's beam lowering her to the floor, a
// short "facing the camera" lock and the turn-around animation. With this
// option on, those are skipped and the first button you press takes control.
#pragma once

#include <cstddef>
#include <cstdint>

// Checks the ROM layout and installs the hooks when `enabled`. Solo only: the
// netplay runner never calls this, so co-op is unaffected.
void mf_fast_load_init(const std::uint8_t* rom, std::size_t size, bool enabled);
