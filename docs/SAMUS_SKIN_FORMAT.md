# Metroid Fusion PC — Samus Skin Pack Format (`MFS1` / `MFS2` / `MFS3`)

`samus.mfs` overrides Samus's 4bpp sprite tiles and RGB555 palette banks at presentation time without modifying the GBA ROM, guest RAM, or save states.

## Versions

### `MFS1` (1× native GBA resolution)
- **Header (4 bytes):** ASCII `"MFS1"`
- **Records:** sequence of fixed 36-byte records (`4-byte little-endian key` + `32-byte payload`)
- **Tile payload:** 32 bytes (`8×8` 4bpp GBA tile, 2 pixels per byte, low nibble first; index `0` is transparent)
- **Palette payload:** 32 bytes (16 little-endian RGB555 words, bit 15 must be `0`)

### `MFS2` (Multi-resolution `1×–4×`)
- **Header (8 bytes):**
  - Bytes `0..3`: ASCII `"MFS2"`
  - Byte `4`: `scale` (`1`, `2`, `3`, or `4`; tile resolution is `(8 * scale) × (8 * scale)`)
  - Bytes `5..7`: reserved, must be `0x00, 0x00, 0x00`
- **Records:** variable-length records (`4-byte little-endian key` + payload):
  - **Graphics tile** (`(key & 0x80000000) == 0`): `32 * scale * scale` bytes (4bpp row-major, `4 * scale` bytes per row, low nibble = even pixel, high nibble = odd pixel)
  - **Palette bank** (`(key & 0x80000000) != 0`): 32 bytes (16 little-endian RGB555 words, bit 15 must be `0`)

### `MFS3` (Multi-resolution `1×–4×` with full-body unbounded frame overrides)
- **Header (8 bytes):**
  - Bytes `0..3`: ASCII `"MFS3"`
  - Byte `4`: `scale` (`1`, `2`, `3`, or `4`)
  - Byte `5`: reserved, must be `0x00`
  - Bytes `6..7`: little-endian `uint16` `sprite_count`
- **Full-Body Sprites:** `sprite_count` records, each:
  - `uint16 width`, `uint16 height` (in `scale` pixels, max `256×256`)
  - `ceil(width / 2) * height` bytes of 4bpp row-major pixel data (low nibble = even pixel)
- **Frame Bindings:** `uint32 binding_count`, then `binding_count` records sorted strictly ascending by `oam_rom_offset`:
  - `uint32 oam_rom_offset` (must be `0x280000..0x31ffff`, even)
  - `uint16 sprite_id` (index into the sprite list)
  - `int16 offset_x`, `int16 offset_y` (in `scale` pixels relative to Samus's anchor)
  - `uint8 flags` (bit 0 = horizontal flip, bit 1 = vertical flip)
  - `uint8 replace_tile_end` (`1..128`; the full-body renderer blanks/replaces this many body tiles)
- **Tile & Palette Records:** the remaining bytes are `MFS2`-format records (tile and palette overrides) used for Morph Ball, Screw Attack, Arm Cannon, palettes, and fallback. `MFS3` renders Samus's body without GBA tile-grid cropping while keeping the real GBA Arm Cannon OAM layer intact.

## Validation Rules (Enforced by Both C++ Loader and Online Lobby Server)
- Maximum pack size: **4 MiB** (`4,194,304` bytes).
- File must end cleanly on a record boundary (non-empty packs with at least one record are required by local skin loading and the online lobby server).
- Keys must be **strictly ascending** (unique and sorted ascending by unsigned 32-bit `key`).
- **Graphics keys:** `offset = key`, `0x2b505a <= offset <= 0x2e4650 - 32`, even offset (`(offset - 0x2b505a) % 2 == 0`).
- **Palette keys:** `offset = key & 0x7fffffff`, `0x28dd7c <= offset <= 0x28f93c - 32`, 32-byte aligned (`(offset - 0x28dd7c) % 32 == 0`), bit 15 clear on all 16 words.
- **1× Fallback:** For `MFS2` packs with `scale > 1`, the engine automatically downsamples tiles to `8×8` (majority-vote with half-coverage opacity) so the native PPU framebuffer, frame dumps, pause/focus overlays, and fallback renderers always display the custom skin cleanly.

## Tooling
```bash
# Generate a 2x (16x16 per tile) editable sprite sheet and palettes.txt
python3 tools/samus/samus_sheets.py template work/ --scale 2

# Compile edited sheet + palettes (auto-detects scale 1..4 from BMP dimensions)
python3 tools/samus/samus_sheets.py compile work/samus.bmp --palettes work/palettes.txt -o samus.mfs

# Or author at 2x/3x/4x and downsample directly into a native 1x MFS1 pack
python3 tools/samus/samus_sheets.py compile work/samus.bmp --palettes work/palettes.txt --downscale-1x -o samus.mfs

# Compile a full-body MFS3 pack from a frames.json manifest
python3 tools/samus/samus_sheets.py compile work/samus.bmp --palettes work/palettes.txt --frames work/frames.json -o samus.mfs
```

## Launcher workflow
Open **Controller Settings → Custom Sprites** (the button sits under
**Custom Music**).

- **Browse pack...** installs any `MFS1`/`MFS2`/`MFS3` file as `samus.mfs`
  beside the EXE. The previous pack is kept as `samus.mfs.bak`.
- **Atlas from ROM...** decodes the cartridge tiles into a 2x `samus.bmp`,
  writes `palettes.txt` with the Fusion, Varia, Gravity and SA-X banks
  prefilled, and writes `tiles.txt` with the tile-range guide. Edit the tiles
  you want to change, then **Build samus.mfs**.
- **Create blank atlas...** does the same with a magenta sheet for artists who
  prefer to start from scratch.
- **Build samus.mfs** accepts a BMP, PNG or JPEG tile atlas at 1x–4x plus an optional
  `palettes.txt`. Magenta pixels/tiles keep the cartridge art; other pixels
  must be grayscale palette indices (`n * 17`, `n = 0..15`). Index 0 is
  transparent, so a partially painted tile can use magenta for transparent
  pixels.
- **Remove pack** restores the cartridge sprites and keeps a backup.

The clean per-frame PNGs in `samus_sprites/` are art references and palette
swatches. To turn a full-body PNG sheet into `samus.mfs`, author a
`frames.json` manifest that binds each frame to a Samus OAM offset and compile
it with the `--frames` command above; the launcher can then install the
resulting `MFS3` pack.
