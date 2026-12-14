#include <cstdio>

#include "version.h"
#include "loader.h"

using namespace mw2;

static void Usage() {
    std::puts("mw2-launcher " MW2_VERSION_FULL "\n"
              "Gebruik: mw2-launcher [--test] [--windowed] [--mute] [--no-input-capture] [--no-update]\n"
              "                      [--game-dir <Steam-map MW2>] [--iw4x-dir <map met iw4x.exe>]\n"
              "                      [--loader iw4x|placeholder] [--inject apc|remote-thread]\n"
              "                      [--game-args \"<extra spelargumenten>\"]\n"
              "Standaard: --game-dir uit de Steam-registry, --iw4x-dir = My Games\\...\\cache\\iw4x.\n"
              "Bij succes staat de pid van het spel op stdout (pid=<n>).");
}

int wmain(int argc, wchar_t** argv) {
    TestFlags flags;
    fs::path gameDir, iw4xDir;
    std::wstring loaderName = L"iw4x", inject = L"apc", gameArgs;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--help" || a == L"-h" || a == L"/?") { Usage(); return 0; }
        else if (a == L"--game-dir" && i + 1 < argc) gameDir = argv[++i];
        else if (a == L"--iw4x-dir" && i + 1 < argc) iw4xDir = argv[++i];
        else if (a == L"--loader" && i + 1 < argc) loaderName = argv[++i];
        else if (a == L"--inject" && i + 1 < argc) inject = argv[++i];
        else if (a == L"--game-args" && i + 1 < argc) gameArgs = argv[++i];
        else if (a.rfind(L"--", 0) == 0 && flags.Set(ToUtf8(a.substr(2)))) {}
        else { std::fwprintf(stderr, L"Onbekende optie: %ls\n", a.c_str()); Usage(); return 2; }
    }
    if (loaderName != L"iw4x" && loaderName != L"placeholder") { Usage(); return 2; }
    if (inject != L"apc" && inject != L"remote-thread") { Usage(); return 2; }

    fs::path myGames = MyGamesDir();
    if (!EnsureMyGamesLayout(myGames)) {
        std::fprintf(stderr, "Kan My Games-map niet aanmaken.\n");
        return 3;
    }
    if (gameDir.empty()) gameDir = DefaultSteamGameDir();
    if (iw4xDir.empty()) iw4xDir = myGames / L"cache" / L"iw4x";
    std::error_code ec;
    if (fs::exists(gameDir, ec)) gameDir = fs::absolute(gameDir, ec);
    if (fs::exists(iw4xDir, ec)) iw4xDir = fs::absolute(iw4xDir, ec);

    wchar_t exePath[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exePath, (DWORD)(sizeof(exePath) / sizeof(exePath[0])));

    LoaderContext ctx;
    ctx.gameDir = gameDir;
    ctx.iw4xDir = iw4xDir;
    ctx.modDir = fs::path(exePath).parent_path();
    ctx.myGames = myGames;
    ctx.logFile = myGames / L"logs" / L"launcher.log";
    ctx.flags = flags;
    ctx.inject = inject;
    ctx.extraArgs = gameArgs;

    AppendLog(ctx.logFile, std::string("mw2-launcher ") + MW2_VERSION_FULL + " gestart");
    AppendLog(ctx.logFile, "Opties: " + (flags.ToString().empty() ? std::string("(geen)") : flags.ToString()) +
                               ", game-dir: " + (gameDir.empty() ? std::string("(niet gevonden)") : ToUtf8(gameDir.wstring())) +
                               ", iw4x-dir: " + ToUtf8(iw4xDir.wstring()));
    AppendLog(ctx.logFile, "My Games: " + ToUtf8(myGames.wstring()));
    if (flags.noUpdate) AppendLog(ctx.logFile, "Updates uitgesteld (--no-update)");
    else AppendLog(ctx.logFile, "Update-check: nog niet geimplementeerd (stub)");

    // Geef de testflags door aan de mod-DLL via een klein configbestand (de iw4x-loader zet ze ook in de env).
    {
        std::ofstream cfg(myGames / L"config" / L"testmode.cfg", std::ios::binary | std::ios::trunc);
        std::string s = flags.ToString();
        for (char& c : s) if (c == ';') c = '\n';
        cfg << s << "\n";
    }

    auto loader = loaderName == L"placeholder" ? CreatePlaceholderLoader() : CreateIw4xLoader();
    AppendLog(ctx.logFile, std::string("Loader: ") + loader->Name() + ", injectie: " + ToUtf8(inject));
    bool ok = loader->Prepare(ctx) && loader->Launch(ctx);
    if (ok && ctx.pid) std::printf("pid=%lu\n", ctx.pid);
    AppendLog(ctx.logFile, ok ? "Klaar" : "Mislukt");
    return ok ? 0 : 1;
}
