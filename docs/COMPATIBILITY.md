# Compatibility and tested status

**Metroid Fusion PC — Windows x64**
Last updated: 2026-11-27

## ROM-loading release 1.3.0

The Windows launcher loads the player's cartridge and the bundled open BIOS
at runtime. It boots the USA ROM, the supplied Fusion Debug and Arachnus
Hornoad Hatch builds, and a MARS randomizer seed under Wine. A scripted
19,000-frame USA run reproduced the final frame and SRAM from 1.2.20.

The Windows updater upgraded 1.2.26 in place under Wine, preserving the ROM
and BIOS paths and the test save. The new runtime resumed a 1.2.26
four-player randomizer campaign and produced matching checkpoints for all
four seats. Two-player relay tests completed on Linux and Wine with matching
checkpoints under variable latency and packet loss.

The results below describe the native and hybrid builds before 1.3.0.

## Tested path

| Area | Status | Evidence / notes |
| --- | --- | --- |
| Boot / BIOS | **Pass** | Open BIOS SHA-1 `598c0b2c6c5d15bbba218773574c9e7856d141f3`, statically recompiled. Headless 600-frame run exits 0. |
| Intro / title | **Pass** | 1,200-frame headless run and 19,000-frame scripted run reach the title and New Game. |
| First navigation room | **Pass** | `tests/new-game-input.csv` (553 events) reaches the first navigation-room message. Final PC `0x000003e4`, 0 unmapped, 0 unhandled I/O. |
| Windows build | **Pass** | `MetroidFusionPC.exe` runs under Wine 11.22 with SDL2 2.32.10. Single-player 600 frames exit 0. |
| Installed package | **Pass** | Clean ZIP extracted to `~/Documents/games/Metroid Fusion PC`; game starts from the installed folder and finds the bundled BIOS and local ROM. |
| Launcher | **Pass (offscreen)** | Runs with SDL's dummy/offscreen video and audio under Wine; ROM verified, box-art slot now uses the default launcher art (no custom cover). |
| High resolution | **Pass** | 4x Scale4x path captured at 960x640 under Wine. 1x–4x selectable in the launcher. |
| Frame interpolation | **Pass** | 300 guest frames take the same 5.4 s wall time with interpolation off or at 120 Hz; guest speed is unchanged. Interpolated presents run on the game thread while the pacer waits. |
| Controllers | **Implemented** | SDL standard mapping for d-pad, A/B, Start/Select, L/R, plus left-stick movement and analog triggers. Standard Xbox/PlayStation/Switch Pro pads are expected; a physical pad was not available for an automated test. |
| Save states | **Implemented** | Nine slots, F1–F9 load / Shift+F1–F9 save. Basic runs are clean; long-session state coverage is not exhaustive. |
| Netplay, direct | **Pass** | Two Windows builds under Wine, 600 ticks, delay-sync/rollback; both report `netplay agreed tick=600` and identical 1,337,220-byte paired checkpoints. |
| Netplay through relay | **Pass** | Two-, three- and four-player Linux engine instances through the site's `mf_online` relay module, 300 ticks each, identical paired files. Four Windows builds under Wine also completed a 120-tick four-seat match with identical 1,753,062-byte checkpoints. Mixed native/16:9 peers and four-seat 16:9 matches also produced identical checkpoints. |
| Widescreen | **Pass** | Fixed 284×160 and adaptive views up to 304px for USA, one-byte Debug and verified MARS layouts, and USA-based hacks whose render path matches stock (ROM-pointer literals masked). Native mode is byte-identical and guest state is unchanged; wide mode intentionally relocates validated HUD OAM. BG3's stock priority-3 back layer is authenticated. Ordinary OBJ margins bypass Fusion's native WINOUT only for sprites crossing a native edge. Room transitions rebuild margins every frame from live guest state, covering fade-out, door tunnel and fade-in without stale maps or black side bars. Water/fog BG0 hardware rings wrap immediately. Menus and unknown layouts pillarbox. Mixed native/adaptive relay checkpoints are identical. |
| Online auth / lobby | **Implemented** | uwucammie device-code endpoints, `/api/mf/auth`, room create/join/ready/start/leave and UDP relay are deployed. The relay UDP range answered an external packet on the VPS. A full real-account sign-in still needs a player account. |
| Full game | **Not tested** | No complete route through all sectors, bosses and the ending. |
| Audio | **Implemented** | The mixer and sound code are native. The former door/pause pop was HLE BIOS calls coalescing the sound driver's DMA2 IRQs; IRQs are now delivered during long HLE SWIs. A scripted sweep of 19 room loads plus pause cycles shows no sound-DMA counter drift and no corrupted FIFO B frames (162 before). Host output is unfiltered again. Long-session music and every SFX are still not exhaustively tested. |
| Pause menu Quit | **Pass** | On the stock USA image (and byte-compatible Debug/padded images) Sleep is replaced by Quit through a gated, all-or-nothing data patch applied after identity hashing. Solo Yes exits with the normal save flush; No/B/L/R are unchanged. Co-op Yes maps to Save and leave and was checked for both seats, through a lagged relay with 436 rollback frames, and on resume. MARS is byte-identical and keeps Warp. Hacks of the USA ROM get it when the prompt's code is stock: the English Sleep messages, the per-language pointers and the OBJ sheet are followed through the game's pointers (Special Edition and the 32 MiB TX-267 both pass), and a restyled SLEEP button keeps its picture. Players already frozen by the old Sleep in a saved co-op campaign stay frozen. |

