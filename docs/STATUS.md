# Stand (Übergabe-Datei)

> **03.12.2026: Repo ist jetzt privat, kein Passwort mehr.** Das alte Secret
> `PORTAL_KEY` ist entfernt (Passwort vergessen). Eingaben und IPA werden
> unverschlüsselt abgelegt (`Portal.ipa` im Release `ipa-latest`). Die alten,
> verschlüsselten `inputs.7z` lassen sich nicht mehr öffnen und müssen aus der
> eigenen Steam-Installation neu gepackt werden
> (`python3 scripts/pack_inputs_windows.py <Portal-Ordner>`).

Hier zuerst lesen, um weiterzumachen.

## Aktueller Weg (seit 30.11.2026): Windows-Version

Verwendet werden die **Windows-DLLs** statt des Linux-Depots. Plan, Aufbau und
Messwerte: `docs/WINDOWS-WEG.md`. Der Recompiler-Code liegt jetzt in `recomp/`
(Kopie von source-recomp, GPL-3.0, Herkunft in `recomp/UPSTREAM.md`).
Spielprofil: `portal1win`. Der Linux-Weg (`portal1`) bleibt als Alternative.

Lokales Arbeiten: Windows-DLLs aus dem eigenen Spielordner nach
`/mnt/user-data/uploads/Portal` kopieren, dann
`recomp/config/local.json` = `{"game": "portal1win", "games": {"portal1win":
{"game_root": "/mnt/user-data/uploads/Portal"}}}`, `python3 tools/gameprep.py`,
Generierung mit `build_game.generate(..., whole_game=True, objdump='llvm-objdump')`.

## Ziel

Portal 1 (Steam-App 400) nativ auf dem iPhone SE 2020, gebaut ohne Mac per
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
dem eigenen Spielordner), per Apple-Geräte-App → Dateien → Portal.
Spielstände: `Documents/portal-userdata`. Log: Einstellungen → Portal → Log →
`Documents/game.log`.

## Erledigt

- 30.11.2026: Workflow, Skripte, Patch, README angelegt. Werkzeugkette auf GitHub
  (macos-15-intel) läuft: SDL2/FreeType/gl4es, Patch-Prüfung, libd3d9metal.
  macos-26 (arm64) bekam keinen Runner zugeteilt.
- 30.11.2026: Secret `PORTAL_KEY` gesetzt.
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

- 30.11.2026 abends: Headless-Lauf erreicht die Engine-Hauptschleife (Hauptmenü ohne
  Grafik); `+map testchmb_a_00` lädt bis in client.dll, stürzt dann nur wegen
  `-noshaderapi` ab (NULL-Rendertarget, Testartefakt). Ton: `runtime/win_audio.c`
  (waveOut → SDL-Audio, 44,1 kHz Stereo, vom Engine-`CAudioWave` geöffnet).
- A13 ohne BC-Texturen: `patches/mtld3d-0001-bc-textures-gate.patch` (DXT/ATI1/ATI2
  nur mit `supportsBCTextureCompression`), Source entpackt dann selbst; die App bleibt
  bei Metal (`rt_ios_game.windows`) und setzt `+mat_picmip 1` (`P2_IOS_NO_BC`).
- Eingaben für CI: verschlüsseltes `inputs.7z` im verwaisten Zweig **`inputs`** (diese
  Sitzung darf keine Releases anlegen); `fetch_inputs.sh` nimmt Release oder Zweig.

- 30.11.2026 spät: **testchmb_a_00 läuft lokal** (Server-Entitäten denken, Map geladen) mit
  dem echten Renderpfad shaderapivk → D3D9-Brücke → `runtime/linux/null_d3d9.c`
  (`P2_NULL_D3D9=1`, nur Linux-Test). Neu: `runtime/win_window.c` – die Windows-Engine
  erzeugt ihr Fenster selbst (CreateWindowExW „Valve001“) und liest Eingaben als
  WM_*-Nachrichten; das Spielfenster ist jetzt ein echtes SDL-Fenster (Metal auf iOS),
  SDL-Ereignisse (auch Touch-Steuerung) werden per Event-Watch zu Nachrichten.
  Pfad-Fix: `GetFullPathName("C:.")` = aktuelles Verzeichnis (vorher war „mod“ = Wurzel).
  `bin/dxsupport.cfg` usw. kommen aus `prep/bin` (bin_data), da `bin/` nicht aufs iPhone kopiert wird.
  Lokaler Test: `P2_NULL_D3D9=1 TIMEOUT=400 tools/run_linux_test.sh /mnt/user-data/uploads/Portal
  -condebug +map testchmb_a_00` → `portal/console.log`.

- Eingabe Ende-zu-Ende geprüft: `P2_WIN_TEST_TYPE='60:\`echo inputworks|'` tippt per
  SDL-Ereignissen in die Konsole → `inputworks` steht in `portal/console.log`.
  500 s in testchmb_a_00 ohne Absturz (lokal fehlen nur Sound-VPKs).
