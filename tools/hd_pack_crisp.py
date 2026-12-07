#!/usr/bin/env python3
"""Turn 8x8 indexed tiles into a 4x HD pack that keeps hard pixel edges.

    python tools/hd_pack_crisp.py <tiles_dir> [<tiles_dir> ...] <pack_dir>
        [--style bevel|rim|nearest] [--manifest m.json --skip-cats a,b]

Input tiles are 8x8 indexed PNGs named <hash>.png (hd_dump output or
tools/hd_extract_rom.py output); when a hash is in several folders the
first folder wins, so put in-game dumps (exact palettes) first.

Every source pixel becomes a 4x4 block of the same palette index, so
silhouettes, outlines and every boundary between colours stay exactly
where they were, as straight steps on the 4x4 grid: no rounding, no
diagonals, no blending, no new colours, index 0 untouched. Detail is added
only inside blocks, in 1-pixel (at 4x) rims along colour boundaries that
lie inside the tile, using other indices of the tile's own palette:

  bevel  (default) light from the top left, panel style: where a lighter
         region meets a darker one (or transparency), the lighter region's
         top/left rim takes the next lighter shade of its colour and its
         bottom/right rim the next darker shade. Shades come only from
         indices the tile already uses, on the same colour ramp. Rims need
         enough contrast, a region at least 2 source pixels thick, and never
         go on single-pixel specks, so dithers and fine texture stay as drawn.
  rim    only the darker inner rim, on sides facing transparency or a much
         darker colour: crisper outlines, no highlights.
  nearest plain 4x copy (for A/B comparisons; looks like no pack).

The tile's own outer border is never treated as an edge (the neighbour
tile is unknown), so walls tile seamlessly. Where a palette has no
suitable lighter or darker shade the block is left as is.

The pack folder gets pack.ini (scale=4) and one 32x32 <hash>.png per tile.
"""
import argparse
import colorsys
import json
import multiprocessing
import os
import re
import sys

from PIL import Image

HASH_NAME = re.compile(r"^[0-9a-fA-F]{16}\.png$")
SCALE = 4
MAX_STEP_DEFAULT = 80.0  # --max-step: luma jump allowed for a rim shade


def luma(c):
    return 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]


def _hsv(c):
    return colorsys.rgb_to_hsv(c[0] / 255.0, c[1] / 255.0, c[2] / 255.0)


def same_ramp(a, b):
    """True if colour b reads as a lighter/darker shade of colour a."""
    ha, sa, va = _hsv(a)
    hb, sb, vb = _hsv(b)
    if sa < 0.18 or sb < 0.18 or va < 0.12 or vb < 0.12:
        # greys and near-black: both must be grey-ish (or the dark one
        # nearly black, which works as a shadow for anything)
        return (sa < 0.25 and sb < 0.25) or min(va, vb) < 0.12
    dh = abs(ha - hb)
    dh = min(dh, 1.0 - dh) * 360.0
    return dh <= 22.0 and abs(sa - sb) <= 0.4


def shade_maps(pal, used):
    """Per index: nearest lighter / darker index of the same colour ramp, or None.

    Only indices the tile itself uses are candidates (the artist's own
    ramp). A shade must differ in luma by MIN_STEP..MAX_STEP and pass
    same_ramp(); bigger jumps (grey straight to white) read as harsh lines.
    """
    MIN_STEP, MAX_STEP = 10.0, MAX_STEP_DEFAULT
    light = [None] * 16
    dark = [None] * 16
    lum = [luma(c) for c in pal]
    for i in used:
        if i == 0:
            continue
        for want, table in ((1, light), (-1, dark)):
            best = None
            for j in range(1, 16):
                if j == i or pal[j] == pal[i] or j not in used:
                    continue
                step = (lum[j] - lum[i]) * want
                if step < MIN_STEP or step > MAX_STEP or not same_ramp(pal[i], pal[j]):
                    continue
                score = step
                if best is None or score < best[0]:
                    best = (score, j)
            table[i] = best[1] if best else None
    return light, dark, lum


