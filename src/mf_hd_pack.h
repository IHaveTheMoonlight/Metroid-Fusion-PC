// mf_hd_pack.h - HD tile packs: hi-res replacement art for BG and OBJ tiles.
//
// config.ini [MetroidFusion]:
//   hd_pack = <folder>   load hd_packs/<folder>/ beside the exe (empty = off)
//   hd_dump = 0/1        write each new tile the game shows to hd_dump/
//
// A pack folder holds pack.ini (`scale=2|3|4`) and one indexed PNG per tile,
// named <16 hex digit FNV-1a 64 hash of the tile's raw pixel bytes>.png and
// 8*scale pixels square. Pixel values are palette indices (0 = transparent);
// the game's live palette colours them, so fades and palette effects work.
// Dumped tiles use the same names: 8x8 indexed PNGs whose palette is the bank
// the tile was first drawn with.
//
// Everything here is presentation only: guest state, savestates, frame hashes
// and co-op sync are unaffected.
#pragma once

#include <cstdint>
#include <cstddef>
#include <filesystem>

// Reads the config next to the exe and starts the pack / dump. Safe to call
// once at startup; with both keys off it does nothing.
void mf_hd_pack_init(const std::filesystem::path& exe_dir);

// FNV-1a 64 of a tile's raw bytes (32 for 4bpp, 64 for 8bpp): the pack key.
std::uint64_t mf_hd_tile_hash(const std::uint8_t* raw, std::size_t size);
