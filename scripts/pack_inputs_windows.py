#!/usr/bin/env python3
"""Packt die Eingaben des Windows-Wegs (Spielprofil portal1win) verschlüsselt in
inputs.7z (AES-256, Dateinamen verschlüsselt), für den Release "inputs".

    python3 scripts/pack_inputs_windows.py <Portal-Spielordner> [inputs.7z]
    (mit PORTAL_KEY=... davor wird wie früher verschlüsselt)

Inhalt (nur, was der Build braucht; die Spieldaten kommen per Dateifreigabe aufs iPhone):
  inputs/game/bin/<Modul>.dll|.asi|.flt      Windows-Module aus recomp/tools/games.py (portal1win)
  inputs/game/bin/dxsupport.cfg ...          bin_data aus games.py (Grafikstufen, Haptik)
  inputs/game/portal/bin/client.dll ...
  inputs/game/portal/resource/game.icns      App-Symbol
  inputs/game/hl2/resource/gameui_*.txt      Spracherkennung
"""
import os
import sys
from pathlib import Path

import py7zr

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'recomp/tools'))
import games  # noqa: E402


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    game = Path(sys.argv[1])
    out = Path(sys.argv[2] if len(sys.argv) > 2 else 'inputs.7z')
    key = os.environ.get('PORTAL_KEY') or None  # Repo ist privat: ohne Passwort
    profile = games.GAMES['portal1win']
    found = {}
    for directory in profile['lib_dirs']:
        for path in sorted((game / directory).iterdir()) if (game / directory).is_dir() else []:
            found.setdefault(path.name.lower(), path)
    missing = [m for m in profile['modules'] if m.lower() not in found]
    if missing:
        sys.exit(f'fehlende Windows-Module: {", ".join(missing)}')
    files = [found[m.lower()] for m in profile['modules']]
    bin_names = {p.name.lower(): p for p in (game / 'bin').iterdir()}
    files += [bin_names[n.lower()] for n in profile.get('bin_data', ()) if n.lower() in bin_names]
    files += [game / 'portal/resource/game.icns', *sorted((game / 'hl2/resource').glob('gameui_*.txt'))]
    with py7zr.SevenZipFile(out, 'w', password=key, header_encryption=bool(key)) as archive:
        for path in files:
            if path.is_file():
                archive.write(path, f'inputs/game/{path.relative_to(game).as_posix()}')
    print(f'{out}: {out.stat().st_size / 1e6:.1f} MB, {len(files)} Dateien')


if __name__ == '__main__':
    main()
