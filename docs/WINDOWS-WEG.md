# Windows-Weg: Portal aus den Windows-DLLs

Ziel: Portal (Steam-Build mit `shaderapivk.dll`, SDL2, DXVK – Stand 2024/25)
aus eigene **Windows-Kopie** (`<Spielordner>`) nativ auf dem
iPhone, ohne das Linux-Depot 404. Spielprofil `portal1win` in `recomp/`.

## Warum das geht

- Gleicher Prozessorcode (i386) wie die Linux-Version → derselbe Recompiler.
- Seit dem 2024er-Update nutzt auch die Windows-Version **SDL2**, **FreeType/Fontconfig**
  und **DXVK** (`shaderapivk.dll` → `Direct3DCreate9Ex`). Für genau diese Importe hat
  `source-recomp` schon iPhone-Ersatz; Namen und Aufrufkonvention (cdecl/stdcall)
  sind auf i386 gleich.
- Neu ist nur die **Windows-Systemschicht** (kernel32, user32, gdi32, winmm, Winsock …).

## Aufbau

| Teil | Datei | Stand |
|---|---|---|
| PE-Auslegung: DLLs an feste Adressen, Relocations, IAT auflösen, ELF-Hülle für die Pipeline | `recomp/tools/winprep.py`, `gameprep.py` (`format: pe`) | fertig |
| Recompiler: `fs:`-Segment (TEB), Segmentregister lesen, `pop m32`, `pushad/popad`, `loop`, `lock xchg`, `fxam`, `int n` als Abbruch | `recomp/tools/lift.py`, `float_lift.py` | fertig |
| TEB/PEB pro Thread, `rt_teb`, SEH-Kette `fs:[0]`, statisches TLS (nur tier0) | `runtime/win_teb.c` | offen |
| Lader: DllMain (stdcall) in Abhängigkeitsreihenfolge, LoadLibrary/GetProcAddress/GetModuleHandle auf die vorbereiteten Module, Start über `LauncherMain` | `runtime/win_loader.c`, `src/main.c` | offen |
| kernel32: Speicher (VirtualAlloc 64-KB-Raster, Heap), Threads, Sync-Objekte, Dateien (`C:\Portal\…` → Spielordner, `\` → `/`, Groß/Klein egal), Zeit, Strings, Umgebung, Fehlercodes | `runtime/win_kernel32.c` … | offen |
| user32/gdi32/imm32/shell32/ole/advapi32 (Registry leer), wininet/wldap32: meist Attrappen | `runtime/win_user.c`, `win_misc.c` | offen |
| winmm (timeGetTime, waveOut für Miles), Winsock (Loopback/Stub) | `runtime/win_winmm.c`, `win_sock.c` | offen |
| Steam-Schnittstellen: MSVC-`thiscall` (this in ECX, Aufgerufener räumt Stapel) für die Stub-vtables | `runtime/win_steam.c` | offen |
| Renderer: iPhone SE 2020 (A13) kann **keine BC/DXT-Texturen** in Metal → mtld3d braucht CPU-Entpackung von DXT1/3/5 (sonst kein Bild; `togl`/OpenGL gibt es in der Windows-Version nicht) | mtld3d (Rust) | offen |
| Testlauf auf Linux (x86_64) hier in der Sitzung, bevor iPhone-Builds | `runtime/linux_compat.h` | offen |

## Messwerte (30.11.2026)

- 36 Module (bin/ + portal/bin, Miles-Plugins), 0x10000000–0x129D0000.
- 115.855 Funktionen, 6,74 Mio. Befehle, 640 MB C in 185 Dateien; Übersetzung 2,5 min.
- 66 Funktionen nicht übersetzt: 3DNow!-Pfade (`femms`, nie benutzt), x87-Sonderfälle
  der CRT (`fnsave`), ein paar Datenreste. Keine davon häufig aufgerufen.
- 567 Importe aus System-/Host-DLLs (kernel32 236, user32 107, gdi32 40, winmm 28,
  Winsock 29, SDL2 26, Steam 25, FreeType 14, Fontconfig 10, …).

## Spieldateien

Die Windows-DLLs sind Valve-Code: wie beim Linux-Weg nur verschlüsselt auf GitHub
(`inputs.7z` mit `windows/bin/*.dll`, `windows/portal/bin/*.dll`).
