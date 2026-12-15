"""Metroid Fusion PC online lobby and UDP relay.

Mounted on the existing uwucammie site. Accounts come from the same
game-auth device flow as the other Cammie games; this module only adds the
short-lived bearer token used by the launcher, a 2-4 seat room directory, and
one UDP relay port per room so link-cable traffic works through home NATs.

The relay is deliberately tiny: every game client sends to the room's port and
the relay forwards each datagram to every other client. recomp-net's session
protocol is left untouched.
"""

from __future__ import annotations

import asyncio
import hashlib
import os
import random
import secrets
import socket
import sys
import time
from pathlib import Path

from aiohttp import web

PROJECT = "metroid-fusion"
MIN_MEMBERS = 2
MAX_MEMBERS = 4
# Larger rooms send channel counts the 1.2.6 client cannot parse or launch.
LARGE_ROOM_VERSION = (1, 2, 7)
TOKEN_TTL = 24 * 3600
ROOM_TTL = 2 * 3600
RELAY_IDLE_TTL = 30 * 60
MAX_SKIN_BYTES = 4 * 1024 * 1024
MAX_READY_REQUEST_BYTES = MAX_SKIN_BYTES * 2 + 64 * 1024  # hex-encoded skin + JSON wrapper
_SKIN_PALETTE_KEY = 0x80000000
_SKIN_GFX_BEGIN = 0x2B505A
_SKIN_GFX_END = 0x2E4650
_SKIN_PAL_BEGIN = 0x28DD7C
_SKIN_PAL_END = 0x28F93C
RELAY_HOST = os.environ.get("MF_RELAY_HOST", "13.140.226.81").strip()
RELAY_PORT_MIN = int(os.environ.get("MF_RELAY_PORT_MIN", "42100"))
RELAY_PORT_MAX = int(os.environ.get("MF_RELAY_PORT_MAX", "42199"))

TOKENS: dict[str, dict] = {}
ROOMS: dict[str, "Room"] = {}
_CLEANUP_TASK: asyncio.Task | None = None
_RELAY_TASKS: set[asyncio.Task] = set()


def _digest(value: str) -> str:
    return hashlib.sha256(value.encode()).hexdigest()


def _json_error(message: str, status: int = 400) -> web.Response:
    return web.json_response({"error": message}, status=status)


async def _body(request: web.Request) -> dict:
    try:
        data = await request.json()
    except Exception:
        raise web.HTTPBadRequest(reason="Invalid JSON")
    if not isinstance(data, dict):
        raise web.HTTPBadRequest(reason="Invalid request")
    return data


def _text(data: dict, key: str, maximum: int) -> str:
    value = data.get(key)
    if not isinstance(value, str) or not value or len(value) > maximum:
        raise web.HTTPBadRequest(reason=f"Invalid {key}")
    return value


def _name(data: dict) -> str:
    value = data.get("name")
    if not isinstance(value, str):
        value = ""
    value = " ".join(value.split())[:32]
    return value or "Player"


def _rtt(value: str | None) -> int:
    """A client's measured round trip to the relay in ms, or -1 if unknown."""
    try:
        rtt = int(value or "")
    except ValueError:
        return -1
    return rtt if 0 <= rtt <= 2000 else -1


def _max_slots(data: dict) -> int:
    value = data.get("max_slots", MIN_MEMBERS)
    if isinstance(value, bool) or not isinstance(value, int):
        raise web.HTTPBadRequest(reason="Invalid max_slots")
    if value < MIN_MEMBERS or value > MAX_MEMBERS:
        raise web.HTTPBadRequest(reason="Invalid max_slots")
    return value


_HEX = set("0123456789abcdef")


def _identity(data: dict) -> dict:
    """The ROM SHA-1 and game build a client says it will boot ("" if absent).

    Co-op needs byte-identical ROM files and the same game build; the lobby
    relays both so the launcher can name the player who differs before start.
    """
    out = {}
    for key, size in (("rom", 40), ("build", 64)):
        value = data.get(key)
        out[key] = value if isinstance(value, str) and len(value) == size and set(value) <= _HEX else ""
    return out


def _update_identity(member: dict, data: dict) -> None:
    for key, value in _identity(data).items():
        if value:
            member[key] = value


