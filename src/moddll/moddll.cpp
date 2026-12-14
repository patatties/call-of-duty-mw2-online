#include "../common/common.h"
#include "version.h"
#include "hooks.h"

using namespace mw2;

static fs::path g_logFile;

void mw2::hooks::Log(const std::string& line) {
    if (!g_logFile.empty()) AppendLog(g_logFile, line);
}

// Alle werk gebeurt hier, niet in DllMain (loader lock).
static DWORD WINAPI WorkerThread(LPVOID) {
    fs::path myGames = MyGamesDir();
    if (myGames.empty() || !EnsureMyGamesLayout(myGames)) return 1;
    g_logFile = myGames / L"logs" / L"mw2mod.log";

    AppendLog(g_logFile, std::string("mw2mod ") + MW2_VERSION_FULL + " geladen");

    std::string src;
    TestFlags flags = LoadTestFlags(myGames, &src);
    AppendLog(g_logFile, "testflags (" + src + "): " + (flags.ToString().empty() ? std::string("(geen)") : flags.ToString()));

    hooks::Init();
    AppendLog(g_logFile, std::string("hooklaag: ") + hooks::Backend());
    return 0;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        HANDLE h = CreateThread(nullptr, 0, WorkerThread, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    }
    return TRUE;
}
