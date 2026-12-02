# Metroid Fusion link-cable netplay over a UDP relay

Status: working prototype, verified with two real game instances (2026-11-24).
Scope: the launcher → lobby → relay → two game instances path. This document
does not describe the legacy recomp-net WebSocket backend; the game currently
bypasses it (`src/mf_netplay.cpp`, `MF_CUSTOM_NETPLAY`).

---

## 1. Components

```
launcher (recomp-ui)                 uwucammie.com                 relay
  │  RecompLauncherCNetplayCallbacks     │                          │
  ├── /api/game-auth/* ──────────────────►│                          │
  ├── /api/mf/lobby/*  ──────────────────►│  POST /rooms ───────────►│ one UDP socket/room
  │                                       │  DELETE /rooms/{id} ────►│ learns 2 clients
  │  launch fields (bind/peer/session)    │                          │
  ▼                                       │                          │
game instance A (seat 0) ─────────────── UDP ──────────────────────►│
game instance B (seat 1) ─────────────── UDP ──────────────────────►│
```

- **Lobby server** (`uwucammie.com`): accounts, room codes, seats, readiness,
  start/leave, and relay allocation. HTTPS + bearer token.
- **Relay** (`netplay/relay.py`): one public UDP port per room; forwards every
  datagram between the two learned endpoints. No game/JSON parsing except the
  optional recomp-net session-id filter.
- **Game**: `GbaNetplayMatch` / recomp-net delay-sync or rollback session.

The lobby server is **not on the input path**. Once both instances launch, all
game traffic goes peer → relay → peer.

---

## 2. Endpoint rules (the part that decides whether a relay works)

### 2.1 What recomp-net actually does

`rnet_session_start_lan(session, bind_endpoint, peer_endpoint)` calls
`rnet_transport_start_lan`:

1. Parse and resolve `bind_endpoint` (`host:port`, port 0 allowed), create an
   unconnected UDP socket, `SO_REUSEADDR`, 256 KiB receive buffer, bind it.
2. Parse and resolve `peer_endpoint`; **port 0 is rejected**. Store the one
   resolved `sockaddr_in` as `t->peer`.
3. Every send goes to `t->peer`.
4. Every receive is accepted **only if `src == t->peer` exactly**
   (`sockaddr_equal`: family, port, address). Anything else is discarded in a
   loop before the session sees it.
5. If `peer_endpoint` is empty, the transport accepts the first valid decoded
   session packet's source as the peer (`accept_first_peer`); the game's
   launch validation only permits an empty peer for seat 0.

Consequences:

- `peer_endpoint` is not merely "where to send". It is also the only source
  address the transport will listen to.
- A relay is transparent **iff** every relayed datagram arrives from exactly
  the address the peer configured, and the peer configured the relay.
- Therefore **both peers must set `peer_endpoint` to the same relay
  `host:port`**, and the relay must send from the **same socket** it receives
  on. A relay that uses one socket per direction (two ports) is rejected by a
  peer configured for the other port. `tests/link/udp_relay.py` in gbarecomp is
  such a two-hop harness; it works only because each peer is configured for
  its own relay hop.
- No `connect()` is used, so an unconnected UDP socket is fine.
- DNS is resolved once at session start. Do not change the relay's IP mid-match.

### 2.2 Required values

| Launch | `bind_endpoint` | `peer_endpoint` |
|---|---|---|
| Relay, seat 0 (host) | `0.0.0.0:0` (or `0.0.0.0:7777`) | relay `host:port` |
| Relay, seat 1 (guest) | `0.0.0.0:0` (or `0.0.0.0:7778`) | **same** relay `host:port` |
| Direct LAN, seat 0 | `0.0.0.0:7777` | guest's LAN `ip:port`, or empty to learn |
| Direct LAN, seat 1 | `0.0.0.0:7778` | host's LAN `ip:port` |

- Both binds may be `0.0.0.0:0` behind a relay. The relay learns each client
  from its first datagram. recomp-net retransmits HELLO/READY every 100 ms
  while linking, so losing the first datagrams until the second client exists
  is harmless.
- On one machine, direct LAN must use two different local ports. Behind a
  relay, `:0` avoids the question.
