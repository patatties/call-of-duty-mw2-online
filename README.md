# Call of Duty: Modern Warfare 2 (2009) – mod, alleen multiplayer

Moderniseringslaag voor de Steam-versie van MW2 multiplayer (AppID 10190, `iw4mp.exe`), gekoppeld aan de launcher TwoFly.
Dit is de **mod-laag**: de originele game blijft onaangeraakt (vanilla). Status: **skelet** (v0.1.0), nog geen werkende mod.

**Er staan geen gamebestanden in deze repo** (geen `.iwd`, `.ff`, exe's of DLL's van de game). De game moet je zelf bezitten.

## Onderdelen

- `src/launcher/`: `mw2-launcher.exe`. Verwerkt opdrachtregel-opties, maakt de mappen in `Documenten\My Games\Call of Duty Modern Warfare 2\` (`config`, `saves`, `logs`, `cache`) en schrijft een log. De startmethode zit achter de interface `ILoader`:
  - `iw4x` (standaard): start `iw4x.exe` (IW4x x64) suspended met `IW4x_INSTALL=<iw4x-dir>` en `BASE_INSTALL=<Steam-map>`, werkmap = iw4x-dir, `PATH` aangevuld met de Steam-map (voor `bink2w64.dll`), venster geminimaliseerd zonder focus (`SW_SHOWMINNOACTIVE`). `mw2mod.dll` wordt geladen via een early-bird APC op `LoadLibraryW` (na de statische imports, vóór het entrypoint); `--inject remote-thread` gebruikt `CreateRemoteThread` na het hervatten. Controleert de SHA-256 van `iw4x.exe`/`iw4x.dll` tegen de geteste pin en logt afwijkingen. Weigert een iw4x-dir binnen de Steam-map.
  - `placeholder`: logt alleen wat er zou gebeuren (smoke-test zonder game).
- `src/moddll/`: `mw2mod.dll`. `DllMain` leest alleen de omgeving en zet hooks (MinHook); de rest draait in een thread die `mw2mod <versie> geladen` naar `logs\mw2mod.log` schrijft en wacht tot IW4x klaar is (eerste venster van het proces) voordat de mod-init draait.
  - **Vanilla-bewaking** (`ingame.cpp`, altijd aan als `BASE_INSTALL` gezet is): `NtCreateFile`/`NtOpenFile`/`NtQuery(Full)AttributesFile` gehookt. Niets onder de Steam-map wordt geschreven: schrijfpogingen gaan naar My Games (`userraw\logs` → `logs\iw4x`, `players` → `saves\players`, de rest → `cache\homepath`), zonder `MW2MOD_HOME` worden ze geweigerd.
  - **Testmodus**: geen invoer pakken (`ClipCursor`, `RegisterRawInputDevices`, `SetForegroundWindow`, `SetCursorPos` genegeerd; `ShowWindow` geminimaliseerd zonder activeren), geen netwerk behalve loopback (`connect`/`sendto`/DNS geblokkeerd; `MW2MOD_ALLOW_NETWORK=1` zet dat uit) en geluid gedempt via de Windows-audiosessie van het eigen proces.
- `tests/`: `smoke.ps1` plus een minimale testhost (`testhost.cpp`) om de DLL zonder game te laden.
- `twofly.json`: manifest voor TwoFly.
- `third_party/minhook/`: MinHook v1.3.4 (BSD-2-Clause), ongewijzigd uit de officiële tag; zie de README daar.

## Bouwen

Vereist Visual Studio 2022 Build Tools (C++, bevat CMake en Ninja). C++20, x64.

```powershell
.\build.ps1                 # bouwt naar ..\work\build\, kopieert naar dist\launcher\
.\build.ps1 -Release        # versie zonder -dev+hash
.\build.ps1 -WithMinHook    # met MinHook (nodig voor bewaking en testmodus-hooks)
.\tests\smoke.ps1           # smoke-test (geen game nodig)
```

`dist\` en `build\` staan in `.gitignore`. De build downloadt niets.

## Testmodus

Opties van de launcher: `--test --windowed --mute --no-input-capture --no-update`, `--game-dir <Steam-map MW2>` (standaard uit de Steam-registry), `--iw4x-dir <map met iw4x.exe>` (standaard `My Games\...\cache\iw4x`), `--loader iw4x|placeholder`, `--inject apc|remote-thread`, `--game-args "<extra>"`. Bij succes print de launcher `pid=<n>`.
Met `--test`/`--windowed` krijgt het spel `+set r_displayMode 2 +set r_fullscreen 0 +set r_mode 1280x720 ...` en `-nointro`. IW4x haalt alle aanhalingstekens uit de opdrachtregel, dus spelargumenten mogen geen spaties bevatten; paden gaan via de omgeving.
De launcher schrijft de flags naar `config\testmode.cfg`; de DLL leest die, of de omgevingsvariabele `MW2MOD_FLAGS` (bv. `test;windowed;mute`), die voorrang heeft.
Voor geautomatiseerde tests overschrijft `MW2_MYGAMES_DIR` de My Games-map, zodat tests niet in je echte Documenten schrijven.

## Versie

`MAJOR.MINOR.PATCH`, bij niet-release builds plus `-dev+<korte git-hash>` (gegenereerd in `version.h`).

## Licentie en IW4x

GPL-3.0-or-later (zie `LICENSE`).
De mod draait naast IW4x (GPL-3.0, https://github.com/iw4x): getest met iw4x-client r5550 + iw4x-rawfiles v0.3.8. Deze repo bevat geen IW4x-bestanden; IW4x wordt apart van de officiële GitHub-releases gehaald.
