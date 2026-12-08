#!/usr/bin/env python3
"""Generate and compile blank Samus tile atlases (1x-4x) with no cartridge data."""
import argparse
import json
from pathlib import Path
import struct

BASE_WIDTH = 512
BASE_TILE = 8
UNEDITED = (255, 0, 255)
PALETTE_KEY = 0x80000000
MAX_BYTES = 4 * 1024 * 1024
VALID_SCALES = (1, 2, 3, 4)


def layout():
    graphics, palettes = [], []
    for row in Path(__file__).with_name("layout.tsv").read_text().splitlines():
        kind, address, count, name = row.split("\t")
        entries = graphics if kind == "graphics" else palettes
        entries.append((int(address, 16), int(count), name))
    return graphics, palettes


def dimensions(graphics, scale=1):
    count = sum(count for _, count, _ in graphics)
    base_height = ((count + BASE_WIDTH // BASE_TILE - 1) // (BASE_WIDTH // BASE_TILE)) * BASE_TILE
    return BASE_WIDTH * scale, base_height * scale


def xy(tile_number, scale=1):
    tile_px = BASE_TILE * scale
    cols = BASE_WIDTH // BASE_TILE
    return (tile_number % cols) * tile_px, (tile_number // cols) * tile_px


def template(directory, scale=1):
    if scale not in VALID_SCALES:
        raise ValueError(f"scale must be one of {VALID_SCALES}")
    graphics, palettes = layout()
    width, height = dimensions(graphics, scale)
    tile_px = BASE_TILE * scale
    directory.mkdir(parents=True, exist_ok=True)
    header = struct.pack("<2sIHHI", b"BM", width * height * 3 + 54, 0, 0, 54)
    bitmap = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0,
                         width * height * 3, 2835, 2835, 0, 0)
    (directory / "samus.bmp").write_bytes(header + bitmap + bytes(UNEDITED) * (width * height))
    guide = [
        f"# Scale: {scale}x ({tile_px}x{tile_px} pixels per tile). Rows wrap at x={width}.",
        "# First pixel (x, y), tile count, part.",
    ]
    tile_number = 0
    for _, count, name in graphics:
        x, y = xy(tile_number, scale)
        guide.append(f"{x:4} {y:4} {count:3} {name}")
        tile_number += count
    (directory / "tiles.txt").write_text("\n".join(guide) + "\n", encoding="utf-8")
    color_rows = ["# Uncomment a row and replace its 16 entries with RRGGBB colors.",
                  "# Index 0 is transparent. The other 15 entries are opaque."]
    for offset, count, name in palettes:
        for bank in range(count):
            key = offset + 32 * bank
            color_rows.append(f"# {name}, bank {bank}")
            color_rows.append(f"# {key:06x} " + " ".join(["000000"] * 16))
    (directory / "palettes.txt").write_text("\n".join(color_rows) + "\n", encoding="utf-8")


def read_bmp(path, graphics):
    bmp = path.read_bytes()
    if len(bmp) < 54 or bmp[:2] != b"BM":
        raise ValueError("use an uncompressed 24-bit BMP")
    data_start, header_size, width, height, planes, depth, compression = struct.unpack_from(
        "<IIiiHHI", bmp, 10)
    matched_scale = None
    for s in VALID_SCALES:
        if (width, abs(height)) == dimensions(graphics, s):
            matched_scale = s
            break
    if (header_size < 40 or data_start < 14 + header_size or
            matched_scale is None or (planes, depth, compression) != (1, 24, 0)
            or data_start + width * abs(height) * 3 > len(bmp)):
        raise ValueError("use an uncompressed 24-bit BMP with 1x, 2x, 3x, or 4x template dimensions")
    rows = [
        bmp[data_start + y * width * 3:data_start + (y + 1) * width * 3]
        for y in range(abs(height))
    ]
    return (rows if height < 0 else rows[::-1]), matched_scale


def read_palette_records(path, palettes):
    valid = {offset + 32 * bank for offset, count, _ in palettes for bank in range(count)}
    records = {}
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        fields = line.partition("#")[0].split()
        if not fields:
            continue
        try:
            offset = int(fields[0], 16)
            if offset not in valid or len(fields) != 17 or offset in records:
                raise ValueError
            colors = bytes.fromhex("".join(fields[1:]))
            if len(colors) != 48 or any(len(color) != 6 for color in fields[1:]):
                raise ValueError
        except ValueError:
            raise ValueError(f"invalid palette row {number}") from None
        words = [
            (colors[i] >> 3) | (colors[i+1] >> 3) << 5 | (colors[i+2] >> 3) << 10
            for i in range(0, 48, 3)
        ]
        records[offset] = struct.pack("<16H", *words)
    return {PALETTE_KEY | offset: value for offset, value in records.items()}


def downsample_tile_to_1x(indices, scale):
    """Majority-vote downsample a (8*scale)x(8*scale) indexed tile to 8x8,
    matching src/mf_skin_pack.cpp downsample_tile_to_1x() byte-for-byte."""
    tile_px = BASE_TILE * scale
    total = scale * scale
    out = []
    for ty in range(BASE_TILE):
        for tx in range(BASE_TILE):
            counts = [0] * 16
            best_c = 0
            best_n = 0
            total_opaque = 0
            for sy in range(scale):
                row_off = (ty * scale + sy) * tile_px + tx * scale
                for sx in range(scale):
                    v = indices[row_off + sx]
                    if v:
                        total_opaque += 1
                        counts[v] += 1
                        if counts[v] > best_n:
                            best_n = counts[v]
                            best_c = v
            out.append(best_c if total_opaque * 2 >= total else 0)
    return bytes(out[i] | (out[i + 1] << 4) for i in range(0, 64, 2))


def read_sprite_bmp(path):
    bmp = path.read_bytes()
    if len(bmp) < 54 or bmp[:2] != b"BM":
        raise ValueError(f"{path}: use an uncompressed 24-bit BMP")
    data_start, header_size, width, height, planes, depth, compression = struct.unpack_from(
        "<IIiiHHI", bmp, 10)
    h = abs(height)
    stride = (width * 3 + 3) & ~3
    if (header_size < 40 or data_start < 14 + header_size or
            width < 1 or width > 256 or h < 1 or h > 256 or
            (planes, depth, compression) != (1, 24, 0) or
            data_start + stride * h > len(bmp)):
        raise ValueError(f"{path}: invalid 24-bit BMP sprite (max 256x256)")
    raw_rows = [bmp[data_start + y * stride:data_start + y * stride + width * 3] for y in range(h)]
    rows = raw_rows if height < 0 else raw_rows[::-1]
    out = bytearray()
    for y in range(h):
        row = rows[y]
        indices = []
        for x in range(width):
            b, g, r = row[x * 3], row[x * 3 + 1], row[x * 3 + 2]
            if (b, g, r) == UNEDITED:
                indices.append(0)
            elif r == g == b and r % 17 == 0:
                indices.append(r // 17)
            else:
                raise ValueError(f"{path}: pixel ({x}, {y}) must be grayscale index (n*17) or magenta")
        if width & 1:
            indices.append(0)
        for i in range(0, len(indices), 2):
            out.append(indices[i] | (indices[i + 1] << 4))
    return width, h, bytes(out)


def read_frames_manifest(path):
    manifest = json.loads(path.read_text(encoding="utf-8"))
    base_dir = path.parent
    sprites = []
    id_to_idx = {}
    for entry in manifest.get("sprites", []):
        sid = entry["id"]
        if sid in id_to_idx:
            raise ValueError(f"duplicate sprite id {sid!r}")
        w, h, pix = read_sprite_bmp(base_dir / entry["bmp"])
        id_to_idx[sid] = len(sprites)
        sprites.append((w, h, pix))
    if len(sprites) > 1024:
        raise ValueError("too many sprites (max 1024)")
    bindings = {}
    for b in manifest.get("bindings", []):
        oam_raw = b["oam"]
        oam_off = int(oam_raw, 16) if isinstance(oam_raw, str) else int(oam_raw)
        if oam_off < 0x280000 or oam_off >= 0x320000 or (oam_off & 1):
            raise ValueError(f"invalid OAM ROM offset {oam_raw!r}")
        sid = b["sprite"]
        if sid not in id_to_idx:
            raise ValueError(f"unknown sprite id {sid!r}")
        ox = int(b.get("offset_x", 0))
        oy = int(b.get("offset_y", 0))
        if not (-512 <= ox <= 512 and -512 <= oy <= 512):
            raise ValueError(f"binding offset out of range: ({ox}, {oy})")
        flags = ((1 if b.get("hflip") else 0) | (2 if b.get("vflip") else 0) |
                 (4 if b.get("hide_arm_cannon") else 0) |
                 (8 if b.get("armed_cannon") else 0) |
                 (16 if b.get("armed") else 0))
        rep_end = int(b.get("replace_tile_end", 64))
        if not (1 <= rep_end <= 128):
            raise ValueError(f"invalid replace_tile_end {rep_end}")
        # Optional body/legs graphics ROM offsets (MFS4): Fusion reuses one
        # OAM layout for frames with different art, e.g. idle breathing.
        gfx = []
        for field in ("body", "legs"):
            raw = b.get(field, 0)
            off = int(raw, 16) if isinstance(raw, str) else int(raw)
            if off and not (0x280000 <= off < 0x320000):
                raise ValueError(f"invalid {field} graphics offset {raw!r}")
            gfx.append(off)
        # "armed": true is the missile-mode variant of the same frame (MFS4).
        key = (oam_off, gfx[0], gfx[1], 1 if flags & 16 else 0)
        if key in bindings:
            raise ValueError(f"duplicate binding {oam_raw!r}")
        bindings[key] = (id_to_idx[sid], ox, oy, flags, rep_end)
    if len(bindings) > 4096:
        raise ValueError("too many frame bindings (max 4096)")
    sorted_bindings = [(*key[:3], *bindings[key]) for key in sorted(bindings)]
    return sprites, sorted_bindings


def compile_sheet(bitmap, palette, output, downscale_1x=False, frames=None):
    graphics, palettes = layout()
    rows, scale = read_bmp(bitmap, graphics)
    tile_px = BASE_TILE * scale
    out_scale = 1 if downscale_1x else scale
    records = read_palette_records(palette, palettes) if palette else {}
    tile_number = 0
    for offset, count, name in graphics:
        for number in range(count):
            x, y = xy(tile_number, scale)
            tile_number += 1
            pixels = [
                tuple(rows[dy][dx * 3:(dx + 1) * 3])
                for dy in range(y, y + tile_px) for dx in range(x, x + tile_px)
            ]
            if all(pixel == UNEDITED for pixel in pixels):
                continue
            if any(r != g or r != b or r % 17 for b, g, r in pixels):
                raise ValueError(f"{name} at ({x}, {y}) must use the 16 grayscale indices "
                                 "or remain entirely magenta")
            key = offset + 32 * number
            if downscale_1x and scale > 1:
                indices = [pixel[0] // 17 for pixel in pixels]
                records[key] = downsample_tile_to_1x(indices, scale)
            else:
                records[key] = bytes(
                    (pixels[i][0] // 17) | (pixels[i+1][0] // 17) << 4
                    for i in range(0, tile_px * tile_px, 2)
                )
    if frames is not None and not downscale_1x:
        sprites, bindings = read_frames_manifest(frames)
        v4 = any(body or legs or (flags & 28) for _, body, legs, _, _, _, flags, _ in bindings)
        magic = b"MFS4" if v4 else b"MFS3"
        buf = bytearray(struct.pack("<4sBBH", magic, out_scale, 0, len(sprites)))
        for w, h, pix in sprites:
            buf += struct.pack("<HH", w, h) + pix
        buf += struct.pack("<I", len(bindings))
        for oam_off, body, legs, sp_id, ox, oy, flags, rep_end in bindings:
            if v4:
                buf += struct.pack("<IIIHhhBB", oam_off, body, legs, sp_id, ox, oy, flags, rep_end)
            else:
                buf += struct.pack("<IHhhBB", oam_off, sp_id, ox, oy, flags, rep_end)
        for key in sorted(records):
            buf += struct.pack("<I", key) + records[key]
        data = bytes(buf)
        fmt = f"{magic.decode()} ({out_scale}x, {len(sprites)} sprites, {len(bindings)} frame bindings)"
    else:
        header = b"MFS1" if out_scale == 1 else struct.pack("<4sBBBB", b"MFS2", out_scale, 0, 0, 0)
        data = header + b"".join(struct.pack("<I", key) + records[key] for key in sorted(records))
        fmt = "MFS1 (1x)" if out_scale == 1 else f"MFS2 ({out_scale}x)"
    if len(data) > MAX_BYTES:
        raise ValueError(f"sprite pack exceeds {MAX_BYTES // (1024 * 1024)} MiB")
    output.write_bytes(data)
    print(f"Wrote {output} [{fmt}] with {len(records)} edited tiles and palette banks ({len(data)} bytes)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    create = commands.add_parser("template", help="generate a blank sheet and guides")
    create.add_argument("directory", type=Path)
    create.add_argument("--scale", type=int, choices=VALID_SCALES, default=1,
                        help="resolution multiplier (1=8x8 tiles, 2=16x16, 3=24x24, 4=32x32)")
    build = commands.add_parser("compile", help="compile an edited BMP and optional palettes")
    build.add_argument("bitmap", type=Path)
    build.add_argument("--palettes", type=Path)
    build.add_argument("--frames", type=Path,
                       help="optional JSON manifest of full-body custom sprites & OAM frame bindings "
                            "(outputs MFS3, or MFS4 when bindings name body/legs graphics)")
    build.add_argument("--downscale-1x", action="store_true",
                       help="downsample a 2x/3x/4x sheet into a native 1x MFS1 pack")
    build.add_argument("-o", "--output", type=Path, default=Path("samus.mfs"))
    args = parser.parse_args()
    try:
        if args.command == "template":
            template(args.directory, args.scale)
        else:
            compile_sheet(args.bitmap, args.palettes, args.output,
                          downscale_1x=args.downscale_1x, frames=args.frames)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