def _identity_mismatch(room: "Room") -> str | None:
    """An error naming the first member whose build or ROM differs from the host's."""
    host = next((m for m in room.members if m["host"]), room.members[0])
    for member in room.members:
        if member is host:
            continue
        if member.get("build") and host.get("build") and member["build"] != host["build"]:
            return f"{member['name']} has a different version of the game than the host"
        if member.get("rom") and host.get("rom") and member["rom"] != host["rom"]:
            return (f"{member['name']}'s ROM file is different from the host's. "
                    "Everyone needs the exact same .gba file")
    return None


def _client_version(data: dict) -> tuple[int, ...]:
    value = data.get("version")
    if not isinstance(value, str):
        return (0,)
    parts = []
    for piece in value.split(".")[:4]:
        if not piece.isdigit():
            return (0,)
        parts.append(int(piece))
    return tuple(parts) or (0,)


def _account(request: web.Request) -> dict | None:
    header = request.headers.get("Authorization", "")
    if not header.startswith("Bearer "):
        return None
    token = header[7:].strip()
    entry = TOKENS.get(token)
    if not entry or entry["expires"] <= time.time():
        TOKENS.pop(token, None)
        return None
    return entry


def _require_account(request: web.Request) -> dict:
    entry = _account(request)
    if entry is None:
        raise web.HTTPUnauthorized(reason="Sign in with uwucammie")
    return entry


def _room_code() -> str:
    alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
    for _ in range(200):
        code = "".join(secrets.choice(alphabet) for _ in range(6))
        if code not in ROOMS:
            return code
    raise web.HTTPServiceUnavailable(reason="No room codes available")


def _member(room: "Room", account: dict) -> dict | None:
    for member in room.members:
        if member["account"] == account["account_id"]:
            return member
    return None


class Room:
    def __init__(self, code: str, name: str, account: dict, port: int,
                 relay: asyncio.subprocess.Process, max_slots: int = 2,
                 private: bool = False, healthlink: bool = False,
                 deathlink: bool = False, instant_pickups: bool = False,
                 pickup_alerts: bool = True) -> None:
        self.id = secrets.token_hex(6)
        self.code = code
        self.name = name
        self.private = bool(private)
        self.healthlink = bool(healthlink)
        self.deathlink = bool(deathlink)
        self.instant_pickups = bool(instant_pickups)
        # On by default, like the Q.O.L/Extras pickup-alert switch.
        self.pickup_alerts = bool(pickup_alerts)
        self.host_account = account["account_id"]
        self.max_slots = max(MIN_MEMBERS, min(MAX_MEMBERS, int(max_slots)))
        self.members: list[dict] = [{
            "seat": 0,
            "account": account["account_id"],
            "name": account["name"],
            "ready": True,
            "host": True,
            "rom": "",
            "build": "",
        }]
        self.relay_port = port
        self.session_id = secrets.randbits(32) or 1
        self.started = False
        self.created = time.time()
        self.last_active = time.time()
        self.relay = relay

    def _seat_for(self, account: dict | None) -> int | None:
        if account is None:
            return None
        member = _member(self, account)
        return member["seat"] if member is not None else None

    def public(self, account: dict | None = None) -> dict:
        seat = self._seat_for(account)
        payload = {
            "id": self.id,
            "code": self.code,
            "name": self.name,
            "private": self.private,
            "healthlink": self.healthlink,
            "deathlink": self.deathlink,
            "instant_pickups": self.instant_pickups,
            "pickup_alerts": self.pickup_alerts,
            "relay": f"{RELAY_HOST}:{self.relay_port}",
            "session_id": self.session_id,
            "started": self.started,
            "max_slots": self.max_slots,
            "players": len(self.members),
            "members": [
                {
                    "seat": member["seat"],
                    "name": member["name"],
                    "account": member["account"],
                    "ready": member["ready"],
                    "host": member["host"],
                    "samus_skin": bool(member.get("samus_skin")) and seat is not None,
                    "rom": member.get("rom", ""),
                    "build": member.get("build", ""),
                    "rtt": member.get("rtt", -1),
                }
                for member in sorted(self.members, key=lambda m: m["seat"])
            ],
        }
        if seat is not None:
            payload["seat"] = seat
        return payload


async def _watch_relay(room: Room) -> None:
    while await room.relay.stdout.read(64):
        room.last_active = time.time()
    status = await room.relay.wait()
    if ROOMS.get(room.code) is room:
        ROOMS.pop(room.code)
        print(f"Metroid Fusion relay on port {room.relay_port} exited ({status})", flush=True)


