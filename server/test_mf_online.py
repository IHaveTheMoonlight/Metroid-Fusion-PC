import asyncio
import hashlib
import os
import socket
import sys
import threading
import time
from types import SimpleNamespace

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "server"))
import mf_online  # noqa: E402
from aiohttp import web  # noqa: E402
from aiohttp.test_utils import TestClient, TestServer  # noqa: E402

SESSION_SECRET = "a" * 64


class FakeDB:
    def __init__(self):
        self.rows = {
            "gamesession:session1": {"secret": hashlib.sha256(SESSION_SECRET.encode()).hexdigest(),
                                     "expires": 9999999999, "project": "metroid-fusion",
                                     "account": "acct1", "epoch": 1},
            "account:acct1": {"id": "acct1", "name": "Cammie", "verified": True, "epoch": 1},
            "gamesession:session2": {"secret": hashlib.sha256(("b" * 64).encode()).hexdigest(),
                                     "expires": 9999999999, "project": "metroid-fusion",
                                     "account": "acct2", "epoch": 1},
            "account:acct2": {"id": "acct2", "name": "Ridley", "verified": True, "epoch": 1},
        }

    async def get(self, key):
        value = self.rows.get(key)
        return SimpleNamespace(revision=1, value=value) if value else SimpleNamespace(revision=0, value={})


async def auth(client, sid, secret):
    r = await client.post("/api/mf/auth", json={"project": "metroid-fusion", "session_id": sid, "session_secret": secret})
    assert r.status == 200, await r.text()
    return await r.json()


