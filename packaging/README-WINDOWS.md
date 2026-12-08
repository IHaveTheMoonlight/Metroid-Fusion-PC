Metroid Fusion PC
=================

A Windows launcher for your own Metroid Fusion Game Boy Advance ROM.

Version 1.3.17
Windows 10 or 11, 64-bit.


Quick start
-----------

1. Extract this folder somewhere you can write to.
2. Put your own Metroid Fusion (USA) ROM next to MetroidFusionPC.exe,
   named "Metroid Fusion (USA).gba". You can also pick it in the launcher.
3. Run MetroidFusionPC.exe and press Play.

Bring your own ROM. The launcher includes an open-source GBA BIOS.

ROM SHA-1: ca33f4348c2c05dd330d37b97e2c5a69531dfe87

For a debug build or modified ROM, use Browse For ROM. The launcher runs
the selected file in compatibility mode for solo play.
Each alternate ROM has separate save files in saves/compatibility/.

Custom Samus sprites
--------------------

Open Controller Settings, then press Custom Sprites (under Custom Music/SFX).

- Browse pack... installs an MFS1, MFS2 or MFS3 samus.mfs pack. The previous
  pack is kept as samus.mfs.bak.
- Atlas from ROM... decodes the current ROM into an editable 2x samus.bmp,
  writes palettes.txt with the Fusion, Varia, Gravity and SA-X banks, and
  writes tiles.txt with the tile-range guide.
- Create blank atlas... starts from a magenta sheet instead.
- Build samus.mfs compiles a 1x-4x BMP/PNG/JPEG atlas plus palettes.txt.
- Remove pack restores the ROM's art (and keeps a backup).

Magenta pixels/tiles keep the cartridge art; other pixels must be grayscale
palette indices (n * 17 for n = 0..15). Index 0 is transparent. The clean
per-frame sheets and swatches in samus_sprites are art references; full-body
PNG sheets need a frames.json manifest. The CLI builder is in tools\samus
(use --frames for full-body MFS3 sprites). Packs apply on the next PLAY and
are shared with your room when you ready up.


Controls
--------

Keyboard: arrows move, X = A/jump, Z = B/shoot, Enter = Start,
Right Shift = Select, C = L, V = R.

Controllers work without setup: Xbox, PlayStation, Switch Pro, 8BitDo and
any other pad SDL recognizes. Every connected pad works at once, and pads can
be plugged in or removed while playing.

  A / B            bottom / right face button (Cross / Circle on PlayStation)
  D-pad or stick   move
  LB / RB or LT / RT   L / R
  Start / Back     Start / Select

The launcher works with a controller too: press any button to highlight PLAY,
then A. Select your controller and open Configure to remap buttons, sticks
or triggers. Select a binding and press Backspace to clear it. Reset to
Defaults restores the pad bindings. The mapping applies to all connected pads.


In-game menu
------------

Press Esc, the controller's Home/Guide button, or click the right stick to
open the settings menu. Move with the d-pad or left stick, A to change a
setting, B to go back. It has:

  Display    fullscreen, window size, Show FPS (also toggled with F)
  Graphics   smoothing, screen model, frame interpolation
  Audio      sound on/off, volume
  System     save and load state (9 slots), Skip new-game intro
  Controls   swap A/B to Nintendo positions

Display, graphics, audio and controller layout changes apply immediately and
are kept between sessions. Show FPS displays real game frames and total
displayed frames, including interpolation.

For multiple buttons per action or to change the menu shortcut, edit
gamepad.ini next to the exe:

  [gamepad]
  layout = standard          (or swapped)
  b = b, x                   (B on both the right and left face buttons)
  menu = guide, rightstick   (buttons that open the in-game menu)

Values are SDL controller names: a, b, x, y, back, start, guide, leftstick,
rightstick, leftshoulder, rightshoulder, dpup, dpdown, dpleft, dpright,
leftx-, leftx+, lefty-, lefty+, lefttrigger, righttrigger. "none" unbinds.


