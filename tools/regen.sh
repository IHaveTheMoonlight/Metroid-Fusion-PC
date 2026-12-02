#!/usr/bin/env bash
# Regenerate the cartridge and BIOS translation units from the local ROM.
# Usage: tools/regen.sh [path-to-gba_recompile] [path-to-rom] [path-to-open-bios]
set -Eeuo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOL="${1:-$ROOT/build/generator/gba_recompile}"
ROM="${2:-$ROOT/Metroid Fusion (USA).gba}"
BIOS="${3:-$ROOT/bios/open_gba_bios.bin}"
[[ -x "$TOOL" ]] || { echo "missing generator: $TOOL" >&2; exit 1; }
[[ -f "$ROM" ]] || { echo "missing ROM: $ROM" >&2; exit 1; }
[[ -f "$BIOS" ]] || { echo "missing open BIOS: $BIOS" >&2; exit 1; }
mkdir -p "$ROOT/generated/cart" "$ROOT/generated/bios" "$ROOT/logs"
"$TOOL" --rom "$ROM" --config "$ROOT/game.toml" \
  --config "$ROOT/symbols/AMTE_symbols.toml" \
  --symbols "$ROOT/symbols/imported_symbols.tsv" \
  --data-symbols "$ROOT/symbols/imported_data_symbols.tsv" \
  --out "$ROOT/generated/cart" --max-functions 65536
"$TOOL" --bios "$BIOS" --config "$ROOT/bios/gba_bios_open_min.toml" \
  --out "$ROOT/generated/bios"
echo "regenerated cart and BIOS"
