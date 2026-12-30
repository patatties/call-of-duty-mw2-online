# Call of Duty: Modern Warfare 2 (2009) – mod, alleen multiplayer

Moderniseringslaag voor de Steam-versie van MW2 multiplayer (AppID 10190, `iw4mp.exe`), gekoppeld aan de launcher TwoFly.
Dit is de **mod-laag**: de originele game blijft onaangeraakt (vanilla). Status: **v0.3.8** (VFS-laag in `mw2mod.dll`, repack zonder uitpakken, updater; IW4x-route heeft geen Steam-client of login nodig; vooraf geconverteerde IW4x-fastfiles in de `.iw4x.bin` zodat de zone-conversie bij de start vervalt; spelersprofiel/`iw4x.stat` en `players\` blijven bewaard in `Documenten\My Games\...\saves\iw4x\players`; mod-versie rechtsonder in het IW4x-hoofdmenu; schone afsluiting: bij `DLL_PROCESS_DETACH` stoppen de VFS- en testhooks met bedienen zodat het spel met exitcode 0 afsluit).

**Joinen van een server (v0.3.5):** IW4x controleert vóór het joinen of het fastfile van de kaart bestaat met `GetFileAttributesA("zone\english\mp_<map>.ff")`, een pad relatief aan zijn eigen map (`fs_basepath`). In de repack staan de vanilla-kaarten in het vanilla-deel van de VFS en in de mod-route in de Steam-map (`BASE_INSTALL`), niet in de IW4x-map; daardoor faalde die controle en viel de client terug naar het hoofdmenu. De VFS zoekt zo'n pad nu ook in het andere deel, en in de mod-route vangt `mw2mod.dll` (`GetFileAttributesA/W`-hook) het op met `BASE_INSTALL`.



**Er staan geen gamebestanden in deze repo** (geen `.iwd`, `.ff`, exe's of DLL's van de game). De game moet je zelf bezitten.

## Onderdelen

- `src/launcher/`: `mw2-launcher.exe`. Verwerkt opdrachtregel-opties, maakt de mappen in `Documenten\My Games\Call of Duty Modern Warfare 2\` (`config`, `saves`, `logs`, `cache`) en schrijft een log. De startmethode zit achter de interface `ILoader`:
  - `iw4x` (standaard): start `iw4x.exe` (IW4x x64) suspended met `IW4x_INSTALL=<iw4x-dir>` en `BASE_INSTALL=<Steam-map>`, werkmap = iw4x-dir, `PATH` aangevuld met de Steam-map (voor `bink2w64.dll`), venster geminimaliseerd zonder focus (`SW_SHOWMINNOACTIVE`). `mw2mod.dll` wordt geladen via een early-bird APC op `LoadLibraryW` (na de statische imports, vóór het entrypoint); `--inject remote-thread` gebruikt `CreateRemoteThread` na het hervatten. Controleert de SHA-256 van `iw4x.exe`/`iw4x.dll` tegen de geteste pin en logt afwijkingen. Weigert een iw4x-dir binnen de Steam-map.
  - `placeholder`: logt alleen wat er zou gebeuren (smoke-test zonder game).
- `src/moddll/`: `mw2mod.dll`. `DllMain` leest alleen de omgeving en zet hooks (MinHook); de rest draait in een thread die `mw2mod <versie> geladen` naar `logs\mw2mod.log` schrijft en wacht tot IW4x klaar is (eerste venster van het proces) voordat de mod-init draait.
  - **Vanilla-bewaking** (`ingame.cpp`, altijd aan als `BASE_INSTALL` gezet is): `NtCreateFile`/`NtOpenFile`/`NtQuery(Full)AttributesFile` gehookt. Niets onder de Steam-map wordt geschreven: schrijfpogingen gaan naar My Games (`userraw\logs` → `logs\iw4x`, `players` → `saves\players`, de rest → `cache\homepath`), zonder `MW2MOD_HOME` worden ze geweigerd.
  - **VFS voor de repack** (`vfs.cpp`, `vfshooks.cpp`): met `MW2MOD_VFS_EXE` (gezet door de repack-stub) leest `mw2mod.dll` de vanilla- en IW4x-bestanden rechtstreeks uit de repack-`.exe`/`.bins` (ruwe opslag, elk bestand in één deel), via IAT-hooks op `iw4x.exe` en `iw4x.dll`: `CreateFileA/W`, `ReadFile`, `ReadFileEx`, `SetFilePointer(Ex)`, `GetFileSize(Ex)`, `GetFileInformationByHandle`, `CloseHandle`, `CreateFileMappingA/W`, `MapViewOfFile(Ex)`, `UnmapViewOfFile`, `GetFileAttributesA/W/ExA/ExW`, `FindFirstFileA/W/ExW`, `FindNextFileA/W`, `FindClose`, `CreateDirectoryA/W`, `CopyFileW`, `MoveFileExW`. Mod-bestanden uit het mod-deel gaan vóór vanilla; reads worden uit de `.bins` bediend, writes gaan naar de tijdelijke loader-map. Ook de `Unlinker.exe`-kindprocessen van IW4x krijgen de DLL (via een `CreateProcessA/W`-hook in `iw4x.dll`), zodat de zone-conversie de virtuele `iw4x\*.iwd` kan lezen. Zonder VFS (TwoFly-modpad) werkt alles vanaf de echte vanilla-map.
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
.\tests\iw4x-install-test.ps1   # ophalen van IW4x, tegen een nep-GitHub op 127.0.0.1
```

`dist\` en `build\` staan in `.gitignore`. De build downloadt niets.

## Testmodus

Opties van de launcher: `--test --windowed --mute --no-input-capture --no-update`, `--game-dir <Steam-map MW2>` (standaard uit de Steam-registry), `--iw4x-dir <map met iw4x.exe>` (standaard `My Games\...\cache\iw4x`), `--loader iw4x|placeholder`, `--inject apc|remote-thread`, `--game-args "<extra>"`. Bij succes print de launcher `pid=<n>`.
Met `--test`/`--windowed` krijgt het spel `+set r_displayMode 2 +set r_fullscreen 0 +set r_mode 1280x720 ...` en `-nointro`. IW4x haalt alle aanhalingstekens uit de opdrachtregel, dus spelargumenten mogen geen spaties bevatten; paden gaan via de omgeving.
De launcher schrijft de flags naar `config\testmode.cfg`; de DLL leest die, of de omgevingsvariabele `MW2MOD_FLAGS` (bv. `test;windowed;mute`), die voorrang heeft.
Voor geautomatiseerde tests overschrijft `MW2_MYGAMES_DIR` de My Games-map, zodat tests niet in je echte Documenten schrijven.

## Repack v0.3.1 (VFS, geen uitpakken, geen Steam nodig)

De repack-stub pakt alleen nog de loader-subset uit (`iw4mp.exe`, statische DLL's, IW4x-rootbestanden + `miles\`, mod-deel: 24 bestanden, ± 26 MB) naar `%TEMP%\MW2Online`, start `iw4x.exe` suspended, injecteert `mw2mod.dll` (early-bird APC) en geeft `MW2MOD_VFS_EXE`/`MW2MOD_VFS_DLL` mee. De rest (6,5 GB vanilla, de IW4x-rawfiles en de vooraf geconverteerde `zone\iw4x\stage\*.ff`) wordt via de VFS uit de `.bins` gelezen. Na afsluiten (ook na een crash bij de volgende start) wordt de temp-map verwijderd. Zie `work\notes\repack-v0.3.3.md` en `repack-v0.3.4.md` in de werkmap voor tests en details.

**Geen zone-conversie meer bij de start (v0.3.4):** `repack\build.ps1` converteert de IW4x-fastfiles (x86, `zone\<groep>\*.ff`) eenmalig met Unlinker naar `zone\iw4x\stage\` en pakt ze in de `.iw4x.bin`. De VFS wijst `main\iw4x\stage\*` virtueel naar de IW4x-bestanden (`iw4x\*`) en meldt voor alle bestanden uit de packs dezelfde vaste tijd als voor de uitgepakte loader-subset, zodat IW4x' zone-conversie de bestanden als actueel ziet: geen Unlinker-kindprocessen, geen `IW4x - Converting fastfiles`-venster en geen honderden MB's in `%TEMP%`. De officiële IW4x-pin blijft ongewijzigd; de afgeleide `zone\iw4x\stage\`-bestanden tellen niet mee in het inhouds-id.

**Profiel/playerconfig blijft bewaard (v0.3.4):** IW4x schrijft zijn statistieken/profiel (`players\iw4x.stat`), spelerscache en `iw4x_config.cfg` onder `fs_basepath` = de IW4x-map (bij de repack de tijdelijke loader-map). De stub maakt daarom een junction `iw4x\players` (en `game\players`) naar `Documenten\My Games\Call of Duty Modern Warfare 2\saves\iw4x\players` (in testmodus `cache\iw4x-testhome\players`). Een bestaand profiel wordt bij de volgende start gelezen en een nieuw profiel gaat bij afsluiten niet verloren; `mw2mod.log` logt welke `players\`-bestanden het spel opent (`state: open ...`).

**Schone afsluiting (v0.3.3):** bij `DLL_PROCESS_DETACH` zet `mw2mod.dll` alle hooks uit (`VfsShutdown` + `BeginDetach`), zodat andere DLL's tijdens het afsluiten van het proces naar de originele functies doorvallen. Voorheen eindigde het spel bij het sluiten van het venster (WM_CLOSE) met een access violation (`0xC0000005`); nu exitcode 0.

**Geen Steam nodig (v0.3.1):** de IW4x-route controleert niet meer of de Steam-client draait of is ingelogd en gebruikt alleen de gamebestanden uit de repack/.bins; alleen `--official` (de originele 32-bit `iw4mp.exe`, VAC/Steam) vereist Steam. Getest met Steam volledig afgesloten: hoofdmenu `IW4x: Multiplayer` bereikt. De losse mod-launcher (`launcher\mw2-launcher.exe`) heeft nog wel een vanilla-map nodig (standaard uit de Steam-installatie), maar ook daar hoeft de Steam-client niet te draaien.

## Versie

`MAJOR.MINOR.PATCH`, bij niet-release builds plus `-dev+<korte git-hash>` (gegenereerd in `version.h`).

## Licentie en IW4x

GPL-3.0-or-later (zie `LICENSE`).
De mod draait naast IW4x (GPL-3.0, https://github.com/iw4x): getest met iw4x-client r5550 + iw4x-rawfiles v0.3.8. Deze repo bevat geen IW4x-bestanden; de launcher haalt IW4x bij de eerste start zelf op van de officiële releases (github.com/iw4x, ± 835 MB) naar `My Games\...\cache\iw4x`. `iw4x-pin.txt` legt de versie vast, met SHA-256 per download en per bestand; klopt iets niet, dan wordt er niets geïnstalleerd. Ontbreekt of verandert later een bestand, dan wordt dat hersteld. Lukt het niet, dan toont de launcher een melding (exitcode 5; 4 = MW2 niet gevonden in Steam). `--no-update` downloadt nooit; met een eigen `--iw4x-dir` beheert de launcher die map niet.

## Updates en release-assets

De launcher en de repack-stub gebruiken dezelfde updater (`src/common/updater.h`, eigen code):

1. Bij het starten: `GET https://api.github.com/repos/patatties/call-of-duty-mw2-online/releases/latest` (3 s timeout, User-Agent `mw2-updater`, geen persoonsgegevens).
2. Is de semver-tag nieuwer dan de huidige versie, dan gaan het mod-pakket en `checksums.txt` naar `Documenten\My Games\Call of Duty Modern Warfare 2\cache\update\<versie>\`. De SHA-256 wordt tegen `checksums.txt` gecontroleerd; klopt iets niet (of ontbreekt het), dan wordt er niets geinstalleerd.
3. Geen internet, GitHub onbereikbaar, 404 (nog geen release), rate limit of een andere fout: gewoon starten met de huidige versie.
4. `--no-update` slaat de controle eenmalig over. `--postpone-updates` zet "updates uitstellen" blijvend aan (`config\update.cfg`, regel `postpone=1`), `--resume-updates` zet het weer uit. Het resultaat staat in `logs\launcher.log` (regels die met `update:` beginnen).
5. Alleen voor tests: de omgevingsvariabele `MW2_UPDATE_API` (bv. `http://127.0.0.1:8123`) vervangt `https://api.github.com`. Asset-URL's moeten dan met die basis beginnen; zonder de variabele moeten ze met `https://github.com/patatties/call-of-duty-mw2-online/releases/download/` beginnen.

### Asset-contract van een release (`vX.Y.Z`)

| Asset | Verplicht | Inhoud |
|---|---|---|
| `mw2mod-<versie>.zip` | ja | Het mod-deel, `<versie>` = tag zonder `v`. Zip (stored of deflate, geen zip64/versleuteling); paden met `/`, relatief aan de mod-root, bv. `launcher/mw2-launcher.exe`, `launcher/mw2mod.dll`. Dezelfde indeling als `dist\` van deze repo. **Nooit gamebestanden.** |
| `checksums.txt` | ja | `<sha256>  <bestandsnaam>` per regel, voor elk asset hierboven en hieronder. |
| `mw2-repack-stub-<versie>.exe` | nee | Een nieuwe repack-stub (alleen eigen code, geen repack: de stub bevat geen vanilla-deel). `<versie>` is de stub-versie; wordt alleen gebruikt als die nieuwer is dan de draaiende stub. Moet compatibel zijn met de bestaande `.bin`-indeling. Sinds v0.3.8 is dit bestand byte voor byte de geinstalleerde exe (ondertekend, er komt niets achter); mod-deel en trailer staan in `Call of Duty Modern Warfare 2.dat`. De eerste start na een update vanaf een oudere versie zet ze daar zelf neer; kan dat niet (map alleen-lezen, schijf vol), dan start het spel uit de oude vorm. |
| `twofly.json` | aanbevolen | Bijgewerkt manifest (de updater leest het niet). |

Installeren door de launcher: alle bestanden uit de zip komen in de mod-root (de map boven `launcher\`). Een bestaand bestand, ook de draaiende `mw2-launcher.exe`, wordt eerst hernoemd naar `<naam>.old`; daarna komt het nieuwe op zijn plek. Mislukt een bestand, dan wordt alles teruggezet. De `.old`-bestanden worden bij de volgende start opgeruimd. Als de launcher zichzelf vervangt, start hij zich opnieuw (met `--updated`, dus zonder nieuwe controle). De geinstalleerde versie staat in `mw2mod-installed.txt` naast `launcher\`. Is de installatiemap alleen-lezen, dan gaat de mod naar `My Games\...\cache\mod-overlay\` en laadt de launcher `mw2mod.dll` van daar.

### Versie

`mw2-launcher --version` toont `mw2-launcher vX.Y.Z` (releasebuild) of `vX.Y.Z-dev+<hash>` (anders), en de eerste regel van elke run in `logs\launcher.log` is dezelfde versieregel. De exe heeft numerieke FileVersion (`X.Y.Z.0`) en ProductVersion met `+hash`. `build.ps1` houdt `twofly.json` ("version") gelijk aan de projectversie in `CMakeLists.txt`.

**IW4x-route (sinds v0.3.2):** rechtsonder in het IW4x-hoofdmenu staat naast de IW4x-versie het mod-versienummer, bv. `IW4x r5550 | mod v0.3.2` (bij development builds met `-dev+<hash>`). `mw2mod.dll` zet daarvoor de UI-versiestring van `iw4x.exe` (r5550, offset `0x26F26E`, die IW4x zelf al naar "IW4x r5550" wijst) naar de eigen string; de IW4x-versie wordt niet aangemaakt of vervangen, en er wordt niets in het spelgeheugen of in `iw4mp.exe` gepatcht. Het resultaat staat in `logs\mw2mod.log` (`hoofdmenu-versielabel: ...`). Meldt `mod-part/iw4x-pin.txt` een andere IW4x-versie dan r5550, dan wordt niet gepatcht en logt de DLL dat.

De officiële `iw4mp.exe` (`--official`, VAC) blijft onaangeraakt: daar staat de versie nergens in het spel (besluit van Peter, `work\notes\uitzondering-versielabel.md`), alleen in de stub, het log, de VERSIONINFO en `twofly.json`.

### Updater testen

```powershell
.\build.ps1                       # bouwt ook tests\updater_unit.cpp (mw2-updater-test.exe)
..\repack\build.ps1 -StubOnly     # alleen nodig voor het repack-gedeelte van de tests
.\tests\updater-test.ps1          # -Target unit|launcher|repack
```

De tests starten het spel niet en maken geen GitHub-release: een kleine nep-GitHub (`tests\updater\serve-release.ps1`, `HttpListener` op 127.0.0.1) serveert een nep-release uit `..\work\updater-test\`. Gebruikt `--dry-run` (stopt voor het starten van het spel) en een tijdelijke My Games-map (`MW2_MYGAMES_DIR`).
