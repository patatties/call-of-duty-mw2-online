#include "../common/common.h"
#include "version.h"
#include "hooks.h"
#include "ingame.h"
#include "vfs.h"
#include "vfshooks.h"

using namespace mw2;

static fs::path g_logFile;
static ingame::Status g_status;

void mw2::hooks::Log(const std::string& line) {
    if (!g_logFile.empty()) AppendLog(g_logFile, line);
}

static void FlushQueue() {
    for (const auto& l : ingame::Drain()) hooks::Log(l);
}

// Alle werk gebeurt hier, niet in DllMain (loader lock).
static DWORD WINAPI WorkerThread(LPVOID) {
    fs::path myGames = MyGamesDir();
    if (myGames.empty() || !EnsureMyGamesLayout(myGames)) return 1;
    g_logFile = myGames / L"logs" / L"mw2mod.log";

    AppendLog(g_logFile, std::string("mw2mod ") + MW2_VERSION_FULL + " geladen (pid " +
                             std::to_string(GetCurrentProcessId()) + ")");
    if (VfsActive()) {
        AppendLog(g_logFile, "vfs: actief; bestands-I/O wordt uit de repack-.exe/.bins bediend");
        VfsHooksInstallAll();
    }

    std::string src;
    TestFlags flags = LoadTestFlags(myGames, &src);
    AppendLog(g_logFile, "testflags (" + src + "): " + (flags.ToString().empty() ? std::string("(geen)") : flags.ToString()));

    hooks::Init();
    AppendLog(g_logFile, std::string("hooklaag: ") + hooks::Backend());

    if (!g_status.inGame) return 0;  // testhost: klaar

    AppendLog(g_logFile, "IW4x gedetecteerd (iw4x.dll geladen)");
    AppendLog(g_logFile, "vanilla-bewaking: " +
                             (g_status.guardActive ? "actief op " + ToUtf8(g_status.guardedDir) +
                                  (g_status.overlayDir.empty() ? std::string(", schrijven wordt geweigerd")
                                                               : ", schrijven omgeleid naar " + ToUtf8(g_status.overlayDir))
                                                   : std::string(g_status.guardedDir.empty() ? "uit (geen BASE_INSTALL)" : "NIET actief")));
    if (g_status.flags.test) {
        AppendLog(g_logFile, std::string("testmodus: invoer-hooks ") + (g_status.inputHooks ? "actief" : "uit") +
                                 ", netwerkblokkade " + (g_status.netHooks ? "actief" : (g_status.noNetwork ? "MISLUKT" : "uit")));
    }
    FlushQueue();

    const bool mute = g_status.flags.mute;
    if (mute) CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // Uitgestelde init: wachten tot IW4x klaar is met Loader::Initialize en het spel zijn
    // venster heeft gemaakt. Pas daarna mag de mod echt iets aan het spel doen.
    const ULONGLONG start = GetTickCount64();
    bool ready = false;
    int mutedTotal = 0;
    ULONGLONG lastVfs = start;
    bool vfsIwLogged = false;
    bool menuLabelDone = false, menuLabelFailed = false;
    // Versielabel in het IW4x-hoofdmenu (rechtsonder, waar IW4x zijn eigen "IW4x r5550" toont, na de zone-conversie).
    const std::string menuLabel = std::string("IW4x r5550 | mod v") + MW2_VERSION_FULL;
    for (;;) {
        if (ingame::IsDetaching()) break;
        if (VfsActive()) {
            if (!vfsIwLogged && GetModuleHandleW(L"iw4x.dll")) {
                VfsHooksInstallAll();
                vfsIwLogged = true;
                AppendLog(g_logFile, "vfs: IAT-hooks ook op iw4x.dll");
            }
            if (GetTickCount64() - lastVfs > 10000) { lastVfs = GetTickCount64(); VfsLogStats(); }
        }
        if (mute) {
            int m = ingame::MuteOwnSessions();
            if (m > 0) {
                mutedTotal += m;
                AppendLog(g_logFile, "geluid: " + std::to_string(m) + " audio-sessie(s) gedempt (totaal " +
                                         std::to_string(mutedTotal) + ")");
            }
        }
        if (!ready) {
            std::wstring w = ingame::FindOwnTopWindow();
            if (!w.empty()) {
                ready = true;
                char b[64];
                std::snprintf(b, sizeof b, "%.1f s", (GetTickCount64() - start) / 1000.0);
                AppendLog(g_logFile, "spelvenster gevonden na " + std::string(b) + ": " + ToUtf8(w));
                AppendLog(g_logFile, "uitgestelde init: IW4x is geinitialiseerd; mod-init draait nu (nog geen spelhooks)");
            } else if (GetTickCount64() - start > 180000) {
                ready = true;
                AppendLog(g_logFile, "uitgestelde init: geen spelvenster na 180 s, mod-init overgeslagen");
            }
        }
        if (ready && !menuLabelDone && !menuLabelFailed) {
            std::string d;
            if (ingame::SetMenuVersionLabel(menuLabel, &d)) {
                AppendLog(g_logFile, "hoofdmenu-versielabel: gezet: " + d);
                menuLabelDone = true;
                FlushQueue();
            } else if (GetTickCount64() - start > 90000) {
                AppendLog(g_logFile, "hoofdmenu-versielabel: NIET gezet: " + d);
                menuLabelFailed = true;
                FlushQueue();
            }
        }
        FlushQueue();
        Sleep(ready ? 250 : 250);
    }
}

static std::wstring EnvStr(const wchar_t* name) {
    wchar_t b[4096];
    DWORD n = GetEnvironmentVariableW(name, b, 4096);
    return (n > 0 && n < 4096) ? std::wstring(b, n) : std::wstring();
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        // Vroeg: logpad, VFS uit de repack-exe/.bins en de IAT-hooks, zodat ze er staan vóór
        // IW4x' Loader::Initialize bestands-I/O doet.
        {
            fs::path mg = MyGamesDir();
            if (!mg.empty() && EnsureMyGamesLayout(mg)) g_logFile = mg / L"logs" / L"mw2mod.log";
        }
        std::wstring vfsExe = EnvStr(L"MW2MOD_VFS_EXE");
        if (!vfsExe.empty()) {
            std::wstring base = EnvStr(L"BASE_INSTALL"), iw = EnvStr(L"IW4x_INSTALL");
            if (VfsInit(vfsExe, base, iw)) VfsHooksInstallAll();
        }
        g_status = ingame::Install();
        HANDLE h = CreateThread(nullptr, 0, WorkerThread, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    } else if (reason == DLL_PROCESS_DETACH) {
        // De statische C++-state van deze DLL wordt bij procesafsluiting opgeruimd terwijl andere DLL's
        // (iw4x, kernel32) tijdens hun eigen teardown nog onze hooks aanroepen. Laat ze direct doorvallen
        // naar de originele functies; bij FreeLibrary daarna de hooks ook echt weghalen.
        ingame::BeginDetach();
        VfsShutdown();
        if (reserved == nullptr) ingame::Uninstall();
    }
    return TRUE;
}