- `bind_endpoint` and `peer_endpoint` are validated to 63 characters or less.
- The relay's advertised endpoint must be the address the peers target **and**
  the source address the relay's replies carry. On a multi-homed relay host,
  bind the UDP socket to the advertised public IP (`--bind-host <ip>`), not
  `0.0.0.0`, or the kernel may choose a different source IP.
- If the relay is behind NAT/port-forwarding, the public UDP port must map to
  the same internal port and the source port must be preserved. Do not use a
  port-translating load balancer.
- IPv6 is not used by this pin; use IPv4 (`host:port`).

### 2.3 Why a single-port relay works

The relay binds one UDP socket per room:

```
client A (bind 0.0.0.0:52344) ──► relay 203.0.113.10:39001
client B (bind 0.0.0.0:52813) ──► relay 203.0.113.10:39001
```

- On A's first packet the relay records `A = 198.51.100.7:52344`.
- On B's first packet it records `B = 203.0.113.99:52813`.
- Every A datagram is sent to B **from the relay socket**, source
  `203.0.113.10:39001`.
- B's `t->peer` is `203.0.113.10:39001`, so `sockaddr_equal` accepts it. The
  reverse holds for A.
- The relay does not echo a packet to its sender; it does not answer unknown
  sources. A third endpoint is refused. This makes it neither a loop nor an
  open reflector.
- The optional `session_id` filter reads the recomp-net header
  (`u32 magic` at 0, `u16 type` at 4, `u32 session_id` at 6, little-endian)
  and drops datagrams for another match. This is what keeps a stale rematch
  packet out of a reused relay port. It is a filter, **not authentication**:
  the session id is visible on the wire.

Corroboration inside recomp-net: the library's own lobby-client input-relay
path does exactly this. When a `launch` message carries `relay_endpoint`,
`rnet_lobby_client.c` (`fill_peer_bind_from_join` / `using_server_input_relay`)
sets `bind_hostport = 0.0.0.0:0` and `peer_hostport = relay_endpoint` for every
peer, then calls the ordinary `rnet_session_start_lan`. `netplay/relay.py` is
the self-hosted equivalent of that server-side UDP input relay.

### 2.4 Session-id and handshake requirements

- `session_id` is a nonzero `u32`, identical on both peers, carried in every
  packet header. A mismatch is silently dropped by recomp-net and by the
  relay (when configured). Allocate a **fresh, nonzero** id per match; never
  reuse the previous match's id on a rematch. It only filters packets — it is
  not simulation input and is not part of the startup identity digest.
- The lobby server allocates it (see §4). The CLI requires
  `--netplay-session N`; the launcher passes it in `launch.session_id`.
- HELLO: slot, slot_count, delay. Sent every 100 ms while linking. The guest
  adopts the host's delay from HELLO before RUNNING.
- READY: sent every 100 ms until START. Slot 0 sends START once every occupied
  seat is ready. A late START is retransmitted when slot 0 sees a READY.
- Delay-sync: `wire_tick = sim_tick + D`; INPUT bundles carry the last
  `bundle_redundancy` frames; INPUT_CONFIRM hashes the resolved pad set and
  must agree before admission.
- Rollback: same INPUT plane plus rollback episode packets; still no
  server/relay awareness.
- Startup barrier (after RUNNING): guest uploads its save (MEMCARD), host
  replies with the assembled boot state (BOOT, up to 8 MiB), both agree on a
  probe digest, then controller time starts at 0. This is the largest burst a
  relay will see.
- Startup timeout: 60 s. A peer that starts more than 60 s after its partner
  will fail with "multiplayer startup timed out".
- BYE: best-effort leave; the peer drops immediately instead of waiting for
  silence.

---

## 3. What the game binary accepts today

`src/main.cpp` (netplay-enabled build) creates the launch and parses
`--netplay-*`; the runtime enters `GbaNetplayMatch` instead of single-player.

Wiring requirement (present in this tree, added by the concurrent launcher
work; **not** changed by this prototype):

