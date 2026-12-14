# Call of Duty: Modern Warfare 2 (2009) – mod, alleen multiplayer

Moderniseringslaag voor de Steam-versie van MW2 multiplayer (AppID 10190, `iw4mp.exe`), gekoppeld aan de launcher TwoFly.
Dit is de **mod-laag**: de originele game blijft onaangeraakt (vanilla). Status: **skelet** (v0.1.0), nog geen werkende mod.

**Er staan geen gamebestanden in deze repo** (geen `.iwd`, `.ff`, exe's of DLL's van de game). De game moet je zelf bezitten.

## Onderdelen

- `src/launcher/`: `mw2-launcher.exe`. Verwerkt opdrachtregel-opties, maakt de mappen in `Documenten\My Games\Call of Duty Modern Warfare 2\` (`config`, `saves`, `logs`, `cache`) en schrijft een log. De manier waarop de game gestart wordt zit achter de interface `ILoader`; nu is er alleen een placeholder die logt wat hij zou doen. De loadmethode is bewust nog niet gekozen.
- `src/moddll/`: `mw2mod.dll`. Start bij het laden een thread (niets in `DllMain`) en schrijft `mw2mod <versie> geladen` naar `logs\mw2mod.log`. De hooklaag is een stub.
- `tests/`: `smoke.ps1` plus een minimale testhost (`testhost.cpp`) om de DLL zonder game te laden.
- `twofly.json`: manifest voor TwoFly.
- `third_party/minhook/`: plek voor MinHook (BSD-2-Clause), later handmatig toe te voegen; zie de README daar.

## Bouwen

Vereist Visual Studio 2022 Build Tools (C++, bevat CMake en Ninja). C++20, x64.

```powershell
.\build.ps1                 # bouwt naar ..\work\build\, kopieert naar dist\launcher\
.\build.ps1 -Release        # versie zonder -dev+hash
.\build.ps1 -WithMinHook    # pas als third_party\minhook\ gevuld is
.\tests\smoke.ps1           # smoke-test (geen game nodig)
```

`dist\` en `build\` staan in `.gitignore`. De build downloadt niets.

## Testmodus

Opties van de launcher: `--test --windowed --mute --no-input-capture --no-update --game-dir <pad>`.
De launcher schrijft de flags naar `config\testmode.cfg`; de DLL leest die, of de omgevingsvariabele `MW2MOD_FLAGS` (bv. `test;windowed;mute`), die voorrang heeft.
Voor geautomatiseerde tests overschrijft `MW2_MYGAMES_DIR` de My Games-map, zodat tests niet in je echte Documenten schrijven.

## Versie

`MAJOR.MINOR.PATCH`, bij niet-release builds plus `-dev+<korte git-hash>` (gegenereerd in `version.h`).

## Licentie en IW4x

GPL-3.0-or-later. Het bestand `LICENSE` bevat nog een tijdelijke tekst; de volledige GPL-3.0-tekst moet nog worden toegevoegd.
Relatie met IW4x: nog te bepalen (onderzoek loopt).
