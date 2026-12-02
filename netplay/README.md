# netplay prototype

Standalone research/prototype artifacts for Metroid Fusion link-cable netplay
over a single-port UDP relay. Nothing here is part of the game build except the
documented contracts; no core game file is modified by this directory.

- **`PROTOCOL.md`** — the important one. Endpoint rules, why a transparent
  relay works, the lobby/server JSON API, exact launch arguments/fields, and
  verification results.
- `relay.py` — one UDP socket per room, learns two clients, forwards between
  them, optional recomp-net session-id filter, local HTTP room API.
- `relay_selftest.py` — raw-UDP contract test (31 checks).
- `session_probe.c` + `CMakeLists.txt` — two-process recomp-net session probe.
  Builds recomp-net standalone; does not touch the game build.
- `session_relay_test.py` — runs two `session_probe` processes through the
  relay, including a 1 MiB STATE_BEGIN/CHUNK/ACK transfer (the launch barrier).
- `game_loopback_test.py` — two real `MetroidFusionRecomp` instances with SDL
  dummy video/audio through the relay; verifies matching paired archives.

Quick start:

```sh
# relay contract
python3 netplay/relay_selftest.py

# recomp-net protocol through the relay
cmake -S netplay -B netplay/build -G Ninja
cmake --build netplay/build
python3 netplay/session_relay_test.py

# two real game instances (needs a netplay-enabled build and the ROM/BIOS)
python3 netplay/game_loopback_test.py            # delay-sync mode
python3 netplay/game_loopback_test.py --rollback # rollback mode
```

All test scripts create their own relay and room; none contact an external
server.
