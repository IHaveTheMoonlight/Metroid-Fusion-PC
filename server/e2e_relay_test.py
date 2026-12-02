"""End-to-end: uwucammie lobby module + relay + two real game instances."""
import argparse
import asyncio
import hashlib
import os
import random
import shutil
import statistics
import tempfile
import sys
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, os.path.join(os.path.dirname(__file__)))
import mf_online  # noqa: E402
from aiohttp import web  # noqa: E402
from aiohttp.test_utils import TestClient, TestServer  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
GAME = os.path.join(ROOT, "build/host/MetroidFusionRecomp")
SECRET = "a" * 64
FRAME_MS = 280896 * 1000 / 16777216


class FakeDB:
    async def get(self, key):
        rows = {
            "gamesession:s1": {"secret": hashlib.sha256(SECRET.encode()).hexdigest(),
                               "expires": 9999999999, "project": "metroid-fusion",
                               "account": "a1", "epoch": 1},
            "account:a1": {"id": "a1", "name": "Cammie", "verified": True, "epoch": 1},
            "gamesession:s2": {"secret": hashlib.sha256(SECRET.encode()).hexdigest(),
                               "expires": 9999999999, "project": "metroid-fusion",
                               "account": "a2", "epoch": 1},
            "account:a2": {"id": "a2", "name": "Ridley", "verified": True, "epoch": 1},
        }
        v = rows.get(key)
        return SimpleNamespace(revision=1 if v else 0, value=v or {})


class ImpairedPeer(asyncio.DatagramProtocol):
    """One player's UDP endpoint. The real relay sees a distinct NAT mapping."""
    def __init__(self, relay, seat, broadband):
        self.relay = relay
        self.seat = seat
        self.broadband = broadband
        self.rng = random.Random(1009 + seat)
        self.client = None
        self.pending = set()
        self.drops = [0, 0]
        self.forwarded = [0, 0]

    def connection_made(self, transport):
        self.transport = transport
        self.loop = asyncio.get_running_loop()
        self.started = self.loop.time()

    def datagram_received(self, packet, address):
        downlink = address == self.relay
        if downlink:
            target = self.client
            if target is None:
                return
        else:
            if self.client is None:
                self.client = address
            if address != self.client:
                return
            target = self.relay
        direction = int(downlink)
        elapsed = self.loop.time() - self.started
        # Independent uplink/downlink jitter, with a lasting slow path on
        # one side followed by recovery and a brief loss burst on the other.
        phase = (int(elapsed / 2.5) + self.seat + 2 * direction) % 4
        if self.broadband:
            low, high = ((2, 7), (4, 12), (8, 16), (3, 10))[phase]
            loss = 0.01
        else:
            low, high = ((8, 18), (22, 49), (44, 95), (13, 34))[phase]
            loss = 0.015 if elapsed < 2.5 or phase != 2 else 0.07
        if self.rng.random() < loss:
            self.drops[direction] += 1
            return

        def deliver():
            self.pending.discard(handle)
            self.transport.sendto(packet, target)
            self.forwarded[direction] += 1

        handle = self.loop.call_later(self.rng.uniform(low, high) / 1000, deliver)
        self.pending.add(handle)

    def close(self):
        for handle in self.pending:
            handle.cancel()
        self.pending.clear()
        self.transport.close()


def frame_gaps(path, seat, expected_frames, max_gap_ms):
    frames = [tuple(map(int, line.split())) for line in path.read_text().splitlines()]
    assert [tick for tick, _ in frames] == list(range(expected_frames)), (
        f"seat {seat} did not present each simulation frame exactly once before save and leave"
    )
    gaps = [(current - previous) / 1000 for (_, previous), (_, current) in zip(frames, frames[1:])]
    if not gaps:
        print(f"Seat {seat} presented one frame")
        return True
    p99 = gaps[0] if len(gaps) == 1 else statistics.quantiles(gaps, n=100, method="inclusive")[98]
    peak = max(gaps)
    late_frames = sum(gap > FRAME_MS * 2 for gap in gaps)
    print(f"Seat {seat} {len(frames)} real frames, P99 gap {p99:.2f} ms, "
          f"peak {peak:.2f} ms at tick {frames[gaps.index(peak) + 1][0]}, "
          f"{late_frames} gaps over two frame periods")
    return max_gap_ms is None or peak <= max_gap_ms


