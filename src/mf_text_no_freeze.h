#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Apply the No Text Freeze patch to an in-memory image (the runtime's ROM
// buffer). The file on disk is never modified. Returns false with `error` set
// when the ROM does not match a supported AMTE/MARS layout.
bool mf_apply_text_no_freeze(std::uint8_t* rom, std::size_t size,
                             std::string* error);

// Extend the guest's SpriteCheckOnScreen draw distance into the widescreen
// margins (32px), and raise ProjectileCheckOnScreen's horizontal despawn
// distance so beam shots/missiles can cross the full margin instead of
// disappearing at the native edge. Safe to apply always; the PPU still clips
// when widescreen is off. Applied independently of the no-freeze option.
bool mf_apply_wide_sprite_cull(std::uint8_t* rom, std::size_t size,
                               std::string* error);