def crisp(grid, pal, style="bevel"):
    """grid: 64 indices (8x8). pal: 16 RGB tuples. Returns 1024 indices (32x32)."""
    S = SCALE
    out = [0] * (64 * S * S)
    W = 8 * S
    used = set(grid)
    light, dark, lum = shade_maps(pal, used) if style != "nearest" else (None, None, None)
    CONTRAST = 18.0

    def at(x, y):
        if 0 <= x < 8 and 0 <= y < 8:
            return grid[y * 8 + x]
        return None  # outside the tile: unknown, never an edge

    for y in range(8):
        for x in range(8):
            v = grid[y * 8 + x]
            block = [v] * (S * S)
            if v and style != "nearest":
                nb = {"t": at(x, y - 1), "l": at(x - 1, y), "b": at(x, y + 1), "r": at(x + 1, y)}
                same = sum(1 for n in nb.values() if n is None or n == v)

                def edge(n, need_darker=False):
                    if n is None or n == v:
                        return False
                    if n == 0:
                        return True
                    diff = lum[v] - lum[n]
                    if need_darker:
                        return -diff >= CONTRAST * 2  # neighbour much darker
                    return diff >= CONTRAST  # rims sit on the lighter side

                def thick(n):
                    # the region continues on the far side (or off-tile)
                    return n is None or n == v

                if style == "bevel" and same >= 1:
                    hl, sh = light[v], dark[v]
                    et = edge(nb["t"]) and thick(nb["b"])
                    el = edge(nb["l"]) and thick(nb["r"])
                    eb = edge(nb["b"]) and thick(nb["t"])
                    er = edge(nb["r"]) and thick(nb["l"])
                    if hl is not None:
                        if et:
                            for i in range(S):
                                block[i] = hl
                        if el:
                            for i in range(S):
                                block[i * S] = hl
                    if sh is not None:
                        if eb:
                            for i in range(S):
                                block[(S - 1) * S + i] = sh
                        if er:
                            for i in range(S):
                                block[i * S + S - 1] = sh
                    # mitred corners where a highlight meets a shadow
                    if (et and hl is not None) and (er and sh is not None):
                        block[S - 1] = v
                    if (el and hl is not None) and (eb and sh is not None):
                        block[(S - 1) * S] = v
                elif style == "rim":
                    sh = dark[v]
                    if sh is not None and same >= 1:
                        if edge(nb["t"], True):
                            for i in range(S):
                                block[i] = sh
                        if edge(nb["l"], True):
                            for i in range(S):
                                block[i * S] = sh
                        if edge(nb["b"], True):
                            for i in range(S):
                                block[(S - 1) * S + i] = sh
                        if edge(nb["r"], True):
                            for i in range(S):
                                block[i * S + S - 1] = sh
            for by in range(S):
                row = (y * S + by) * W + x * S
                out[row:row + S] = block[by * S:(by + 1) * S]
    return out


def load_tile(path):
    with Image.open(path) as im:
        if im.size != (8, 8) or im.mode != "P":
            return None
        get = getattr(im, "get_flattened_data", None) or im.getdata
        grid = list(get())
        p = im.getpalette() or []
    p = (p + [0] * 48)[:48]
    pal = [tuple(p[i * 3:i * 3 + 3]) for i in range(16)]
    if max(grid) > 15:
        return None
    return grid, pal, p


def save_tile(path, pixels, flat_pal):
    im = Image.new("P", (8 * SCALE, 8 * SCALE))
    im.putpalette(flat_pal)
    im.putdata(pixels)
    im.save(path, transparency=0, bits=4, optimize=True)


def convert_one(job):
    src, dst, style, max_step = job
    global MAX_STEP_DEFAULT
    MAX_STEP_DEFAULT = max_step
    t = load_tile(src)
    if t is None:
        return -1
    grid, pal, flat = t
    save_tile(dst, crisp(grid, pal, style), flat)
    return os.path.getsize(dst)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("dirs", nargs="+", help="tile folder(s) then the pack folder")
    ap.add_argument("--style", choices=("bevel", "rim", "nearest"), default="bevel")
    ap.add_argument("--manifest", action="append", default=[],
                    help="hd_extract_rom.py manifest(s), for --skip-cats")
    ap.add_argument("--max-step", type=float, default=MAX_STEP_DEFAULT,
                    help="largest luma jump for a rim shade (default 80; 60 subtler, 110 stronger)")
    ap.add_argument("--jobs", type=int, default=0, help="worker processes (default: all cores)")
    ap.add_argument("--skip-cats", default="",
                    help="comma list of manifest categories to leave out")
    args = ap.parse_args()
    if len(args.dirs) < 2:
        ap.error("need at least one tile folder and the pack folder")
    *srcs, pack = args.dirs
    skip = {c for c in args.skip_cats.split(",") if c}
    cats = {}
    for m in args.manifest:
        with open(m, encoding="utf-8") as f:
            for h, v in json.load(f).items():
                cats.setdefault(h, v[0])

    chosen = {}
    for d in srcs:
        for n in os.listdir(d):
            if HASH_NAME.match(n):
                chosen.setdefault(n.lower(), os.path.join(d, n))
    if not chosen:
        sys.exit("no <hash>.png tiles found")
    os.makedirs(pack, exist_ok=True)
    jobs = []
    skipped = 0
    for n in sorted(chosen):
        if skip and cats.get(n[:16]) in skip:
            skipped += 1
            continue
        jobs.append((chosen[n], os.path.join(pack, n), args.style, args.max_step))
    done = bad = total_bytes = 0
    workers = args.jobs or os.cpu_count() or 1
    if workers > 1 and len(jobs) > 500:
        with multiprocessing.Pool(workers) as pool:
            results = pool.imap_unordered(convert_one, jobs, chunksize=256)
            for r in results:
                if r < 0:
                    bad += 1
                else:
                    done += 1
                    total_bytes += r
    else:
        for j in jobs:
            r = convert_one(j)
            if r < 0:
                bad += 1
            else:
                done += 1
                total_bytes += r
    with open(os.path.join(pack, "pack.ini"), "w", encoding="utf-8", newline="\n") as f:
        f.write("; 4x crisp pack (style=%s) made by tools/hd_pack_crisp.py\n" % args.style)
        f.write("scale=%d\n" % SCALE)
    print("%d tiles -> %s (%s, %.1f MB)%s%s" % (
        done, pack, args.style, total_bytes / 1e6,
        ", %d skipped by category" % skipped if skipped else "",
        ", %d unreadable" % bad if bad else ""))


if __name__ == "__main__":
    main()
