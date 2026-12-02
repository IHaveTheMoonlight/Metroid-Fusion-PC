#!/usr/bin/env python3
"""End-to-end self-test for netplay/relay.py with two UDP clients.

Runs the real relay executable as a subprocess, drives its HTTP room API, and
proves the forwarding rules a recomp-net link-cable session depends on:

* a room learns exactly two client endpoints and forwards both ways;
* no echo back to the sender;
* a third endpoint is refused;
* the optional session-id filter drops stale/foreign datagrams;
* rooms are isolated and closeable through the token-protected API.

No game code and no recomp-net code is involved here; session-level proof is
``session_relay_test.py``.
"""
from __future__ import annotations

import json
import os
import pathlib
import signal
import socket
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request

HERE = pathlib.Path(__file__).resolve().parent
RELAY = HERE / "relay.py"
MAGIC = 0x524E4554
SESSION_A = 0xC0FFEE01
SESSION_B = 0xC0FFEE02

checks = 0


def check(condition: bool, label: str) -> None:
    global checks
    if not condition:
        raise AssertionError(f"FAILED: {label}")
    checks += 1
    print(f"  ok  {label}")


def http_json(method: str, url: str, body: dict | None = None, token: str | None = None) -> tuple[int, dict]:
    data = None
    headers = {"Content-Type": "application/json"}
    if body is not None:
        data = json.dumps(body).encode()
    if token:
        headers["Authorization"] = f"Bearer {token}"
    request = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(request, timeout=3) as response:
            payload = response.read()
            return response.status, json.loads(payload) if payload else {}
    except urllib.error.HTTPError as exc:
        payload = exc.read()
        return exc.code, json.loads(payload) if payload else {}


def packet(session_id: int, marker: bytes, body: bytes = b"") -> bytes:
    """A recomp-net-shaped datagram: magic, type, session, marker, checksum."""
    assert len(marker) == 4
    return struct.pack("<IHI", MAGIC, 1, session_id) + marker + body + b"\0\0\0\0"


def recv_exact(sock: socket.socket, expected: bytes, label: str) -> None:
    data = sock.recv(65535)
    check(data == expected, label)


def recv_nothing(sock: socket.socket, label: str) -> None:
    try:
        data = sock.recv(65535)
    except socket.timeout:
        check(True, label)
        return
    raise AssertionError(f"FAILED: {label}: got {data!r}")


