// Minimale testhost: laadt een DLL, wacht tot mw2mod.log de regel "geladen" bevat.
// Gebruik: testhost <pad-naar-mw2mod.dll>
#include <cstdio>

#include "../src/common/common.h"

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { std::fprintf(stderr, "gebruik: testhost <dll>\n"); return 2; }
    HMODULE m = LoadLibraryW(argv[1]);
    if (!m) { std::fprintf(stderr, "LoadLibrary mislukt: %lu\n", GetLastError()); return 3; }

    mw2::fs::path log = mw2::MyGamesDir() / L"logs" / L"mw2mod.log";
    for (int i = 0; i < 50; ++i) {  // max 5 s
        std::error_code ec;
        if (mw2::fs::exists(log, ec) && mw2::ReadAll(log).find("geladen") != std::string::npos) {
            Sleep(200);  // laat de werkthread netjes afronden voor FreeLibrary
            FreeLibrary(m);
            std::puts("testhost: DLL geladen en log gevonden");
            return 0;
        }
        Sleep(100);
    }
    std::fprintf(stderr, "testhost: geen logregel binnen 5 s\n");
    return 1;
}
