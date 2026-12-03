#pragma once
// Game-owned native replacements for reviewed guest routines.
void mf_install_hooks();

#include <cstddef>
#include <cstdint>

bool mf_has_usa_coop_layout(const uint8_t*, std::size_t);
// USA co-op layout with the Fusion Debug byte (0xA3) set.
bool mf_is_usa_debug_rom(const uint8_t*, std::size_t);
void mf_solo_rom_init(const uint8_t*, std::size_t, bool, bool, const char*);
void mf_before_solo_instruction(uint32_t, int);
bool mf_solo_no_item_freeze();
