#!/usr/bin/env bash
# Unpack the haxorhax E-MU SysEx archive into banks/syx/.
# Usage: scripts/import_syx.sh ~/Downloads
set -euo pipefail
SRC="${1:-$HOME/Downloads}"
DEST="$(cd "$(dirname "$0")/.." && pwd)/banks/syx"
mkdir -p "$DEST"
for f in "$SRC"/*.zip; do
  unzip -qo "$f" -d "$DEST" 2>/dev/null && echo "ok   $(basename "$f")" || echo "skip $(basename "$f")"
done
echo "presets: $(find "$DEST" -path '*/presets/*.syx' | wc -l | tr -d ' ')"
echo "arps:    $(find "$DEST" -path '*/arps/*.syx' | wc -l | tr -d ' ')"