Display
-------

The launcher's Settings page and the in-game menu both offer:

  Fullscreen           Off or Borderless (Alt+Enter toggles it in game)
  Window scale         1x–6x integer window sizing over crisp native 1x GBA pixels
  Widescreen           Off or 16:9 (authentic extra room pixels, no stretching)
  Frame interpolation  Off, 90, 120, 144, 165 or 240 Hz (launcher also
                       offers "Display refresh")
  Screen model         Raw, Unlit, Frontlit, Backlit or Classic GBA LCD colors

Fullscreen is always borderless: it uses your desktop resolution and
alt-tabs instantly.

The game itself still runs at the GBA's 59.7275 Hz. Frame interpolation only
changes how often the finished frame is presented; it does not speed up or
slow down gameplay. Widescreen reads the live room maps to draw 22
extra pixels on each side of the native 240-pixel center; unsupported scenes
and unverified ROM layouts use black side margins.

Nine save states are available with F1-F9 to load and Shift+F1-F9 to save.
The normal battery save is at saves\metroid_fusion_usa.sav.


Online
------

Choose NETPLAY in the launcher, sign in with uwucammie in the browser, then
host or join a room for two to four players. The host picks the room size; at
least two players must join and everyone must be ready before the host starts.
Every player needs this build and the same ROM. Use the original USA ROM,
a compatible USA debug ROM or a supported MARS / Randovania seed. Select the patched file with
Browse For ROM. The launcher identifies supported randomizer ROMs and keeps a
separate shared campaign for each seed.
The host chooses the starting file. Each player moves independently and
can take different doors. In the same room, you can see your teammates,
their shots, and the enemies you fight together. Story progress, security
clearance, map exploration, permanent blocks, abilities and tank pickups
are shared.

The pause map shows your teammates' player numbers and points toward them
when their tiles are off screen. If they are in another area, it shows the
area's name. Nearby teammates also appear on the HUD minimap.

Any player can use a save station. Shift+F1 saves the whole team and leaves.
The same host resumes the team's saved positions when starting a new lobby.
The shared checkpoint is netplay\campaign.paired on the host. Solo saves are
separate. The full campaign has not been tested end to end.


Files
-----

MetroidFusionPC.exe    the launcher and GBA runtime
SDL2.dll               SDL2 runtime
assets\                launcher art and fonts
bios\open_gba_bios.bin open-source GBA BIOS
game.toml              ROM/BIOS identity and defaults
saves\                 battery saves
README.txt             this file
LICENSE                license summary
THIRD_PARTY_NOTICES.md component attribution
licenses\              full license texts


Troubleshooting
---------------

- "ROM not recognized" appears: check that the file has a valid GBA
  cartridge header and fits in 32 MiB.
- The controller does nothing: check that Steam Input or another remapper is
  not holding the pad exclusively. Plugging it in again while the game runs
  is fine.
- The Guide/Home button does not open the menu: Steam or the Xbox Game Bar
  may be using it. Click the right stick instead.
- Online says sign-in failed: make sure uwucammie.com is reachable and try
  again from the launcher. The sign-in code expires after ten minutes.
- The game is too slow: set Frame interpolation to Off. New installs already
  default to native 1x rendering with interpolation off.


Credits and license
-------------------

Built with GBARecomp by mstan, recomp-ui, SDL2 and Dear ImGui. Symbol names
and research from the metroidret/mf decompilation. The included BIOS
replacement follows the VBA-M/Normmatt open-source BIOS lineage.

GBARecomp is used under the PolyForm Noncommercial 1.0.0 license. See
LICENSE and the licenses folder.

Unofficial fan project. Metroid and Metroid Fusion are trademarks of
Nintendo. This project is not affiliated with or endorsed by Nintendo.
No game ROM is included or distributed.
