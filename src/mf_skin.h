#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gba { class GbaBus; }
class MfSkinPack;

inline constexpr unsigned mf_samus_graphics_offset = 0x129c;
using MfSamusTiles = std::array<std::uint8_t, 128 * 32>;

void mf_skin_begin_rom(const std::uint8_t* rom, std::size_t size);
void mf_skin_invalidate_cache();
unsigned mf_skin_rom_index_build_count();
void mf_samus_tiles(const gba::GbaBus& bus, MfSamusTiles& tiles,
                    const MfSkinPack& pack, const std::uint8_t* live_tiles = nullptr);
void mf_samus_hires_tiles(const gba::GbaBus& bus, std::vector<std::uint8_t>& hires_tiles,
                          const MfSkinPack& pack, const std::uint8_t* live_tiles = nullptr);
void mf_samus_palettes(const gba::GbaBus& bus, const MfSkinPack& pack,
                       const std::uint8_t* source, std::uint8_t* output, unsigned banks);
