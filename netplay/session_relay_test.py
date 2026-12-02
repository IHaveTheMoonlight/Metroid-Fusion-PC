#!/usr/bin/env python3
"""Two real recomp-net sessions through netplay/relay.py.

Unlike relay_selftest.py (raw UDP), this drives ``rnet_session_create`` /
``rnet_session_start_lan`` / ``pump`` / ``try_admit`` in two separate processes
and requires both to agree on a digest of every published input row. That is
the same session/transport code the GBA netplay runtime links.

The guest starts first and the host one second later, so the relay's "learn
both endpoints, drop until the peer exists" behaviour is exercised rather than
avoided. Both peers bind ``127.0.0.1:0`` exactly as a relayed launcher launch
does (``bind_endpoint = 0.0.0.0:0`` in the real game).

Usage:
    python3 netplay/session_relay_test.py [path/to/session_probe]
"""
from __future__ import annotations

import json
import pathlib
import subprocess
import sys
import time
import urllib.error
import urllib.request

HERE = pathlib.Path(__file__).resolve().parent
RELAY = HERE / "relay.py"
DEFAULT_PROBE = HERE / "build" / "session_probe"
SESSION_ID = 0x51A7E001
TICKS = 120
DELAY = 6
# Roughly the size of a GBA boot snapshot, so the relay carries a launch-sized
# STATE_BEGIN/CHUNK/ACK burst as well as the small input packets.
TRANSFER_BYTES = 1 << 20


def http_json(method: str, url: str, body: dict | None = None, token: str | None = None):
    data = json.dumps(body).encode() if body is not None else None
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    request = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(request, timeout=5) as response:
            payload = response.read()
            return response.status, json.loads(payload) if payload else {}
    except urllib.error.HTTPError as exc:
        payload = exc.read()
        return exc.code, json.loads(payload) if payload else {}


def start_relay():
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
        raise RuntimeError(proc.stderr.read() if proc.stderr else "relay did not start")
    ready = json.loads(line)
    return proc, int(ready["http_port"])


def spawn_probe(probe: pathlib.Path, slot: int, peer_port: int, ticks: int):
    return subprocess.Popen(
        [
            str(probe),
            "--slot", str(slot),
            "--session", str(SESSION_ID),
            "--bind", "127.0.0.1:0",
            "--peer", f"127.0.0.1:{peer_port}",
            "--delay", str(DELAY),
            "--ticks", str(ticks),
            "--timeout-ms", "25000",
            "--transfer-bytes", str(TRANSFER_BYTES),
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def run_probe(proc, timeout: float):
    try:
        out, err = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, err = proc.communicate()
        raise AssertionError(f"probe timed out\nstdout:\n{out}\nstderr:\n{err}")
    return proc.returncode, out, err


def extract_hash(output: str) -> str:
    for line in output.splitlines():
        if line.startswith("OK ") and "hash=" in line:
            return line.rsplit("hash=", 1)[1].strip()
    raise AssertionError(f"no OK/hash line in probe output:\n{output}")


def main() -> int:
    probe = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else DEFAULT_PROBE
    if not probe.is_file():
        print(f"session_probe not found at {probe}", file=sys.stderr)
        print("build it with: cmake -S netplay -B netplay/build -G Ninja && "
              "cmake --build netplay/build", file=sys.stderr)
        return 2

    relay, http_port = start_relay()
    probes = []
    base = f"http://127.0.0.1:{http_port}"
    try:
        status, room = http_json("POST", f"{base}/rooms", {"session_id": SESSION_ID, "name": "session-probe"})
        assert status == 201, room
        relay_port = int(room["udp_port"])
        relay_endpoint = room["relay_endpoint"]
        print(f"relay room {room['room_id']} at {relay_endpoint} (session {SESSION_ID:#x})")

        guest = spawn_probe(probe, 1, relay_port, TICKS)
        probes.append(guest)
        print("guest  (seat 1) started first; waiting 1.0 s before the host")
        time.sleep(1.0)
        host = spawn_probe(probe, 0, relay_port, TICKS)
        probes.append(host)

        guest_rc, guest_out, guest_err = run_probe(guest, 40)
        host_rc, host_out, host_err = run_probe(host, 40)

        for label, rc, out, err in (("guest", guest_rc, guest_out, guest_err),
                                    ("host", host_rc, host_out, host_err)):
            print(f"--- {label} rc={rc} ---")
            print(out.strip())
            if err.strip():
                print(err.strip(), file=sys.stderr)
            assert rc == 0, f"{label} exited {rc}"
            assert f"admitted={TICKS}" in out, f"{label} did not admit {TICKS} ticks"
            assert "RUNNING" in out, f"{label} never reached RUNNING"
            assert f"TRANSFER slot={1 if label == 'guest' else 0} bytes={TRANSFER_BYTES} ok" in out, \
                f"{label} did not complete the launch-sized state transfer"

        guest_hash = extract_hash(guest_out)
        host_hash = extract_hash(host_out)
        assert guest_hash == host_hash, f"published rows differ: guest {guest_hash} host {host_hash}"
        print(f"both peers agreed on {TICKS} published rows (hash {guest_hash})")

        status, stats = http_json("GET", f"{base}/rooms/{room['room_id']}")
        assert status == 200 and stats["client_count"] == 2 and stats["ready"] is True, stats
        assert stats["packets_out"] >= TICKS, stats
        assert stats["dropped_no_peer"] > 0, "the guest started before the host; early datagrams must be dropped"
        print(f"relay forwarded {stats['packets_out']} datagrams "
              f"({stats['packets_in']} in, {stats['dropped_no_peer']} before the peer existed)")

        # A third process with the wrong session id must never link. The relay's
        # session filter and recomp-net's own header check both reject it.
        wrong = subprocess.Popen(
            [
                str(probe),
                "--slot", "0",
                "--session", str(SESSION_ID + 1),
                "--bind", "127.0.0.1:0",
                "--peer", f"127.0.0.1:{relay_port}",
                "--delay", str(DELAY),
                "--ticks", "1",
                "--timeout-ms", "1500",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        probes.append(wrong)
        rc, out, err = run_probe(wrong, 10)
        assert rc == 4, f"wrong-session probe should time out, rc={rc}\n{out}\n{err}"
        assert "RUNNING" not in out, f"wrong-session probe linked:\n{out}"
        print("wrong-session third process never reached RUNNING")

        status, _ = http_json("DELETE", f"{base}/rooms/{room['room_id']}", token=room["token"])
        assert status == 200, "room close failed"
        print("session relay test: PASS")
        return 0
    finally:
        for proc in probes:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
        relay.terminate()
        try:
            relay.wait(timeout=5)
        except subprocess.TimeoutExpired:
            relay.kill()
            relay.wait(timeout=5)


if __name__ == "__main__":
    raise SystemExit(main())
