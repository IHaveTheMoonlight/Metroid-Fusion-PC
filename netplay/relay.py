#!/usr/bin/env python3
"""Single-port transparent UDP relay for recomp-net link-cable sessions.

Why this works
--------------
``rnet_transport_start_lan(bind, peer)`` binds one UDP socket and then:

* sends every datagram to ``peer``;
* accepts a datagram only when its source sockaddr is *exactly* ``peer``
  (``sockaddr_equal`` in rnet_transport.c). A datagram from any other address
  is discarded in a loop before the session layer ever sees it.

So a relay is transparent when **both** peers set ``peer_endpoint`` to the
relay and the relay sends everything back from the *same* socket address the
peers target. One socket per room is therefore mandatory: a relay that used a
separate socket per direction (the two-hop harness in
``gbarecomp/tests/link/udp_relay.py``) would be rejected by each peer because
the return source port would differ from the configured peer port.

Both peers may bind ``0.0.0.0:0`` (an ephemeral port). The relay learns their
observed source endpoints from the first datagram each sends and forwards to
the other. recomp-net retransmits HELLO/READY every 100 ms while linking, so a
peer that starts before the other is not a problem.

Room lifecycle
--------------
Rooms are created over a tiny local HTTP API (the launcher backend is expected
to sit in front of it in production) or programmatically via ``RelayServer``.
Each room owns one UDP socket. Closing a room closes the socket.

UDP packet layout used for optional session filtering (recomp-net,
``docs/protocol.md``):

    offset 0  u32 magic      0x524E4554 ("RNET")
    offset 4  u16 type
    offset 6  u32 session_id (little endian)
    ...
    last 4    u32 checksum

When a room is created with ``session_id``, only datagrams carrying that id are
forwarded; everything else is counted and dropped. This keeps a stale match's
packets out of a rematch that reuses the same relay port.

Run ``--help`` for options. The first stdout line is a JSON "ready" event so
test harnesses can discover the ephemeral HTTP/UDP ports.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import secrets
import signal
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any, Optional

RELAY_VERSION = "1.0"
RNET_MAGIC = 0x524E4554
HEADER_LEN = 14  # magic(4) + type(2) + session_id(4) + checksum(4)
MAX_DATAGRAM = 65535
MAX_CLIENTS = 2

# NOTE: every log line goes to stderr. stdout is reserved for the one machine
# readable "ready" line so `relay.py | reader` cannot be corrupted by logs.


def log(message: str) -> None:
    print(f"[relay] {message}", file=sys.stderr, flush=True)


def _endpoint_text(host: str, port: int) -> str:
    if ":" in host and not host.startswith("["):
        return f"[{host}]:{port}"
    return f"{host}:{port}"


def _parse_session_id(data: bytes) -> Optional[int]:
    if len(data) < 10:
        return None
    return int.from_bytes(data[6:10], "little")


def _is_rnet_packet(data: bytes) -> bool:
    if len(data) < HEADER_LEN:
        return False
    return int.from_bytes(data[0:4], "little") == RNET_MAGIC


class Room:
    """One UDP relay room: one socket, up to two learned clients."""

    def __init__(
        self,
        room_id: str,
        sock: socket.socket,
        udp_port: int,
        advertise_host: str,
        session_id: Optional[int] = None,
        name: str = "",
        ttl_seconds: float = 300.0,
        require_rnet_magic: bool = True,
    ) -> None:
        self.room_id = room_id
        self.sock = sock
        self.udp_port = udp_port
        self.advertise_host = advertise_host
        self.session_id = session_id
        self.name = name
        self.ttl_seconds = ttl_seconds
        self.require_rnet_magic = require_rnet_magic
        self.token = secrets.token_hex(16)
        self.created_at = time.time()
        self.last_activity = self.created_at
        self.clients: list[tuple[str, int]] = []
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, name=f"relay-{room_id}", daemon=True)
        self.counters = {
            "packets_in": 0,
            "packets_out": 0,
            "bytes_in": 0,
            "bytes_out": 0,
            "dropped_no_peer": 0,
            "dropped_third_client": 0,
            "dropped_bad_session": 0,
            "dropped_malformed": 0,
            "dropped_send_error": 0,
        }

    @property
    def relay_endpoint(self) -> str:
        return _endpoint_text(self.advertise_host, self.udp_port)

    def start(self) -> None:
        self._thread.start()

    def stop(self, reason: str = "closed") -> None:
        self._stop.set()
        try:
            self.sock.close()
        except OSError:
            pass
        if self._thread.is_alive() and threading.current_thread() is not self._thread:
            self._thread.join(timeout=2.0)
        log(f"room {self.room_id}: {reason} ({self._summary()})")

    def _summary(self) -> str:
        with self._lock:
            c = dict(self.counters)
            n = len(self.clients)
        return (
            f"clients={n} in={c['packets_in']} out={c['packets_out']} "
            f"no_peer={c['dropped_no_peer']} third={c['dropped_third_client']} "
            f"bad_session={c['dropped_bad_session']}"
        )

    def _client_index(self, addr: tuple[str, int]) -> int:
        for i, known in enumerate(self.clients):
            if known == addr:
                return i
        return -1

    def _handle_datagram(self, data: bytes, addr: tuple[str, int]) -> None:
        now = time.time()
        with self._lock:
            self.counters["packets_in"] += 1
            self.counters["bytes_in"] += len(data)

            if self.session_id is not None:
                if self.require_rnet_magic and not _is_rnet_packet(data):
                    self.counters["dropped_malformed"] += 1
                    return
                if _parse_session_id(data) != self.session_id:
                    self.counters["dropped_bad_session"] += 1
                    return

            index = self._client_index(addr)
            if index < 0:
                if len(self.clients) >= MAX_CLIENTS:
                    self.counters["dropped_third_client"] += 1
                    return
                self.clients.append(addr)
                index = len(self.clients) - 1
                log(f"room {self.room_id}: learned client {index + 1} {addr[0]}:{addr[1]}")
            self.last_activity = now
            target = self.clients[1 - index] if len(self.clients) == 2 else None
            if target is None:
                self.counters["dropped_no_peer"] += 1
                return

        try:
            self.sock.sendto(data, target)
        except OSError as exc:
            with self._lock:
                self.counters["dropped_send_error"] += 1
            log(f"room {self.room_id}: send to {target[0]}:{target[1]} failed: {exc}")
            return
        with self._lock:
            self.counters["packets_out"] += 1
            self.counters["bytes_out"] += len(data)

    def _run(self) -> None:
        self.sock.settimeout(0.5)
        while not self._stop.is_set():
            try:
                data, addr = self.sock.recvfrom(MAX_DATAGRAM)
            except socket.timeout:
                continue
            except (ConnectionResetError, ConnectionRefusedError):
                # Windows/Linux can surface a prior send's ICMP unreachable as
                # an error on the next receive. The room is still usable.
                continue
            except OSError as exc:
                if self._stop.is_set():
                    break
                log(f"room {self.room_id}: recv error: {exc}")
                time.sleep(0.01)
                continue
            self._handle_datagram(data, (addr[0], addr[1]))

    def stats(self) -> dict[str, Any]:
        with self._lock:
            counters = dict(self.counters)
            clients = [f"{a[0]}:{a[1]}" for a in self.clients]
            last = self.last_activity
        return {
            "room_id": self.room_id,
            "name": self.name,
            "relay_endpoint": self.relay_endpoint,
            "udp_port": self.udp_port,
            "session_id": self.session_id,
            "client_count": len(clients),
            "clients": clients,
            "ready": len(clients) == 2,
            "created_at": self.created_at,
            "last_activity": last,
            "age_seconds": round(time.time() - self.created_at, 3),
            **counters,
        }


class RelayServer:
    """Owns the rooms and the local HTTP control API."""

    def __init__(
        self,
        *,
        bind_host: str = "0.0.0.0",
        advertise_host: str = "",
        udp_port_base: int = 0,
        max_rooms: int = 64,
        http_host: str = "127.0.0.1",
        http_port: int = 0,
        api_token: str = "",
        room_ttl: float = 300.0,
        require_rnet_magic: bool = True,
    ) -> None:
        self.bind_host = bind_host
        self.advertise_host = advertise_host or ("127.0.0.1" if bind_host in ("0.0.0.0", "") else bind_host)
        self.udp_port_base = udp_port_base
        self.max_rooms = max_rooms
        self.http_host = http_host
        self.http_port = http_port
        self.api_token = api_token
        self.room_ttl = room_ttl
        self.require_rnet_magic = require_rnet_magic
        self.rooms: dict[str, Room] = {}
        self._rooms_lock = threading.Lock()
        self._httpd: Optional[ThreadingHTTPServer] = None
        self._http_thread: Optional[threading.Thread] = None
        self._reaper: Optional[threading.Thread] = None
        self._stop = threading.Event()
        self.started_at = time.time()

    # ---- room management -------------------------------------------------
    def _new_udp_socket(self) -> tuple[socket.socket, int]:
        """Bind a fresh UDP socket. Prefer the configured range so a public
        deployment can open exactly one firewall window."""
        candidates: list[int]
        if self.udp_port_base:
            candidates = list(range(self.udp_port_base, self.udp_port_base + self.max_rooms))
        else:
            candidates = [0]
        for port in candidates:
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                # No SO_REUSEADDR: two relay sockets silently sharing one UDP
                # port would split a room's traffic. UDP has no TIME_WAIT, so
                # there is nothing to reuse after a close.
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
                sock.bind((self.bind_host, port))
                return sock, sock.getsockname()[1]
            except OSError:
                sock.close()
        raise RuntimeError(
            f"no free UDP port in {self.udp_port_base}..{self.udp_port_base + self.max_rooms - 1}"
        )

    def create_room(
        self,
        *,
        session_id: Optional[int] = None,
        name: str = "",
        ttl_seconds: Optional[float] = None,
        room_id: Optional[str] = None,
        udp_port: Optional[int] = None,
    ) -> Room:
        with self._rooms_lock:
            if len(self.rooms) >= self.max_rooms:
                raise RuntimeError("relay room limit reached")
            if room_id is not None:
                if not isinstance(room_id, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,32}", room_id):
                    raise ValueError("room_id must match [A-Za-z0-9_-]{1,32}")
            rid = room_id or secrets.token_hex(4)
            if rid in self.rooms:
                raise ValueError(f"room {rid!r} already exists")
            if udp_port:
                sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                try:
                    sock.bind((self.bind_host, udp_port))
                except OSError:
                    sock.close()
                    raise
                port = sock.getsockname()[1]
            else:
                sock, port = self._new_udp_socket()
            room = Room(
                room_id=rid,
                sock=sock,
                udp_port=port,
                advertise_host=self.advertise_host,
                session_id=session_id,
                name=name,
                ttl_seconds=self.room_ttl if ttl_seconds is None else ttl_seconds,
                require_rnet_magic=self.require_rnet_magic,
            )
            self.rooms[rid] = room
        room.start()
        log(f"room {rid}: created udp {port} session_id={session_id} name={name!r}")
        if session_id is None:
            log(f"room {rid}: WARNING no session_id - any first two datagram sources win the room")
        return room

    def get_room(self, room_id: str) -> Optional[Room]:
        with self._rooms_lock:
            return self.rooms.get(room_id)

    def close_room(self, room_id: str, reason: str = "closed") -> bool:
        with self._rooms_lock:
            room = self.rooms.pop(room_id, None)
        if room is None:
            return False
        room.stop(reason=reason)
        return True

    def list_rooms(self) -> list[dict[str, Any]]:
        with self._rooms_lock:
            rooms = list(self.rooms.values())
        return [r.stats() for r in rooms]

    # ---- lifecycle -------------------------------------------------------
    def start_http(self) -> None:
        relay = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            server_version = f"mf-relay/{RELAY_VERSION}"

            def log_message(self, fmt: str, *args: Any) -> None:  # noqa: A003
                # Keep the control API out of stderr unless --debug-http.
                if os.environ.get("RELAY_DEBUG_HTTP"):
                    super().log_message(fmt, *args)

            # -- helpers --
            def _send_json(self, status: int, payload: Any) -> None:
                body = json.dumps(payload, separators=(",", ":")).encode()
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Access-Control-Allow-Origin", "*")
                self.send_header("Access-Control-Allow-Headers", "Authorization, Content-Type")
                self.send_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS")
                self.end_headers()
                self.wfile.write(body)

            def _error(self, status: int, code: str, detail: str = "") -> None:
                self._send_json(status, {"error": code, "detail": detail})

            def _read_json(self) -> dict[str, Any]:
                length = int(self.headers.get("Content-Length") or "0")
                if length <= 0:
                    return {}
                if length > 64 * 1024:
                    raise ValueError("body too large")
                raw = self.rfile.read(length)
                value = json.loads(raw.decode("utf-8"))
                if not isinstance(value, dict):
                    raise ValueError("body must be a JSON object")
                return value

            def _authorized(self, room: Optional[Room] = None) -> bool:
                if not relay.api_token and room is None:
                    return True
                auth = self.headers.get("Authorization", "")
                token = auth[7:].strip() if auth.lower().startswith("bearer ") else ""
                if relay.api_token and secrets.compare_digest(token, relay.api_token):
                    return True
                if room is not None and secrets.compare_digest(token, room.token):
                    return True
                return not relay.api_token and room is None

            def _path_parts(self) -> list[str]:
                return [p for p in self.path.split("?", 1)[0].split("/") if p]

            # -- methods --
            def do_OPTIONS(self) -> None:  # noqa: N802
                self.send_response(204)
                self.send_header("Access-Control-Allow-Origin", "*")
                self.send_header("Access-Control-Allow-Headers", "Authorization, Content-Type")
                self.send_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS")
                self.send_header("Content-Length", "0")
                self.end_headers()

            def do_GET(self) -> None:  # noqa: N802
                parts = self._path_parts()
                if parts == ["health"]:
                    self._send_json(
                        200,
                        {
                            "ok": True,
                            "version": RELAY_VERSION,
                            "uptime_seconds": round(time.time() - relay.started_at, 3),
                            "rooms": len(relay.rooms),
                            "max_rooms": relay.max_rooms,
                        },
                    )
                    return
                if parts == ["rooms"]:
                    self._send_json(200, {"rooms": relay.list_rooms()})
                    return
                if len(parts) == 2 and parts[0] == "rooms":
                    room = relay.get_room(parts[1])
                    if room is None:
                        self._error(404, "no_such_room")
                        return
                    self._send_json(200, room.stats())
                    return
                self._error(404, "not_found")

            def do_POST(self) -> None:  # noqa: N802
                parts = self._path_parts()
                try:
                    body = self._read_json()
                except (ValueError, json.JSONDecodeError) as exc:
                    self._error(400, "bad_json", str(exc))
                    return

                if parts == ["rooms"]:
                    if not self._authorized():
                        self._error(401, "unauthorized")
                        return
                    session_id = body.get("session_id")
                    if session_id is not None:
                        if not isinstance(session_id, int) or not (1 <= session_id <= 0xFFFFFFFF):
                            self._error(400, "bad_session_id")
                            return
                    ttl = body.get("ttl_seconds")
                    if ttl is not None and (not isinstance(ttl, (int, float)) or ttl < 0):
                        self._error(400, "bad_ttl")
                        return
                    udp_port = body.get("udp_port")
                    if udp_port is not None and (not isinstance(udp_port, int) or not (0 < udp_port < 65536)):
                        self._error(400, "bad_udp_port")
                        return
                    try:
                        room = relay.create_room(
                            session_id=session_id,
                            name=str(body.get("name") or ""),
                            ttl_seconds=ttl,
                            room_id=body.get("room_id"),
                            udp_port=udp_port,
                        )
                    except (ValueError, RuntimeError, OSError) as exc:
                        self._error(409, "create_failed", str(exc))
                        return
                    self._send_json(
                        201,
                        {
                            "room_id": room.room_id,
                            "relay_endpoint": room.relay_endpoint,
                            "udp_port": room.udp_port,
                            "session_id": room.session_id,
                            "token": room.token,
                        },
                    )
                    return

                if len(parts) == 3 and parts[0] == "rooms" and parts[2] == "join":
                    room = relay.get_room(parts[1])
                    if room is None:
                        self._error(404, "no_such_room")
                        return
                    stats = room.stats()
                    self._send_json(
                        200,
                        {
                            "room_id": room.room_id,
                            "relay_endpoint": room.relay_endpoint,
                            "session_id": room.session_id,
                            "player_count": stats["client_count"],
                            "ready": stats["ready"],
                            "seat_hint": min(stats["client_count"], 1),
                        },
                    )
                    return

                self._error(404, "not_found")

            def do_DELETE(self) -> None:  # noqa: N802
                parts = self._path_parts()
                if len(parts) == 2 and parts[0] == "rooms":
                    room = relay.get_room(parts[1])
                    if room is None:
                        self._error(404, "no_such_room")
                        return
                    if not self._authorized(room):
                        self._error(403, "forbidden")
                        return
                    relay.close_room(parts[1], reason="deleted by API")
                    self._send_json(200, {"ok": True, "room_id": parts[1]})
                    return
                self._error(404, "not_found")

        self._httpd = ThreadingHTTPServer((self.http_host, self.http_port), Handler)
        self._httpd.daemon_threads = True
        self.http_port = self._httpd.server_address[1]
        self._http_thread = threading.Thread(target=self._httpd.serve_forever, name="relay-http", daemon=True)
        self._http_thread.start()
        log(f"control API on http://{self.http_host}:{self.http_port}")

    def _reap_loop(self) -> None:
        while not self._stop.wait(2.0):
            if self.room_ttl <= 0:
                continue
            now = time.time()
            expired = []
            with self._rooms_lock:
                for room in self.rooms.values():
                    if now - room.last_activity > room.ttl_seconds:
                        expired.append(room.room_id)
            for rid in expired:
                self.close_room(rid, reason="idle timeout")

    def serve_forever(self) -> None:
        self.start_http()
        self._reaper = threading.Thread(target=self._reap_loop, name="relay-reaper", daemon=True)
        self._reaper.start()
        print(
            json.dumps(
                {
                    "event": "ready",
                    "http_host": self.http_host,
                    "http_port": self.http_port,
                    "udp_port_base": self.udp_port_base,
                    "advertise_host": self.advertise_host,
                    "max_rooms": self.max_rooms,
                },
                separators=(",", ":"),
            ),
            flush=True,
        )
        try:
            while not self._stop.wait(0.5):
                pass
        finally:
            self.shutdown()

    def shutdown(self) -> None:
        if self._stop.is_set():
            return
        self._stop.set()
        if self._httpd is not None:
            self._httpd.shutdown()
            self._httpd.server_close()
        with self._rooms_lock:
            rooms = list(self.rooms.values())
        for room in rooms:
            room.stop(reason="shutdown")
        with self._rooms_lock:
            self.rooms.clear()


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="recomp-net link-cable UDP relay")
    parser.add_argument("--bind-host", default="0.0.0.0", help="UDP bind address (default 0.0.0.0)")
    parser.add_argument(
        "--advertise-host",
        default="",
        help="host:port advertised to clients (default: 127.0.0.1 when bind is 0.0.0.0)",
    )
    parser.add_argument(
        "--udp-port",
        type=int,
        default=0,
        help="first UDP port for rooms; rooms use consecutive ports (0 = OS-assigned)",
    )
    parser.add_argument("--max-rooms", type=int, default=64)
    parser.add_argument("--http-host", default="127.0.0.1")
    parser.add_argument("--http-port", type=int, default=8766)
    parser.add_argument("--api-token", default="", help="require this bearer token for mutating API calls")
    parser.add_argument("--room-ttl", type=float, default=300.0, help="idle seconds before a room closes (0 = never)")
    parser.add_argument(
        "--no-magic-check",
        action="store_true",
        help="with --session enforcement, do not require the RNET magic (testing only)",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    args = build_arg_parser().parse_args(argv)
    server = RelayServer(
        bind_host=args.bind_host,
        advertise_host=args.advertise_host,
        udp_port_base=args.udp_port,
        max_rooms=args.max_rooms,
        http_host=args.http_host,
        http_port=args.http_port,
        api_token=args.api_token,
        room_ttl=args.room_ttl,
        require_rnet_magic=not args.no_magic_check,
    )

    def stop(_sig: int, _frame: Any) -> None:
        server.shutdown()

    signal.signal(signal.SIGINT, stop)
    signal.signal(signal.SIGTERM, stop)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        server.shutdown()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
