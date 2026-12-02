# Portalios – Portal nativ auf dem iPhone

**Portal** (2007, Steam-App 400) als native iPhone-App – gebaut ohne Mac mit
**GitHub Actions**, installiert mit **Sideloadly**. Läuft auf dem
**iPhone SE 2020** (A13) mit 60 FPS.

Grundlage ist [source-recomp](https://github.com/kanapitsas/source-recomp)
(GPL-3.0, Kopie in `recomp/`): Es übersetzt den x86-Code des Spiels Funktion für
Funktion nach C und kompiliert ihn für ARM64 – kein Emulator. Portalios übersetzt
damit die **Windows-DLLs** des Spiels (Profil `portal1win`) und ersetzt die
Windows-Funktionen, die sie aufrufen (`recomp/runtime/win_*.c`): Dateien, Threads,
Fenster und Eingaben über SDL, Ton über SDL, Direct3D 9 über Metal (mtld3d).

- Startet direkt mit `-game portal`, ohne Steam-Client.
- Touch-Steuerung, Bluetooth-Controller, Portale auch per Tippen auf die
  Rückseite des iPhones.
- Geräte ohne BC-Texturen (A13): das Spiel entpackt die Texturen selbst, eine
  Stufe kleiner (`mat_picmip 1`).
- Status: **spielbar, noch experimentell.** HDR-Beleuchtung ist auf dem A13 aus
  Leistungsgründen standardmäßig aus (Einstellungen → Portal → HDR lighting).

> **Du brauchst deine eigene Kopie von Portal.** Dieses Repo enthält keine
> Valve-Dateien. Die Eingaben für den Build und die fertige App liegen hier nur
> **verschlüsselt**; die App ist nur für dich – nicht weitergeben.

## Einrichten (einmalig, für einen eigenen Fork)

1. Repo forken, unter **Settings → Secrets → Actions** ein Secret
   **`PORTAL_KEY`** (beliebiges langes Passwort) anlegen.
2. Die Windows-DLLs aus deinem Portal-Ordner verschlüsselt packen:
   `PORTAL_KEY=… python3 scripts/pack_inputs_windows.py <Portal-Ordner>`
   und das entstandene `inputs.7z` als einzige Datei in einen Zweig **`inputs`**
   legen (oder als Release `inputs` hochladen). Nach einem Spiel-Update neu packen.
3. GitHub Actions baut bei jedem Push (Actions → „iOS-IPA bauen“ → „Run
   workflow“ startet es von Hand). Ein Build dauert etwa 40–50 Minuten.

## App installieren

1. **Releases → `ipa-latest` → `Portal-ipa.7z`** herunterladen.
2. Mit **7-Zip** öffnen, Passwort (`PORTAL_KEY`) eingeben → `Portal.ipa`.
3. iPhone per Kabel anschließen, **Sideloadly** öffnen, `Portal.ipa`
   hineinziehen, Apple-ID eintragen, **Start**.
4. Auf dem iPhone: **Einstellungen → Allgemein → VPN & Geräteverwaltung** →
   der eigenen Apple-ID vertrauen. Falls verlangt: **Einstellungen → Datenschutz &
   Sicherheit → Entwicklermodus** einschalten.

Mit einer kostenlosen Apple-ID läuft die Signatur nach **7 Tagen** ab –
Sideloadly kann sie erneuern (Spielstände bleiben erhalten).

## Spieldaten aufs iPhone kopieren (einmalig, ca. 4,4 GB)

Die App braucht die Ordner **`portal`**, **`hl2`** und **`platform`** aus deinem
Portal-Ordner (Steam: `steamapps/common/Portal`).

1. **Apple-Geräte**-App (Microsoft Store) oder iTunes öffnen, iPhone wählen.
2. **Dateien** → **Portal**.
3. Die drei Ordner hineinziehen (direkt oder zusammen in einem Ordner `game`).
4. Warten, bis die Übertragung fertig ist, dann **Portal** starten.

Fehlen die Daten, zeigt die App beim Start einen Hinweis.

## Auf dem iPhone

Die Touch-Steuerung ist wie ein Controller aufgebaut:

- Linker Daumen: laufen; rechte Bildschirmhälfte: umsehen.
- Portale wie die Schultertasten: **oben links orange**, **oben rechts blau**
  (gedrückt halten und wischen zielt weiter). Oder auf die **Rückseite** des
  iPhones tippen (links/rechts nahe am Rand).
- Rechts unten wie A/B/X/Y: **Springen** (unten), **Ducken** (rechts, an/aus),
  **Benutzen** (links), **Schnellspeichern** (oben; gedrückt halten: Schnellladen).
- Pause oben rechts, Kamera-Modus (Stick/Trackpad) unten links.
- Controller (z. B. PS/Xbox per Bluetooth) funktionieren, die Touch-Knöpfe
  verschwinden dann.
- **Einstellungen → Portal**: Auflösung, Bildrate, HDR-Beleuchtung, Kamera-Tempo,
  Rückseiten-Tippen, Protokoll (`game.log` in den Dateien der App).
- Extra-Startargumente: Datei `launch.args` in die Dateien der App legen (ein
  Argument pro Zeile, z. B. `+map` und `testchmb_a_05`).

## Aufbau

| Pfad | Inhalt |
|---|---|
| `.github/workflows/build-ios.yml` | Build auf `macos-15-intel`: Abhängigkeiten, Metal-Renderer, Rekompilierung, IPA |
| `recomp/` | source-recomp mit Windows-Weg (`tools/winprep.py`, `runtime/win_*.c`) |
| `patches/` | Anpassung für mtld3d (BC-Texturen nur, wenn die GPU sie kann) |
| `scripts/` | Build-Schritte, `pack_inputs_windows.py` |
| `docs/STATUS.md` | technischer Stand und nächste Schritte |

Lizenz: GPL-3.0 wie source-recomp. Inoffizielles Fanprojekt, nicht mit Valve
verbunden. Portal, Steam und Source sind Marken der Valve Corporation.