- iOS: Fenster geht über `rt_ios_create_window` (Szene, Touch-Steuerung), die
  Bild-Hooks (Pause im Hintergrund, Szene, Spielzustand) laufen aus PeekMessage;
  `game_state.c` ruft engine.dll/vstdlib.dll per `__thiscall`.

- 30.11.2026 19:07 UTC: **erster voller CI-Build portal1win erfolgreich** (Run 46485246359,
  31 min: 116.427 Funktionen, 643 MB C, 271 Dateien, Programm 190 MB, IPA 85 MB, mit
  libd3d9metal). IPA verschlüsselt in Release `ipa-latest` → Test auf dem iPhone.

- 02.12.2026 **erste iPhone-Läufe**: (1) Daten nicht gefunden (iTunes-Kopie) → App sucht
  `<mod>/gameinfo.txt` jetzt bis zwei Ebenen unter Documents, listet sonst Documents im Log;
  Log ist im Windows-Build immer an. (2) Daten gefunden, Engine lädt bis shaderapivk,
  libd3d9metal bereit, Suchpfade korrekt; dann SIGBUS in inputsystem.dll nach „Found joystick
  'iOS Accelerometer'“: `rt_return_sret` dropped the hidden pointer SysV-style (callee pops) –
  bei MSVC räumt der Aufrufer ab → in Windows-Modus kein Pop mehr (ac88bf5).
  (3) Fenster, mtld3d-Gerät (A13), client/server/GameUI, Ton (waveOut) laufen; dann
  Division durch null in GameUI.dll+0xf315f: GDI-Schrift hat Höhe 0 → Windows-Build
  startet jetzt immer mit `-freetype` (FreeType + fontconfig wie unter Linux). Dafür:
  `FcPatternAdd` liest den FcValue im MSVC-Layout (16 Byte, Union ab +8), und Pfade, die
  fontconfig liefert (`/System/Library/Fonts/...`, Spieldateien), liest die Engine per
  Windows-API wieder ein (in Kleinbuchstaben!) → `FcPatternGetString` merkt sich jeden
  FC_FILE-Pfad, `win_host_path` findet ihn ohne Groß-/Kleinschreibung wieder (iOS ist
  case-sensitiv, /var/mobile nicht auflistbar). Lokal: keine Abstürze, Schriften laden,
  Maus-Blick im Spiel geprüft (getpos vorher/nachher, Gierwinkel ändert sich).
  (4) Schriften laden jetzt (iOS-Systemschriften + Spielschriften), aber gleicher Absturz
  GameUI+0xf315f: Ursache war **game_state.c** (nur iOS): IEngineVGui::IsGameUIVisible
  ist bei MSVC Vtable-Eintrag 2 (ein Destruktor), nicht 3 – Eintrag 3 ist
  CEngineVGui::Init und wurde alle 100 ms erneut aufgerufen. Außerdem melden
  GetSystemMetrics/EnumDisplaySettings auf iOS jetzt Render-Pixel statt Punkte.
  (5) 02.12. 18:32: GameUI läuft, Menüzustand erkannt („menu 1“), Touch-Manette erstellt;
  dann SIGBUS in `EnumDisplaySettingsA`: memset über das vom Aufrufer gelieferte dmSize
  (Müllwert) lief über das Stack-Ende → jetzt nur die Modusfelder schreiben.
- Spieldaten des Testgeräts: Mod-Ordner `portal` (mit hl2.exe, bin), daneben `hl2`
  und `platform` (viele lose Dateien, u. a.
  platform/resource/sourcescheme.res und linux_fonts, die in der lokalen Kopie fehlten).
- Lokale Nachbildung iPhone: `P2_WIN_DESKTOP=667x375 P2_NULL_D3D9_MODES=667x375,1334x750`,
  iOS-fontconfig unter Linux: `build/portal1win/linux-native-fcmin` (BIN_SUFFIX=-fcmin,
  P2_FONT_DIRS=/usr/share/fonts),.
