#!/usr/bin/env python3
"""Extract every 4bpp tile of Metroid Fusion (USA) from the ROM as HD-pack dump tiles.

    python tools/hd_extract_rom.py <rom.gba> <out_dir> [--manifest out.json]

Writes one 8x8 indexed PNG per distinct non-blank tile, named like the
in-game dump (hd_dump = 1): <FNV-1a 64 hash of the 32 raw VRAM bytes>.png,
16-colour palette, index 0 transparent. The palette is the one the game
draws the tile with, chosen per tile:

  * tileset / common / animated BG tiles: the palette row the tileset's
    metatile tilemap and the rooms' BG0/BG3 tilemaps use for that VRAM slot;
  * sprites, particles, HUD: the row the decomp's OAM frame data uses for
    that tile (embedded hint table, see --gen-tables), else the sprite's row 0;
  * Samus (row 0 / arm cannon row 1 of the Fusion suit), SA-X, beams;
  * menus, cutscenes, title, ending: the palette next to the graphics, rows
    from the matching tilemap when there is one.

Graphics are hashed exactly as they land in VRAM (LZ77 data decompressed,
uncompressed data in place). Tilesets, rooms and sprites are read through
the ROM's own pointer tables, so repointed data in hacks/randomizers is
followed. Everything else uses the US addresses from the embedded table.

--manifest writes {hash: [category, source, palette_quality]} for tools that
want to treat BG and OBJ tiles differently (palette_quality: "map" tilemap
row, "oam" OAM row, "fixed" known row, "guess" fallback).

The embedded table is generated from a Fusion decomp checkout:
    python tools/hd_extract_rom.py --gen-tables <decomp dir> > tables.txt
and pasted over TABLES_BLOB below.
"""
import argparse
import base64
import collections
import json
import os
import re
import struct
import sys
import zlib

ROM_BASE = 0x08000000

# US retail table locations (identical in randovania builds).
TILESET_TABLE = 0x3BF888      # sTilesetEntries[98], 20 bytes each
TILESET_COUNT = 98
ROOM_AREA_TABLE = 0x79B8BC    # sAreaRoomEntryPointers[], 60-byte RoomEntryRom
ROOM_AREAS = 10               # main deck, sectors 1-6, test areas
SPRITE_GFX_TABLE = 0x79A5D8   # sSpritesGraphicsPointers[191]
SPRITE_PAL_TABLE = 0x79A8D4   # sSpritesPalettePointers[191]
SPRITE_LEN_TABLE = 0x2E4A50   # sSpritesGraphicsLength[191]
SPRITE_COUNT = 191
ANIM_GFX_ENTRIES = 0x3C8D58   # sAnimatedGraphicsEntries[], 8 bytes each
COMMON_TILES_GFX = 0x3F28C8   # 4096 bytes -> BG VRAM 0x4800
COMMON_TILES_PAL = 0x40805C   # 16 rows; rows 0-2 -> BG palette rows 0-2
BG_CHAR_BASE_TILE = 0x200     # BG0-2 character base 0x4000 (tile 0x200 of VRAM)
COMMON_TILEMAP = 0x3BE740     # sCommonTilemap, blocks shared by every tileset
COMMON_TILEMAP_LEN = 1856
TANK_GFX = 0x5609A8           # sAnimatedTankGfx, 3 tanks x 4 frames x 0x80
COMMON_SPR_GFX = 0x3E419C     # sCommonSpritesGfx, OBJ VRAM 0x800
COMMON_SPR_PAL = 0x3E40DC     # 6 rows -> OBJ palette rows 2-7
SAMUS_PAL_ROW0 = 0x28DD7C     # default_row_0_fusion.pal
SAMUS_PAL_ROW1 = 0x28DE1C     # default_row_1.pal (arm cannon)
SAX_PAL = 0x2E7D60            # sa_x/default.pal
BEAM_PALS = {"normal": 0x58B464, "charge": 0x58B484, "wide": 0x58B4A4,
             "plasma": 0x58B4C4, "wave": 0x58B4E4, "ice": 0x58B504}


def fnv1a64(data):
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def lz77(rom, off, limit=0x40000):
    """GBA BIOS LZ77 (type 0x10). Returns bytes or None if not a valid stream."""
    if off < 0 or off + 4 > len(rom) or rom[off] != 0x10:
        return None
    size = rom[off + 1] | (rom[off + 2] << 8) | (rom[off + 3] << 16)
    if size == 0 or size > limit:
        return None
    out = bytearray()
    p = off + 4
    try:
        while len(out) < size:
            flags = rom[p]
            p += 1
            for bit in range(8):
                if len(out) >= size:
                    break
                if flags & (0x80 >> bit):
                    b1, b2 = rom[p], rom[p + 1]
                    p += 2
                    n = (b1 >> 4) + 3
                    disp = ((b1 & 15) << 8 | b2) + 1
                    if disp > len(out):
                        return None
                    for _ in range(n):
                        out.append(out[-disp])
                else:
                    out.append(rom[p])
                    p += 1
    except IndexError:
        return None
    return bytes(out[:size])


def rom_ptr(rom, off):
    v = struct.unpack_from("<I", rom, off)[0]
    if ROM_BASE <= v < ROM_BASE + len(rom):
        return v - ROM_BASE
    return None


def read_pal(rom, off, rows=1):
    """List of `rows` rows, each 16 BGR555 u16 values."""
    out = []
    for r in range(rows):
        o = off + r * 32
        if o + 32 > len(rom):
            out.append([0] * 16)
        else:
            out.append(list(struct.unpack_from("<16H", rom, o)))
    return out


