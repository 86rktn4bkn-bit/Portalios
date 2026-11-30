#!/bin/bash
# Lädt inputs.7z (verschlüsselt) aus dem Release "inputs" und entpackt es mit
# dem Secret PORTAL_KEY nach ./inputs:
#   inputs/depot_404/...                      Linux-Binärdateien (download_depot 400 404)
#   inputs/game/portal/resource/game.icns     App-Symbol
#   inputs/game/hl2/resource/gameui_<sprache>.txt   damit die Sprache erkannt wird
# Fehlt etwas davon, wird nur die Werkzeugkette gebaut (ready=false).
set -euo pipefail
cd "$GITHUB_WORKSPACE"
ready=false
if [ -z "${PORTAL_KEY:-}" ]; then
  echo "::warning::Secret PORTAL_KEY fehlt: nur die Werkzeugkette wurde gebaut (siehe README, Schritt 2)."
elif ! gh release download inputs --pattern 'inputs.7z*' --dir enc --clobber 2>/dev/null; then
  echo "::warning::Release 'inputs' mit inputs.7z fehlt: nur die Werkzeugkette wurde gebaut."
else
  first=$(ls enc/inputs.7z enc/inputs.7z.001 2>/dev/null | head -1)
  7zz x -y -bso0 -bsp0 -p"$PORTAL_KEY" -o"$GITHUB_WORKSPACE" "$first"
  rm -rf enc
  if [ ! -f inputs/depot_404/hl2_linux ] || [ ! -f inputs/depot_404/bin/shaderapivk.so ]; then
    echo "::error::inputs/depot_404 ist unvollständig oder der alte Build von 2013 (hl2_linux / bin/shaderapivk.so fehlen)."
    exit 1
  fi
  echo "Depot 404: $(find inputs/depot_404 -type f | wc -l | tr -d ' ') Dateien, $(du -sh inputs/depot_404 | cut -f1)"
  ready=true
fi
echo "ready=$ready" >> "$GITHUB_OUTPUT"
