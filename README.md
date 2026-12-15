# Metroid Fusion PC

A Windows x64 launcher for **Metroid Fusion (USA)** for the Game Boy Advance,
built with [GBARecomp](https://github.com/mstan/gbarecomp) and
[recomp-ui](https://github.com/mstan/recomp-ui). The launcher opens your ROM at
runtime and runs it in the GBA interpreter.

Download and release notes: **https://www.uwucammie.com/metroid-fusion/**

Unofficial fan project. Not affiliated with or endorsed by Nintendo. Metroid,
Metroid Fusion and Game Boy Advance are trademarks of Nintendo. No game ROM is
included or distributed.

## Contributing

Before starting a fix, feature, or other change, search the [issue tracker](https://github.com/UwUCammie/Metroid-Fusion-PC/issues). Open an issue if none covers the work, then wait for a maintainer to assign it to you. See the [contribution guide](CONTRIBUTING.md) for how to claim work and link your pull request.

## What is in the release

- `MetroidFusionPC.exe` — the launcher and GBA runtime.
- SDL2, the open-source GBA BIOS replacement, launcher assets and licenses.
- An empty `saves` folder.

You need your own **Metroid Fusion (USA)** ROM:

- file name: `Metroid Fusion (USA).gba`
- SHA-1: `ca33f4348c2c05dd330d37b97e2c5a69531dfe87`
- game code: `AMTE`

Put the original USA ROM next to the exe, or pick a ROM in the launcher.
Debug builds and modified cartridges with a valid GBA header run in solo
compatibility mode. Saves and save states for
these ROMs are stored by ROM hash under `saves/compatibility/`.

To skip the story cutscene, open the in-game menu at the file-select screen
and enable **System → Skip new-game intro** before starting a new file.

## Features

- Native Windows x64 launcher with automatic updates and release notes.
- Crisp integer Window Scale (1x–6x) over native 1x GBA pixel art, plus custom Samus sprite packs (`MFS1` 1x and `MFS2` 2x–4x with automatic 1x downsampling).
- True 16:9 widescreen for USA, Debug and verified MARS/Randovania ROMs. Extra room pixels are rendered from the live room maps; the native center is never stretched. Edge sprites stay active into the margins, and beam shots/missiles are no longer retired at the native screen edge.
- Frame interpolation at 90/120/144/165/240 Hz or the display refresh rate. The GBA game still runs at
  59.7275 Hz; only the presentation rate changes.
- Borderless fullscreen (Alt+Enter), LCD screen models (Raw, Unlit,
  Frontlit, Backlit, Classic).
- Keyboard and any SDL controller. All connected pads work at once and can be
  hot-plugged; d-pad and left stick move, bumpers and triggers are L/R.
- In-game settings menu (Esc, Guide/Home, or right-stick click) for display,
  graphics, audio, save states and controller layout, usable with a pad.
- Controller remapping and A/B swap through `gamepad.ini`.
- **Custom Music/SFX:** the **Custom Music/SFX** button under Controller
  Settings lists the game's songs and sound effects in two tabs, grouped into
  categories (Sector Music, Boss Music, Ambience, Jingles & Fanfares, Samus,
  Weapons & Explosions, Enemies & Creatures, Voice Announcements and more) with
  a category filter and name/`#id` search. Each row can load an OGG Vorbis
  (`.ogg`) or MP3 (`.mp3`) replacement, preview the replacement or the original sound, and clear
  the replacement. Replacements loop when the original loops and play once when
  it does not. Mappings persist in `music.ini` (keys are sound ids: 0-99 songs,
  100-744 sound effects); only the replaced sound is muted, everything else
  plays normally. Netplay sessions always use the cartridge audio.
- **Custom Sprites:** the **Custom Sprites** button under Custom Music/SFX installs
  an `MFS1`/`MFS2`/`MFS3` Samus pack or builds one from a 1x-4x tile atlas and
  `palettes.txt` for the Fusion, Varia, Gravity and SA-X suits. It can decode
  the current ROM into an editable 2x atlas with a tile guide. The pack is
  stored as `samus.mfs` beside the EXE and applies on the next PLAY. See
  `docs/SAMUS_SKIN_FORMAT.md` for the format and manifest workflow.
- **Roaming SA-X** (ROM **Options** in the launcher, off by default): the
  SA-X wanders the station and can turn up in random rooms, with its
  appearance theme when you walk in. Once it spots you it chases you from room
  to room through doors; get far enough ahead or put a couple of rooms between
  you to lose it. It never appears on its own in boss, save, recharge or
  Navigation rooms but can follow you into them (your ship's docking bay is
  always safe). On the retail game it only starts after the elevator
  cutscene where the SA-X first appears. Once you have the Wave Beam you can
  fight it like the SA-X boss: charged shots (even with the Ice Beam) and
  Screw Attack or Speed Booster contact hurt it. Beat it and it turns into its
  core-X and flies off; after nine kills on a save file it stops hunting you.
  Made for randomizer runs; single player only.
- **Fast save loading** (ROM **Options**, off by default): after loading a
  file or starting a new game, Samus skips the save-load glow, the ship's
  beam-down and the facing-the-screen pause; your first button press takes
  control. Single player only.
- Save states: F1–F9 load, Shift+F1–F9 save, or slots 1–9 from the menu.
- Normal battery saves at `saves/metroid_fusion_usa.sav`.
- Two- to four-player campaign co-op through uwucammie.com.
- Open-source GBA BIOS included, so no retail BIOS dump is needed.

## Controls

| GBA | Keyboard |
| --- | --- |
| D-pad | Arrow keys |
| A / jump | X |
| B / shoot | Z |
| Start | Enter |
| Select | Right Shift |
| L | C |
| R | V |

| GBA | Controller |
| --- | --- |
| D-pad | D-pad or left stick |
| A / jump | A (bottom face button) |
| B / shoot | B (right face button) |
| Start / Select | Start / Back |
| L / R | LB / RB or LT / RT |
| Settings menu | Guide/Home or right-stick click |

In the launcher, select your controller and open **Configure** to map
buttons, sticks or triggers. The mapping applies to all connected pads.
The in-game Controls menu swaps the default A/B layout. Advanced mappings
such as `b = b, x` can go in `gamepad.ini` next to the exe.

Press **F** or enable **Show FPS** in the in-game Display menu. **Game**
counts real frames and **Display** includes any interpolated frames.

## Online

Choose **NETPLAY** in the launcher, sign in with uwucammie in the browser, then
host or join a room for two to four players. The host picks the room size; at
least two players must join and everyone must be ready before the host starts.
The match uses a UDP relay on the VPS, so no port forwarding is needed. Every
player needs the same launcher build and the same ROM. The host selects the
starting file. Each player controls their own character and camera. When
players enter the same room, they see each other and can damage the same
enemies. Story events, security clearance, explored map tiles, permanent
blocks, abilities and tank pickups are shared across rooms.

Use **Browse For ROM** to select a supported USA randomizer seed. MARS and
Randovania ROMs using the MARS 0.18.1 patch layout show **Randomizer ROM ·
Multiplayer available**. Every player should select the same patched file.
Each seed gets a separate shared campaign in `netplay/campaign-<ROM SHA-1>.paired`.
[Randovania Fusion](https://randovania.org/games/fusion/)

Open the pause map to see your teammates' numbered markers. Arrows point
toward them when their tiles are outside the map viewport. While they are in
another area, the map shows its name. Nearby teammates appear on the HUD minimap.

Any player can save at a save station. Shift+F1 saves the whole team and
leaves. The host's launcher resumes its shared campaign automatically the
next time it hosts. All players return to their saved positions, including
when they were in different rooms. The team checkpoint is stored at
`netplay/campaign.paired` on the host and is separate from solo saves.
The full campaign has not been tested end to end.

The site-side lobby and relay code is in [`server/mf_online.py`](server/mf_online.py)
and is mounted by the uwucammie site.

## Preparing the source

Follow the [framework setup instructions](docs/FRAMEWORK_PINS.md#preparing-a-fresh-clone) before building on Windows or Linux.

## Building the Windows release

The build is a MinGW-w64 cross-build with SDL2. It was tested with GCC 16.2.0
and SDL2 2.32.10. The private toolchain used here lives under
`/tmp/opencode/toolchain`; see [`packaging/BUILD_WINDOWS.md`](packaging/BUILD_WINDOWS.md)
for the package recipe.

```bash
TOOLCHAIN_ROOT=/path/to/mingw/root/usr \
SDL2_ROOT=/path/to/SDL2/x86_64-w64-mingw32 \
./tools/build_windows.sh
```

The build takes its sources from the framework and launcher checkouts.
Cartridge and BIOS files are loaded when playing. The script stages
`dist/windows/` and writes
`dist/MetroidFusionPC-windows-x64.zip` plus `dist/SHA256SUMS.txt`.

`dist/MetroidFusionPC-windows-x64.zip` is a **local development artifact**, not
the public download. Only the versioned ZIP produced by `tools/make_release.py`
is uploaded to the site.

`build/`, `dist/`, `.deps/` and `refs/` are gitignored.

## Linux development build

The Linux build is only a development tool for this Windows release. It needs
CMake, Ninja, SDL2, OpenGL, libcurl, FreeType and HarfBuzz.

```bash
cmake -S . -B build/host -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGBARECOMP_TOMLPP_INCLUDE_DIR="$PWD/.deps/tomlplusplus"
cmake --build build/host -j"$(nproc)"
./build/host/MetroidFusionRecomp --config game.toml
```

## Tested status

Boot, intro, title, New Game and the first navigation room are verified. A
scripted 19,000-frame run reaches the first navigation-room message. The
Windows build was run under Wine for single-player, high-resolution and
two- and four-player netplay (identical paired checkpoints for every seat).
The full campaign has not been played through. See
[docs/COMPATIBILITY.md](docs/COMPATIBILITY.md).

## Credits

- GBARecomp by mstan, used under the PolyForm Noncommercial 1.0.0 license.
- recomp-ui, Dear ImGui, SDL2, toml++.
- [metroidret/mf](https://github.com/metroidret/mf) for function names and
  research metadata (MIT). No decomp implementation is linked.
- The open-source GBA BIOS replacement follows the VBA-M/Normmatt lineage and is
  distributed as a separate GPLv2 file.
- SA-X sprites by TheMa-X (the roaming SA-X's built-in sprite pack).
- The Metroid Fusion game itself is Nintendo's.

See [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) and the `licenses/`
folder in the release.
