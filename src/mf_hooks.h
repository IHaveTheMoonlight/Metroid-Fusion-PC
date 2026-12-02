#pragma once
// Game-owned native replacements for reviewed guest routines.
void mf_install_hooks();

#include <cstddef>
#include <cstdint>

struct RecompRuntimeUiItem;
extern const RecompRuntimeUiItem mf_solo_settings[];
bool mf_has_usa_coop_layout(const uint8_t*, std::size_t);
void mf_solo_rom_init(const uint8_t*, std::size_t, bool, bool, const char*);
void mf_before_solo_instruction(uint32_t, int);
int mf_solo_get(const char*, int*);
int mf_solo_set(const char*, int);
int mf_solo_ui_enabled(const char*);