## Performance

- Headless: 3,600 frames in ~4.6 s on the development machine (~784 fps), peak
  RSS ~45 MiB.
- Windowed: 300 frames in ~5.4 s at the 59.7275 Hz pacer, with or without
  120 Hz interpolation.
- New installs default to 1x internal resolution and interpolation off.
  Higher resolution and 90/120/144/165/240 Hz are opt-in in the launcher.

## Static coverage

- Native: IWRAM IRQ dispatcher, software mixers A/B/C, cutscene HBlank handler,
  and the native `SramCheck` hook.
- Remaining interpreter bridges in the 600-frame run: three one-off stack-copy
  PCs (`0x03007D60`, `0x03007D64`, `0x03007D7C`), caused by `SramCheck`'s
  stack-resident copy. They are not per-frame.
- 600-frame interpreted instructions dropped from ~6.97 M before the coverage
  work to ~229 K after.

## Known limitations

- The original USA ROM and randomizer seeds using the MARS 0.18.1 USA patch
  layout support campaign co-op, as do USA-based romhacks that keep the stock
  save-slot table and header (retail progress sharing; Special Edition and
  TX-267 loopback sessions stay in sync). Other recognized GBA ROMs use solo hybrid mode.
- Hacks of the Japanese ROM (game code AMTJ) run in solo hybrid mode with
  every Fusion option off except the Debug menu cheat (the options are written
  against the USA code). The launcher still letters itself in their font.
- Full-game compatibility is unknown. Later rooms, bosses, transitions and the
  ending are untested. The fog/HUD fixes are qualified with real ROM assets and
  synthetic live-memory/PPU fixtures; no complete gameplay save was available
  for a visual full-route capture.
- The pause/map screen and other full-screen menus stay pillarboxed by design.
  A few rooms contain their own black border or padding art at the camera limits;
  those pixels are part of the original room and are not replaced by mirrored
  filler.
- Netplay seats two to four players, link-cable only. No Wireless Adapter,
  single-pak or spectator support.
- The online relay and lobby are hosted on one VPS. A site restart invalidates
  in-memory lobby tokens; the launcher re-authenticates from the stored
  uwucammie session on the next request.
- No Linux/macOS/ARM release is provided. The Linux build in this tree is a
  development tool.
- The game ROM is user-supplied. No Nintendo ROM or retail BIOS is included.
  The bundled `bios/open_gba_bios.bin` is the open-source replacement,
  distributed as a separate GPLv2 file.

## Reproducing the tests

The input replay is a CSV of frame number and active-low GBA key mask, for
example `tests/new-game-input.csv`. Netplay tests use the direct
`--netplay-bind/--netplay-peer` path with SDL's dummy drivers and volume 0.
The relay test is `server/e2e_relay_test.py` against the local `mf_online`
module. Use `--broadband` for a lighter path with 1% packet loss or
`--variable` for sharp latency swings and loss bursts in both directions.
With `--measure-gaps`, it reports actual frame gaps for each player and
checks that real game frames are consecutive. Add `--max-gap-ms` to make
the test fail when either client exceeds a frame-gap budget.

For a source build, see [README.md](../README.md).
