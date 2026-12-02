#!/usr/bin/env bash
# Install a packaged Metroid Fusion PC tree for the current user.
#
# Default: ~/.local/share/MetroidFusionPC + ~/.local/share/applications entry.
# Use --prefix DIR for a conventional PREFIX/share layout (e.g. /usr/local).
set -Eeuo pipefail
IFS=$'\n\t'
umask 022

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"

say()  { printf '==> %s\n' "$*"; }
warn() { printf 'warning: %s\n' "$*" >&2; }
die()  { printf 'error: %s\n' "$*" >&2; exit 1; }

usage() {
    cat <<'EOF'
Usage: install.sh [--prefix DIR]

Installs Metroid Fusion PC and a desktop entry. Without --prefix the app goes
to ${XDG_DATA_HOME:-$HOME/.local/share}/MetroidFusionPC. With --prefix the app
goes to PREFIX/share/MetroidFusionPC.

Environment:
  SRC_DIR   Packaged release tree to install (default: this script's directory
            if it contains the game, otherwise ../dist/MetroidFusionPC)
EOF
}

PREFIX=""
while (( $# > 0 )); do
    case "$1" in
        -h|--help) usage; exit 0 ;;
        --prefix)
            [[ $# -ge 2 ]] || die "--prefix requires a directory"
            PREFIX="$2"; shift 2 ;;
        --prefix=*)
            PREFIX="${1#--prefix=}"; shift ;;
        *)
            die "unknown argument: $1 (try --help)" ;;
    esac
done

if [[ -n "$PREFIX" ]]; then
    PREFIX="${PREFIX/#\~/$HOME}"
    [[ "$PREFIX" = /* ]] || PREFIX="$PWD/$PREFIX"
    APP_DIR="$PREFIX/share/MetroidFusionPC"
    DESKTOP_DIR="$PREFIX/share/applications"
    ICON_DIR="$PREFIX/share/icons/hicolor/256x256/apps"
else
    DATA_ROOT="${XDG_DATA_HOME:-$HOME/.local/share}"
    APP_DIR="$DATA_ROOT/MetroidFusionPC"
    DESKTOP_DIR="$DATA_ROOT/applications"
    ICON_DIR="$DATA_ROOT/icons/hicolor/256x256/apps"
fi

if [[ -n "${SRC_DIR:-}" ]]; then
    SRC="$SRC_DIR"
elif [[ -x "$SCRIPT_DIR/MetroidFusionPC" ]]; then
    SRC="$SCRIPT_DIR"
elif [[ -x "$SCRIPT_DIR/../dist/MetroidFusionPC/MetroidFusionPC" ]]; then
    SRC="$SCRIPT_DIR/../dist/MetroidFusionPC"
else
    die "packaged release not found; run packaging/package.sh first or set SRC_DIR"
fi
[[ -d "$SRC" ]] || die "release directory not found: $SRC"
SRC="$(cd -- "$SRC" && pwd -P)"

for required in \
    "$SRC/MetroidFusionPC" \
    "$SRC/game.toml" \
    "$SRC/bios/open_gba_bios.bin" \
    "$SRC/assets/fonts" \
    "$SRC/README.md" \
    "$SRC/LICENSE" \
    "$SRC/licenses" ; do
    [[ -e "$required" ]] || die "incomplete release tree: missing $required"
done

command -v install >/dev/null 2>&1 || die "required tool not found: install"
[[ "$SRC" != "$APP_DIR" ]] || die "source and destination are the same: $APP_DIR"

say "installing to $APP_DIR"
install -d "$APP_DIR" "$APP_DIR/bios" "$APP_DIR/assets" "$APP_DIR/saves" \
    "$APP_DIR/licenses" "$APP_DIR/docs" "$DESKTOP_DIR" "$ICON_DIR"

install -m 0755 "$SRC/MetroidFusionPC" "$APP_DIR/MetroidFusionPC"
install -m 0644 "$SRC/game.toml" "$APP_DIR/game.toml"
install -m 0644 "$SRC/bios/open_gba_bios.bin" "$APP_DIR/bios/open_gba_bios.bin"
cp -a "$SRC/assets/." "$APP_DIR/assets/"

for doc in README.md THIRD_PARTY_NOTICES.md LICENSE; do
    if [[ -f "$SRC/$doc" ]]; then
        install -m 0644 "$SRC/$doc" "$APP_DIR/$doc"
    fi
done
if [[ -f "$SRC/docs/COMPATIBILITY.md" ]]; then
    install -m 0644 "$SRC/docs/COMPATIBILITY.md" "$APP_DIR/docs/COMPATIBILITY.md"
fi
if [[ -f "$SRC/BUILD-INFO.txt" ]]; then
    install -m 0644 "$SRC/BUILD-INFO.txt" "$APP_DIR/BUILD-INFO.txt"
fi
cp -a "$SRC/licenses/." "$APP_DIR/licenses/"

if [[ -f "$SRC/MetroidFusionPC.png" ]]; then
    install -m 0644 "$SRC/MetroidFusionPC.png" "$ICON_DIR/metroid-fusion-pc.png"
elif [[ -f "$SRC/assets/img/icon.png" ]]; then
    install -m 0644 "$SRC/assets/img/icon.png" "$ICON_DIR/metroid-fusion-pc.png"
else
    warn "no icon.png found; desktop entry will have no icon"
fi

DESKTOP_FILE="$DESKTOP_DIR/metroid-fusion-pc.desktop"
cat > "$DESKTOP_FILE" <<EOF
[Desktop Entry]
Type=Application
Version=1.0
Name=Metroid Fusion PC
GenericName=Metroid Fusion Recompilation
Comment=Experimental PC recompilation of Metroid Fusion (USA)
Exec="$APP_DIR/MetroidFusionPC"
Path=$APP_DIR
Icon=$ICON_DIR/metroid-fusion-pc.png
Terminal=false
Categories=Game;Emulator;
Keywords=metroid;fusion;gba;recomp;
StartupWMClass=MetroidFusionPC
EOF
chmod 0644 "$DESKTOP_FILE"

if command -v desktop-file-validate >/dev/null 2>&1; then
    if ! desktop-file-validate "$DESKTOP_FILE" >/dev/null 2>&1; then
        warn "desktop-file-validate reported an issue with $DESKTOP_FILE"
    fi
fi
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$DESKTOP_DIR" >/dev/null 2>&1 || true
fi
ICON_THEME_DIR="$(dirname "$(dirname "$ICON_DIR")")"
if command -v gtk-update-icon-cache >/dev/null 2>&1 &&
   [[ -f "$ICON_THEME_DIR/index.theme" ]]; then
    gtk-update-icon-cache -q -t -f "$ICON_THEME_DIR" >/dev/null 2>&1 || true
fi

say "installed"
printf '\n  Game:          %s\n' "$APP_DIR/MetroidFusionPC"
printf '  Desktop entry: %s\n' "$DESKTOP_FILE"
printf '  Saves:         %s/saves/metroid_fusion_usa.sav\n' "$APP_DIR"
printf '\nLaunch from the application menu or run the game path above.\n'
printf 'The launcher will ask for your own Metroid Fusion (USA).gba ROM.\n'
printf '\nUninstall:\n'
printf '  rm -rf "%s" "%s" "%s"\n' "$APP_DIR" "$DESKTOP_FILE" "$ICON_DIR/metroid-fusion-pc.png"