```cpp
#if defined(GBAGAME_NETPLAY)
options.netplay = gbarecomp::make_gba_netplay_launch(
    "metroid-fusion-usa", GBARECOMP_NETPLAY_BUILD_ID, "<rom sha256>");
gbarecomp::parse_gba_netplay_arguments(args, *options.netplay);
#endif
```

plus `target_link_libraries(... gbarecomp_netplay)` and compiling `main.cpp`
with `GBAGAME_NETPLAY=1`, and `-DGBARECOMP_NETPLAY=ON` for the framework.
Without that wiring the binary has no `--netplay-*` options at all.

### 3.1 CLI

```
--netplay-bind  HOST:PORT     local bind; port 0 allowed
--netplay-peer  HOST:PORT     peer or relay; port 0 rejected
--netplay-seat  0|1           0 = host/slot 0, 1 = guest/slot 1
--netplay-session N           nonzero u32, identical on both peers
--netplay-delay N             2..20 (default 6)
--netplay-delay-sync          disable rollback (delay-sync only)
--netplay-device cable|wireless
--netplay-view native|16:9|21:9|32:9|adaptive
--netplay-resume FILE         resume an agreed paired checkpoint
--netplay-checkpoint FILE     where to write the agreed pair
```

Parser rules (all validated before any runtime startup):

- All four of `--netplay-bind`, `--netplay-peer`, `--netplay-seat`,
  `--netplay-session` must be present, **including for seat 0**. A direct-LAN
  host that wants first-packet learning must pass `--netplay-peer ""`.
- `--netplay-session 0` is rejected.
- `--netplay-delay` outside 2..20 is rejected.
- `prediction` has no CLI flag; it stays at the default 6. The launcher path
  may set 6..16, but both peers must use the same value.
- `--frames N` (ordinary runtime option) is the agreed finish tick in netplay
  mode. Both peers must pass the same N; it is part of the startup identity.
  Leave it out in production (0 = run until the player quits).
- The build identity and content SHA-256 are baked into the executable. Two
  builds that differ in native code, ROM, BIOS, save hardware or this identity
  refuse to start (anti-desync), even if the display name says otherwise.

### 3.2 Production launch (host, seat 0)

```
MetroidFusionRecomp \
  --rom  "/path/Metroid Fusion (USA).gba" \
  --bios "/path/open_gba_bios.bin" \
  --save "/path/saves/host.sav" \
  --netplay-bind    0.0.0.0:7777 \
  --netplay-peer    relay.uwucammie.com:39001 \
  --netplay-seat    0 \
  --netplay-session 3087007745 \
  --netplay-delay   6
```

### 3.3 Production launch (guest, seat 1)

```
MetroidFusionRecomp \
  --rom  "/path/Metroid Fusion (USA).gba" \
  --bios "/path/open_gba_bios.bin" \
  --save "/path/saves/guest.sav" \
  --netplay-bind    0.0.0.0:7778 \
  --netplay-peer    relay.uwucammie.com:39001 \
  --netplay-seat    1 \
  --netplay-session 3087007745 \
  --netplay-delay   6
```

- Both players need their own cartridge save path; each uploads their own save
  at startup and receives the assembled state.
- **Give each instance a distinct `--netplay-checkpoint`.** The default is
  `<exe-dir>/netplay/session-<id>.paired`, which two instances on one machine
  would write concurrently. On separate PCs the default is fine.
- Rollback is on by default (`prediction` = 6). Add `--netplay-delay-sync` to
  both sides if you want delay-sync only. Never mix modes: rollback,
  prediction, delay, force_turn and the finish tick are all in the startup
  identity.
- The netplay runner always creates a window. For headless CI the verified
  combination is `SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy` (the software
  renderer is selected automatically).

### 3.4 Launcher struct fields

