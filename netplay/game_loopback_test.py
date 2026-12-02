#!/usr/bin/env python3
"""Two real MetroidFusionRecomp instances over netplay/relay.py.

This is the end-to-end check: the actual game binary, the actual GBA
simulation, the actual GbaNetplayMatch startup/checkpoint code, two UDP
sockets and one transparent relay. Video/audio use SDL's dummy drivers, so no
display is required.

The binary must have been built with netplay enabled (``GBARECOMP_NETPLAY``)
and must accept the ``--netplay-*`` arguments. If it does not, the script
explains what is missing instead of pretending to pass.

Each instance gets its own save and checkpoint path. The game writes its
paired checkpoint at the planned finish tick; both archives must be
byte-identical, which proves the two simulations agreed on the same state.

Usage:
    python3 netplay/game_loopback_test.py [--exe build/host/MetroidFusionRecomp]
                                          [--rom "Metroid Fusion (USA).gba"]
                                          [--bios bios/open_gba_bios.bin]
                                          [--frames 120]
"""
from __future__ import annotations

import argparse
import json
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
RELAY = HERE / "relay.py"
SESSION_ID = 0x4D465031  # fresh per match in real use; any nonzero u32 here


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
    return proc, int(json.loads(line)["http_port"])


def instance_command(exe: pathlib.Path, rom: pathlib.Path, bios: pathlib.Path,
                     save: pathlib.Path, checkpoint: pathlib.Path,
                     relay_port: int, seat: int, frames: int,
                     rollback: bool) -> list[str]:
    command = [
        str(exe),
        "--rom", str(rom),
        "--bios", str(bios),
        "--save", str(save),
        "--frames", str(frames),
        "--netplay-bind", "0.0.0.0:0",
        "--netplay-peer", f"127.0.0.1:{relay_port}",
        "--netplay-seat", str(seat),
        "--netplay-session", str(SESSION_ID),
        "--netplay-delay", "6",
        "--netplay-checkpoint", str(checkpoint),
    ]
    if not rollback:
        command.append("--netplay-delay-sync")
    return command


def run_two(exe: pathlib.Path, rom: pathlib.Path, bios: pathlib.Path,
            frames: int, work: pathlib.Path, rollback: bool) -> tuple[bool, str]:
    relay, http_port = start_relay()
    processes: list[subprocess.Popen] = []
    try:
        status, room = http_json(
            "POST", f"http://127.0.0.1:{http_port}/rooms",
            {"session_id": SESSION_ID, "name": "metroid-fusion-game-loopback"},
        )
        if status != 201:
            return False, f"relay room creation failed: {room}"
        relay_port = int(room["udp_port"])
        env = dict(os.environ)
        env["SDL_VIDEODRIVER"] = "dummy"
        env["SDL_AUDIODRIVER"] = "dummy"
        # A stale recomp-net env var must not silently alter the run.
        for key in list(env):
            if key.startswith(("RNET_", "GBA_RB_", "RBE_RB_", "GBA_TEST_")):
                del env[key]

        logs: list[pathlib.Path] = []
        checkpoints: list[pathlib.Path] = []
        for seat in (0, 1):
            seat_dir = work / f"seat{seat}"
            seat_dir.mkdir(parents=True, exist_ok=True)
            save = seat_dir / "cartridge.sav"
            checkpoint = seat_dir / "session.paired"
            checkpoints.append(checkpoint)
            log = seat_dir / "run.log"
            logs.append(log)
            command = instance_command(exe, rom, bios, save, checkpoint, relay_port, seat, frames,
                                       rollback)
            with log.open("w", encoding="utf-8") as stream:
                proc = subprocess.Popen(command, cwd=seat_dir, env=env,
                                        stdout=stream, stderr=subprocess.STDOUT)
            processes.append(proc)
            print(f"started seat {seat} (pid {proc.pid})")
            time.sleep(1.0)  # let the host link first; the guest retries anyway

        deadline = time.monotonic() + 180
        while any(p.poll() is None for p in processes):
            if time.monotonic() > deadline:
                for p in processes:
                    if p.poll() is None:
                        p.kill()
                return False, "instances did not exit within 180 s"
            time.sleep(0.5)

        codes = [p.returncode for p in processes]
        text = "\n".join(
            f"--- seat {i} rc={codes[i]} ---\n{logs[i].read_text(errors='replace')}"
            for i in range(2)
        )
        if any(code != 0 for code in codes):
            return False, f"non-zero exit {codes}\n{text}"
        for i, log in enumerate(logs):
            body = log.read_text(errors="replace")
            if "netplay agreed tick=" not in body:
                return False, f"seat {i} never reached the agreed checkpoint\n{text}"
            if "netplay saved pair=" not in body:
                return False, f"seat {i} did not save its paired checkpoint\n{text}"
        if any(not path.exists() for path in checkpoints):
            return False, f"missing checkpoint archive\n{text}"
        if checkpoints[0].read_bytes() != checkpoints[1].read_bytes():
            return False, f"the two paired archives differ\n{text}"

        status, stats = http_json("GET", f"http://127.0.0.1:{http_port}/rooms/{room['room_id']}")
        if status != 200 or stats.get("client_count") != 2:
            return False, f"relay did not see two clients: {stats}"
        if stats.get("packets_out", 0) < 100:
            return False, f"relay forwarded too few datagrams: {stats}"
        summary = (
            f"mode={'rollback' if rollback else 'delay-sync'}; both instances exited 0; "
            f"agreed checkpoint archives are identical "
            f"({checkpoints[0].stat().st_size} bytes); relay forwarded "
            f"{stats['packets_out']} datagrams ({stats['packets_in']} in, "
            f"{stats['dropped_no_peer']} before the peer existed)\n{text}"
        )
        return True, summary
    finally:
        for proc in processes:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
        relay.terminate()
        try:
            relay.wait(timeout=5)
        except subprocess.TimeoutExpired:
            relay.kill()
            relay.wait(timeout=5)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default=str(ROOT / "build" / "host" / "MetroidFusionRecomp"))
    parser.add_argument("--rom", default=str(ROOT / "Metroid Fusion (USA).gba"))
    parser.add_argument("--bios", default=str(ROOT / "bios" / "open_gba_bios.bin"))
    parser.add_argument("--frames", type=int, default=120)
    parser.add_argument("--rollback", action="store_true",
                        help="use rollback (default game mode) instead of --netplay-delay-sync")
    parser.add_argument("--keep", action="store_true", help="keep the working directory")
    args = parser.parse_args()

    exe = pathlib.Path(args.exe).resolve()
    rom = pathlib.Path(args.rom).resolve()
    bios = pathlib.Path(args.bios).resolve()
    for label, path in (("executable", exe), ("ROM", rom), ("BIOS", bios)):
        if not path.is_file():
            print(f"{label} not found: {path}", file=sys.stderr)
            return 2
    if b"--netplay-bind" not in exe.read_bytes():
        print(
            "this executable does not contain the --netplay-* options.\n"
            "Rebuild with -DGBARECOMP_NETPLAY=ON and the game main.cpp wired to\n"
            "make_gba_netplay_launch + parse_gba_netplay_arguments.",
            file=sys.stderr,
        )
        return 2

    work = pathlib.Path(tempfile.mkdtemp(prefix="mf-game-loopback-"))
    print(f"work dir: {work}")
    ok, message = run_two(exe, rom, bios, args.frames, work, args.rollback)
    print(message)
    if ok:
        print("game loopback test: PASS")
        if not args.keep:
            shutil.rmtree(work, ignore_errors=True)
        return 0
    print("game loopback test: FAIL (logs kept above)", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
