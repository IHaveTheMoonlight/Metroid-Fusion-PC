#!/usr/bin/env bash
# Build a relocatable Linux x86_64 release tree at dist/MetroidFusionPC/.
#
# The ROM is never copied. The bundled open-source BIOS replacement is copied
# as a separate GPLv2 file. The binary is stripped, but the build directory is
# left untouched.
set -Eeuo pipefail
IFS=$'\n\t'
umask 022

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
ROOT="$(cd -- "$SCRIPT_DIR/.." && pwd -P)"

BUILD_DIR="${BUILD_DIR:-$ROOT/build/host}"
DIST_ROOT="${DIST_ROOT:-$ROOT/dist}"
DIST_DIR="$DIST_ROOT/MetroidFusionPC"
BIN_SOURCE="$BUILD_DIR/MetroidFusionRecomp"
OUT_NAME="MetroidFusionPC"

say()  { printf '==> %s\n' "$*"; }
die()  { printf 'error: %s\n' "$*" >&2; exit 1; }

usage() {
    cat <<'EOF'
Usage: packaging/package.sh

Environment:
  BUILD_DIR   Host build directory (default: build/host)
  DIST_ROOT   Output parent directory (default: dist)

Produces dist/MetroidFusionPC/ with the game binary, open BIOS, game.toml,
launcher assets, empty saves/, docs and license texts. It never copies a ROM.
EOF
}

case "${1:-}" in
    -h|--help) usage; exit 0 ;;
    "") ;;
    *) die "unknown argument: $1 (try --help)" ;;
esac

[[ -d "$ROOT" ]] || die "project root not found: $ROOT"
[[ -x "$BIN_SOURCE" ]] || die "missing $BIN_SOURCE; build the game first (cmake --build build/host)"
[[ -f "$ROOT/game.toml" ]] || die "missing game.toml"
[[ -f "$ROOT/bios/open_gba_bios.bin" ]] || die "missing bios/open_gba_bios.bin"
[[ -d "$BUILD_DIR/assets/fonts" ]] || die "missing staged launcher fonts in $BUILD_DIR/assets/fonts"
[[ -d "$BUILD_DIR/assets/img" ]] || die "missing staged launcher images in $BUILD_DIR/assets/img"

for required in \
    "$ROOT/assets/img/icon.png" \
    "$ROOT/README.md" \
    "$ROOT/THIRD_PARTY_NOTICES.md" \
    "$ROOT/docs/COMPATIBILITY.md" \
    "$ROOT/packaging/LICENSE" \
    "$ROOT/packaging/install.sh" \
    "$ROOT/packaging/metroid-fusion-pc.desktop" \
    "$ROOT/packaging/licenses" ; do
    [[ -e "$required" ]] || die "missing required input: $required"
done

for tool in install strip file find sha256sum; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool not found: $tool"
done

[[ -n "$DIST_ROOT" && "$DIST_ROOT" != "/" ]] || die "refusing unsafe DIST_ROOT: '$DIST_ROOT'"
[[ "$(basename "$DIST_DIR")" == "MetroidFusionPC" ]] || die "refusing unsafe DIST_DIR: '$DIST_DIR'"

mkdir -p "$DIST_ROOT"
STAGE="$(mktemp -d "$DIST_ROOT/.MetroidFusionPC.stage.XXXXXX")"
OLD=""
cleanup() {
    if [[ -n "${STAGE:-}" && -d "$STAGE" ]]; then
        rm -rf "$STAGE"
    fi
}
trap cleanup EXIT

say "staging $OUT_NAME"
install -d "$STAGE/bios" "$STAGE/saves" "$STAGE/assets/img" "$STAGE/licenses" "$STAGE/docs"

# Binary: copy first, then strip the copy so build/host is never modified.
install -m 0755 "$BIN_SOURCE" "$STAGE/$OUT_NAME"
strip --strip-unneeded "$STAGE/$OUT_NAME"
if ! file "$STAGE/$OUT_NAME" | grep -q 'ELF 64-bit'; then
    die "stripped binary is not a 64-bit ELF: $STAGE/$OUT_NAME"
fi