class Collector:
    def __init__(self):
        self.tiles = {}    # hash -> (raw, palette row (16 u16), category, source, quality)
        self.counts = collections.Counter()      # category -> new tiles
        self.seen_counts = collections.Counter()  # category -> tiles seen (incl. dupes)

    QUALITY_RANK = {"map": 3, "oam": 3, "fixed": 2, "guess": 1}

    def add(self, raw, pal, category, source, quality):
        if len(raw) != 32 or not any(raw):
            return
        h = fnv1a64(raw)
        self.seen_counts[category] += 1
        old = self.tiles.get(h)
        if old is not None:
            # Keep the first tile unless the new palette is better grounded.
            if self.QUALITY_RANK[quality] > self.QUALITY_RANK[old[4]]:
                self.tiles[h] = (raw, list(pal), old[2], old[3], quality)
            return
        self.tiles[h] = (raw, list(pal), category, source, quality)
        self.counts[category] += 1

    def add_block(self, data, pal_for_index, category, source):
        """pal_for_index(i) -> (palette row, quality) for tile i of data."""
        for i in range(len(data) // 32):
            raw = data[i * 32:(i + 1) * 32]
            if not any(raw):
                continue
            pal, q = pal_for_index(i)
            self.add(raw, pal, category, source, q)


def load_tables():
    return json.loads(zlib.decompress(base64.b85decode(TABLES_BLOB)))


def decode_hints(s):
    """'<tile>:<row>,...' run-length string -> {tile: row}."""
    out = {}
    if not s:
        return out
    for part in s.split(","):
        a, b = part.split(":")
        if "-" in a:
            lo, hi = (int(x, 16) for x in a.split("-"))
        else:
            lo = hi = int(a, 16)
        for t in range(lo, hi + 1):
            out[t] = int(b, 16)
    return out


def nearest_hint(hints, t, span=32):
    """Row of the nearest hinted tile in the same 32-tile OBJ row, else None."""
    if t in hints:
        return hints[t]
    row = t // 32
    for d in range(1, span):
        for c in (t - d, t + d):
            if c // 32 == row and c in hints:
                return hints[c]
    return None


# ---------------------------------------------------------------- BG / rooms

def tilemap_refs(u16s, base_tile, refs, vram_valid):
    """Add (vram tile slot -> palette row) votes from tilemap entries."""
    hit = 0
    for e in u16s:
        slot = base_tile + (e & 0x3FF)
        if 0 <= slot < 2048 and vram_valid[slot]:
            refs[slot][e >> 12] += 1
            hit += 1
    return hit


def rle_blocks(rom, off):
    """Block numbers of a room RLE layer (width, height, two byte planes)."""
    try:
        w, h = rom[off], rom[off + 1]
        n = w * h
        if n == 0 or n > 0x4000:
            return []
        out = [0] * n
        p = off + 2
        for plane in range(2):
            i = 0
            if rom[p] == 1:
                p += 1
                v = rom[p]; p += 1
                while v:
                    if v & 0x80:
                        v &= 0x7F
                        for _ in range(v):
                            if i < n: out[i] |= rom[p] << (8 * plane)
                            i += 1
                        p += 1
                    else:
                        for _ in range(v):
                            if i < n: out[i] |= rom[p] << (8 * plane)
                            i += 1
                            p += 1
                    v = rom[p]; p += 1
            else:
                p += 1
                v = rom[p] << 8 | rom[p + 1]; p += 2
                while v:
                    if v & 0x8000:
                        v &= 0x7FFF
                        for _ in range(v):
                            if i < n: out[i] |= rom[p] << (8 * plane)
                            i += 1
                        p += 1
                    else:
                        for _ in range(v):
                            if i < n: out[i] |= rom[p] << (8 * plane)
                            i += 1
                            p += 1
                    v = rom[p] << 8 | rom[p + 1]; p += 2
        return out
    except IndexError:
        return []


def extract_bg(rom, col, tables):
    tm_sizes = {int(k, 16): v for k, v in tables["tm_sizes"].items()}
    anim_sets = tables["anim_tilesets"]          # [14][48] bytes
    common_gfx = rom[COMMON_TILES_GFX:COMMON_TILES_GFX + 0x1000]
    common_pal = read_pal(rom, COMMON_TILES_PAL, 3)
    tank_gfx = rom[TANK_GFX:TANK_GFX + 3 * 512]

    # Rooms grouped by tileset: BG0/BG3 LZ77 tilemaps and the metatile
    # (block) numbers their RLE BG0/BG1/BG2 layers use.
    room_maps = collections.defaultdict(list)
    room_blocks = collections.defaultdict(collections.Counter)
    areas = []
    for a in range(ROOM_AREAS):
        p = rom_ptr(rom, ROOM_AREA_TABLE + a * 4)
        if p is None:
            break
        areas.append(p)
    starts = sorted(set(areas))
    nrooms = 0
    for a, start in enumerate(areas):
        later = [s for s in starts if s > start]
        end = later[0] if later else start + 60 * 128
        for r in range((end - start) // 60):
            e = start + r * 60
            ts, bg0prop, bg1prop, bg2prop = rom[e], rom[e + 1], rom[e + 2], rom[e + 3]
            ptrs = [rom_ptr(rom, e + 8 + 4 * k) for k in range(5)]
            if ts >= TILESET_COUNT or ptrs[4] is None or ptrs[3] is None or ptrs[1] is None:
                if not later:
                    break
                continue
            nrooms += 1
            bg3 = lz77(rom, ptrs[4] + 4, 0x2000)
            if bg3:
                room_maps[ts].append((0x400, struct.unpack("<%dH" % (len(bg3) // 2), bg3[:len(bg3) // 2 * 2])))
            if bg0prop & 0x40 and ptrs[0] is not None:
                bg0 = lz77(rom, ptrs[0] + 4, 0x2000)
                if bg0:
                    room_maps[ts].append((None, struct.unpack("<%dH" % (len(bg0) // 2), bg0[:len(bg0) // 2 * 2])))
            layers = [ptrs[1]]
            if bg0prop & 0x10 and ptrs[0] is not None:
                layers.append(ptrs[0])
            if bg2prop & 0x10 and ptrs[2] is not None:
                layers.append(ptrs[2])
            for lp in layers:
                room_blocks[ts].update(rle_blocks(rom, lp))

    common_map = struct.unpack_from("<%dH" % COMMON_TILEMAP_LEN, rom, COMMON_TILEMAP)

    anim_entries = []
    for i in range(128):
        o = ANIM_GFX_ENTRIES + i * 8
        typ, fps, states = rom[o], rom[o + 1], rom[o + 2]
        g = rom_ptr(rom, o + 4)
        if g is None:
            break
        anim_entries.append((typ, states, g))

    done_tilesets = set()
    for t in range(TILESET_COUNT):
        o = TILESET_TABLE + t * 20
        gptr, pptr, bptr, tptr = (rom_ptr(rom, o + 4 * k) for k in range(4))
        anim_set = rom[o + 16]
        if None in (gptr, pptr, bptr, tptr):
            continue
        key = (gptr, pptr, bptr, tptr, anim_set)
        if key in done_tilesets:
            continue
        done_tilesets.add(key)
        gfx = lz77(rom, gptr) or b""
        bgg = lz77(rom, bptr) or b""
        tpal = read_pal(rom, pptr, 14)
        bgpal = [None] * 16
        for r in range(14):
            bgpal[r + 2] = tpal[r]
        for r in range(3):
            bgpal[r] = common_pal[r]

        vram = bytearray(0x10000)
        owner = {}   # slot -> list of (raw tile bytes, category, source) placed there
        def place(addr, data, cat, src):
            for i in range(len(data) // 32):
                a = addr + i * 32
                if a < 0 or a + 32 > 0x10000:
                    continue
                vram[a:a + 32] = data[i * 32:(i + 1) * 32]
                owner.setdefault(a // 32, []).append((data[i * 32:(i + 1) * 32], cat, src))

        # Animated BG tiles: slot i -> VRAM 0x4000 + i*0x80, all frames of
        # the default and alternate graphics.
        if anim_set < len(anim_sets):
            row = anim_sets[anim_set]
            for i in range(16):
                for gid in {row[i * 3], row[i * 3 + 2]}:
                    if gid >= len(anim_entries):
                        continue
                    typ, states, g = anim_entries[gid]
                    for f in range(max(states, 1)):
                        place(0x4000 + i * 0x80, rom[g + f * 0x80:g + (f + 1) * 0x80],
                              "bg_animated", "anim %d" % gid)
                        if i >= 12:
                            place(0xFF60 - (15 - i) * 0x80,
                                  rom[g + f * 0x80:g + (f + 1) * 0x80], "bg_animated", "anim %d" % gid)
        place(0x4800, common_gfx, "bg_common", "common tiles")
        for k in range(3):
            for f in range(4):
                place(0x4A00 + k * 0x80, tank_gfx[(k * 4 + f) * 0x80:(k * 4 + f + 1) * 0x80],
                      "bg_common", "tank %d" % k)
        place(0x5800, gfx, "bg_tileset", "tileset %d" % t)
        if bgg:
            place((0xFDE0 - len(bgg)) & ~31, bgg, "bg_background", "tileset %d bg" % t)

        valid = [any(vram[s * 32:(s + 1) * 32]) for s in range(2048)]
        refs = collections.defaultdict(collections.Counter)
        # Metatile tilemap: blocks the rooms use count 4x, the rest of the
        # table up to the highest used block once; common blocks once.
        used = room_blocks.get(t, collections.Counter())
        top = min(max(used) + 1 if used else 0, 0x400)
        if top == 0:
            top = (tm_sizes.get(tptr, 0) - 2) // 8
        for blk in range(top):
            o2 = tptr + 2 + blk * 8
            if o2 + 8 > len(rom):
                break
            w = 4 if blk in used else 1
            for e in struct.unpack_from("<4H", rom, o2):
                slot = BG_CHAR_BASE_TILE + (e & 0x3FF)
                if valid[slot]:
                    refs[slot][e >> 12] += w
        tilemap_refs(common_map, BG_CHAR_BASE_TILE, refs, valid)
        for base, m in room_maps.get(t, []):
            # BG3 uses character base 0x8000; LZ77 BG0 layers vary.
            best = base if base is not None else max(
                (0x200, 0x400),
                key=lambda b: sum(1 for e in m if valid[b + (e & 0x3FF)]))
            tilemap_refs(m, best, refs, valid)

        for slot in sorted(owner):
            if slot in refs:
                row, q = refs[slot].most_common(1)[0][0], "map"
            else:
                row, q = None, "guess"
                for d in range(1, 17):
                    for c in (slot - d, slot + d):
                        if c in refs and c // 32 == slot // 32:
                            row = refs[c].most_common(1)[0][0]
                            break
                    if row is not None:
                        break
                if row is None:
                    row = 2
            pal = bgpal[row] if bgpal[row] is not None else bgpal[2]
            for raw, cat, src in owner[slot]:
                col.add(raw, pal, cat, src, q)
    return nrooms, len(done_tilesets)


# ---------------------------------------------------------------- objects

def extract_sprites(rom, col, tables):
    hints = {int(k, 16): decode_hints(v) for k, v in tables["sprite_hints"].items()}
    seen = set()
    for i in range(SPRITE_COUNT):
        g = rom_ptr(rom, SPRITE_GFX_TABLE + i * 4)
        p = rom_ptr(rom, SPRITE_PAL_TABLE + i * 4)
        n = struct.unpack_from("<I", rom, SPRITE_LEN_TABLE + i * 4)[0]
        if g is None or p is None or n == 0 or n > 0x8000 or (g, p) in seen:
            continue
        seen.add((g, p))
        rows = max(1, n // 0x800)
        pal = read_pal(rom, p, rows)
        h = hints.get(g, {})
        def pal_for(t, h=h, pal=pal):
            r = nearest_hint(h, t)
            if r is None:
                return pal[0], "guess"
            return pal[min(r, len(pal) - 1)], ("oam" if t in h else "guess")
        col.add_block(rom[g:g + n], pal_for, "sprite", "sprite 0x%02x" % (i + 0x10))


def extract_static(rom, col, tables):
    fixed = decode_hints(tables["fixed_hints"])
    common_pal = read_pal(rom, COMMON_SPR_PAL, 6)
    samus0 = read_pal(rom, SAMUS_PAL_ROW0)[0]
    samus1 = read_pal(rom, SAMUS_PAL_ROW1)[0]
    sax = read_pal(rom, SAX_PAL, 2)

    def obj_row(r):
        if r in (0, 1):
            return (samus0, samus1)[r]
        if 2 <= r <= 7:
            return common_pal[r - 2]
        if r in (8, 9):
            return sax[r - 8]
        return common_pal[1]

    def fixed_pal(tile):
        r = nearest_hint(fixed, tile)
        if r is None:
            return common_pal[1], "guess"
        return obj_row(r), ("oam" if tile in fixed else "guess")

    for cat, addr, size, kind in tables["raw"]:
        data = rom[addr:addr + size]
        if kind == "samus":
            col.add_block(data, lambda i: (samus0, "fixed"), cat, "samus body")
        elif kind == "arm":
            col.add_block(data, lambda i: (samus1, "fixed"), cat, "arm cannon")
        elif kind == "sax":
            col.add_block(data, lambda i: (sax[0], "fixed"), cat, "sa-x")
        elif kind.startswith("obj@"):
            base = int(kind[4:], 16)
            col.add_block(data, lambda i, b=base: fixed_pal(b + (i % 32) + (i // 32) * 32), cat, "obj 0x%x" % addr)
        elif kind.startswith("beam:"):
            beam = read_pal(rom, BEAM_PALS[kind[5:]])[0]
            row = list(common_pal[0])
            row[:5] = beam[:5]
            col.add_block(data, lambda i, r=row: (r, "fixed"), cat, "beam " + kind[5:])
        elif kind.startswith("pal:"):
            pa, rows = (int(x, 16) for x in kind[4:].split("/"))
            pal = read_pal(rom, pa, rows)
            col.add_block(data, lambda i, p=pal: (p[0], "fixed"), cat, "0x%x" % addr)

    # Menus, cutscenes, title, ending (LZ77 or raw), palette next to them.
    for cat, addr, lz, size, pal_addr, pal_rows, tm_addr in tables["menus"]:
        data = lz77(rom, addr, 0x10000) if lz else rom[addr:addr + size]
        if not data:
            continue
        pal = read_pal(rom, pal_addr, max(1, pal_rows))
        rows = {}
        if tm_addr:
            m = lz77(rom, tm_addr, 0x10000)
            if m:
                u = struct.unpack("<%dH" % (len(m) // 2), m[:len(m) // 2 * 2])
                votes = collections.defaultdict(collections.Counter)
                for e in u:
                    votes[e & 0x3FF][e >> 12] += 1
                rows = {t: c.most_common(1)[0][0] for t, c in votes.items()}
        def pal_for(i, rows=rows, pal=pal):
            r = rows.get(i)
            if r is None:
                return pal[0], "guess"
            return pal[r % len(pal)], "map"
        col.add_block(data, pal_for, cat, "0x%x" % addr)


# ---------------------------------------------------------------- output

def write_png(path, raw, pal):
    from PIL import Image
    im = Image.new("P", (8, 8))
    flat = []
    for c in pal[:16]:
        for v in (c & 31, (c >> 5) & 31, (c >> 10) & 31):
            flat.append((v << 3) | (v >> 2))
    im.putpalette(flat)
    im.putdata([(raw[i >> 1] >> ((i & 1) * 4)) & 15 for i in range(64)])
    im.save(path, transparency=0, bits=8)


def extract(rom_path, out_dir, manifest_path=None):
    rom = open(rom_path, "rb").read()
    tables = load_tables()
    col = Collector()
    nrooms, nts = extract_bg(rom, col, tables)
    extract_sprites(rom, col, tables)
    extract_static(rom, col, tables)
    os.makedirs(out_dir, exist_ok=True)
    for h, (raw, pal, cat, src, q) in col.tiles.items():
        p = os.path.join(out_dir, "%016x.png" % h)
        write_png(p, raw, pal)
    if manifest_path:
        with open(manifest_path, "w", encoding="utf-8") as f:
            json.dump({"%016x" % h: [v[2], v[3], v[4]] for h, v in col.tiles.items()}, f)
    print("%s: %d tilesets, %d rooms" % (os.path.basename(rom_path), nts, nrooms))
    q = collections.Counter(v[4] for v in col.tiles.values())
    for cat in sorted(col.counts):
        print("  %-14s %6d new tiles (%d seen)" % (cat, col.counts[cat], col.seen_counts[cat]))
    print("  total          %6d distinct tiles -> %s" % (len(col.tiles), out_dir))
    print("  palette source: " + ", ".join("%s %d" % kv for kv in sorted(q.items())))
    return col


# ---------------------------------------------------------------- table generation

def gen_tables(decomp):
    """Build TABLES_BLOB from a Fusion decomp checkout (database.json + src)."""
    db = json.load(open(os.path.join(decomp, "database.json")))
    ent = {e["path"]: (int(e["addr"]["us"], 16), int(e["count"], 16) * e["size"]) for e in db}
    out = {}

    out["tm_sizes"] = {"%x" % a: n for p, (a, n) in ent.items()
                       if p.startswith("tilesets/") and p.endswith(".tm")}

    # sAnimatedTilesetEntries[14][48] from the C source.
    src = open(os.path.join(decomp, "src/data/animated_graphics_data.c"), encoding="utf-8").read()
    enums = open(os.path.join(decomp, "include/constants/animated_graphics.h"), encoding="utf-8").read()
    ids = {}
    m = re.search(r"AnimatedGraphicsId\)?\s*\{(.*?)\}", enums, re.S)
    body = m.group(1) if m else enums[enums.find("ANIMATED_GFX_ID_CRYSTAL"):]
    n = 0
    for name in re.findall(r"(ANIMATED_GFX_ID_\w+)", body):
        if name not in ids:
            ids[name] = n
            n += 1
    blk = src[src.find("sAnimatedTilesetEntries"):]
    blk = blk[blk.find("{") + 1:blk.find("};")]
    sets = []
    for part in re.split(r"\[\d+\]\s*=", blk)[1:]:
        vals = []
        for tok in re.findall(r"ANIMATED_GFX_ID_\w+|TRUE|FALSE|\b\d+\b", part):
            vals.append(ids.get(tok, 1 if tok == "TRUE" else 0 if tok == "FALSE" else int(tok) if tok.isdigit() else 0))
        sets.append((vals + [0] * 48)[:48])
    out["anim_tilesets"] = sets

    # Uncompressed object graphics.
    raw = []
    for p, (a, n) in sorted(ent.items(), key=lambda kv: kv[1][0]):
        if not p.endswith(".gfx"):
            continue
        if p.startswith("samus/graphics/body/"):
            raw.append(("samus", a, n, "samus"))
        elif p.startswith("samus/graphics/arm_cannon/"):
            raw.append(("samus", a, n, "arm"))
        elif p.startswith("sa_x/") and re.match(r"sa_x/[0-9a-f]{6}\.gfx$", p):
            raw.append(("sa_x", a, n, "sax"))
        elif p == "hud/common.gfx":
            raw.append(("hud_common", a, n, "obj@40"))
        elif p.startswith("hud/") and "escape" in p:
            pa = ent["hud/escape_timer_digits.pal"][0]
            raw.append(("hud", a, n, "pal:%x/1" % pa))
        elif p.startswith("hud/"):
            dest = {"missile_icon": 0x53, "power_bomb_icon": 0x53, "ammo_digits": 0x60,
                    "energy_digits": 0x71, "energy_tanks_full": 0x53, "energy_tanks_empty": 0x53,
                    "energy_tank_one_full": 0x73, "energy_tank_one_full_one_empty": 0x73}
            stem = os.path.basename(p)[:-4]
            raw.append(("hud", a, n, "obj@%x" % dest.get(stem, 0x53)))
        elif p.startswith("projectiles/"):
            stem = os.path.basename(p)[:-4]
            beam = stem.split("_beam")[0] if "_beam" in stem else None
            if beam in BEAM_PALS:
                raw.append(("projectile", a, n, "beam:" + beam))
            elif "missile" in stem:
                raw.append(("projectile", a, n, "obj@9c"))
            else:
                raw.append(("projectile", a, n, "obj@80"))
        elif p.startswith("sa_x/") and p.replace(".gfx", ".pal") in ent:
            pa = ent[p.replace(".gfx", ".pal")][0]
            raw.append(("sa_x", a, n, "pal:%x/1" % pa))
        elif p.startswith("sa_x/elevator"):
            raw.append(("sa_x", a, n, "pal:%x/1" % ent["sa_x/elevator_rocks_and_clouds.pal"][0]))
    out["raw"] = raw

    # Menus / cutscenes: pair graphics with the nearest palette and tilemap.
    dirs = ("menus/", "title_intro/", "new_file_intro/", "ending/", "ending_cutscene/", "game_over/",
            "monologue/", "cutscene/", "sa_x_close_up/")
    groups = collections.defaultdict(lambda: {"gfx": [], "pal": [], "tm": []})
    for p, (a, n) in ent.items():
        if not p.startswith(dirs):
            continue
        d = os.path.dirname(p)
        stem = os.path.basename(p).split(".")[0]
        if p.endswith(".gfx") or p.endswith(".gfx.lz"):
            groups[d]["gfx"].append((stem, a, n, p.endswith(".lz")))
        elif p.endswith(".pal"):
            groups[d]["pal"].append((stem, a, n))
        elif p.endswith(".tm.lz"):
            groups[d]["tm"].append((stem, a, n))

    def core(s):
        return re.sub(r"_(bg|obj|top|bottom|gfx|tiles|graphics)(_\d+)?$", "", s)

    menus = []
    for d, g in sorted(groups.items()):
        if not g["pal"]:
            continue
        for stem, a, n, lz in g["gfx"]:
            pals = [x for x in g["pal"] if x[0] == stem] or [x for x in g["pal"] if core(x[0]) == core(stem)]
            if not pals:
                pals = sorted(g["pal"], key=lambda x: abs(x[1] - a))
            tms = [x for x in g["tm"] if x[0] == stem] or [x for x in g["tm"] if core(x[0]) == core(stem)]
            ps, pa, pn = pals[0]
            menus.append((d.split("/")[0], a, lz, n, pa, pn // 32, tms[0][1] if tms else 0))
    out["menus"] = menus

    # OAM palette hints from the decomp's frame data.
    dims = {"8x8": (1, 1), "16x16": (2, 2), "32x32": (4, 4), "64x64": (8, 8), "16x8": (2, 1),
            "32x8": (4, 1), "32x16": (4, 2), "64x32": (8, 4), "8x16": (1, 2), "8x32": (1, 4),
            "16x32": (2, 4), "32x64": (4, 8)}
    oam_re = re.compile(r"OAM_ENTRY(?:_MODE)?\(([^;]*?)\)\s*,?\s*\n")
    inc_re = re.compile(r'INCBIN_\w+\("data/(sprites/[^"]+\.gfx)"\)')
    sprite = collections.defaultdict(lambda: collections.defaultdict(collections.Counter))
    fixed = collections.defaultdict(collections.Counter)
    for root, _, files in os.walk(os.path.join(decomp, "src", "data")):
        for f in files:
            if not f.endswith(".c"):
                continue
            path = os.path.join(root, f)
            txt = open(path, encoding="utf-8", errors="replace").read()
            ents = []
            for mm in oam_re.finditer(txt):
                parts = [x.strip() for x in mm.group(1).split(",")]
                if len(parts) < 7:
                    continue
                try:
                    wh = dims[parts[2].replace("OAM_DIMS_", "")]
                    tile = int(eval(parts[4], {"__builtins__": {}}, {}))
                    pal = int(eval(parts[5], {"__builtins__": {}}, {}))
                except Exception:
                    continue
                ents.append((tile, pal, wh))
            if not ents:
                continue
            rel = os.path.relpath(path, decomp).replace(os.sep, "/")
            if rel.startswith("src/data/sprites/"):
                gfxs = [ent[g][0] for g in inc_re.findall(txt) if g in ent]
                for ga in gfxs:   # variants in one file share the frame layout
                    for tile, pal, (w, h) in ents:
                        if tile < 0x200 or pal < 8:
                            continue
                        for r in range(h):
                            for c in range(w):
                                sprite[ga][tile - 0x200 + r * 32 + c][pal - 8] += 1
            elif f in ("particle_data.c", "hud_data.c", "projectile_data.c", "sprite_debris_data.c"):
                for tile, pal, (w, h) in ents:
                    if tile >= 0x200:
                        continue
                    for r in range(h):
                        for c in range(w):
                            fixed[tile + r * 32 + c][pal] += 1

    def encode(m):
        items = sorted((t, c.most_common(1)[0][0]) for t, c in m.items())
        parts = []
        i = 0
        while i < len(items):
            j = i
            while j + 1 < len(items) and items[j + 1][0] == items[j][0] + 1 and items[j + 1][1] == items[i][1]:
                j += 1
            lo, hi, r = items[i][0], items[j][0], items[i][1]
            parts.append(("%x-%x:%x" % (lo, hi, r)) if hi > lo else ("%x:%x" % (lo, r)))
            i = j + 1
        return ",".join(parts)

    out["sprite_hints"] = {"%x" % a: encode(m) for a, m in sorted(sprite.items())}
    out["fixed_hints"] = encode(fixed)
    blob = base64.b85encode(zlib.compress(json.dumps(out, separators=(",", ":")).encode(), 9)).decode()
    lines = [blob[i:i + 100] for i in range(0, len(blob), 100)]
    print("TABLES_BLOB = (")
    for ln in lines:
        print('    "%s"' % ln)
    print(")")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("rom", nargs="?")
    ap.add_argument("out_dir", nargs="?")
    ap.add_argument("--manifest", help="also write {hash: [category, source, palette quality]} JSON")
    ap.add_argument("--gen-tables", metavar="DECOMP", help="print a new TABLES_BLOB from a decomp checkout")
    args = ap.parse_args()
    if args.gen_tables:
        gen_tables(args.gen_tables)
        return
    if not args.rom or not args.out_dir:
        ap.error("rom and out_dir are required")
    if not TABLES_BLOB:
        sys.exit("TABLES_BLOB is empty: run --gen-tables <decomp> and paste the output")
    extract(args.rom, args.out_dir, args.manifest)


# Generated by --gen-tables from the Fusion decomp (database.json + src/data).
TABLES_BLOB = (
    "c-rlK>y8|`k@dUuZzaCuoz$;=55o}hYHKl)jM2>6SYzLP&j~U!tGY9&-t~Ba4<3)9uB?b)lEGjwZe;!a<(Ds?zJLDD?fc8ezrVPB"
    "ESrD%XyWKUy!bJDv%Gxt)@D8xKaDRRZMLI4?GrF_ihP*%DFe}r0-E;;WG-YOTh@8Jp4NHx*V9&J&{;Ri({AUB4s9)bop({5CV$a|"
    "JUY@9U!P{ug~&dKl1S!8=~$TD@<2A51!N(}>%x-!ay_lf3c6sdw6c$@zgpRsHJ?v$%<FPJ8NZF^5TaShKRXu7Cp&NXdU9pE-WUCz"
    "NM|xx7DL+oIoKFY;`{I_dD`}iEitVl>FQ`>PNTn`iWwjJS=Mp6dNxIK^|Sc0%REPU3ZuNQzM+IIUGFP#$>S*l1#c%^5iTvs*sGsQ"
    "+NO&yOP(I4eJS~2+LtME+FeQH%Q8o|oKL%5%_T~^TPcB|u*u!8c03=#YOfaeII|}WlxBMn1v9P`&0vG&leGlZ)`M|i$I;_p_bHGp"
    "k(a@lk@M;^ITV1%d3DJU(>WXSh3PZrwa!8CYuwM5`z>*@qO{Km_ww*xA6}-fpTB(i<?~P5_w5%fy+8b6{P0ix?~fn;kmXa6f6YJA"
    "n2~?2{Ojaj-(F!VDE(I54)SlTjkb5#{7>Uj?LNm*2WRT&jIV!cZ%pluN%c?djj3$4wH@0yR9msN73=l){qrW?hJ$Uj+qQQ5pTR`F"
    "q_V-)Z(L=AYm!pg;3^wjWu~jWa<x~k_R7^(d~L;>|0}+Edn0bY@hjST@z3M%l^edk+E;G)$_-zBv*`(KRaK6LI^5uXV<Gs>7Jp?@"
    "sJsc4H{qC<P`MK-cVZ=pb!4$kWF1+o?Zl=`YCEy=IM!BTm&bqn<A;}@r@vB5zkHuQ{q5xg)PKxa`i`d1_vvph=+Fg9##5I49VlQO"
    "dTt_bK?PEQ4eADzVd5wa0_L%p?x>0>S$S89`1<x;Wi*bWH{O9FC~mt^#!{3X7Q?S^yHQ~KSmj+XH^7Z_M`bhS_r5`Av%>k}B4+;n"
    "UEW}+MSlxQg~F9@K*5ic(Ytqrf|Y#VjR@O810_h5_jm7t*^!mbrx-?sD$~lje^-WGqwp{n*#7qo78kUsEGgZO3kHx;q!%FaPXQHo"
    "KduA`&G#Y-kjTa@m32nzAxC|?9Mb44zP^(~fG8Vx0su45xv0F$Czu5>-MuR~7>)O!IHpkpC3N9VdefL()*8%cQUfLI(f6PNm+<~w"
    "5VfFi!;CbB??J|3(^WuFZugS{BOZD~0VPGVB{BBzr;-Ad6_6(n6;O#@c~|gB>wG9h>pYgS)_Dl&sBk_-$o!p-f<CcH5jK;lqtbZC"
    "`4X|8+=A=~f9rm};N*e=PS6bqb7?h@$GD8mcOZDm8YpHJ1g)omAifI7a(yWvJE|b(R1kgQ`yrG08VKrK;k=7kn-qv>RzLwu_Fe!i"
    "WLl$&K6wR{7_U%3S<^PomZE4ID9Whx&_Ro41r$bOH4tpG`yM((U=$uY=(enZ@~CjbWrP=$Zos(F##M4q#^tdGpoi{8Hat|D!g+5f"
    "Hrd@ZXt^BjK`vq)--A5W*X=gyJ?yVr8z6Z^LKO7{`!$XVD7tiS=>b%NvibTHG-d8FVy*Kz1Vt_TGA65m0tNd{_lA*Sv0EyH)Vwm4"
    "!O(cQZxH5&BBB9-S4BjF1M3x#w|>+>vIX4s5R1qwpy;hOF6>~V2Flv{qG)KHFNnh3gCfjIbUx-gP|C`<q6rAY<apPhb<k1wAV+O|"
    "5AvL^TLFlW?0b&`Cc80N1I1BUDToT2d-EG0>J0@{G{X#*V^M4y?5|jrw?+kBUqv?HFM%7m+<<6Fj|#|O(?&$n-gJ>0sYd|rZmpmT"
    "m}lee`j6#@=`!hVZ^pQbGPVQ_?C+VC68U(mwIObls`0Lm;7C-)hHVAvO@SF|U}J6^`;;vN5`o8CI?qsniFaBZ>#UIO&hjX1_FnAZ"
    "RF|lMxVzkgyt7^dWv3|35*W%*KsjpNh;#@Q5bRt9l<3STprWm6c+O7iMwXR!3xcNAx&hbuz8erIueb^s=8v+f0ZNLyg=mZO_Zuoe"
    "#cB;=Th|)&qtO~fCT>(ff#Hn1{SP2Y)IBJ2x!f&V=&CWQATHT^5cX56yel)obx&2e*WOYYu>OAI0jL<SfQ-0Xw;<V*?m>=z$K4hJ"
    "P&5kXjW=)=ZpQ_MqwLU`j@Z3c%-Hb5s5FRx+r7ff24=rkK#+Q^8w{-8F9%aJI}D(t$vphGsH`tEmlT=j8qyj>NO06ZA!VgO$vG>a"
    "sKkA^33!Ev5(m>ju~_9@7}>qu3=m^6x58!%LK6xP3k`)^kQ*g7eb=BHqY~ZAPT~l+!sblUmN~*cSp_i`bN{YDCW%G$m+7aEcJ^EJ"
    "|IfU_DRKM}4i<NlXB`LLy;X6({Q6yxa-@|MrLX+%6*Ms-Qmg{SBG73OqK`UlksyZ(r9s_-88=W`6}B2GZ=hT(XA0#8+Iue?<<5Kk"
    "$oFdFWg&~#TQ-OW9zmTOD6%IVT9ka~?=`X4XK3aQtsNOD*LVd*7WF<`n)&K`=?Lm0k`fyg>KMM&p{^rW-i6-$Voh{<#psF-#T0gW"
    "<)L9Z(7<S)HVZypfy^5yO(>NXWj`HS7!^HQ1R6TDaCtklv}IM=XgYeM#%6R{@k3NvY*9Kb(hQyXWiYWr8+vjDzpyi+RC;R=Hb!Se"
    "nXaZziw(I$%ixVlTgKcOQL()_D!w;ICH3YA+n+un#8^9X6p;VQ9opELBP@l^90hTSb*SyEeT3FJYaf0`XYB{to*gKhI2~$fSnE*N"
    "k*mN^yt+#U`eq&4($Vb*3PHE4Ej!<lE3C298LwkqoThV-8t=`ox4rp=`tG$HuFTI3G?^YW`%bSQ(7KHjF#WLub)nPe5IXw;L#?(0"
    "WqpSVMXXTY_d^uBPKDaogEAMbLqkt*#MILpk?{@{igad2+LPEhDl~NV!N6Ez2byz-&xmGpW*-I7o!Q5((diY}Xa^cguU8D^soW^^"
    "%yp>k*ubb?ah*9Ty?s9v?)w@P0&B+(6#3u|lmWX|RdEAlR9BNpL_~tsX_@8kKpARPq1Kx52)*Axqt!VX8EDXHo$cr=SR1a>E0=qG"
    "M%d2l?}drn=@pV_qyAoOb@2!y+&~$zS7{?taGH+;W3za@<(Pek8;PYKTFWpeJ1Z2qFsJ*lNNfe&3W8m3^qn0kCvQ8np<|6Ot>Zhi"
    "Oq{ACO3Wjvv`BdCs~d@x7(2ANV_m1*^MF#O2c$!xS31z1CQPCUZO#hRbyiuDXs^o25<6Bwl03f#&0S5HyP7bICe)#^V=*EkUSbEz"
    "N(~iidL97+&z+qeQRI$XWmYliyfUSuMYH70b*M9)@mf}JXmZ7HsV;T!VLDb2f{WRAprI2vfyv->y@9Y=Ckla(jqQv`Dm!$jyjO*m"
    "j?T$)!bXR7`7E_a+6u+i9y+rh`CiRZm5s0iWprAH#@-yo-0^U6EUV)I<s=@EChbzTsY8SBXq6-$kP6L7-xqT3c|cr*onB?}fHY1r"
    "{-JXt$BuW5|E11*3l0M6a#d`{J4U)TocW12&;r*=ZyB$(u|u0Xdl?StUFF6%P*&ONwE0T6yoFlV(K(3qbnFeVs$*}U7`x+%6e*BV"
    "TXvyiZxqMOjS7`Wf)1t5(4oP1dgWQxr`d!BEbh<-@>!=vI$G6cI2=%P3mFx~JUVdSGK7v5k;*IpN{dnHGoUH-Xp8O8dXqY|z7x9!"
    "H0ag{piy6;fEGPB0jrMZHdI;!p`zX^hFv->r>NTefR@~OFRc2`h$2(zYRi$aYaLobr)Abscc5NhWq>Bvnf)Z=)q0gXmZ~Vi4xe-E"
    "$wuy2s(^MZRh&oaSgL@!o;>qtPluMrBb3z*)y~+p4t1S5LWrU>N2bQit=4kUV_yZwEcDnHpjMB40ZNV3a^yGAa+RUHg<5aM4m1~i"
    "_Hhg?M}53FmlJh9yP(JU0ZpSC4M3UB$b6aBvgaux9ZGp_r}1u}T)#?;qL{$iEVbppn41nQw!=x(jdnO$^_A9g?Bv=26}_R+rjCaT"
    "Xis06s;|_Rsh{<hMNew9nd4PyGfPc%+D>i}(9&D`rKcy2oUGDmc|c94<vP-6?byj_0xCI8l{V_}c0gIwuhOD;Rp*s8tX|Ug6de6Y"
    "JzCzopwssD1q5qzhgS5JP8-J_Z6~J*!(8?Sjn>&7ufQtbfkr)6Plv#DX5WvtGrtl^(4pSw(r$ek_0`RSl#awoBtd;|@Ev_+gG4Yi"
    "Xq53PI~^xM*UzrITRGXSR9fd#kCv-UrDds;PV24j(RMO5fHG5~(()*ZPAk^6PMdnXg8kf~jV{>^G=;1~Q6TC&P*xo2(9*Fem`>^R"
    "nfWw*yqV`wG<(C*vQu|w#}%yV4JT#gI&CPvL!0f`p=B+*wtk^D#@vCjUR--G<fhmTw3trIh6UDIpS|f+b^#j3u|pd>+S^M8P^ayA"
    "sov5{RcWo&W9ESN^af6r^!P0LN`*ReT{dt74SGD5x#7^E^{!*dpuVnj=GS-fI0)yAJ(&!y<7sv)=t{SOu5>HtN~@sLXruEz+Bo)T"
    "Q|!=ot!v-4u6^ptRf>9!uha@Um6j=@4wT-LI^OJ4ujLqfE$1Gu;A?hxReD}IoVL_!Id>u_&^Vn)5etrD2O2vT6e{RC<Hhm9&UkU{"
    "S;rFzCUkUrsChb-w!{uMXnd>tAdEiVnxpv6fdN~+WoPt!H=w=wMd?=R(Mq&OrRDhnl@?o$*T;)YT!)jM2R}6JjSNsHG6q#wI<vsC"
    "zYZ<)lInXUPp8wCo=iroSHS_wJe{^{pyr^XuUJ%~?}P9pJGL3-KKE#Y>CsA@UmI`Y?I0>`Hlf4G?0WLdD%TEe>aAZ0PN&cGfICn)"
    "47xm*PCf-{f%z02>N}Bq-hC50Q1V%A*~t8Aw1$U#bZG9_4AG7qn*qY!iMU3|(`hq^gm%X!j64+GftHSbj*dOjp{`@cM%T$Z1KP<u"
    "^L%cv&u|HJuRO}lqv|Yp-<w~bd`C6{->XA;tBTsI5IPYX+~(@_*a(b1*MmCSgGSSX${jo!6gT_ypuUp@h`i3A1I=THS2$1Ikqwj$"
    "byf;a5$c{-<k_YUZRlhWcuiktM68w2p<r`oM1|K==};FteJ-IBp^EI6E_EgAwJwGCu<2`%&P41$y<QstXwXka;9j^`)G7;}4;*s`"
    "nyz#BZ=sBRcAzP!l@i#iZ1f#yN_wwwEW7Bv%C<LNL}NSS<w?*^%f2^W9*gRXH^_LsSD;xxH&Iv)F1Kjj0_Dy!O#x@>4OPX`Qi)oj"
    "F`!{o3w{eLGds}CdpxwnW0pnMj_|*M;s(rkUIupq#kEAoY2vp~WFC7^Zq6!HjsYE4e!K-c=AP6}d#Tzr3a1P2`ssip?*rArC=bxL"
    "V63!G2?y3g@EvH-i=6;XY1C(e0c=&^K^(QE<Z$qqX|Ma138ieco3Y+PQ45ogn}^;)Ew7kTp}74s>n-zyu(DbR<pzE4AQQ?<Ra9s&"
    "YKjohd>)9Ne*W?bb{!7Cfw{vpyMcwH6zv9fmdCw;p@8C$rW=?$N=$EHam*@=cQ+|8k$Mew9{9Y0NkU$M<*fF_8n5<+_eXpv3W#@u"
    "`dd(l>IirZhX!+FQb*wQnT3i|XO?&Us(taDnf0BS<qs|>63C0xMio{L$Nw!XoaI3`FqfhVJIlsyU@5A72_>j~iAG(05HfZ38M#?P"
    "gC(o>1@|tieSsIJ_9fY(_9dMKzBjO#)xM<DF?<WlV^sUXn^9Dl_iA5w^ht%Csq(k5avn*(fmx&WrFdO-OVnkzBwco~wP}5^as!bD"
    "bE@pxF{rYOt5H?iwWGdspa4XbU6g;QvWwymRd!MOp~@}_KUCR8=uwqj1Zq^-ML0~AU6g~UvTJ!xPJ_8om0c8qsItp45VbEZs<O+o"
    "=W1X4sLC$NKUCR8@rNqA)(2H~k<Zj+*B4!O<;E}#=5*QR*=rS+blJttlWJcWQ&eG2m)#h2*^Nn;-I#URO`|Tm$?CFuB>-<=QJ3A6"
    "b=gJySM5u-y6k3uT#0`J)9n{2dDiHVwAJa7(db;q`gCG_YINtpsT&yW5QVN|VLGue#e;bZ6D#r+jF(9{+%HdY5nHR?Cbbo_=60LZ"
    "pMPCHE#JO;`S$e%C_I9Q8I#NEU%t)%{%?Lfum~>R9n~cS2KNl)-GnMIav6v#OK5y<H>Bg7FM-KC0qZ4|6y3Xq<#4JPwQr$t9e4?c"
    "YcEZ&U`#)0FnW@f;wvn38>+mQ#<IWs{O#Yjg}>DF@&REI7Cu!keBP!nAHRP4`OEav9ilh+oru{!A})WPe*V*ThZuOJ_<Il|fA`@+"
    "{OjlS9xeIzpe6S-kiYyieg87uA?DG(6EQvw<ge3z+`brRj^2e<o`&&xxx<2iliz`5>`@a%DJjb>jyvjkIynBQQ|jO_zyBi~xxMEH"
    "IIP0`5e`pq`~b(ERpL5M@^$QOapv(3Df8CdA0Roo`|U?a#^xU*S#imJfCTmX8VNt@^JV+`tNi%d%kt|l-<RzxkYh@6dheH?f8BUF"
    "@5oCQ5gw(!<tJK_e8D3H+J}i%DR?gqzNrBh`K6*~)Jzsv)I=&|ID*9P;u~b#hRQ2XD>841B=YF;cp`6K*Uw-7^n!SklM;x1`sw?|"
    "ePNWZXlS}OnDV0#6_eA62rbV$eR$hsrW4tk<i(~cq8ziVh_qu=MBe!Kt`>170Yj_<FQbIpQ2m9k{A)~}FKYaBy!uH;OsxMCL|T(N"
    "Vv(E0TZ?1o)lz)>F2qRBvLeba5GaU=o7B-F1Lr!TE9a=GOm##+4n)&o5Bz>cFItPeKEm)gWs;7lju?4Ua&0lxDKuiOj;}GT9GVhL"
    "M!9;3bPekqa*YyG9PGE4&K<)!np6;Zy;>WN33WNhwc&4;7<S9?&<j>pBTy~vOiEMX87%)yfJFYaeA|3p1db=1o(WK(e25-Ax={wm"
    "Tx28QmEq3>g~x@D-qRI-CO~!CbC>wj2=N>P3;94$uK^PR%w>EgaE=~ZeS_oOOwR<|%AX0moKkG-jDsaXEt3KP{7q+{32@P)Ik*&T"
    "d&5P*nS3V5T=ne@a$h?LJaa{r0C$o<zoD?A?a;Zt{%pV_0WWEJCP3N1Arx{-Sd(#<w3RkkA9D{8$=O35a}O~xMAZ;eNAa-|;1Dj~"
    "bm?2fPY=5ZmUTK7B=1GX58}c5keV!hM0Uw5gb>W}lz|ik-CJj0t&t}hISY5nKDhbtHiZULX^$b{H*K8INCk)V5J`2P6-r)))q0qD"
    "G3+xT)|^!cS+;VB1_OtrtVM2mH$C%*t(%DK3Ol0B-J!`Z^BxvLszZyZTrB+4^kw_>?LW4kF}HG^+__5S*D+AZP%jGONB%s=8yft!"
    "#lZqjGttJ%f$;{n9D39+xcAWf4KlA!I*_yPBlFt#c=9Ix09nf0+g1{OgzWukIPs=}*T~hD!_Pzl?=&*1Z;R{dc%9*43Z0nH(8omL"
    "e&kHN!Wh(RyiC<!@qiLlydnmd;6?f_Dqe919`9;rB9ixc%Ma^5A||=9@{k(d5w74NAaLwV2wYjglWLyVc+s8=cVs6KrOfFSA}UA^"
    "0Yo}P-VA;Duq+Nt6e_Y<rP+SWn<JW&?JZ(Cj39|nsE81tQ#cuG`@kQF;aB+yF}k{2G_#7Xr{gVfNUzE#s8PZG_VwFO-~RL~S0V4r"
    "I{E2&y$8PGrDPvyT1V>M{DubCQk}aE{ZY)G#3EZ~o>9+@3AUD#HVaLF_!b$qUOM{{c-e7Ga%DPy6qX-h-@KuLNp*TAW~{$2#S7VP"
    "U*N=Nc^qtFrEIP*2>d~*H#DA=<JSvDL8MQ7_ktk5B3hS^llBp*q}1`3xme~T%>26j_0tYF?9=D3zx@1-6O1>X+li;w0_(8mbJ|<p"
    "lJH)egIS55BX2j9P_jmXO+TN;S2XV;!Qrw)M5W{<u<R{$`o-e4)3T7WN%-~oR^O$OAdV9oN#P=kOx-{1i?1mF=kJXlnva2n$enP^"
    "9TF=SqP4+O*Yhh{wfs?w$U@$GI#?1XpNm9k9_g6myQkxC!{);<m!D?CTWJ1s14h(t%t}XL=jBTlxV|0;kw9|QfPF)VTM5eHGoZ4G"
    "KOu+QY&Zy!%~FPlx46p~lplV5B7`8?dqS+UYdvw7<H7k-bn%Edi0+P!!_Y{1eAhh*uX#V0xMPr)Z!vOmO(QWWJecTw%S8eggg(<f"
    "VUP@Y8xf7oDAx~lWRbr&o3HK(3GXH8jY!T;9x^4rM@i48nm+s($NMRUtDO89DxqeD2}`wjYy@v9&=D+)x*1XZ(&Qb_ZSW0#;EA*G"
    "^d$TPLEtZ5`1_7wLp)6_CyMo*WZ^V#B@DpbfgYv*0U0mkJRB+t`uoVB-Vck@@?_k5$=qpjSZ=!SC6l{`+b$X2JvM*o&-6d&W6p=y"
    "B|p>hNQQH7<NeCV4Rq<W7g$O8UNWBIIzlM_gSX{NNMupIk1TQtAF`F-Pv%b()ubocQbZpWf9KkdPpsDnQoeLq9^XO08@8?x%scQ)"
    "x?&mc7=rvna1$Qy--BNc)>=j~eoWxUQ?VBN4j%Eo*JJX8NAJ^gJSucdhGQS!OP2|1bPRC6n=YL(JjV_Hy>#f?;e$CbhTltf`EHh)"
    "534)L&+G6L<ys+&=g#5YPsS^zuUT;KCv)fiE>#%sC6n`It&_9>-$!P|ojS}@rIXC*ep-I|_I>;G>tE;uJNbe8!xv|G2%FJkxZ;=3"
    "zdUY;5aH8wlmKX?syK{bWI(?E<>$}8Y@hxN3M4}Q{(@|=jmyi&mvOKkkuM#}NAqDFc6>JDU@V?Y98BhO`G}dH21`Wi21``C4wlGn"
    "92}8d92}7yk=-<Sj|U$Hp8@oR56ch?{sudQ_>sQr5J(Zq5GEjnc?cVy_m4Cyhsf7OH$=7&%aBN%?2t0x3C|=-^N<#PzYTfC_ZffL"
    "t!W%4K2O^);rZnQ20X)%lmW9h3x|Q>EbO6lF7j_&hIHVscFThAhzLHp12EfB049+=(_rR`;rNWfJ9f#BL*Od{A26Q8hlKW5{LSN#"
    "*=$Zj-dcb8Jf&fp_;($qt-WraQtbyD+6LG9x1-juPGDd|gK?Y|bd!%Z50201gy*x*gWt(V@RiRo50TH=44E^PBl%`NOlFw)JVo-&"
    "d|2>S_G^j5%J#N#*yL{<cK$^*?qKB2aN*Gf`Q-7*&-{c5rySuq;#qp_r`VXcHm0qOS!?6d+Qt{=y<#RAAEz6$mg?v%A2EC61~U6~"
    "bOEgp9?cLvM>ldvV|#O&mddY_gD@|uMC@&b_u7?{ReK{XZmm-gWiq!Rja3*kg(go!;d8OW#OG-m=HnGJ6u|ikW16&0LzwGmtJF<H"
    ";;f`Rq`48U2veTY2Pt8@U^QE@gV{g2LnL9*4whgG!6V#Rj?f8Dj|J!P93pw_gvZBP;xlEDGM8sQEJI<VB{V_gm(wyVl+x7>EBm=Z"
    "8WO%=^RV&z-3&Wd>rUVf(I9Y#NE$1n4)SlpbCFLR2-`JgfvRybrU2;?Y{yTccd(L-6FdhzC=GlU@Lk~OV9Y?Ogf@aAQEK5J;nPNF"
    "5`JT7MuufDE+YejXN^ySQv?S~&&VhZhG}NOnSnDe{BGU`vj}tnbQS0d=sNMcb;hSfzFP;g3El?0UGR3`?Si)hZx_5Bcsu%!Id=Tv"
    "vnqem+qxE=tVQxEFBIW*C<b3bwu&rJC<;DLjtkYvLM1Z#K5<a8YUgp7i8NaZVqL|2Ufi&d2&;J!B`EWX=Y3eYR8}H!lBsgnX;^nz"
    "^7s<#eIvz2rflo55wb(7NwM2uC&fMu`z}fWEFA*}K7twJDxWri?3j8ZQ*T8Gs5lISK(Mi%VQ0vM8<~0|Y>Ix#zq9FwY|3l=olQSx"
    "(+n@@cQ*ZyP3t!O&ZZx-3Dp$-cQ*Z)O?Gd#v{>h5yg0#U4)z!%pV#r|H+wlsFKJosL3$@GBJSmX+ZGXB&ZoV(oUYK`%xYKNh12WV"
    "n|V#6#rq*tn~~O>9mFnyjh&9RQ(Szr)qy3}9K9$Qit?_NT|3_xn)7v7rF@2UU5z|(zTk|_tve*O+tsbmoUy}{B|hv;KQ|YQa9V<U"
    "vp)%k{Tb)x{Scnw;RQK_Qkot5|6R`~n17G{(R8_S9}XwUiW9OAVtT^zbkjk+mOAW%%#F>oUK+++ntS4o7cRJOSiYex8X!i7uPx0-"
    "JmkpB>*>fCans7_Ggf&z9A_>p4*T$tx8{=&4vY5~e#*_Q+?uFuZfy?M_UvGtjM;OW(%MgYQu9D>d8<yO@mH@m`u_XXYjL|~^38Jc"
    "#Nl)P8U^v)evN|oejYsW{Wb*R2dowv!(kmxXa5)#@#8#1;?vI}e)7%9UpWRV4vRRgfsPB9JfF^gAwDep!v2(%O2LX!5T{mr8p!TE"
    "ObfoB(=eCH6AMFsIrX@F<Bs_ie|eaz`zdl0Da7J_ic`W!M)MdGpHt$jpx@&0PxP`(^RlXjN_DDmFlB#m4(ZR3`-!q*Pk)q4gWtPE"
    "NwdvA9mUyY<R!R^i~K%`dxy6>a?J|Yw$_1J_9SjcMz$lu$)&AzY;N0->_FIg0GE!Yxp}c77nG@kZ}^R{=E78I7boqI`sH-;Pif!U"
    ";^s4g5)$!Y&-u(nEZ%Nte5|6~!X@&8<x=;KTWaJCyMw78rgEu&!sp0sz{xg1_>v#D11H-7zu(HWEr@f;B_K{V$|tZWn!{#iv*mxC"
    "(XLbe*BLF(+WZTR*3Qen&}hS9+Ev^34A@#eQ^C#;fj=tN!^Yrqx;6#orI#c0YlLC@8Tv&_`BKeS2ytvJh|YIupKA-`@P0D<G(;qX"
    "yqrdbL-}yUZxKL=bHx_vbIocIqEh3|ZmXR*Uw*VSZOvjn+eUEm)i(?NU&Ug5oW6WbU%B?M4^zITt+erNX|Jr_B-GdVytVdsQyy*X"
    "V>C6Yi&68r*?<*)Z_c_jbO>vHWl{;yUc#E2F>;vbgnK*qcp4*k-iJVwj@xH$b7fBJ9nX6U@;cef*&AGVTgE3by7p<)d;<GQjO;5h"
    "s@98Gq)dV^{$FYcInQ;WoF)rRQX~cN;G2UuafdeCp=Tm-b%+l*4U3p33&XOOVcBz)@J(B8p5HWV#6yH~CmtfSb=8QoH;WB|IWdG8"
    "%645zmiZuoigPF5VUP^*BfsRAr+}<{2Zdln_Hc@OU?|p|p;%u-u_8|JEe0ccpax+Rp;MM{EQ7EJ=86_D7^qq5Lcy#r3-Q))24ShL"
    "1aG6!D|j1CSHauqj${eKZdd3P^$31>wrCFfzO)5c(-6R1CVwu#a$3mEr#UU)(@mil9!$;saPIj%*pQmV<R>%!w(YGg4fMbEI^6o!"
    ">p0RAH{OQ46~4}uOp#QB*rMT7orwt;?g;ds5}QqDZq501*@X%0<skXPW@a1TI^6O+&bKw3Y8ET_wpLT~uw7f5`#GV9+jDJMHRF=c"
    "ElV;kQSwduIV4<fHUEPxK-`ySr*Ue`nZ(_BOa#tHj>zGj))pK%vrDV!?IBYkW#9BgZh1m}NtF;9IWB8$c{0=V)zL5p)cTXJ1f@Vy"
    "T>ZHVk=^S7*rR_Y5tW=osR~Bk5C2lqHP~jChB-HkGD)J<iiFQ6JFA4xCtIuUl!vm`fz5mqeX^r3ixc<gA8u#ej!h?3&Yuk0QA{Hc"
    "Q8-(TO}OoVuH#d}5Ooi+ZU5C9Jo3MXH+bZK&sCHp|9hDebG4T0zI-i*Xr_t%FtP|*4p#suE`B9ZxyhuchqX%9p%&sQ%S|Y;BF6tE"
    "<$A0nS)P*0@{-NHR)!cJ;`U?d&gV`WL<a>btD4Y1++yF%!)68X@I}jRig@LV#bIueDg8F{slqCAb9*O&k1r<UYH+B&P|~TeGO6!M"
    "J~!2w&vQQa&vmXr!F@i1o-(H+ROnb_Z=59Dd892#S9e6ggNDK-fwD_7S!rqlQ~njW6PP42g;MrS!Gb-4Lkpt&v4kW^k0Mok5(>{W"
    "r+g<egj7GjZOKo2CO;W%1GS{|Q6q&<f(PAXMAlI|f=}{Ynq()obte|Sz!t-&RjNB^6U%pCj+x~<?z*dd2ZI6$PJYK7c9-v%-rd(4"
    "ABgMPB1&t^a?5rS8UCrY6{0Z<tx4vYTR3K6jmG$)nvjNZZP+qtSf&=&7K@*fR+G-8U8y@)O6*F~bssiTZE4shiETH3z|ykeJPNNz"
    "C$rh?o3W<it;{Cp&>RV9DG3oPM<OpsNMk<a6LRQARxxULPJWle$`RW}TFJCdrImtrN=e6qMT4piGl^Y1yVIh9gv&^gTt2OrS*#a+"
    "63Fhva*+j+?6RIgBl*I`W^vb8{Brpue0IyVMf3SV9X;;K%`B~{3mSm5`CCE2LvYPWaE)|DEY-Rrg_gx29esjUGjLSkRF}>VGwEhA"
    "UPm!rLrY|kjxHYQIPs)gHddS<m*I!Cv|I+^u=ZBcSL3#(HAqh*mvD-J#4<NV_>tN0!(LiugYbPhL}R>J;%7#KY;58&-Yju@)VfHu"
    "f>5|>9FJ|0pUYUh4T#ZTq#C1&Qmu|zPN5plrHiSTeH?|0_$2R;s)j6|xQM07AT7gVjf2p_iGWEh!Ux(S6r~*14q{?Ujz$DhC??h}"
    "2?e5ktbH)e>=xP?wDWcv;8s3SaAh~Z#8HGzHOg0M1&JrKN)U5J6mt`bjbbenm?{dmY3BJ_1svik`^?U=7NOnKWvJuW=wWX7%ODX5"
    "?$ONW=FLrWJ^<7Hpp9CYRx@(MO>0(An&xJB)t%0sp5@^|re+GHCA0#d<}KLi0PM~9l4V`mJFfjKt$FiZgw0ORPIyAa*R$P`_G3hW"
    "8bxei?y_tuY}clDRP`LD_gX9Cj$IdF|CZA=wPuC;dEHwjaIn&(s@v%io<EWfhmCMpm`6Ci1(plvt)y$4<ugsNnPK+z+HUzhL}TUi"
    "Sxe^mfJ7XDn0rjU>?-^j@>d3VX}f-#7993VuQ2j!jHU6i1{}^n!vV)xtHu)1>FEkC%#}qF8UkyoEr+s0`)otzyw9A!T9qX(WUcWk"
    "SMp=8RaiAE=v&Y%*DdkPc<gQR_E&)y3B>HJD(h0dZR;GQV2R4LSvCv5XEs<iPCv*F&WOO=lqTU=byA{4<w!Uq0TPee&p^O_R&Qbb"
    "8ZRLMXa-Yv_)WB<c?u3}X9X81oKT2%lr7C|q8&}uj?J`@)eg(uh;u9Yux_5zWRg2K*mjO>)JurKoce35`fCzAY%^xA79(1bnnma-"
    "d=iQ!UmGY6jD@4>&x+^Gzc6P1527=N*lST4>5*(q_Ox3j`EC)`AGW7JQHqN#NxtLOv!3>)Ob6pK5{JT}crbW9tww>i2o1Ls>c{o4"
    "3nfEzL}<8u&{mue3$a--fJ%nQ%(OY?x>^g50o0XrsI9W6Jl=ZLNBH<yL=$L!FQe#|QM83KNqmiSCZEKXmrr8B%O}~aoqWRbTe5s&"
    "+-&{mh1p?$*f`hAe?O|0$5u3Y6fU<~*VHoKQwlAtu(kcwv_L?pv1}J>IQnqRtG(&ZT_kQ26X!qT7nVy7c$WRCBDd}7@Q<4>UNaRE"
    "qRj10X*jCR&vY!G;Vsp)gs0<gSzViBtGQ+kc`n?yMsW|18tm9=un9*}VrC~PJN%w*BQ?xCOJY=HC^nac_)FpbHj1*H#7!C2r7if_"
    "oD||AX|eN}Lb9HgsBAm5M8_I9Hxh_F+|Kp1L<LVQ(R9|x%JOxzFvX5Rv=CM%ze8~Qa3H5c3BX`5!u%SX6+CR|hr>7>>Hvnrqcs`$"
    "9r8A&RQF~&T*tCK*^q*V{Ee9fZ=Mc!l9jX%R-)jckl2Vzhfwa}Vy+C++SBb3JPG0o-ab{g^9<)!@z`;?{VK^nq6Pk_2d|+YV$R^@"
    "c-B?R^h<DQsY^jZ&?pO$C9$#<FIk<X#Z34Ni9V{fYrt-0>t5umm4jzVeyt2Yc#$tke)X8D;+oDxySToyZJRh(5R+e|qr8!>dQ76b"
    "9;&bXxv5u=sD?4F0&FjvI^oshxs(y*EXl@l1pMnh&(vA1)Q%#1z9j)f={JAq*zqNA!;1fhFvv;@q_B*uaib_Qitk(&6*iteQd4FU"
    "SFJ%0p+$YjA;D4P);H^5KCA<=bn7;j&X9-D#!ITB$g*$2520<|lBo()YS|$M*p}qeK3<YE=R>*er*h+<FRfTr3@z}(I1?jye{?Io"
    "=y_=0Q4H<2q{l~QTEUU1gG>Yhn$Y_4uJw^!Uhoi_Hxf+2?v77_2YGy8O%yzq!bicQBN+uRuCLf|WMjnLLwMOpSO&2Rc`i>@z<L;A"
    "NAbK^1wkT6V~Zfk?o^hiT#mHeOg4#u$a8tJA=cAy6C8;=Nn14G9x^`yU8Du*SeE0DwH$wu7M4xoRAY-%Nei!XLIT~S1!!Lu>W{Th"
    "f0GurO`=+3i)u*=`_i1y|N8K<fBxIH9%rXsY6Qi#$cdbv5EH4cZ%Jxbzh`MSMxu>@{eju4g(<Ka<8X{|EHwF;);3(xmOF?O4~cly"
    "LlWm`<B<xQjKr_zh8J_A9ktjcwKk5&$qKI0dUirqS`_0@Rt3BhoZ|L!sEfiB#0Zh7gzTzZaZx;X9KND3*=8<Y>r5ylJ|Prso$<T%"
    "Nx<qZokdvODJ=etum~Ql`dRRrAowRiSR}IGYh<BK?IP3W+qB7K{Wm~r99I"
)

if __name__ == "__main__":
    main()