- Test-Skript: `P2_WIN_TEST_TYPE='130:\`getpos|\`;135:@600 0;140:\`getpos|'` – Schritte
  mit `;`, Sekunden ab Fenster, `@dx dy` = relative Mausbewegung. Im Menü ist die Konsole
  (-console) schon offen: dort ohne führendes `` ` `` tippen.

- 02.12. 19:30 **Portal läuft auf dem iPhone SE 2020**: Menü, testchmb_a_00 bis _02,
  60 FPS (GPU ~9 ms), App ~1,3 GB, 10 min ohne Absturz. Rückmeldung vom Gerät: Bild viel zu
  hell (Lightmap-Flächen fast weiß, Modelle normal) und Portal-Knöpfe fehlen.
  → HDR standardmäßig aus (`+mat_hdr_level 0`, Schalter Réglages „HDR lighting“, P2_HDR);
  Portal-Knöpfe immer sichtbar (auch mit Rückseiten-Tippen); Renderer-Einstellung
  „OpenGL“ wird im Windows-Build ignoriert (vorher: Zähler „OPENGL“, kein Shader-Cache,
  kein mat_picmip). Offen: Ursache der HDR-Helligkeit (Lightmap-Format/sRGB in mtld3d?).

- 02.12. 21:47: mit HDR aus immer noch fast weiße Flächen (Wände/Böden), Modelle normal.
  Lokal (P2_NULL_D3D9_NO_DXT=1, P2_NULL_D3D9_DUMP) sehen Lightmaps und entpackte Texturen
  normal aus → CPU-Seite in Ordnung. Ohne BC entpackt die Engine DXT1 nach **R8G8B8**,
  mtld3d erweitert das in einer Render-Passage zu BGRA8; Modelle (DXT5 → A8R8G8B8) sind
  nicht betroffen. Versuch: R8G8B8 bei CheckDeviceFormat ablehnen (`P2_D3D9_NO_R8G8B8=1`,
  Standard ohne BC, Schalter „Texture fix (A13 brightness)“) → X8R8G8B8.

- 02.12. 23:25: R8G8B8-Versuch half nicht (immer noch weiß, HDR an/aus egal). **Ursache
  gefunden**: shaderapivk prüft `CheckDeviceFormat(X8R8G8B8, QUERY_SRGBREAD, TEXTURE, DXT1)`
  (+ A8R8G8B8 SRGBREAD|SRGBWRITE) und schaltet damit seinen ganzen sRGB-Rendering-Weg
  (Flag in shaderapivk.dll bei 0x100500b4; `-nosrgb` schaltet ihn ab). Unser mtld3d-Patch
  lehnt DXT ohne BC komplett ab → Engine nimmt den Weg ohne sRGB (laut mtld3d ungetestet,
  HL2: schwarze Lightmaps; Portal auf A13: fast weiß). Lokal nachgewiesen (null D3D9,
  `P2_NULL_D3D9_STATS=1`): ohne Antwort nie `SRGBWRITEENABLE/SRGBTEXTURE=1`, mit Antwort
  beide an. Lösung in `runtime/d3d9.c`: `P2_D3D9_SRGB_DXT=1` (ohne BC von metal_ios.m
  gesetzt) beantwortet nur die reine SRGBREAD-Frage für DXT1-5 mit OK; die Frage ohne
  Usage bleibt abgelehnt (Engine entpackt weiter). Schalter „Texture fix“ wieder entfernt,
  X8R8G8B8 statt R8G8B8 bleibt (einfache Kopie statt Render-Pass beim Hochladen).
- Touch: neue Disposition `RT_IOS_LAYOUT_PORTAL_PAD` (portal1win) wie ein Controller:
  LT orange oben links, RT blau oben rechts (graue Knöpfe, farbiger Portal-Ring, selbst
  gezeichnet), Losange rechts unten A Springen / B Ducken (Umschalter) / X Benutzen /
  Y Schnellspeichern (halten: laden), Kamera-Stick-Ruhepunkt .62. Tests in
  `tests/checks_touch_layout.c` (lokal: siehe Commit). Portal-2-Disposition wieder wie
  im Original (Portal-Knöpfe nur ohne Rückseiten-Tippen).

## Offen / nächste Schritte (Windows-Weg)

1. Lokale Läufe weiter bis Hauptmenü (headless), dann Map `testchmb_a_00`.
2. Fehlende Windows-Funktionen nach Bedarf ergänzen (Abbruch nennt den Namen).
   SEH (`RaiseException`, `RtlUnwind`) fehlt noch: nur nach `Sys_Error` gesehen.
3. IPA auf dem iPhone testen (Grafik über shaderapivk → mtld3d); bei Fehlern
   `game.log` aus den App-Dateien auswerten (Einstellungen → Portal → Protokoll).
4. Neue DLL-Version von Valve: `PORTAL_KEY=… python3 scripts/pack_inputs_windows.py
   <Portal-Ordner>` und `inputs.7z` im Zweig `inputs` ersetzen.

## Offen (Linux-Weg, falls doch `download_depot 400 404` macht)

1. `download_depot 400 404` in der Steam-Konsole (Konto, dem Portal gehört).
2. Depot 404 + `portal/resource/game.icns` + `hl2/resource/gameui_*.txt` mit
   `scripts/pack_inputs.py` zu `inputs.7z` packen, Release `inputs` anlegen.
3. Secret `PORTAL_KEY` setzen (Claude kann Actions-Secrets nicht setzen).
4. Ersten vollen Build prüfen (Laufzeit, RAM auf dem 3-Kern-Runner, Linkfehler).
5. Auf dem iPhone testen: Start, Menü, `testchmb_a_00`; `game.log` auswerten.
   Ein Absturz mit `target not recompiled` = fehlende Wurzel →
   `config/portal1-roots.json` ergänzen (eigener Patch).