def start_relay() -> tuple[subprocess.Popen, int]:
    proc = subprocess.Popen(
        [
            sys.executable,
            str(RELAY),
            "--bind-host", "127.0.0.1",
            "--advertise-host", "127.0.0.1",
            "--udp-port", "0",
            "--http-host", "127.0.0.1",
            "--http-port", "0",
            "--room-ttl", "0",
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    assert proc.stdout is not None
    line = proc.stdout.readline()
    if not line:
        stderr = proc.stderr.read() if proc.stderr else ""
        raise AssertionError(f"relay did not start: {stderr}")
    ready = json.loads(line)
    check(ready.get("event") == "ready", "relay announces readiness")
    return proc, int(ready["http_port"])


def udp_client() -> socket.socket:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("127.0.0.1", 0))
    sock.settimeout(0.35)
    return sock


def main() -> int:
    proc, http_port = start_relay()
    base = f"http://127.0.0.1:{http_port}"
    clients: list[socket.socket] = []
    try:
        status, health = http_json("GET", f"{base}/health")
        check(status == 200 and health.get("ok") is True, "GET /health")

        status, room = http_json("POST", f"{base}/rooms", {"session_id": SESSION_A, "name": "selftest"})
        check(status == 201, "POST /rooms creates a room")
        check(room.get("session_id") == SESSION_A, "room keeps the requested session id")
        relay_port = int(room["udp_port"])
        relay_addr = ("127.0.0.1", relay_port)
        check(room.get("relay_endpoint") == f"127.0.0.1:{relay_port}", "relay advertises one endpoint")
        token = room["token"]

        a, b, c = udp_client(), udp_client(), udp_client()
        clients += [a, b, c]

        a_packet = packet(SESSION_A, b"A001", b"hello-from-a")
        b_packet = packet(SESSION_A, b"B001", b"hello-from-b")

        a.sendto(a_packet, relay_addr)
        recv_nothing(b, "first client's datagram is dropped while alone")

        b.sendto(b_packet, relay_addr)
        recv_exact(a, b_packet, "A receives B through the relay")
        recv_nothing(b, "relay does not echo B to itself")

        a.sendto(a_packet, relay_addr)
        recv_exact(b, a_packet, "B receives A through the relay")
        recv_nothing(a, "relay does not echo A to itself")

        c.sendto(packet(SESSION_A, b"C001", b"third"), relay_addr)
        recv_nothing(a, "a third client cannot reach A")
        recv_nothing(b, "a third client cannot reach B")
        recv_nothing(c, "a third client gets nothing back")

        a.sendto(packet(SESSION_A + 1, b"A002", b"wrong-session"), relay_addr)
        recv_nothing(b, "a datagram with the wrong session id is dropped")

        a.sendto(packet(SESSION_A, b"A003", b"right-session"), relay_addr)
        recv_exact(b, packet(SESSION_A, b"A003", b"right-session"), "correct session id still forwards")

        status, stats = http_json("GET", f"{base}/rooms/{room['room_id']}")
        check(status == 200 and stats["client_count"] == 2 and stats["ready"] is True, "room reports two clients")
        check(stats["packets_in"] >= 6, "packet counters count input")
        check(stats["packets_out"] >= 3, "packet counters count forwarded output")
        check(stats["dropped_third_client"] >= 1, "third-client drops are counted")
        check(stats["dropped_bad_session"] >= 1, "session-mismatch drops are counted")
        check(stats["dropped_no_peer"] >= 1, "pre-peer drops are counted")

        status, joined = http_json("POST", f"{base}/rooms/{room['room_id']}/join", {})
        check(status == 200 and joined["ready"] is True, "join lookup reports the room ready")

        status, room2 = http_json("POST", f"{base}/rooms", {"session_id": SESSION_B, "name": "selftest-2"})
        check(status == 201 and room2["udp_port"] != relay_port, "a second room gets its own UDP socket")
        d, e = udp_client(), udp_client()
        clients += [d, e]
        d.sendto(packet(SESSION_B, b"D001", b"room-two"), ("127.0.0.1", int(room2["udp_port"])))
        recv_nothing(e, "room two has no peer yet")
        e.sendto(packet(SESSION_B, b"E001", b"room-two-b"), ("127.0.0.1", int(room2["udp_port"])))
        recv_exact(d, packet(SESSION_B, b"E001", b"room-two-b"), "room two forwards independently")
        recv_nothing(a, "room two traffic does not leak into room one")

        status, _ = http_json("DELETE", f"{base}/rooms/{room2['room_id']}")
        check(status == 403, "DELETE without the room token is refused")
        status, _ = http_json("DELETE", f"{base}/rooms/{room2['room_id']}", token=room2["token"])
        check(status == 200, "DELETE with the room token closes the room")
        d.sendto(packet(SESSION_B, b"D002", b"after-close"), ("127.0.0.1", int(room2["udp_port"])))
        recv_nothing(e, "a closed room forwards nothing")

        status, _ = http_json("DELETE", f"{base}/rooms/{room['room_id']}", token=token)
        check(status == 200, "first room also closes cleanly")
    finally:
        for sock in clients:
            sock.close()
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
        stderr = proc.stderr.read() if proc.stderr else ""
        if proc.returncode not in (0, -signal.SIGTERM):
            print(stderr, file=sys.stderr)
            raise AssertionError(f"relay exited {proc.returncode}")
        check(proc.returncode in (0, -signal.SIGTERM), "relay shuts down on SIGTERM")

    print(f"relay selftest: PASS ({checks} checks)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
