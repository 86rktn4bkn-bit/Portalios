# Stand (Übergabe-Datei)

Hier zuerst lesen, um weiterzumachen.

## Aktueller Weg (Besitzer, 30.11.2026): Windows-Version

Besitzer will die **Windows-DLLs** verwenden statt des Linux-Depots. Plan, Aufbau und
Messwerte: `docs/WINDOWS-WEG.md`. Der Recompiler-Code liegt jetzt in `recomp/`
(Kopie von source-recomp, GPL-3.0, Herkunft in `recomp/UPSTREAM.md`).
Spielprofil: `portal1win`. Der Linux-Weg (`portal1`) bleibt als Alternative.

Lokales Arbeiten (diese Sitzung): Windows-DLLs aus `<Spielordner>`
nach `/mnt/user-data/uploads/Portal` holen (device_stage_files), dann
`recomp/config/local.json` = `{"game": "portal1win", "games": {"portal1win":
{"game_root": "/mnt/user-data/uploads/Portal"}}}`, `python3 tools/gameprep.py`,
Generierung mit `build_game.generate(..., whole_game=True, objdump='llvm-objdump')`.

## Ziel

Portal 1 (Steam-App 400) nativ auf eigene iPhone SE 2020, gebaut ohne Mac per
GitHub Actions, installiert mit Sideloadly, Start ohne Steam mit `-game portal`.

## Weg

- [source-recomp](https://github.com/kanapitsas/source-recomp) übersetzt die
  **Linux**-Binärdateien (Depot 404), nicht die Windows-DLLs. Portal 1 ist dort
  experimentell unterstützt (`--game portal1`).
- Gepinnt: source-recomp `44192e1438ea48bc29dc19afd1d4c01509cd561b`,
  mtld3d `101f37d3d45c760e95e20176f758b9d309c23885` (Workflow-`env`).
- Repo ist **öffentlich** → Depot 404 nur verschlüsselt (Release `inputs`,
  `inputs.7z`, AES, Secret `PORTAL_KEY`), IPA nur verschlüsselt (Release
  `ipa-latest`, `Portal-ipa.7z`). Kein Cache von Valve-Dateien oder daraus
  erzeugtem Code (Fork-PRs könnten Caches lesen).
- `patches/0001-portalios-ios-sideload.patch`:
  - `ios/main_ios.c`: `prep/` und `linux/` werden auch im App-Paket gesucht;
    Spieldaten dürfen direkt in `Documents` liegen (statt `Documents/game`);
    ohne Spieldaten Hinweisfenster statt stillem Beenden.
  - `tools/build_ios.py`: `P2_IOS_EMBED_DATA=1` kopiert prep + Linux-Depot ins
    App-Paket, `P2_IOS_UNSIGNED=1` signiert nur ad hoc (+ Entitlement
    increased-memory-limit, `ios/unsigned.entitlements`).
  - `tools/language.py`: Portal 1 liest `gameui_*` aus `hl2/resource`.

## Daten auf dem iPhone

`Documents/` der App: `portal/`, `hl2/`, `platform/` (≈4,4 GB, aus
`<Spielordner>`), per Apple-Geräte-App → Dateien → Portal.
Spielstände: `Documents/portal-userdata`. Log: Einstellungen → Portal → Log →
`Documents/game.log`.

## Erledigt

- 30.11.2026: Workflow, Skripte, Patch, README angelegt. Werkzeugkette auf GitHub
  (macos-15-intel) läuft: SDL2/FreeType/gl4es, Patch-Prüfung, libd3d9metal.
  macos-26 (arm64) bekam keinen Runner zugeteilt.
- 30.11.2026: Secret `PORTAL_KEY` von Besitzer gesetzt.
- 30.11.2026 Windows-Weg: `winprep.py`, Recompiler-Erweiterungen, ganzes Spiel
  übersetzt (115.855 Funktionen, 66 offen, keine wichtige).

## Offen / nächste Schritte (Windows-Weg)

1. Laufzeit auf Linux x86_64 bauen (Apple-Teile abschirmen), um hier zu testen.
2. `win_teb.c`, `win_loader.c`, `main.c`-Start über LauncherMain.
3. kernel32-Kern, dann die übrigen DLLs; Ziel: tier0/vstdlib-DllMain laufen durch,
   dann Engine-Start bis zum Fenster.
4. mtld3d: CPU-Entpackung DXT1/3/5 für A13.
5. CI auf `portal1win` umstellen.

## Offen (Linux-Weg, falls Besitzer doch `download_depot 400 404` macht)

1. Besitzer: `download_depot 400 404` in der Steam-Konsole (Konto, dem Portal gehört).
2. Depot 404 + `portal/resource/game.icns` + `hl2/resource/gameui_*.txt` mit
   `scripts/pack_inputs.py` zu `inputs.7z` packen, Release `inputs` anlegen.
3. Besitzer: Secret `PORTAL_KEY` setzen (Claude kann Actions-Secrets nicht setzen).
4. Ersten vollen Build prüfen (Laufzeit, RAM auf dem 3-Kern-Runner, Linkfehler).
5. Auf dem iPhone testen: Start, Menü, `testchmb_a_00`; `game.log` auswerten.
   Ein Absturz mit `target not recompiled` = fehlende Wurzel →
   `config/portal1-roots.json` ergänzen (eigener Patch).