async def _create_relay(room_code: str, name: str, account: dict,
                        max_slots: int, private: bool = False,
                        healthlink: bool = False, deathlink: bool = False,
                        instant_pickups: bool = False,
                        pickup_alerts: bool = True) -> Room:
    ports = list(range(RELAY_PORT_MIN, RELAY_PORT_MAX + 1))
    random.shuffle(ports)
    for port in ports:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 256 * 1024)
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 256 * 1024)
            try:
                sock.bind(("0.0.0.0", port))
            except OSError:
                continue
            fd = sock.fileno()
            relay = await asyncio.create_subprocess_exec(
                sys.executable, str(Path(__file__).with_name("mf_relay.py")), str(fd),
                str(max_slots),
                pass_fds=(fd,), stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE)
        room = Room(room_code, name, account, port, relay, max_slots,
                    private=private, healthlink=healthlink,
                    deathlink=deathlink, instant_pickups=instant_pickups,
                    pickup_alerts=pickup_alerts)
        task = asyncio.create_task(_watch_relay(room))
        _RELAY_TASKS.add(task)
        task.add_done_callback(_RELAY_TASKS.discard)
        return room
    raise web.HTTPServiceUnavailable(reason="No relay port available")


def _close_room(room: Room) -> None:
    ROOMS.pop(room.code, None)
    room.relay.stdin.close()


async def _stop_relays(_app: web.Application) -> None:
    global _CLEANUP_TASK
    if _CLEANUP_TASK is not None:
        _CLEANUP_TASK.cancel()
        await asyncio.gather(_CLEANUP_TASK, return_exceptions=True)
        _CLEANUP_TASK = None
    for room in list(ROOMS.values()):
        _close_room(room)
    if _RELAY_TASKS:
        await asyncio.gather(*_RELAY_TASKS)


async def _cleanup_loop() -> None:
    while True:
        await asyncio.sleep(60)
        now = time.time()
        for code, room in list(ROOMS.items()):
            idle = now - room.last_active
            if room.started:
                # A finished or abandoned match stops sending relay traffic.
                # Keep live matches, but release the port after a long idle.
                if idle > RELAY_IDLE_TTL:
                    _close_room(room)
                continue
            if not room.members or idle > ROOM_TTL:
                _close_room(room)
                continue
        for token, entry in list(TOKENS.items()):
            if entry["expires"] <= now:
                TOKENS.pop(token, None)


def _ensure_cleanup() -> None:
    global _CLEANUP_TASK
    if _CLEANUP_TASK is None or _CLEANUP_TASK.done():
        _CLEANUP_TASK = asyncio.create_task(_cleanup_loop())


async def auth(request: web.Request) -> web.Response:
    data = await _body(request)
    if data.get("project") != PROJECT:
        return _json_error("Unknown game")
    session_id = _text(data, "session_id", 32)
    session_secret = _text(data, "session_secret", 128)
    db = request.app["db"]
    session = await db.get("gamesession:" + session_id)
    now = time.time()
    if (not session.revision or session.value.get("expires", 0) <= now
            or not secrets.compare_digest(session.value.get("secret", ""), _digest(session_secret))
            or session.value.get("project") != PROJECT):
        return _json_error("Sign in with uwucammie again", 401)
    account = await db.get("account:" + session.value["account"])
    if (not account.revision or not account.value.get("verified")
            or account.value.get("epoch") != session.value.get("epoch")):
        return _json_error("Sign in with uwucammie again", 401)
    token = secrets.token_urlsafe(32)
    TOKENS[token] = {
        "account_id": account.value["id"],
        "name": account.value.get("name") or "Player",
        "expires": now + TOKEN_TTL,
    }
    return web.json_response({
        "token": token,
        "expires": int(now + TOKEN_TTL),
        "name": account.value.get("name") or "Player",
        "account_id": account.value["id"],
    })


async def lobby_create(request: web.Request) -> web.Response:
    account = _require_account(request)
    data = await _body(request)
    slots = _max_slots(data)
    if slots > 2 and _client_version(data) < LARGE_ROOM_VERSION:
        return _json_error("Update to 1.2.7 to host a room with more than two players", 409)
    _ensure_cleanup()
    code = _room_code()
    private = bool(data.get("private", False))
    healthlink = bool(data.get("healthlink", False))
    deathlink = bool(data.get("deathlink", False))
    instant_pickups = bool(data.get("instant_pickups", False))
    pickup_alerts = bool(data.get("pickup_alerts", True))
    room = await _create_relay(code, _name(data), account, slots,
                               private=private, healthlink=healthlink,
                               deathlink=deathlink, instant_pickups=instant_pickups,
                               pickup_alerts=pickup_alerts)
    _update_identity(room.members[0], data)
    ROOMS[code] = room
    return web.json_response(room.public(account))


