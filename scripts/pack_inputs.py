#!/usr/bin/env python3
"""Packt die Build-Eingaben verschlüsselt in inputs.7z (AES-256, Dateinamen
ebenfalls verschlüsselt), für den Release "inputs" dieses Repos.

    PORTAL_KEY=... python3 scripts/pack_inputs.py <depot_404> <Portal-Spielordner> [inputs.7z]

Inhalt:
  inputs/depot_404/...                         komplettes Linux-Depot (download_depot 400 404)
  inputs/game/portal/resource/game.icns        App-Symbol
  inputs/game/hl2/resource/gameui_*.txt        Sprachdateien (für die Spracherkennung)

Braucht py7zr (pip install py7zr). Unter Windows geht dasselbe mit 7-Zip:
Ordner "inputs" in dieser Form anlegen, "Zum Archiv hinzufügen", Format 7z,
Passwort setzen, "Dateinamen verschlüsseln" anhaken.
"""
import os
import sys
from pathlib import Path

import py7zr


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    depot, game = Path(sys.argv[1]), Path(sys.argv[2])
    out = Path(sys.argv[3] if len(sys.argv) > 3 else 'inputs.7z')
    key = os.environ.get('PORTAL_KEY')
    if not key:
        sys.exit('PORTAL_KEY fehlt')
    for required in (depot / 'hl2_linux', depot / 'bin/shaderapivk.so'):
        if not required.is_file():
            sys.exit(f'{required} fehlt: kein aktuelles Depot 404 (download_depot 400 404)')
    extra = [game / 'portal/resource/game.icns', *sorted((game / 'hl2/resource').glob('gameui_*.txt'))]
    with py7zr.SevenZipFile(out, 'w', password=key, header_encryption=True) as archive:
        archive.writeall(depot, 'inputs/depot_404')
        for path in extra:
            if path.is_file():
                archive.write(path, f'inputs/game/{path.relative_to(game).as_posix()}')
    print(f'{out}: {out.stat().st_size / 1e6:.1f} MB')


if __name__ == '__main__':
    main()
