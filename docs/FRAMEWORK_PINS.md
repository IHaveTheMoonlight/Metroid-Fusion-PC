# Framework pins

The game is built against these upstream checkouts. They are development
dependencies and are intentionally not committed into this repository.

| Component | Repository | Commit |
| --- | --- | --- |
| GBARecomp | https://github.com/mstan/gbarecomp | `e3c834d399b66f5a823c2f0f9d878b62dc05d25a` |
| recomp-ui | https://github.com/mstan/recomp-ui | `6374aae201b930c97425718249f5d39b2275ca13` |
| toml++ | https://github.com/marzer/tomlplusplus | `30172438cee64926dc41fdd9c11fb3ba5b2ba9de` |
| Metroid Fusion decomp metadata | https://github.com/metroidret/mf | `419e87c1c82515b05820caca009ef9ca5e8664b0` |

## Preparing a fresh clone

Run these commands once from the project root before building.

```bash
git clone https://github.com/mstan/gbarecomp.git gbarecomp
git -C gbarecomp checkout --detach e3c834d399b66f5a823c2f0f9d878b62dc05d25a
git -C gbarecomp submodule update --init external/arm-recomp-core external/rbengine external/recomp-net
git clone https://github.com/mstan/recomp-ui.git recomp-ui
git -C recomp-ui checkout --detach 6374aae201b930c97425718249f5d39b2275ca13
git -C gbarecomp apply "$PWD/patches/gbarecomp.patch"
git -C recomp-ui apply "$PWD/patches/recomp-ui.patch"
git -C gbarecomp/external/arm-recomp-core apply "$PWD/patches/arm-recomp-core.patch"
git -C gbarecomp/external/rbengine apply "$PWD/patches/rbengine.patch"
git -C gbarecomp/external/recomp-net apply "$PWD/patches/recomp-net.patch"
git clone https://github.com/marzer/tomlplusplus.git .deps/tomlplusplus
git -C .deps/tomlplusplus checkout --detach 30172438cee64926dc41fdd9c11fb3ba5b2ba9de
```

## Framework history

Both framework checkouts carry small local build/integration patches for this
port (the call-return frame fix and Windows launcher seams in GBARecomp, and the
uwucammie account text in recomp-ui). Those patches are part of the release
tree's source history and are not upstream.

The 1.2.7 release adds GBARecomp local commit `b8de2a7` (two-to-four-player
netplay seats) on top of the pinned upstream checkout. The 1.2.9 release adds
local commit `691dc5a` (widescreen netplay composition and fail-closed wide
snapshot restore). The 1.2.10 release adds GBARecomp local commit `90515f5`
(live SDL logical-layout reset) and recomp-ui local commit `0f63bd1` (launcher
widescreen row). The 1.2.11 release adds GBARecomp local commit `85fc3eb`
(stable adaptive netplay presentation, OBJ margin policy and explicit co-op
clip state). The 1.2.12 release adds GBARecomp local commit `ef270a8` (cull
wholly off-screen OBJ slivers in wide margins). The 1.2.13 release adds GBARecomp
local commit `d8c4211` (crop relocated HUD sprites to native columns), plus
game-local commit `2bcbad1` for BG3 back-layer authentication and opt-in,
default-off development TCP commands. The 1.2.14 release adds GBARecomp local
commit `7201ac6` (host-only DAC slew limiting), and 1.2.15 adds `1c5ef3f`
(post-resampler discontinuity guard). The 1.2.16 release adds `9947e2c`
(deliver IRQs during long HLE BIOS calls, reverting both slew limiters), and
1.2.17 adds `7aa5b03` (in-place guest ROM patch and game-requested exit seams).
1.2.18 includes GBARecomp through `bd01393` (foreground frame pacing during
rollback and cheaper hybrid execution) and recomp-net `5517af9` (input and
shared-state retransmission). 1.2.19 adds GBARecomp commit `3ad0119` for
shared-menu rollback and interpolation pacing. 1.2.20 includes GBARecomp
through `b280419` for adaptive co-op pacing, reduced rollback work, and
cheaper hybrid instruction dispatch. The build uses the local framework
working trees. See `dist/release/1.2.20/latest.json` for the shipped file hashes.
1.2.21 includes GBARecomp through `0359e94` for cheaper interpreter dispatch,
display timing, and sprite rendering. See `dist/release/1.2.21/latest.json`
for the shipped file hashes.
1.2.22 includes GBARecomp through `0c49467` for cheaper interpreter register
transfers and steadier frame recovery after co-op CPU hitches. The build uses
the local framework working trees. See `dist/release/1.2.22/latest.json` for
the shipped file hashes.
1.2.23 includes GBARecomp through `dad10c4` for a smaller rollback history,
fewer corrections when peer inputs arrive at different times, and reliable
Save and Leave during rollback. See `dist/release/1.2.23/latest.json` for the
shipped file hashes.
1.2.24 includes GBARecomp through `6184b73` for cheaper widescreen rendering,
reusable rollback buffers, and more time for local frames during replay. The
build uses the local framework working trees. See
`dist/release/1.2.24/latest.json` for the shipped file hashes.
1.2.25 includes GBARecomp through `2d09b48` and recomp-net through `cc9816b`.
These changes reduce scanline and memory timing costs, enable verified RAM
execution in hybrid co-op, and recover missing inputs that fall outside the
recent retransmission window. The build uses the local framework working
trees. See `dist/release/1.2.25/latest.json` for the shipped file hashes.
1.2.26 includes GBARecomp through `b3f6b1b` for cheaper scanline compositing,
more scheduler headroom during rollback, closer co-op startup alignment, and
confirmed-only replay after the final visible Save and Leave frame. The build
uses the local framework working trees. See `dist/release/1.2.26/latest.json`
for the shipped file hashes.

1.3.3 includes recomp-ui commit `a6732d8` for two- to four-player GBA lobbies.
1.3.4 adds the Custom Sprites launcher surface and the matching `RecompLauncherCSprites` seam fields in the local GBARecomp/recomp-ui working trees.
