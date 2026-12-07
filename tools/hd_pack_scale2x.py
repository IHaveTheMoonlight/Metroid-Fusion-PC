#!/usr/bin/env python3
"""Turn an hd_dump folder into an HD tile pack by Scale2x on the index grid.

    python tools/hd_pack_scale2x.py <hd_dump folder> <pack folder> [--scale 2|4]

Each dumped tile is an 8x8 indexed PNG named <hash>.png. Scale2x compares
palette indices only for equality, so it works on indexed art and keeps every
pixel a valid index into the tile's live palette. --scale 4 (the default)
applies it twice. The pack folder gets pack.ini and one <hash>.png per tile;
copy it to hd_packs/<name>/ beside the game and set `hd_pack = <name>` in
config.ini's [MetroidFusion] section.

This makes a demo pack (rounded diagonals, no new detail) that proves the
pipeline end to end; real packs are drawn by artists at 2x-4x on top of the
dumped tiles, keeping the same indices.
"""
import argparse
import os
import re
import sys

from PIL import Image

HASH_NAME = re.compile(r"^[0-9a-fA-F]{16}\.png$")


def scale2x(grid, w, h):
    """Scale2x of a w*h list of indices; edges repeat the border pixel."""
    out = [0] * (w * 2 * h * 2)
    ow = w * 2
    for y in range(h):
        for x in range(w):
            e = grid[y * w + x]
            b = grid[max(y - 1, 0) * w + x]
            hh = grid[min(y + 1, h - 1) * w + x]
            d = grid[y * w + max(x - 1, 0)]
            f = grid[y * w + min(x + 1, w - 1)]
            if b != hh and d != f:
                e0 = d if d == b else e
                e1 = f if b == f else e
                e2 = d if d == hh else e
                e3 = f if hh == f else e
            else:
                e0 = e1 = e2 = e3 = e
            o = (y * 2) * ow + x * 2
            out[o] = e0
            out[o + 1] = e1
            out[o + ow] = e2
            out[o + ow + 1] = e3
    return out, w * 2, h * 2


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("dump_dir")
    ap.add_argument("pack_dir")
    ap.add_argument("--scale", type=int, choices=(2, 4), default=4)
    args = ap.parse_args()

    os.makedirs(args.pack_dir, exist_ok=True)
    names = sorted(n for n in os.listdir(args.dump_dir) if HASH_NAME.match(n))
    if not names:
        sys.exit(f"no <hash>.png tiles in {args.dump_dir}")
    done = skipped = 0
    for name in names:
        with Image.open(os.path.join(args.dump_dir, name)) as im:
            if im.mode != "P" or im.size != (8, 8):
                skipped += 1
                continue
            pixels = getattr(im, "get_flattened_data", None) or im.getdata
            grid, w, h = list(pixels()), 8, 8
            palette = im.getpalette()
        passes = 2 if args.scale == 4 else 1
        for _ in range(passes):
            grid, w, h = scale2x(grid, w, h)
        out = Image.new("P", (w, h))
        out.putpalette(palette)
        out.putdata(grid)
        out.save(os.path.join(args.pack_dir, name.lower()), transparency=0)
        done += 1
    with open(os.path.join(args.pack_dir, "pack.ini"), "w", encoding="utf-8", newline="\n") as f:
        f.write(f"; Scale2x demo pack made from {os.path.basename(os.path.abspath(args.dump_dir))}\n")
        f.write(f"scale={args.scale}\n")
    print(f"{done} tiles -> {args.pack_dir} ({args.scale}x){f', {skipped} skipped' if skipped else ''}")


if __name__ == "__main__":
    main()