# Runtime data.
install -m 0644 "$ROOT/game.toml" "$STAGE/game.toml"
install -m 0644 "$ROOT/bios/open_gba_bios.bin" "$STAGE/bios/open_gba_bios.bin"
cp -a "$BUILD_DIR/assets/." "$STAGE/assets/"

# No cover art or console brand mark ships: the launcher draws its neutral
# placeholder, and the generic build's shared brand mark is another console's.
rm -f "$STAGE/assets/img/boxart.tga" "$STAGE/assets/img/brand_mark.tga"
install -m 0644 "$ROOT/assets/img/icon.png" "$STAGE/assets/img/icon.png"
install -m 0644 "$ROOT/assets/img/icon.png" "$STAGE/MetroidFusionPC.png"

# Player-facing documents and license texts.
install -m 0644 "$ROOT/README.md" "$STAGE/README.md"
install -m 0644 "$ROOT/THIRD_PARTY_NOTICES.md" "$STAGE/THIRD_PARTY_NOTICES.md"
install -m 0644 "$ROOT/docs/COMPATIBILITY.md" "$STAGE/docs/COMPATIBILITY.md"
install -m 0644 "$ROOT/packaging/LICENSE" "$STAGE/LICENSE"
cp -a "$ROOT/packaging/licenses/." "$STAGE/licenses/"
install -m 0755 "$ROOT/packaging/install.sh" "$STAGE/install.sh"
install -m 0644 "$ROOT/packaging/metroid-fusion-pc.desktop" \
    "$STAGE/metroid-fusion-pc.desktop"

# An empty saves directory, with no copied saves.
find "$STAGE/saves" -mindepth 1 -delete
[[ -z "$(find "$STAGE/saves" -mindepth 1 -print -quit)" ]] || die "saves/ is not empty"

# Hard package-boundary checks: no ROM, no save files or save states.
if find "$STAGE" -type f \( \
        -iname '*.gba' -o -iname '*.agb' -o \
        -iname '*.sav' -o -iname '*.srm' -o -iname '*.state*' \) \
        -print -quit | grep -q .; then
    die "refusing to package ROM/save files (found one under $STAGE)"
fi
if find "$STAGE" -maxdepth 1 -type f -iname 'metroid fusion*' -print -quit | grep -q .; then
    die "refusing to package a file that looks like the game ROM"
fi
# Build metadata.
{
    printf 'Metroid Fusion PC - Linux x86_64\n'
    printf 'Packaged: %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
    printf 'Binary SHA-256: %s\n' "$(sha256sum "$STAGE/$OUT_NAME" | cut -d' ' -f1)"
    printf 'Expected ROM: Metroid Fusion (USA).gba\n'
    printf 'Expected ROM SHA-1: ca33f4348c2c05dd330d37b97e2c5a69531dfe87\n'
    printf 'Expected ROM code: AMTE\n'
    printf 'Bundled BIOS: bios/open_gba_bios.bin (open replacement, SHA-1 598c0b2c6c5d15bbba218773574c9e7856d141f3)\n'
    printf 'ROM included: no\n'
} > "$STAGE/BUILD-INFO.txt"

# Swap the finished tree into place. Keep the old tree until the move succeeds.
if [[ -e "$DIST_DIR" ]]; then
    OLD="$DIST_ROOT/.MetroidFusionPC.old.$$"
    mv "$DIST_DIR" "$OLD"
fi
if ! mv "$STAGE" "$DIST_DIR"; then
    if [[ -n "$OLD" && -d "$OLD" ]]; then
        mv "$OLD" "$DIST_DIR"
    fi
    die "could not move the staged package into $DIST_DIR"
fi
STAGE=""
if [[ -n "$OLD" ]]; then
    rm -rf "$OLD"
fi
trap - EXIT

say "release tree ready: $DIST_DIR"
say "binary: $(du -h "$DIST_DIR/$OUT_NAME" | cut -f1) (stripped)"
say "package: $(du -sh "$DIST_DIR" | cut -f1)"
printf '\nTop-level contents:\n'
find "$DIST_DIR" -maxdepth 1 -mindepth 1 -printf '  %f\n' | sort
printf '\nNo ROM was packaged. The launcher will ask for your own\n'
printf 'Metroid Fusion (USA).gba (SHA-1 ca33f4348c2c05dd330d37b97e2c5a69531dfe87).\n'