`RecompLauncherCNetplayLaunch` (filled by the backend's `fill_launch`):

| Field | Value for a relay match |
|---|---|
| `enabled` | 1 |
| `local_slot` | 0 host / 1 guest |
| `bind_hostport` | local bind, e.g. `0.0.0.0:7777` / `0.0.0.0:7778` |
| `peer_hostport` | relay `host:port` (both seats) |
| `session_id` | nonzero u32 from the lobby |
| `input_delay` | 6 (2..20, both sides equal) |
| `input_prediction` | 6 (6..16, both sides equal) |
| `rollback` | 1 (or 0 for delay-sync) |
| `force_turn` | 0 |
| `force_input_relay` | 0 (informational; the relay is not the WS backend's) |
| `max_slots` | 2 |
| `player_count` | 2 when starting |
| `occupied_mask` | 3 |
| `slot_port_valid` | 1 |
| `slot_port[0..1]` | `{0, 1}` |
| `is_spectator`, `host_spectates`, `lobby_kind` | 0 |

`accept_netplay` rejects anything else (this build is exactly two consoles).
It maps the above to `GbaNetplayLaunch`: `local_seat`, `bind_endpoint`,
`peer_endpoint`, `session_id`, `input_delay`, `prediction`, `rollback`,
`force_turn`, `seat_machine[2] = slot_port[2]`.

---

## 4. Lobby/server API (implemented by `src/mf_netplay.cpp`)

Base: `https://uwucammie.com/api` (override with `MF_API_BASE`).
Project key: `metroid-fusion`. Client version: `1.0.0`.
All lobby calls: `Authorization: Bearer <token>`, JSON. The client sends
`Origin: https://uwucammie.com`.

### 4.1 Sign-in

| Method | Path | Body | Response |
|---|---|---|---|
| POST | `/game-auth/start` | `{"project":"metroid-fusion","version":"1.0.0"}` | `{"device_id","device_secret","user_code","verification_uri","interval"}` |
| POST | `/game-auth/poll` | `{"device_id","device_secret"}` | `{"status":"pending"}` or `{"status":"approved","session_id","session_secret","name","account_id"}`; 401 if expired |
| POST | `/mf/auth` | `{"project":"metroid-fusion","session_id","session_secret"}` | `{"token","expires","name","account_id"}` |

The token is cached in `<exe-dir>/online.json` with the session/secret until
`expires`. The store is per executable directory, so an install signs in once.

### 4.2 Lobby calls

| Method | Path | Body | Response used by the client |
|---|---|---|---|
| GET | `/mf/lobby/list` | — | `{"rooms":[{"code","name","players","max_slots"}]}` |
| POST | `/mf/lobby/create` | `{"name","max_slots":2,"bind","version"}` | `{"code","relay","session_id","seat":0}` |
| POST | `/mf/lobby/join` | `{"code","name","bind","version"}` | `{"code","relay","session_id","seat":1}` |
| GET | `/mf/lobby/room?code=CODE` | — | `{"started","relay","session_id","members":[{"seat","name","account","ready","host"}]}` |
| POST | `/mf/lobby/ready` | `{"code","ready":true|false}` | 2xx |
| POST | `/mf/lobby/start` | `{"code"}` | 2xx; sets `started=true` |
| POST | `/mf/lobby/leave` | `{"code"}` | 2xx |

Rules the client relies on:

- `relay` is a single `host:port`; `session_id` is nonzero and **new for every
  match**, including rematches. `seat` is 0 for the host and 1 for the joiner.
- Room codes must be URL-safe (`[A-Za-z0-9]`, 4–12 chars): the client appends
  the code to `/mf/lobby/room?code=` without escaping it.
- Only the host may `start`, and only with two seated players; the server
  should require both ready (the UI gates the button, but do not trust it).
- `started` is the launch signal for **both** peers. Each peer polls `/room`
  about once per second; the host also sets its local launch-pending flag from
  the `start` response. A one-second skew between the two launches is fine
  (HELLO retries), but keep it well under the 60 s startup timeout.
- `members` must be stable and seat-indexed. Keep the local member row present
  even before a second player joins.
- Errors: JSON `{"error":"..."}` is shown to the player; 401 means sign-in
  required; 404 means the room is gone. The client maps these to short
  messages.
- The bind string is informational for a relayed match (the server returns
  the relay endpoint); it is only used as the local UDP bind. Do not advertise
  it to the other player.

### 4.3 Relay allocation

The lobby server owns the relay, not the game. Recommended glue:

1. On `create`:
   - allocate `session_id` (random u32, nonzero; store it on the room);
   - call the relay control API (private network / localhost):
     `POST /rooms {"room_id": <room code>, "session_id": <id>, "name": <room name>}`
     with the relay's API token;
   - store the returned relay `token` on the room;
   - return `relay` = `relay_endpoint` from that response.
2. On `join`: verify code/version/seat, return the stored `relay` and
   `session_id`. Do not create a second relay room.
3. On `start`: set `started=true`. Optionally confirm
   `GET /rooms/{code}` reports `ready` (two clients) before allowing it; that
   is advisory only — the relay learns seats from traffic, it does not
   authenticate them.
4. On `leave`, empty room, host close, or TTL expiry:
   `DELETE /rooms/{code}` with `Authorization: Bearer <relay room token>`.
5. On a rematch: close the old relay room and create a new one with a new
   `session_id` and (preferably) a new UDP port. This guarantees no late
   datagram from match N enters match N+1.
6. Rooms should expire after ~30 minutes, or ~2 minutes after becoming empty.
   A relay room's own idle TTL should be longer than any expected match.

Minimal relay control API (implemented by `netplay/relay.py`):

| Method | Path | Auth | Purpose |
|---|---|---|---|
| GET | `/health` | none | liveness, room count |
| POST | `/rooms` | API token if configured | create; body `{room_id?, session_id?, name?, ttl_seconds?, udp_port?}`; returns `{room_id, relay_endpoint, udp_port, session_id, token}` |
| GET | `/rooms/{id}` | none (keep private) | counters, clients, `ready` |
| POST | `/rooms/{id}/join` | none | advisory `{relay_endpoint, session_id, player_count, ready, seat_hint}` |
| DELETE | `/rooms/{id}` | room token or API token | close the socket |

Production: bind the HTTP API to localhost/VPC only, set `--api-token`, expose
only the UDP range publicly. Recommended relay flags:

```
python3 netplay/relay.py \
  --bind-host 0.0.0.0 \
  --advertise-host relay.uwucammie.com \
  --udp-port 39000 --max-rooms 64 \
  --http-host 127.0.0.1 --http-port 8766 \
  --api-token "$RELAY_API_TOKEN" \
  --room-ttl 3600
```

Open UDP 39000–39063 only. One socket per room is essential (§2.3). Each room
is independent; no cross-room traffic is possible. The session filter assumes
recomp-net's default protocol magic `0x524E4554`; a build that changes
`RNetConfig.protocol_magic` needs `--no-magic-check` (and still matches the
session id).

### 4.4 Example flow

```
# host
POST /api/mf/lobby/create        {"name":"Samus","max_slots":2,"bind":"0.0.0.0:7777","version":"1.0.0"}
 -> {"code":"AB12CD","relay":"relay.uwucammie.com:39001","session_id":3087007745,"seat":0}

# guest
POST /api/mf/lobby/join          {"code":"AB12CD","name":"Ridley","bind":"0.0.0.0:7778","version":"1.0.0"}
 -> {"code":"AB12CD","relay":"relay.uwucammie.com:39001","session_id":3087007745,"seat":1}

# both
POST /api/mf/lobby/ready         {"code":"AB12CD","ready":true}

# host, once both are ready
POST /api/mf/lobby/start         {"code":"AB12CD"}
 -> 2xx

# both poll once per second; started=true is the launch signal
GET  /api/mf/lobby/room?code=AB12CD
 -> {"started":true,"relay":"relay.uwucammie.com:39001","session_id":3087007745,
     "members":[{"seat":0,"name":"Samus","ready":true,"host":true},
                {"seat":1,"name":"Ridley","ready":true,"host":false}]}
```

Both launchers then build the game command from §3.2/§3.3 with that `relay`
and `session_id`.

---

## 5. Verification performed

All commands were run on this machine on 2026-11-24. The last two use the real
game binary built with netplay enabled (the build and launcher backend were
created concurrently in `src/main.cpp` / `src/mf_netplay.cpp`; this work did
not modify them).

| Test | Command | Result |
|---|---|---|
| Relay unit/contract | `python3 netplay/relay_selftest.py` | PASS, 31 checks: two-way forwarding, no echo, third client refused, session filter, room isolation, token delete, SIGTERM |
| recomp-net session | `cmake -S netplay -B netplay/build -G Ninja && cmake --build netplay/build && python3 netplay/session_relay_test.py` | PASS: two separate processes, guest started 1 s before host, 1 MiB BOOT transfer, 120 admitted ticks, both printed `hash=a163d031`; relay forwarded 1950 datagrams, 22 dropped before the peer existed; wrong-session third process never reached RUNNING |
| Real game, delay-sync | `python3 netplay/game_loopback_test.py` | PASS: two `MetroidFusionRecomp` instances, SDL dummy video/audio, 120 ticks, identical 1,337,496-byte paired archives, relay forwarded 7869 datagrams |
| Real game, rollback | `python3 netplay/game_loopback_test.py --rollback` | PASS: rollback driver started on both, boot digest agreed, quiesced, identical 1,337,496-byte paired archives, relay forwarded 3299 datagrams |

The real-game logs show the full startup barrier through the relay:
`MEMCARD` 33,109 bytes guest→host, `BOOT` 1,337,502 bytes host→guest, then
120 simulated frames and a 236-byte checkpoint transfer per seat. This is the
strongest available evidence that a transparent single-port relay is
compatible: the game's own `rnet_transport_start_lan` exact-source filter
accepted every relayed datagram.

Artifacts:

- `netplay/relay.py` — relay + HTTP control API.
- `netplay/relay_selftest.py` — raw-UDP relay contract test.
- `netplay/session_probe.c`, `netplay/CMakeLists.txt` — recomp-net session
  probe (standalone, does not touch the game build).
- `netplay/session_relay_test.py` — two-process session/1 MiB transfer test.
- `netplay/game_loopback_test.py` — two real game instances, delay-sync or
  rollback.

---

## 6. Failure modes to watch

| Symptom | Cause |
|---|---|
| Both peers "Connecting" forever, relay `packets_out > 0` | One peer's `peer_endpoint` is not the relay, or the relay replies from a different source port/IP (two sockets, multi-homed, port-translating NAT). |
| Relay shows one client, `dropped_no_peer` climbing | Other peer never launched, wrong relay port, or firewall. recomp-net retries HELLO every 100 ms. |
| "multiplayer startup timed out" | Peer launched >60 s later; relay room closed mid-start; state transfer could not complete. |
| "cannot open netplay transport" | Bind port in use (two instances on one machine both using 7777), or peer port 0. |
| "peer save/RTC configuration mismatch" / boot digest mismatch | Different save type/size, ROM, BIOS, build identity, or game version. The lobby must match `game_version` and the ROM fingerprint. |
| Match runs but desyncs | Out of scope for the relay: different builds/settings, mods, or a real simulation bug. The relay only forwards bytes. |
| Rematch times out | Session id reused, old relay room/data still around, or both instances reused the same local bind. Use a fresh session id and a fresh room. |

---

## 7. Next steps for uwucammie integration

1. **Server**: implement §4 against the existing account/session system.
   Keep `game_version` and a ROM/disc fingerprint in the room; refuse a join
   from a different build/ROM before either client launches.
2. **Relay service**: run `netplay/relay.py` (or a Rust/Go port with the same
   one-socket rule) on a public host; expose only the UDP range; put the HTTP
   control API behind the lobby server. Bind the UDP socket to the advertised
   IP on multi-homed hosts and preserve the UDP port through any NAT.
3. **Launcher**: point `MF_API_BASE` at the production API during testing,
   verify sign-in, create/join/ready/start/leave, then launch both instances.
   The fields in §3.4 are already wired by `mf_configure_netplay` →
   `fill_launch` → `accept_netplay`.
4. **Rematch**: new `session_id`, new relay room/port, both clients back in
   the waiting room before the next start.
5. **Operational checks**: alert on relay rooms with one client for >60 s,
   rooms older than the TTL, UDP send errors, and relay control-API failures.
   The lobby should fail closed (refuse start) if it cannot allocate the relay.
6. **Optional hardening**: a per-match secret in the relay filter is not
   possible without changing the recomp-net header (the session id is the only
   match key). Treat the room code as the access control and rate-limit joins;
   the relay already refuses third endpoints and never answers unknown
   sources.