async def main():
    mf_online.RELAY_PORT_MIN, mf_online.RELAY_PORT_MAX = 43100, 43199
    # Plain default web.Application() — register_routes() must raise client_max_size
    # so >512 KiB MFS2 skins (>1 MiB hex JSON) succeed without extra app boilerplate.
    app = web.Application()
    app["db"] = FakeDB()
    mf_online.register_routes(app)
    client = TestClient(TestServer(app))
    await client.start_server()
    try:
        a = await auth(client, "session1", SESSION_SECRET)
        b = await auth(client, "session2", "b" * 64)
        assert a["name"] == "Cammie" and b["name"] == "Ridley"
        ha = {"Authorization": "Bearer " + a["token"]}
        hb = {"Authorization": "Bearer " + b["token"]}

        r = await client.post("/api/mf/lobby/create", headers=ha, json={"name": "Fusion room", "max_slots": 2})
        assert r.status == 200, await r.text()
        created = await r.json()
        code = created["code"]
        assert created["seat"] == 0 and created["relay"]
        relay_host, relay_port = created["relay"].rsplit(":", 1)
        relay_port = int(relay_port)

        r = await client.get("/api/mf/lobby/list", headers=hb)
        listing = await r.json()
        assert any(room["code"] == code for room in listing["rooms"])

        assert listing["rooms"][0]["relay"] == created["relay"]
        assert listing["rooms"][0]["host_rtt"] == -1

        # Signed-in guests show their account name even when the launcher
        # sends no name (older builds did, and everyone became "Player").
        r = await client.post("/api/mf/lobby/join", headers=hb, json={"code": code, "name": ""})
        assert r.status == 200, await r.text()
        joined = await r.json()
        assert joined["seat"] == 1 and joined["session_id"] == created["session_id"]
        assert [m["name"] for m in joined["members"]] == ["Cammie", "Ridley"]
        assert all(m["rtt"] == -1 for m in joined["members"])

        # Each player reports its own relay round trip with the room poll.
        r = await client.get(f"/api/mf/lobby/room?code={code}&rtt=37", headers=ha)
        assert r.status == 200
        r = await client.get(f"/api/mf/lobby/room?code={code}&rtt=9999", headers=hb)
        polled = await r.json()
        assert [m["rtt"] for m in polled["members"]] == [37, -1]

        def make_mfs1(entries):
            out = bytearray(b"MFS1")
            for key, payload in entries:
                out += key.to_bytes(4, "little") + payload
            return bytes(out)

        def make_mfs2(scale, entries):
            out = bytearray(b"MFS2" + bytes([scale, 0, 0, 0]))
            for key, payload in entries:
                out += key.to_bytes(4, "little") + payload
            return bytes(out)

        def make_mfs3(scale, sprites, bindings, entries=()):
            out = bytearray(b"MFS3" + bytes([scale, 0]) + len(sprites).to_bytes(2, "little"))
            for w, h, pix in sprites:
                out += w.to_bytes(2, "little") + h.to_bytes(2, "little") + pix
            out += len(bindings).to_bytes(4, "little")
            for oam_off, sp_id, ox, oy, flags, rep_end in bindings:
                out += (oam_off.to_bytes(4, "little") + sp_id.to_bytes(2, "little") +
                        ox.to_bytes(2, "little", signed=True) + oy.to_bytes(2, "little", signed=True) +
                        bytes([flags, rep_end]))
            for key, payload in entries:
                out += key.to_bytes(4, "little") + payload
            return bytes(out)

        assert mf_online._valid_samus_skin(make_mfs3(2, [(16, 16, b"\x22" * 128)], [(0x2C0000, 0, -8, -16, 0, 64)]))
        assert not mf_online._valid_samus_skin(make_mfs3(2, [(16, 16, b"\x22" * 128)], [(0x100000, 0, 0, 0, 0, 64)]))
        assert not mf_online._valid_samus_skin(make_mfs3(2, [(16, 16, b"\x22" * 128)], [(0x2C0000, 1, 0, 0, 0, 64)]))
        assert not mf_online._valid_samus_skin(make_mfs3(2, [(16, 16, b"\x22" * 128)], [(0x2C0000, 0, 0, 0, 4, 64)]))

        def make_mfs4(scale, sprites, bindings):
            out = bytearray(b"MFS4" + bytes([scale, 0]) + len(sprites).to_bytes(2, "little"))
            for w, h, pix in sprites:
                out += w.to_bytes(2, "little") + h.to_bytes(2, "little") + pix
            out += len(bindings).to_bytes(4, "little")
            for oam_off, body, legs, sp_id, ox, oy, flags, rep_end in bindings:
                out += (oam_off.to_bytes(4, "little") + body.to_bytes(4, "little") +
                        legs.to_bytes(4, "little") + sp_id.to_bytes(2, "little") +
                        ox.to_bytes(2, "little", signed=True) + oy.to_bytes(2, "little", signed=True) +
                        bytes([flags, rep_end]))
            return bytes(out)

        spr = [(16, 16, b"\x22" * 128)]
        # One OAM layout told apart by body graphics; the wildcard binding sorts first.
        assert mf_online._valid_samus_skin(make_mfs4(1, spr, [
            (0x2C0000, 0, 0, 0, -8, -16, 0, 128),
            (0x2C0000, 0x2B6000, 0x2B7000, 0, -8, -16, 0, 128),
            (0x2C0000, 0x2B6100, 0x2B7000, 0, -8, -16, 0, 128)]))
        assert not mf_online._valid_samus_skin(make_mfs4(1, spr, [
            (0x2C0000, 0x2B6100, 0, 0, 0, 0, 0, 128), (0x2C0000, 0x2B6000, 0, 0, 0, 0, 0, 128)]))
        assert not mf_online._valid_samus_skin(make_mfs4(1, spr, [(0x2C0000, 0x100000, 0, 0, 0, 0, 0, 128)]))
        assert not mf_online._valid_samus_skin(make_mfs4(1, spr, [(0x2C0000, 0, 0, 1, 0, 0, 0, 128)]))
        # Bits 2-4 (hide the arm cannon, open cannon when armed, missile-mode
        # variant) are MFS4-only; higher bits stay invalid.
        assert mf_online._valid_samus_skin(make_mfs4(1, spr, [(0x2C0000, 0, 0, 0, 0, 0, 4, 128)]))
        assert mf_online._valid_samus_skin(make_mfs4(1, spr, [(0x2C0000, 0, 0, 0, 0, 0, 12, 128)]))
        assert not mf_online._valid_samus_skin(make_mfs4(1, spr, [(0x2C0000, 0, 0, 0, 0, 0, 32, 128)]))
        # A missile-mode variant shares its plain binding's key and sorts after it.
        assert mf_online._valid_samus_skin(make_mfs4(1, spr, [
            (0x2C0000, 0x2B6000, 0, 0, 0, 0, 4, 128), (0x2C0000, 0x2B6000, 0, 0, 0, 0, 20, 128)]))
        assert not mf_online._valid_samus_skin(make_mfs4(1, spr, [
            (0x2C0000, 0x2B6000, 0, 0, 0, 0, 20, 128), (0x2C0000, 0x2B6000, 0, 0, 0, 0, 4, 128)]))
        assert not mf_online._valid_samus_skin(make_mfs4(1, spr, [
            (0x2C0000, 0x2B6000, 0, 0, 0, 0, 4, 128), (0x2C0000, 0x2B6000, 0, 0, 0, 0, 4, 128)]))
        assert not mf_online._valid_samus_skin(make_mfs3(1, spr, [(0x2C0000, 0, 0, 0, 4, 128)]))

        host_skin = make_mfs1([(0x2B505A, b"\x11" * 32)])
        # Build a realistic >550 KiB MFS2 (2x) skin (>1.1 MiB hex JSON) to test body-size limit!
        guest_skin = make_mfs2(2, [(0x2B505A + i * 32, b"\x22" * 128) for i in range(4300)])
        assert len(guest_skin) > 550_000
        ready = "/api/mf/lobby/ready"
        r = await client.post(ready, headers=ha, json={"code": code, "ready": True, "samus_skin": "broken"})
        assert r.status == 400
        # Reject invalid MFS2 scale, unsorted/duplicate keys, out-of-range keys, and palette bit 15.
        for bad in (
            make_mfs2(5, [(0x2B505A, b"\x22" * 32)]),
            make_mfs2(2, [(0x2B505A, b"\x22" * 128), (0x2B505A, b"\x22" * 128)]),
            make_mfs2(2, [(0x2B507A, b"\x22" * 128), (0x2B505A, b"\x22" * 128)]),
            make_mfs2(2, [(0x000000, b"\x22" * 128)]),
            make_mfs2(2, [(0x8028DD7C, b"\x00\x80" + b"\x00" * 30)]),
        ):
            r = await client.post(ready, headers=ha, json={"code": code, "ready": True, "samus_skin": bad.hex()})
            assert r.status == 400
        r = await client.post(ready, headers=ha, json={"code": code, "ready": True, "samus_skin": host_skin.hex()})
        assert r.status == 200, await r.text()
        # Raw binary skin upload on /api/mf/lobby/ready?code=... works and validates too.
        r = await client.post(f"{ready}?code={code}",
                              headers={**hb, "Content-Type": "application/octet-stream"},
                              data=b"not-a-skin")
        assert r.status == 400
        r = await client.post(f"{ready}?code={code}",
                              headers={**hb, "Content-Type": "application/octet-stream"},
                              data=guest_skin)
        assert r.status == 200, await r.text()
        # Same build, different ROM file: the room lists both and refuses to start.
        build, host_rom, guest_rom = "c" * 64, "1" * 40, "2" * 40
        r = await client.post(ready, headers=ha, json={"code": code, "ready": True, "samus_skin": host_skin.hex(),
                                                        "rom": host_rom, "build": build})
        assert r.status == 200, await r.text()
        r = await client.post(ready, headers=hb, json={"code": code, "ready": True, "samus_skin": guest_skin.hex(),
                                                        "rom": guest_rom, "build": build})
        assert r.status == 200, await r.text()
        listed = {m["seat"]: m for m in (await r.json())["members"]}
        assert listed[0]["rom"] == host_rom and listed[1]["rom"] == guest_rom and listed[1]["build"] == build
        r = await client.post("/api/mf/lobby/start", headers=ha, json={"code": code})
        assert r.status == 409 and "ROM file is different" in (await r.json())["error"], await r.text()
        # A different build is named before the ROM.
        r = await client.post(ready, headers=hb, json={"code": code, "ready": True, "samus_skin": guest_skin.hex(),
                                                        "rom": host_rom, "build": "d" * 64})
        assert r.status == 200, await r.text()
        r = await client.post("/api/mf/lobby/start", headers=ha, json={"code": code})
        assert r.status == 409 and "different version" in (await r.json())["error"], await r.text()
        # Malformed values are ignored rather than stored.
        assert mf_online._identity({"rom": "XYZ", "build": "c" * 63}) == {"rom": "", "build": ""}
        r = await client.post(ready, headers=hb, json={"code": code, "ready": True, "samus_skin": guest_skin.hex(),
                                                        "rom": host_rom, "build": build})
        assert r.status == 200, await r.text()
        r = await client.post("/api/mf/lobby/start", headers=ha, json={"code": code})
        assert r.status == 200, await r.text()
        started = await r.json()
        assert started["started"] is True

        r = await client.get(f"/api/mf/lobby/room?code={code}", headers=hb)
        room = await r.json()
        assert room["started"] and len(room["members"]) == 2
        assert room["session_id"] == created["session_id"]
        assert all(member["samus_skin"] for member in room["members"])
        skin_url = f"/api/mf/lobby/samus-skin?code={code}&seat="
        r = await client.get(skin_url + "1", headers=ha)
        assert r.status == 200 and await r.read() == guest_skin
        r = await client.get(skin_url + "0", headers=hb)
        assert r.status == 200 and await r.read() == host_skin
        r = await client.get(skin_url + "0")
        assert r.status == 401
        r = await client.post(ready, headers=hb, json={"code": code, "ready": False})
        assert r.status == 409

        # A fresh 2-player lobby can start immediately with no ready-up step.
        r = await client.post("/api/mf/lobby/create", headers=ha, json={"name": "No ready gate"})
        assert r.status == 200, await r.text()
        nr_code = (await r.json())["code"]
        assert (await r.json())["members"][0]["ready"] is True
        r = await client.post("/api/mf/lobby/join", headers=hb, json={"code": nr_code})
        assert r.status == 200, await r.text()
        assert all(m["ready"] for m in (await r.json())["members"])
        r = await client.post("/api/mf/lobby/start", headers=ha, json={"code": nr_code})
        assert r.status == 200 and (await r.json())["started"] is True, await r.text()
        r = await client.post("/api/mf/lobby/leave", headers=ha, json={"code": nr_code})
        assert r.status == 200

        # The first packet is replayed when the second peer registers.
        # Subsequent packets are forwarded directly.
        loop = asyncio.get_running_loop()

        class Peer(asyncio.DatagramProtocol):
            def __init__(self):
                self.q = asyncio.Queue()

            def datagram_received(self, data, addr):
                self.q.put_nowait(data)

        pa_proto, pb_proto = Peer(), Peer()
        ta, pa = await loop.create_datagram_endpoint(lambda: pa_proto, local_addr=("127.0.0.1", 0))
        tb, pb = await loop.create_datagram_endpoint(lambda: pb_proto, local_addr=("127.0.0.1", 0))
        # A ping probe is echoed and does not take a client slot.
        tp, pp = await loop.create_datagram_endpoint(Peer, local_addr=("127.0.0.1", 0))
        tp.sendto(b"MFPING12345678", ("127.0.0.1", relay_port))
        assert await asyncio.wait_for(pp.q.get(), 1) == b"MFPING12345678"
        tp.close()
        ta.sendto(b"a1", ("127.0.0.1", relay_port))
        await asyncio.sleep(0.05)
        tb.sendto(b"b1", ("127.0.0.1", relay_port))
        assert await asyncio.wait_for(pa_proto.q.get(), 1) == b"b1"
        assert await asyncio.wait_for(pb_proto.q.get(), 1) == b"a1"
        ta.sendto(b"a2", ("127.0.0.1", relay_port))
        assert await asyncio.wait_for(pb_proto.q.get(), 1) == b"a2"
        ta.close(); tb.close()
        await asyncio.sleep(0.2)

        # Reuse the registered endpoints and check that a blocked website
        # event loop cannot hold up either client's datagrams.
        relay = mf_online.ROOMS[code].relay
        relay.stdin.close()
        await asyncio.wait_for(relay.wait(), 1)
        await asyncio.sleep(0.2)
        assert code not in mf_online.ROOMS
        r = await client.post("/api/mf/lobby/create", headers=ha, json={"name": "Isolated relay"})
        assert r.status == 200, await r.text()
        created = await r.json()
        code = created["code"]
        target = ("127.0.0.1", int(created["relay"].rsplit(":", 1)[1]))
        gate = threading.Event()

        def exchange():
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as a, \
                    socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as b:
                for peer in (a, b):
                    peer.bind(("127.0.0.1", 0))
                    peer.settimeout(1)
                a.sendto(b"first", target)
                time.sleep(0.02)
                b.sendto(b"second", target)
                assert a.recv(16) == b"second"
                assert b.recv(16) == b"first"
                gate.set()
                time.sleep(0.08)
                b.settimeout(0.2)
                a.sendto(b"during HTTP stall", target)
                assert b.recv(32) == b"during HTTP stall"

        traffic = loop.run_in_executor(None, exchange)
        while not gate.is_set() and not traffic.done():
            await asyncio.sleep(0.001)
        if gate.is_set():
            time.sleep(0.4)  # deliberately stall the website loop
        await traffic

        r = await client.post("/api/mf/lobby/leave", headers=hb, json={"code": code})
        assert r.status == 200
        r = await client.post("/api/mf/lobby/leave", headers=ha, json={"code": code})
        assert r.status == 200
        assert code not in mf_online.ROOMS

        # Private lobbies appear in /list without exposing their join code, and
        # require the matching code when joined from the list or directly by code.
        r = await client.post("/api/mf/lobby/create", headers=ha,
                              json={"name": "Secret room", "max_slots": 2, "private": True})
        assert r.status == 200, await r.text()
        priv = await r.json()
        pcode = priv["code"]
        pid = priv["id"]
        assert priv["private"] is True and pcode and pid
        assert priv["healthlink"] is False and priv["deathlink"] is False and priv["instant_pickups"] is False
        assert priv["pickup_alerts"] is True  # on by default

        r = await client.get("/api/mf/lobby/list", headers=hb)
        listing = await r.json()
        prow = next(row for row in listing["rooms"] if row["id"] == pid)
        assert prow["private"] is True and prow["code"] == "" and prow["name"] == "Secret room"
        assert prow["healthlink"] is False and prow["deathlink"] is False and prow["instant_pickups"] is False
        assert prow["pickup_alerts"] is True

        r = await client.post("/api/mf/lobby/join", headers=hb, json={"room_id": pid})
        assert r.status == 403
        r = await client.post("/api/mf/lobby/join", headers=hb, json={"room_id": pid, "code": "WRONG1"})
        assert r.status == 403
        r = await client.post("/api/mf/lobby/join", headers=hb, json={"room_id": pid, "code": pcode.lower()})
        assert r.status == 200, await r.text()
        assert (await r.json())["code"] == pcode

        r = await client.post("/api/mf/lobby/leave", headers=hb, json={"code": pcode})
        assert r.status == 200
        # Direct join by code (CODE tab) also joins a private room.
        r = await client.post("/api/mf/lobby/join", headers=hb, json={"code": pcode})
        assert r.status == 200, await r.text()
        r = await client.post("/api/mf/lobby/leave", headers=hb, json={"code": pcode})
        assert r.status == 200
        r = await client.post("/api/mf/lobby/leave", headers=ha, json={"code": pcode})
        assert r.status == 200
        assert pcode not in mf_online.ROOMS

        # Multiplayer options (healthlink, deathlink, instant_pickups,
        # pickup_alerts) propagate from create -> list -> join -> room poll.
        r = await client.post("/api/mf/lobby/create", headers=ha,
                              json={"name": "Hardcore", "max_slots": 2,
                                    "healthlink": True, "deathlink": True,
                                    "instant_pickups": True,
                                    "pickup_alerts": False})
        assert r.status == 200, await r.text()
        hc = await r.json()
        assert hc["healthlink"] is True and hc["deathlink"] is True and hc["instant_pickups"] is True
        assert hc["pickup_alerts"] is False
        hcode = hc["code"]
        r = await client.get("/api/mf/lobby/list", headers=hb)
        hrow = next(row for row in (await r.json())["rooms"] if row["code"] == hcode)
        assert hrow["healthlink"] is True and hrow["deathlink"] is True and hrow["instant_pickups"] is True
        assert hrow["pickup_alerts"] is False
        r = await client.post("/api/mf/lobby/join", headers=hb, json={"code": hcode})
        assert r.status == 200, await r.text()
        joined_hc = await r.json()
        assert joined_hc["healthlink"] is True and joined_hc["deathlink"] is True and joined_hc["instant_pickups"] is True
        assert joined_hc["pickup_alerts"] is False
        r = await client.post("/api/mf/lobby/leave", headers=hb, json={"code": hcode})
        assert r.status == 200
        r = await client.post("/api/mf/lobby/leave", headers=ha, json={"code": hcode})
        assert r.status == 200
        assert hcode not in mf_online.ROOMS
        print("mf_online local test: PASS")
    finally:
        await client.close()


asyncio.run(main())
