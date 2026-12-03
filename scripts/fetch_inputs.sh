#!/bin/bash
# Lädt inputs.7z aus dem Release "inputs" (oder Zweig "inputs") und entpackt es
# nach ./inputs. Das Repo ist privat: inputs.7z ist normalerweise unverschlüsselt.
# Ist das Secret PORTAL_KEY gesetzt, wird es als Passwort benutzt (alter Weg).
#   inputs/depot_404/...                      Linux-Binärdateien (download_depot 400 404)
#   inputs/game/portal/resource/game.icns     App-Symbol
#   inputs/game/hl2/resource/gameui_<sprache>.txt   damit die Sprache erkannt wird
# Fehlt etwas davon, wird nur die Werkzeugkette gebaut (ready=false).
set -euo pipefail
cd "$GITHUB_WORKSPACE"
ready=false
# Quelle: Release "inputs", sonst Zweig "inputs" (verwaister Zweig nur mit
# inputs.7z, für Sitzungen ohne Recht, Releases anzulegen).
fetched=false
if true; then
  if gh release download inputs --pattern 'inputs.7z*' --dir enc --clobber 2>/dev/null; then
    fetched=true
  elif git fetch -q --depth 1 origin inputs 2>/dev/null; then
    mkdir -p enc
    git show FETCH_HEAD:inputs.7z > enc/inputs.7z && fetched=true
  fi
fi
if [ "$fetched" != true ]; then
  echo "::warning::inputs.7z fehlt (Release oder Zweig 'inputs'): nur die Werkzeugkette wurde gebaut."
else
  first=$(ls enc/inputs.7z enc/inputs.7z.001 2>/dev/null | head -1 || true)
  if ! 7zz x -y -bso0 -bsp0 -p"${PORTAL_KEY:-}" -o"$GITHUB_WORKSPACE" "$first"; then
    echo "::error::inputs.7z lässt sich nicht entpacken (verschlüsselt mit unbekanntem Passwort?). Neu packen ohne Passwort, siehe README."
    exit 1
  fi
  rm -rf enc
  if [ -f inputs/game/bin/engine.dll ]; then
    # Windows-Weg (Spielprofil portal1win, docs/WINDOWS-WEG.md).
    echo "Windows-DLLs: $(find inputs/game -name '*.dll' | wc -l | tr -d ' ') Dateien"
    echo "profile=portal1win" >> "$GITHUB_OUTPUT"
    ready=true
  elif [ -f inputs/depot_404/hl2_linux ] && [ -f inputs/depot_404/bin/shaderapivk.so ]; then
    echo "Depot 404: $(find inputs/depot_404 -type f | wc -l | tr -d ' ') Dateien, $(du -sh inputs/depot_404 | cut -f1)"
    echo "profile=portal1" >> "$GITHUB_OUTPUT"
    ready=true
  else
    echo "::error::inputs.7z enthält weder inputs/game/bin/engine.dll (Windows) noch ein aktuelles inputs/depot_404 (Linux)."
    exit 1
  fi
fi
echo "ready=$ready" >> "$GITHUB_OUTPUT"
