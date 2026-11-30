# Portalios – Portal 1 nativ auf dem iPhone (ohne Mac, ohne Steam)

Baut **Portal** (2007, Steam-App 400) als native iPhone-App, gedacht fürs
**iPhone SE 2020**, komplett per **GitHub Actions** – installiert wird mit
**Sideloadly** unter Windows.

Grundlage ist [source-recomp](https://github.com/kanapitsas/source-recomp)
(GPL-3.0): Es übersetzt den x86-Code der **Linux-Version** des Spiels
Funktion für Funktion nach C und kompiliert ihn für ARM64. Kein Emulator.
Dieses Repo enthält nur den Workflow und ein paar kleine Anpassungen
(`patches/`); der Code von source-recomp wird beim Build von einem festen
Commit geholt.

- Startet **ohne Steam** (die iPhone-Version von source-recomp hat einen
  eingebauten Offline-Ersatz) und automatisch mit `-game portal`.
- Sprache: Deutsch (Texte und Untertitel), Stimmen Englisch – änderbar über
  `GAME_LANGUAGE` im Workflow.
- Status: **experimentell** (laut source-recomp auf einem iPhone bis Kammer 16
  durchgespielt). Auf dem SE 2020 (A13) läuft es voraussichtlich über OpenGL.

> **Du musst Portal besitzen.** Valve-Dateien und alles, was daraus gebaut
> wird (auch die IPA), liegen hier nur **verschlüsselt**. Die fertige App ist
> nur für dich – nicht weitergeben.

## Einmalig einrichten

### 1. Linux-Dateien von Portal holen (ca. 150 MB)

Steam öffnen (mit dem Konto, dem Portal gehört), `steam://open/console` im
Browser oder Ausführen-Fenster eingeben, dann in der Steam-Konsole:

```
download_depot 400 404
```

Warten bis „Depot download complete“. Der Ordner liegt danach unter
`C:\Program Files (x86)\Steam\steamapps\content\app_400\depot_404`.

### 2. Passwort als GitHub-Secret hinterlegen

Repo auf GitHub → **Settings → Secrets and variables → Actions → New
repository secret**

- Name: `PORTAL_KEY`
- Wert: das Passwort (dasselbe, mit dem `inputs.7z` verschlüsselt ist)

### 3. Eingaben verschlüsselt hochladen

`depot_404` plus das App-Symbol und die Sprachdateien aus deinem Spielordner
werden mit dem Passwort zu `inputs.7z` gepackt (`scripts/pack_inputs.py`, oder
mit 7-Zip: Format 7z, Passwort, „Dateinamen verschlüsseln“) und im Release
**`inputs`** dieses Repos abgelegt.

Danach baut GitHub Actions bei jedem Push automatisch (Actions → „iOS-IPA
bauen“ → „Run workflow“ startet es von Hand). Ein Build dauert grob 1–2 Stunden.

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
- Portale: die beiden Portal-Knöpfe oben, oder auf die **Rückseite** des
  iPhones tippen (links/rechts nahe am Rand).
- Controller (z. B. PS/Xbox per Bluetooth) funktionieren, die Touch-Knöpfe
  verschwinden dann.
- **Einstellungen → Portal**: Auflösung, Bildrate, Renderer (Metal/OpenGL),
  Kamera-Tempo, Rückseiten-Tippen, Protokoll (`game.log` in den Dateien der App).
- Extra-Startargumente: Datei `launch.args` in die Dateien der App legen
  (ein Argument pro Zeile, z. B. `+map` und `testchmb_a_05`).

## Aufbau

| Pfad | Inhalt |
|---|---|
| `.github/workflows/build-ios.yml` | Build auf `macos-15-intel`: Abhängigkeiten, Rekompilierung, IPA |
| `patches/` | Anpassungen an source-recomp (prep/linux im App-Paket, Ad-hoc-Signatur für Sideloadly, Portal-Sprache, Hinweis bei fehlenden Daten) |
| `scripts/` | Build-Schritte, `pack_inputs.py` |
| `docs/STATUS.md` | aktueller Stand und nächste Schritte |

Lizenz der Patches und Skripte: GPL-3.0 wie source-recomp. Inoffizielles
Fanprojekt, nicht mit Valve verbunden. Portal, Steam und Source sind Marken der
Valve Corporation.