async def lobby_join(request: web.Request) -> web.Response:
    account = _require_account(request)
    data = await _body(request)
    raw_room_id = data.get("room_id")
    room_id = ""
    if raw_room_id is not None:
        if not isinstance(raw_room_id, str) or len(raw_room_id) > 32:
            raise web.HTTPBadRequest(reason="Invalid room_id")
        room_id = raw_room_id.strip()
    raw_code = data.get("code")
    code = ""
    if raw_code is not None:
        if not isinstance(raw_code, str) or len(raw_code) > 8:
            raise web.HTTPBadRequest(reason="Invalid code")
        code = raw_code.strip().upper()
    if room_id:
        room = next((r for r in ROOMS.values() if r.id == room_id), None)
    else:
        if not code:
            raise web.HTTPBadRequest(reason="Invalid code")
        room = ROOMS.get(code)
    if room is None:
        return _json_error("That room no longer exists", 404)
    existing = _member(room, account)
    if room_id and room.private and existing is None:
        if not code:
            return _json_error("Enter the join code for this private room", 403)
        if not secrets.compare_digest(code, room.code):
            return _json_error("Incorrect join code", 403)
    if room.started:
        return _json_error("That match has already started", 409)
    if existing is not None:
        return web.json_response(room.public(account))
    if room.max_slots > 2 and _client_version(data) < LARGE_ROOM_VERSION:
        return _json_error("Update to 1.2.7 to join a room with more than two players", 409)
    if len(room.members) >= room.max_slots:
        return _json_error("That room is full", 409)
    used = {member["seat"] for member in room.members}
    seat = next(seat for seat in range(room.max_slots) if seat not in used)
    room.members.append({
        "seat": seat,
        "account": account["account_id"],
        # The account name, like the host's. Older launchers sent an empty
        # name for signed-in players, which showed every guest as "Player".
        "name": account["name"] or _name(data),
        "ready": True,
        "host": False,
        **_identity(data),
    })
    room.last_active = time.time()
    return web.json_response(room.public(account))


async def lobby_room(request: web.Request) -> web.Response:
    account = _require_account(request)
    code = (request.query.get("code") or "").strip().upper()
    room = ROOMS.get(code)
    if room is None:
        return _json_error("That room no longer exists", 404)
    room.last_active = time.time()
    member = _member(room, account)
    if member is not None and "rtt" in request.query:
        member["rtt"] = _rtt(request.query.get("rtt"))
    return web.json_response(room.public(account))


async def lobby_list(request: web.Request) -> web.Response:
    _require_account(request)
    now = time.time()
    rows = []
    for room in sorted(ROOMS.values(), key=lambda r: r.created, reverse=True):
        if room.started or len(room.members) >= room.max_slots or now - room.last_active > ROOM_TTL:
            continue
        rows.append({
            "id": room.id,
            "code": "" if room.private else room.code,
            "name": room.name,
            "private": room.private,
            "healthlink": room.healthlink,
            "deathlink": room.deathlink,
            "instant_pickups": room.instant_pickups,
            "pickup_alerts": room.pickup_alerts,
            "players": len(room.members),
            "max_slots": room.max_slots,
            "host": room.members[0]["name"],
            "relay": f"{RELAY_HOST}:{room.relay_port}",
            "host_rtt": room.members[0].get("rtt", -1),
            # What the host boots, so the browser can flag a mismatch
            # before anyone joins.
            "rom": room.members[0].get("rom", ""),
            "build": room.members[0].get("build", ""),
        })
        if len(rows) >= 50:
            break
    return web.json_response({"rooms": rows})