async def main(options, work):
    mf_online.RELAY_HOST = "127.0.0.1"
    mf_online.RELAY_PORT_MIN, mf_online.RELAY_PORT_MAX = 43100, 43199
    app = web.Application()
    app["db"] = FakeDB()
    mf_online.register_routes(app)
    client = TestClient(TestServer(app))
    await client.start_server()
    try:
        async def auth(sid):
            r = await client.post("/api/mf/auth", json={"project": "metroid-fusion",
                                                        "session_id": sid, "session_secret": SECRET})
            assert r.status == 200, await r.text()
            return (await r.json())["token"]

        ta, tb = await auth("s1"), await auth("s2")
        ha = {"Authorization": "Bearer " + ta}
        hb = {"Authorization": "Bearer " + tb}
        r = await client.post("/api/mf/lobby/create", headers=ha, json={"name": "Cammie's room"})
        assert r.status == 200, await r.text()
        room = await r.json()
        code, relay = room["code"], room["relay"]
        r = await client.post("/api/mf/lobby/join", headers=hb, json={"code": code, "name": "Ridley"})
        assert r.status == 200, await r.text()
        for h in (ha, hb):
            r = await client.post("/api/mf/lobby/ready", headers=h, json={"code": code, "ready": True})
            assert r.status == 200, await r.text()
        r = await client.post("/api/mf/lobby/start", headers=ha, json={"code": code})
        assert r.status == 200, await r.text()
        started = await r.json()
        assert started["started"] and started["session_id"] == room["session_id"]

        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
                   GBARECOMP_SELFHEAL_RECOMPILE="0")
        base = ["--config", "game.toml", "--mute", "--frames", str(options.frames),
                "--rom", str(options.rom), "--bios", "bios/open_gba_bios.bin"]
        if options.campaign:
            campaign = work / "campaign.paired"
            shutil.copyfile(options.campaign, campaign)
            base += ["--netplay-campaign", str(campaign)]

        async def run_peer(seat, trace):
            target = relay
            proxy = None
            if options.variable or options.broadband:
                address, port = relay.rsplit(":", 1)
                transport, proxy = await asyncio.get_running_loop().create_datagram_endpoint(
                    lambda: ImpairedPeer((address, int(port)), seat, options.broadband),
                    local_addr=("127.0.0.1", 0))
                target = "127.0.0.1:" + str(transport.get_extra_info("sockname")[1])
            peer_env = dict(env, MF_TEST_SEAT=str(seat), MF_FRAME_TIMES=str(work / f"{seat}.time"))
            if options.measure_gaps or options.max_gap_ms is not None:
                peer_env["GBARECOMP_NETPLAY_FRAME_TIMES"] = str(work / f"{seat}.frames")
            if trace:
                peer_env["GBARECOMP_NETPLAY_INPUT_REPLAY"] = str(trace)
            executable = options.guest_game if seat == 1 and options.guest_game else options.game
            argv = [str(executable)] + base + ["--netplay-bind", "127.0.0.1:0", "--netplay-peer", target,
                           "--netplay-seat", str(seat), "--netplay-session", str(room["session_id"]),
                           "--save", str(work / f"{seat}.sav"),
                           "--netplay-checkpoint", str(work / f"{seat}.paired")]
            log_path = work / f"{seat}.log"
            try:
                with log_path.open("wb") as log:
                    process = await asyncio.create_subprocess_exec(*argv, cwd=ROOT, env=peer_env,
                                                                    stdout=log, stderr=log)
                    try:
                        status = await asyncio.wait_for(process.wait(), options.frames / 10 + 120)
                    finally:
                        if process.returncode is None:
                            process.kill()
                            await process.wait()
                assert status == 0, f"seat {seat} exited {status}\n{log_path.read_text()[-5000:]}"
                if proxy:
                    print(f"Seat {seat} UDP uplink/downlink: delivered {proxy.forwarded}, dropped {proxy.drops}")
                    assert all(proxy.forwarded) and sum(proxy.drops)
            finally:
                if proxy:
                    proxy.close()

        await asyncio.gather(run_peer(0, options.host_input), run_peer(1, options.guest_input))
        host, guest = [(work / f"{seat}.paired").read_bytes() for seat in range(2)]
        assert host == guest and len(host) > 100000
        print(f"Relay co-op agreed after {options.frames} frames ({len(host)} checkpoint bytes)")
        if options.measure_gaps or options.max_gap_ms is not None:
            within_budget = [frame_gaps(work / f"{seat}.frames", seat, options.frames, options.max_gap_ms)
                             for seat in range(2)]
            assert all(within_budget), f"frame gap exceeded {options.max_gap_ms:g} ms"
    finally:
        await client.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, default=Path(GAME))
    parser.add_argument("--guest-game", type=Path, help="Override the guest executable or use a wrapper")
    parser.add_argument("--rom", type=Path, default=Path(ROOT) / "Metroid Fusion (USA).gba")
    parser.add_argument("--frames", type=int, default=600)
    parser.add_argument("--campaign", type=Path)
    parser.add_argument("--host-input", type=Path, help="Frame-indexed KEYINPUT trace")
    parser.add_argument("--guest-input", type=Path, help="Frame-indexed KEYINPUT trace")
    profile = parser.add_mutually_exclusive_group()
    profile.add_argument("--variable", action="store_true", help="Apply sharp WAN latency swings and loss bursts")
    profile.add_argument("--broadband", action="store_true", help="Apply lighter, varying latency and 1% packet loss")
    parser.add_argument("--measure-gaps", action="store_true", help="Measure real frame gaps on both clients")
    parser.add_argument("--max-gap-ms", type=float, help="Fail if either client exceeds this gap")
    parser.add_argument("--output", type=Path, help="Retain logs and checkpoints in a new directory")
    options = parser.parse_args()
    for name in ("game", "guest_game", "rom", "campaign", "host_input", "guest_input"):
        value = getattr(options, name)
        if value is not None:
            setattr(options, name, value.resolve())
    if options.frames < 1:
        parser.error("--frames must be positive")
    if options.max_gap_ms is not None and not options.max_gap_ms > 0:
        parser.error("--max-gap-ms must be positive")
    if options.output:
        options.output = options.output.resolve()
        options.output.mkdir()
        asyncio.run(main(options, options.output))
    else:
        with tempfile.TemporaryDirectory(prefix="mf-relay-test-") as folder:
            asyncio.run(main(options, Path(folder)))
