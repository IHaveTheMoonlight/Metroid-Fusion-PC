# Packaging

Linux x86_64 release tooling for **Metroid Fusion PC**. The Windows build is
documented separately in [BUILD_WINDOWS.md](BUILD_WINDOWS.md).

## Build the release tree

From the repository root:

```bash
./packaging/package.sh
```

The script builds `dist/MetroidFusionPC/` from the existing host build in
`build/host/`. It is idempotent: rerunning it replaces the tree only after the
new tree has staged successfully. It fails loudly on a missing build, missing
assets, or any attempt to include a ROM, save or retail BIOS.

Environment overrides:

```bash
BUILD_DIR=/path/to/build/host DIST_ROOT=/path/to/dist ./packaging/package.sh
```

`strip` is applied to the copied binary only; the binary in `build/host/` is
left untouched.

## Release layout

```
MetroidFusionPC/
├── MetroidFusionPC              stripped Linux x86_64 binary
├── MetroidFusionPC.png          256x256 application icon
├── README.md                    player quick start
├── BUILD-INFO.txt               build date, hashes, expected ROM
├── LICENSE                      project license summary + MIT text
├── THIRD_PARTY_NOTICES.md       component attribution
├── install.sh                   per-user installer
├── metroid-fusion-pc.desktop    portable desktop entry
├── game.toml                    ROM/BIOS identity, save path, window title
├── bios/
│   └── open_gba_bios.bin        16 KiB open-source BIOS replacement (GPLv2)
├── assets/
│   ├── fonts/                   Lato, Noto Symbols, OpenMoji
│   └── img/                     launcher art, GBA pad, flags, verdict icons
├── docs/
│   └── COMPATIBILITY.md         tested scope and known limitations
├── licenses/                    license texts and font/image notices
└── saves/                       empty; the game writes the SRAM here
```

The ROM is deliberately **not** included. Put your own copy at
`MetroidFusionPC/Metroid Fusion (USA).gba` or select it in the launcher. The
expected identity is:

- ROM SHA-1: `ca33f4348c2c05dd330d37b97e2c5a69531dfe87`
- game code: `AMTE`
- save: `saves/metroid_fusion_usa.sav`

The packaged `bios/open_gba_bios.bin` is the open replacement, not a Nintendo
BIOS. It is a separate GPLv2 work; the rest of the release is not GPLv2.

## Install

From the packaged tree, either run it in place:

```bash
cd MetroidFusionPC
./MetroidFusionPC
```

or install it for the current user:

```bash
./install.sh
```

That copies the application to `~/.local/share/MetroidFusionPC`, installs the
desktop entry to `~/.local/share/applications` and the icon to
`~/.local/share/icons/hicolor/256x256/apps`. An existing `saves/` directory is
preserved; `rom.cfg`, `bios.cfg`, `config.ini` and `keybinds.ini` are left in
place on upgrade.

For a conventional prefix:

```bash
./install.sh --prefix "$HOME/.local"   # same layout as the default
./install.sh --prefix /usr/local       # needs write access to /usr/local
```

When running from the source tree, `packaging/install.sh` uses
`dist/MetroidFusionPC` automatically, or set `SRC_DIR` explicitly.

## Uninstall

Defaults:

```bash
rm -rf "$HOME/.local/share/MetroidFusionPC"
rm -f  "$HOME/.local/share/applications/metroid-fusion-pc.desktop"
rm -f  "$HOME/.local/share/icons/hicolor/256x256/apps/metroid-fusion-pc.png"
```

For a custom prefix, remove the corresponding
`PREFIX/share/MetroidFusionPC`, desktop entry and icon. Delete the application
directory only after backing up `saves/` if you want to keep your progress.

## Requirements on the target machine

The package is dynamically linked against the system runtime:

- Linux x86_64 with a recent glibc (the current binary imports `GLIBC_2.43`;
  rebuild on older distributions).
- SDL2, OpenGL 3.3, FreeType, HarfBuzz and libcurl.
- No compiler, Python or CMake is needed to play.

## Notes

- The launcher writes settings beside the executable, so install to a writable
  location. A system-wide `/usr` install needs write access for the first-run
  files; the per-user install is the recommended default.
- Do not move the binary by itself. It resolves `assets/`, `game.toml` and
  `bios/` relative to its own directory.
- `BUILD-INFO.txt` records the stripped binary's SHA-256, the expected ROM
  identity and the BIOS identity for support requests.