def _valid_samus_skin(skin: bytes) -> bool:
    if len(skin) <= 4 or len(skin) > MAX_SKIN_BYTES:
        return False
    has_bindings = False
    if skin.startswith(b"MFS1"):
        pos = 4
        tile_bytes = 32
    elif skin.startswith(b"MFS2"):
        if len(skin) <= 8:
            return False
        scale = skin[4]
        if scale not in (1, 2, 3, 4) or skin[5:8] != b"\x00\x00\x00":
            return False
        pos = 8
        tile_bytes = 32 * scale * scale
    elif skin.startswith(b"MFS3") or skin.startswith(b"MFS4"):
        v4 = skin.startswith(b"MFS4")
        binding_bytes = 20 if v4 else 12
        if len(skin) < 8:
            return False
        scale = skin[4]
        if scale not in (1, 2, 3, 4) or skin[5] != 0:
            return False
        sprite_count = int.from_bytes(skin[6:8], "little")
        if sprite_count > 1024:
            return False
        pos = 8
        tile_bytes = 32 * scale * scale
        for _ in range(sprite_count):
            if len(skin) - pos < 4:
                return False
            w = int.from_bytes(skin[pos:pos + 2], "little")
            h = int.from_bytes(skin[pos + 2:pos + 4], "little")
            pos += 4
            if w == 0 or w > 256 or h == 0 or h > 256:
                return False
            pix_bytes = ((w + 1) // 2) * h
            if len(skin) - pos < pix_bytes:
                return False
            pos += pix_bytes
        if len(skin) - pos < 4:
            return False
        binding_count = int.from_bytes(skin[pos:pos + 4], "little")
        pos += 4
        if binding_count > 4096 or len(skin) - pos < binding_count * binding_bytes:
            return False
        prev_key = (-1, -1, -1, -1)
        for _ in range(binding_count):
            oam_off = int.from_bytes(skin[pos:pos + 4], "little")
            at = pos + 4
            body = legs = 0
            if v4:
                # Optional body/legs graphics ROM offsets (0 = any frame art).
                body = int.from_bytes(skin[at:at + 4], "little")
                legs = int.from_bytes(skin[at + 4:at + 8], "little")
                at += 8
            sprite_id = int.from_bytes(skin[at:at + 2], "little")
            off_x = int.from_bytes(skin[at + 2:at + 4], "little", signed=True)
            off_y = int.from_bytes(skin[at + 4:at + 6], "little", signed=True)
            flags = skin[at + 6]
            rep_end = skin[at + 7]
            pos += binding_bytes
            # MFS4 missile-mode variants (flag 16) share a plain binding's key.
            key = (oam_off, body, legs, 1 if v4 and flags & 16 else 0)
            gfx_bad = any(g and not 0x280000 <= g < 0x320000 for g in (body, legs))
            if (oam_off < 0x280000 or oam_off >= 0x320000 or (oam_off & 1) != 0
                    or gfx_bad or key <= prev_key or sprite_id >= sprite_count
                    or off_x < -512 or off_x > 512 or off_y < -512 or off_y > 512
                    or (flags & (~31 if v4 else ~3)) != 0 or rep_end == 0 or rep_end > 128):
                return False
            prev_key = key
        has_bindings = binding_count > 0
    else:
        return False

    prev_key = -1
    count = 0
    while pos < len(skin):
        if len(skin) - pos < 4:
            return False
        key = int.from_bytes(skin[pos:pos + 4], "little")
        pos += 4
        if key <= prev_key:
            return False
        prev_key = key
        is_pal = bool(key & _SKIN_PALETTE_KEY)
        offset = key & ~_SKIN_PALETTE_KEY
        payload = 32 if is_pal else tile_bytes
        if len(skin) - pos < payload:
            return False
        if is_pal:
            if offset < _SKIN_PAL_BEGIN or offset > _SKIN_PAL_END - 32 or ((offset - _SKIN_PAL_BEGIN) & 31) != 0:
                return False
            # Reject RGB555 words with bit 15 set (matches MfSkinPack::load)
            for i in range(0, 32, 2):
                if skin[pos + i + 1] & 0x80:
                    return False
        else:
            if offset < _SKIN_GFX_BEGIN or offset > _SKIN_GFX_END - 32 or ((offset - _SKIN_GFX_BEGIN) & 1) != 0:
                return False
        pos += payload
        count += 1
    return count > 0 or has_bindings


async def lobby_ready(request: web.Request) -> web.Response:
    account = _require_account(request)
    is_binary = (request.content_type or "").lower() == "application/octet-stream"
    if is_binary:
        code = (request.query.get("code") or "").strip().upper()
        if not code or len(code) > 8:
            raise web.HTTPBadRequest(reason="Invalid code")
        data = {}
    else:
        data = await _body(request)
        code = _text(data, "code", 8).strip().upper()
    room = ROOMS.get(code)
    if room is None:
        return _json_error("That room no longer exists", 404)
    member = _member(room, account)
    if member is None:
        return _json_error("You are not in that room", 403)
    if room.started:
        return _json_error("That match has already started", 409)
    skin = b""
    if is_binary:
        ready = True
        raw = await request.read()
        if len(raw) > MAX_SKIN_BYTES:
            return _json_error("Invalid Samus skin")
        if raw:
            if not _valid_samus_skin(raw):
                return _json_error("Invalid Samus skin")
            skin = raw
    else:
        ready = bool(data.get("ready", True))
        encoded = data.get("samus_skin", "")
        if ready and encoded:
            if not isinstance(encoded, str) or len(encoded) > MAX_SKIN_BYTES * 2:
                return _json_error("Invalid Samus skin")
            try:
                skin = bytes.fromhex(encoded)
            except ValueError:
                return _json_error("Invalid Samus skin")
            if not _valid_samus_skin(skin):
                return _json_error("Invalid Samus skin")
    member["samus_skin"] = skin
    member["ready"] = ready
    if not is_binary:
        _update_identity(member, data)
    room.last_active = time.time()
    return web.json_response(room.public(account))


async def lobby_samus_skin(request: web.Request) -> web.Response:
    account = _require_account(request)
    code = (request.query.get("code") or "").strip().upper()
    room = ROOMS.get(code)
    if room is None:
        return _json_error("That room no longer exists", 404)
    if _member(room, account) is None:
        return _json_error("You are not in that room", 403)
    seat = request.query.get("seat")
    if not room.started or seat not in ("0", "1", "2", "3"):
        return _json_error("Invalid match seat")
    member = next((m for m in room.members if str(m["seat"]) == seat), None)
    if not member or not member.get("samus_skin"):
        return _json_error("No Samus skin for that seat", 404)
    return web.Response(body=member["samus_skin"], content_type="application/octet-stream",
                        headers={"Cache-Control": "no-store"})


async def lobby_start(request: web.Request) -> web.Response:
    account = _require_account(request)
    data = await _body(request)
    code = _text(data, "code", 8).strip().upper()
    room = ROOMS.get(code)
    if room is None:
        return _json_error("That room no longer exists", 404)
    if room.host_account != account["account_id"]:
        return _json_error("Only the host can start", 403)
    if len(room.members) < MIN_MEMBERS:
        return _json_error("Waiting for at least one more player", 409)
    mismatch = _identity_mismatch(room)
    if mismatch:
        return _json_error(mismatch, 409)
    # Netplay uses compact wire seats. Reassign 0..N-1 at start so a guest
    # that left and was replaced cannot leave a hole for the lockstep ring.
    ordered = sorted(room.members, key=lambda m: (not m["host"], m["seat"]))
    for seat, member in enumerate(ordered):
        member["seat"] = seat
    room.members = ordered
    room.started = True
    room.last_active = time.time()
    return web.json_response(room.public(account))


async def lobby_leave(request: web.Request) -> web.Response:
    account = _require_account(request)
    data = await _body(request)
    code = _text(data, "code", 8).strip().upper()
    room = ROOMS.get(code)
    if room is None:
        return web.json_response({"left": True})
    member = _member(room, account)
    if member is None:
        return web.json_response({"left": True})
    if member["host"]:
        _close_room(room)
    else:
        room.members.remove(member)
        room.last_active = time.time()
        if not room.members:
            _close_room(room)
    return web.json_response({"left": True})


def register_routes(app: web.Application) -> None:
    # Ensure the mounting aiohttp Application accepts hex-encoded MFS2 skins
    # (up to MAX_SKIN_BYTES = 4 MiB -> ~8 MiB hex JSON) even with default settings.
    if getattr(app, "_client_max_size", 0) < MAX_READY_REQUEST_BYTES:
        app._client_max_size = MAX_READY_REQUEST_BYTES
    app.on_cleanup.append(_stop_relays)
    app.router.add_post("/api/mf/auth", auth)
    app.router.add_post("/api/mf/lobby/create", lobby_create)
    app.router.add_post("/api/mf/lobby/join", lobby_join)
    app.router.add_get("/api/mf/lobby/room", lobby_room)
    app.router.add_get("/api/mf/lobby/list", lobby_list)
    app.router.add_post("/api/mf/lobby/ready", lobby_ready)
    app.router.add_get("/api/mf/lobby/samus-skin", lobby_samus_skin)
    app.router.add_post("/api/mf/lobby/start", lobby_start)
    app.router.add_post("/api/mf/lobby/leave", lobby_leave)
