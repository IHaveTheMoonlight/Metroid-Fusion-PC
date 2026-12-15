# Third-party notices

Metroid Fusion PC is an unofficial, noncommercial fan project. It is not
affiliated with, endorsed by, or sponsored by Nintendo. Metroid, Metroid Fusion,
Game Boy Advance and related marks belong to Nintendo.

**No Nintendo ROM and no retail GBA BIOS is included** in this repository or in
any package produced from it. The user must supply their own legally obtained
`Metroid Fusion (USA).gba` (SHA-1
`ca33f4348c2c05dd330d37b97e2c5a69531dfe87`).

## Components

| Component | Author / upstream | License | Notes |
| --- | --- | --- | --- |
| **GBARecomp** | Matthew Stanley (`mstan`), https://github.com/mstan/gbarecomp, pin `e3c834d399b66f5a823c2f0f9d878b62dc05d25a` | **PolyForm Noncommercial 1.0.0** | Copyright (c) 2026 Matthew Stanley. Static recompiler and runtime used to build this project. Because the release links GBARecomp, the release as a whole is restricted to noncommercial use. Full text: `licenses/GBARECOMP-PolyForm-Noncommercial-1.0.0.txt`. |
| **recomp-ui** | Matthew Stanley (`mstan`), https://github.com/mstan/recomp-ui, pin `6374aae201b930c97425718249f5d39b2275ca13` | MIT | Copyright (c) 2026 Matthew Stanley. Launcher, ImGui backends and shared UI assets. Full text: `licenses/RECOMP-UI-MIT.txt`. |
| **metroidret/mf** | YohannDR, https://github.com/metroidret/mf, commit `419e87c1c82515b05820caca009ef9ca5e8664b0` | MIT | Copyright (c) 2025 YohannDR. Used as symbol/address metadata and as an implementation reference. No upstream C/ASM implementation is copied into the execution path. Full text: `licenses/MF-METADATA-MIT.txt`. |
| **Open GBA BIOS replacement** | VBA-M / Normmatt lineage, distributed as the separate file `bios/open_gba_bios.bin` | **GPLv2** | SHA-1 `598c0b2c6c5d15bbba218773574c9e7856d141f3`, 16 KiB. This file is a separate GPLv2 work bundled for convenience; the rest of the project is not GPLv2. Full text: `licenses/GPL-2.0.txt`. Upstream source links: `licenses/BIOS-SOURCE.md` (Normmatt/ReGBA and VBA-M). |
| **SDL2** | Sam Lantinga and contributors, https://libsdl.org | zlib | Window, input, audio and file-dialog backend. Dynamically linked as a system library; not bundled in the Linux package. Full text: `licenses/SDL2-ZLIB.txt`. |
| **Dear ImGui** | Omar Cornut and contributors, https://github.com/ocornut/imgui | MIT | Immediate-mode UI used by the launcher and runtime overlays. Copyright (c) 2014-2025 Omar Cornut. Full text: `licenses/DEAR-IMGUI-MIT.txt`. |
| **toml++** | Mark Gillard, https://github.com/marzer/tomlplusplus | MIT | TOML parser used for `game.toml` and launcher settings. Full text: `licenses/TOMLPLUSPLUS-MIT.txt`. |
| **stb_vorbis** | Sean Barrett and contributors, https://github.com/nothings/stb | Public Domain / MIT | OGG Vorbis decoder used by the custom-music preview and runtime overlay. The bundled `src/stb_vorbis.c` carries its own public-domain/MIT header. |
| **dr_mp3** | David Reid, https://github.com/mackron/dr_libs (based on minimp3 by Lieff) | Public Domain / MIT-0 | MP3 decoder used by the custom-music preview and runtime overlay. The bundled `src/dr_mp3.h` (v0.7.4) carries its own license text. |
| **LodePNG** | Lode Vandevenne, https://github.com/lvandeve/lodepng, version 20261102 (commit `079d5f920f602d306fef17e3edeb5810d82c9e55`) | zlib | Copyright (c) 2005-2026 Lode Vandevenne. PNG decoder/encoder for HD tile packs (reads indexed replacement tiles with their raw palette indices, writes `hd_dump/` tiles). The bundled `src/lodepng.cpp` and `src/lodepng.h` carry their own license text. |
| **Lato** | Łukasz Dziedzic | SIL Open Font License 1.1 | Launcher UI font. |
| **Rajdhani** | Indian Type Foundry, https://github.com/google/fonts/tree/main/ofl/rajdhani | SIL Open Font License 1.1 | Launcher body font (Navigation Room theme). Full text: `assets/fonts/Rajdhani-OFL.txt`. |
| **Share Tech Mono** | Carrois Type Design (Ralph du Carrois), https://github.com/google/fonts/tree/main/ofl/sharetechmono | SIL Open Font License 1.1 | Launcher heading and tagline font. Full text: `assets/fonts/ShareTechMono-OFL.txt`. |
| **Noto Sans Symbols 2** / **Noto Color Emoji flags** | The Noto Project Authors | SIL Open Font License 1.1 | Symbol fallback and flag sheet. |
| **OpenMoji** | OpenMoji Project | CC BY-SA 4.0 | Emoji fallback glyphs. |
| **libcurl** | Daniel Stenberg and contributors, https://curl.se | curl license | Optional runtime dependency used by the launcher's netplay support. Dynamically linked; not bundled. |
| **FreeType / HarfBuzz** | The FreeType Project / HarfBuzz contributors | FreeType license (FTL) or GPLv2 / MIT | System runtime libraries used for text shaping and color emoji. Dynamically linked; not bundled. |

The font and image notices retained from recomp-ui are reproduced in
`licenses/FONT-NOTICES.md` and `licenses/IMAGE-NOTICES.md`.

## Artwork

The Windows release uses shared launcher artwork from recomp-ui. Samus Aran,
Metroid and related character designs remain Nintendo's intellectual property.

The SA-X sprites built into the game (`assets/sprites/sax_builtin.mfs`, and
the front-facing elevator frame in `src/mf_sax_elevator_art.inc` taken from
them) are fan art by **TheMa-X**, included with credit. The SA-X design is
Nintendo's.

## Source and license texts

Full license texts and the retained font/image notices are kept in
`packaging/licenses/` in the source tree and are copied into the `licenses/`
directory of every package. The project-specific license summary is in
`packaging/LICENSE` (installed as `LICENSE`).
