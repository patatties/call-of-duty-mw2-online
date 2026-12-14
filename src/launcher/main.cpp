#include <cstdio>

#include "version.h"
#include "loader.h"

using namespace mw2;

static void Usage() {
    std::puts("mw2-launcher " MW2_VERSION_FULL "\n"
              "Gebruik: mw2-launcher [--test] [--windowed] [--mute] [--no-input-capture]\n"
              "                      [--no-update] [--game-dir <pad>]");
}

int wmain(int argc, wchar_t** argv) {
    TestFlags flags;
    fs::path gameDir;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--help" || a == L"-h" || a == L"/?") { Usage(); return 0; }
        else if (a == L"--game-dir" && i + 1 < argc) gameDir = argv[++i];
        else if (a.rfind(L"--", 0) == 0 && flags.Set(ToUtf8(a.substr(2)))) {}
        else { std::fwprintf(stderr, L"Onbekende optie: %ls\n", a.c_str()); Usage(); return 2; }
    }

    fs::path myGames = MyGamesDir();
    if (!EnsureMyGamesLayout(myGames)) {
        std::fprintf(stderr, "Kan My Games-map niet aanmaken.\n");
        return 3;
    }

    wchar_t exePath[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exePath, (DWORD)(sizeof(exePath) / sizeof(exePath[0])));

    LoaderContext ctx;
    ctx.gameDir = gameDir;
    ctx.modDir = fs::path(exePath).parent_path();
    ctx.myGames = myGames;
    ctx.logFile = myGames / L"logs" / L"launcher.log";
    ctx.flags = flags;

    AppendLog(ctx.logFile, std::string("mw2-launcher ") + MW2_VERSION_FULL + " gestart");
    AppendLog(ctx.logFile, "Opties: " + (flags.ToString().empty() ? std::string("(geen)") : flags.ToString()) +
                               ", game-dir: " + (gameDir.empty() ? std::string("(niet opgegeven)") : ToUtf8(gameDir.wstring())));
    AppendLog(ctx.logFile, "My Games: " + ToUtf8(myGames.wstring()));
    if (flags.noUpdate) AppendLog(ctx.logFile, "Updates uitgesteld (--no-update)");
    else AppendLog(ctx.logFile, "Update-check: nog niet geimplementeerd (stub)");

    // Geef de testflags door aan de mod-DLL via een klein configbestand.
    {
        std::ofstream cfg(myGames / L"config" / L"testmode.cfg", std::ios::binary | std::ios::trunc);
        std::string s = flags.ToString();
        for (char& c : s) if (c == ';') c = '\n';
        cfg << s << "\n";
    }

    auto loader = CreatePlaceholderLoader();
    AppendLog(ctx.logFile, std::string("Loader: ") + loader->Name());
    bool ok = loader->Prepare(ctx) && loader->Launch(ctx);
    AppendLog(ctx.logFile, ok ? "Klaar" : "Mislukt");
    return ok ? 0 : 1;
}
