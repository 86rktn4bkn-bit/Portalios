# Portalios – Portal 1 nativ auf dem iPhone (ohne Mac, ohne Steam)

Baut **Portal** (2007, Steam-App 400) als native iPhone-App, gedacht fürs
**iPhone SE 2020**, komplett per **GitHub Actions** – installiert wird mit
**Sideloadly** unter Windows.

Grundlage ist [source-recomp](https://github.com/kanapitsas/source-recomp)
(GPL-3.0, Kopie in `recomp/`): Es übersetzt x86-Code Funktion für Funktion nach
C und kompiliert ihn für ARM64. Kein Emulator. Portalios übersetzt damit die
**Windows-DLLs** deines Spielordners (Profil `portal1win`) und ersetzt die
Windows-Funktionen, die sie aufrufen (`recomp/runtime/win_*.c`: Dateien,
Threads, Fenster und Eingaben über SDL, Ton über SDL, Direct3D 9 über Metal).

- Startet **ohne Steam** (eingebauter Offline-Ersatz) und automatisch mit
  `-game portal`.
- Sprache: Deutsch (Texte und Untertitel), Stimmen Englisch – änderbar über
  `GAME_LANGUAGE` im Workflow.
- Status: **experimentell**. Lokal (Linux, ohne GPU) läuft die erste
  Testkammer; auf dem iPhone ist es noch ungetestet. Das SE 2020 (A13) kann
  keine BC-Texturen: das Spiel entpackt sie dann selbst (mehr Speicher, daher
  automatisch `mat_picmip 1`).

> **Du musst Portal besitzen.** Valve-Dateien und alles, was daraus gebaut
> wird (auch die IPA), liegen hier nur **verschlüsselt**. Die fertige App ist
> nur für dich – nicht weitergeben.

## Einmalig einrichten

Erledigt: das Secret **`PORTAL_KEY`** ist gesetzt, und die nötigen Windows-DLLs
aus deinem Spielordner liegen verschlüsselt im Zweig **`inputs`**
(`scripts/pack_inputs_windows.py`). Nach einem Spiel-Update von Valve müssen sie
neu gepackt werden.

GitHub Actions baut bei jedem Push automatisch (Actions → „iOS-IPA bauen“ →
„Run workflow“ startet es von Hand). Ein Build dauert mehrere Stunden.

## App installieren

1. **Releases → `ipa-latest` → `Portal-ipa.7z`** herunterladen.
2. Mit **7-Zip** öffnen, Passwort eingeben → `Portal.ipa`.
3. iPhone per Kabel anschließen, **Sideloadly** öffnen, `Portal.ipa`
   hineinziehen, Apple-ID eintragen, **Start**.
4. Auf dem iPhone: **Einstellungen → Allgemein → VPN & Geräteverwaltung** →
   deiner Apple-ID vertrauen. Falls verlangt: **Einstellungen → Datenschutz &
   Sicherheit → Entwicklermodus** einschalten.

Mit einer kostenlosen Apple-ID läuft die Signatur nach **7 Tagen** ab –
Sideloadly kann sie erneuern (Spielstände bleiben erhalten).

## Spieldaten aufs iPhone kopieren (einmalig, ca. 4,4 GB)

Die App braucht die Ordner **`portal`**, **`hl2`** und **`platform`** aus
deinem Spielordner (`Desktop\Portal`).

1. **Apple-Geräte**-App (Microsoft Store) oder iTunes öffnen, iPhone wählen.
2. **Dateien** → **Portal**.
3. Die drei Ordner `portal`, `hl2` und `platform` hineinziehen (entweder
   direkt oder zusammen in einem Ordner namens `game`).
4. Warten, bis die Übertragung fertig ist, dann **Portal** auf dem iPhone
   starten.

Fehlen die Daten, zeigt die App beim Start einen Hinweis.

## Auf dem iPhone

- Linker Daumen: laufen, rechte Bildschirmhälfte: umsehen, Knöpfe für
  Springen, Ducken, Benutzen, Pause.
- Portale: die Portal-Knöpfe oben links und oben rechts (blau außen, orange
  innen), oder auf die **Rückseite** des iPhones tippen (links/rechts nahe am Rand).
- **Einstellungen → Portal → HDR lighting**: aus (Standard). Mit HDR war das Bild
  auf dem iPhone SE viel zu hell.
- Controller (z. B. PS/Xbox per Bluetooth) funktionieren, die Touch-Knöpfe
  verschwinden dann.
- **Einstellungen → Portal**: Auflösung, Bildrate, Renderer (Metal),
  Kamera-Tempo, Rückseiten-Tippen, Protokoll (`game.log` in den Dateien der App).
- Extra-Startargumente: Datei `launch.args` in die Dateien der App legen
  (ein Argument pro Zeile, z. B. `+map` und `testchmb_a_05`).

## Aufbau

| Pfad | Inhalt |
|---|---|
| `.github/workflows/build-ios.yml` | Build auf `macos-15-intel`: Abhängigkeiten, Metal-Renderer, Rekompilierung, IPA |
| `recomp/` | source-recomp mit Windows-Weg (`tools/winprep.py`, `runtime/win_*.c`) |
| `patches/` | Anpassung für mtld3d (BC-Texturen nur, wenn die GPU sie kann) |
| `scripts/` | Build-Schritte, `pack_inputs_windows.py` |
| `docs/STATUS.md` | aktueller Stand und nächste Schritte |

Lizenz der Patches und Skripte: GPL-3.0 wie source-recomp. Inoffizielles
Fanprojekt, nicht mit Valve verbunden. Portal, Steam und Source sind Marken der
Valve Corporation.
