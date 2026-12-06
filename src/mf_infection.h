// mf_infection.h - optional "Infection" mode for solo play.
//
// X still fly off to form their monsters as usual, but once a monster is
// destroyed, the X it turns back into heads straight for Samus. Absorbing
// any X no longer heals or refills: it fills a hidden infection meter that
// drains again while she stays clear of them, and a full meter kills her on
// the spot. Core-X cores still give their upgrades. Shooting a chaser
// freezes it for a few seconds (it still infects on touch). The radar next
// to the minimap shows the meter, its reading getting sicker as it fills.
// The beam charges without the Charge Beam (the Chargeable Normal Beam
// option is forced on), and charged shots hurt everything missiles do except
// the Gerons and hatches that stand in for missile blocks. X come in random colours (the stock three plus
// six tints in rooms with spare palettes), since colour no longer changes
// what they give.
#pragma once

#include <cstddef>
#include <cstdint>

// level: 0 off, 1 mild, 2 normal, 3 severe, 4 lethal.
void mf_infection_init(const std::uint8_t* rom, std::size_t size, int level, bool radar);

// True once mf_infection_init has turned the mode on for this ROM.
bool mf_infection_enabled();
