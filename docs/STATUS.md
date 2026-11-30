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
- 30.11.2026 Windows-Schicht geschrieben: `runtime/win_teb.c` (TEB/PEB, TLS, stdcall-
  und thiscall-Aufrufe), `win_loader.c` (DllMain-Reihenfolge, LoadLibrary/GetProcAddress,
  LauncherMain), `win_sync.c` (Objekte, Threads, Warten, kritische Abschnitte),
  `win_file.c` (Pfade C:\Portal → Spielordner, virtuelle bin\*.dll), `win_kernel32.c`,
  `win_misc.c` (user32/gdi32/Registry/winmm/Winsock meist neutral). Steam- und D3D9-Brücke
  kennen MSVC-Konventionen (`steam_arg_bytes.c`, `d3d9_arg_bytes.c`, generiert).
- Lokaler Linux-Testbuild: `recomp/tools/build_linux_test.sh` (alles -O0, ~45 min auf
  2 Kernen), Start: `recomp/tools/run_linux_test.sh /mnt/user-data/uploads/Portal -noshaderapi`.

- 30.11.2026 Lokale Läufe 1–11 (headless, `-noshaderapi`): alle 36 Module laden, DllMains
  laufen, Engine, Material-System, Steam-Stub, client/server, GameUI, Miles (ohne Gerät),
  ServerBrowser. Behoben unterwegs: CRT-`memcpy`/`memmove` nativ (`winprep.CRT_NATIVES`,
  Tabellen mit negativen Indizes), Code-Zeiger aus Relokationen im Code als Wurzeln
  (Linear-Sweep verliert sich hinter Switch-Tabellen), `xlatb`, `fnstenv/fldenv/fnsave/frstor`,
  `SDL_PumpEvents`, Steam-Stub im Linux-Test über `dlopen(NULL)`.
- Lokale Spieldaten in `/mnt/user-data/uploads/Portal`: alle VPKs außer Sound, `hl2/scripts`,
  wichtige `hl2/resource`, `portal/maps/background1|2`, `testchmb_a_00` (ca. 2,6 GB).

## Offen / nächste Schritte (Windows-Weg)

1. Lokale Läufe weiter bis Hauptmenü (headless), dann Map `testchmb_a_00`.
2. Fehlende Windows-Funktionen nach Bedarf ergänzen (Abbruch nennt den Namen).
   SEH (`RaiseException`, `RtlUnwind`) fehlt noch: nur nach `Sys_Error` gesehen.
3. Ton: winmm waveOut auf SDL-Audio (jetzt: „no device", Spiel ohne Ton).
4. Grafik: shaderapivk.dll → D3D9-Brücke (mtld3d) statt `-noshaderapi`;
   mtld3d: CPU-Entpackung DXT1/3/5 für A13.
5. CI auf `portal1win` umstellen: `PORTAL_KEY=… python3 scripts/pack_inputs_windows.py
   <Portal-Ordner>` → `inputs.7z` in Release `inputs`.

## Offen (Linux-Weg, falls Besitzer doch `download_depot 400 404` macht)

1. Besitzer: `download_depot 400 404` in der Steam-Konsole (Konto, dem Portal gehört).
2. Depot 404 + `portal/resource/game.icns` + `hl2/resource/gameui_*.txt` mit
   `scripts/pack_inputs.py` zu `inputs.7z` packen, Release `inputs` anlegen.
3. Besitzer: Secret `PORTAL_KEY` setzen (Claude kann Actions-Secrets nicht setzen).
4. Ersten vollen Build prüfen (Laufzeit, RAM auf dem 3-Kern-Runner, Linkfehler).
5. Auf dem iPhone testen: Start, Menü, `testchmb_a_00`; `game.log` auswerten.
   Ein Absturz mit `target not recompiled` = fehlende Wurzel →
   `config/portal1-roots.json` ergänzen (eigener Patch).
