// Alles wat mw2mod.dll in het spelproces (iw4x.exe) doet naast het loggen.
//  - Vanilla-bewaking: geen enkele schrijf-/aanmaak-/verwijderpoging onder BASE_INSTALL (de
//    Steam-map van MW2) komt daar aan. Met MW2MOD_HOME wordt ze omgeleid naar My Games
//    (logs\iw4x, saves\players, cache\homepath), anders geweigerd. Altijd aan met BASE_INSTALL.
//  - Testmodus (MW2MOD_FLAGS): geen invoer pakken (ClipCursor, raw input,
//    SetForegroundWindow, SetCursorPos uit), geen netwerk buiten loopback, geluid
//    van het eigen proces gedempt via de Windows audio-sessie.
// Install() draait in DllMain (vroeg, vóór IW4x' Loader::Initialize) en doet daar
// alleen dingen die onder de loader lock veilig zijn: env lezen en MinHook-hooks zetten.
#pragma once
#include <string>
#include <vector>

#include "../common/common.h"

namespace mw2::ingame {

struct Status {
    bool inGame = false;          // iw4x.dll is in dit proces geladen
    std::wstring guardedDir;      // BASE_INSTALL (leeg = geen bewaking)
    std::wstring overlayDir;      // MW2MOD_HOME: schrijfpogingen naar BASE_INSTALL gaan hierheen (leeg = weigeren)
    bool guardActive = false;
    bool inputHooks = false;
    bool netHooks = false;
    TestFlags flags;              // uit env MW2MOD_FLAGS (DllMain-veilig)
    bool noNetwork = false;
};

// Vroeg (DllMain). Zet hooks volgens env. Logt niets naar bestand; berichten gaan in de wachtrij.
const Status& Install();
// Haalt berichten uit de wachtrij (thread-safe), om door de werkthread te loggen.
std::vector<std::string> Drain();
// Dempt alle audio-sessies van dit proces (alle actieve afspeelapparaten). Geeft het aantal terug.
int MuteOwnSessions();
// Zoekt een zichtbaar of verborgen top-level venster van dit proces (titel terug, of leeg).
std::wstring FindOwnTopWindow();
// IW4x-route: zet het mod-versielabel in de UI-versiestring van iw4x.exe (rechtsonder in het hoofdmenu).
bool SetMenuVersionLabel(const std::string& label, std::string* detail);
void Uninstall();
// Bij DLL_PROCESS_DETACH: alle hooks meteen naar de originele functie laten doorvallen (de statische
// C++-state van deze DLL wordt daarna opgeruimd terwijl andere DLL's tijdens het afsluiten nog hooks aanroepen).
void BeginDetach();
bool IsDetaching();

}  // namespace mw2::ingame
