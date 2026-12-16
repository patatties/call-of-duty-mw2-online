#include <cstdio>

#include "version.h"
#include "loader.h"
#include "iw4x_install.h"
#include "../common/updater.h"

using namespace mw2;

static void Usage() {
    std::puts("mw2-launcher " MW2_VERSION_FULL "\n"
              "Gebruik: mw2-launcher [--version] [--test] [--windowed] [--mute] [--no-input-capture] [--no-update]\n"
              "                      [--postpone-updates | --resume-updates] [--dry-run]\n"
              "                      [--game-dir <Steam-map MW2>] [--iw4x-dir <map met iw4x.exe>]\n"
              "                      [--loader iw4x|iw4x-plain|placeholder] [--inject apc|remote-thread]\n"
              "                      [--window <B>x<H>] [--aspect auto|standard|custom] [--custom-aspect <b/h>] [--fov <graden>]\n"
              "                      [--show-noactivate] [--prepare-only] [--discord]\n"
              "                      [--game-args \"<extra spelargumenten>\"]\n"
              "Updates: --no-update slaat de controle eenmalig over; --postpone-updates zet 'updates uitstellen' blijvend aan\n"
              "(config\\update.cfg), --resume-updates zet het weer uit. --dry-run stopt voor het starten van het spel;\n"
              "--prepare-only doet ook de controles en de config van de loader, maar start het spel niet.\n"
              "Standaard: --game-dir uit de Steam-registry, --iw4x-dir = My Games\\...\\cache\\iw4x.\n"
              "iw4x-plain: IW4x zonder injectie; --window/--aspect/--custom-aspect/--fov gelden alleen in de testmodus.\n"
              "Discord rich presence van IW4x staat standaard uit (de launcher zet de pijpnaam in iw4x.dll om); --discord zet hem aan.\n"
              "Bij succes staat de pid van het spel op stdout (pid=<n>).");
}

// Versie die na een update in de installatie staat (de gecompileerde versie kan ouder zijn, bv. bij een overlay).
static std::string InstalledVersion(const fs::path& root) {
    std::string t = ReadAll(root / L"mw2mod-installed.txt");
    while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
    return t;
}

// Fout melden: log, stderr en (buiten de testmodus) een venster; vanuit TwoFly is er anders niets te zien.
static int Fail(const LoaderContext& ctx, int code, const std::wstring& msg) {
    std::string one = ToUtf8(msg);
    for (char& c : one) if (c == 0x0A) c = 0x20;
    AppendLog(ctx.logFile, "Mislukt: " + one);
    std::fprintf(stderr, "%s\n", ToUtf8(msg).c_str());
    if (!ctx.flags.test) {
        std::wstring t = msg + L"\n\nLog: " + ctx.logFile.wstring();
        MessageBoxW(nullptr, t.c_str(), L"Call of Duty MW2 Online", MB_OK | MB_ICONERROR);
    }
    return code;
}

// Start dezelfde exe opnieuw (na vervangen van de launcher zelf), wacht en geeft de exitcode door.
static int Restart(const fs::path& exe, const fs::path& log) {
    std::wstring cmd = GetCommandLineW();
    cmd += L" --updated";
    STARTUPINFOW si{}; si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        AppendLog(log, "update: herstart mislukt (fout " + std::to_string(GetLastError()) + ")");
        return -1;
    }
    AppendLog(log, "update: opnieuw gestart als nieuwe launcher (pid " + std::to_string(pi.dwProcessId) + ")");
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return (int)code;
}

int wmain(int argc, wchar_t** argv) {
    TestFlags flags;
    fs::path gameDir, iw4xDir;
    std::wstring loaderName = L"iw4x-plain", inject = L"apc", gameArgs;
    bool dryRun = false, updated = false, postponeOn = false, postponeOff = false, showNoActivate = false, prepareOnly = false, discord = false;
    int winW = 0, winH = 0;
    float customAspect = 0.0f, fov = 0.0f;
    std::string aspect;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--help" || a == L"-h" || a == L"/?") { Usage(); return 0; }
        else if (a == L"--version") {
            wchar_t ep[MAX_PATH * 2]; GetModuleFileNameW(nullptr, ep, (DWORD)(sizeof(ep) / sizeof(ep[0])));
            std::string iv = InstalledVersion(fs::path(ep).parent_path().parent_path());
            std::printf("mw2-launcher v%s\n", MW2_VERSION_FULL);
            if (!iv.empty()) std::printf("mod v%s (geinstalleerd via update)\n", iv.c_str());
            return 0;
        }
        else if (a == L"--dry-run") dryRun = true;
        else if (a == L"--updated") updated = true;  // intern: herstart na een update, geen nieuwe controle
        else if (a == L"--postpone-updates") postponeOn = true;
        else if (a == L"--resume-updates") postponeOff = true;
        else if (a == L"--game-dir" && i + 1 < argc) gameDir = argv[++i];
        else if (a == L"--iw4x-dir" && i + 1 < argc) iw4xDir = argv[++i];
        else if (a == L"--loader" && i + 1 < argc) loaderName = argv[++i];
        else if (a == L"--inject" && i + 1 < argc) inject = argv[++i];
        else if (a == L"--game-args" && i + 1 < argc) gameArgs = argv[++i];
        else if (a == L"--window" && i + 1 < argc) { if (swscanf(argv[++i], L"%dx%d", &winW, &winH) != 2 || winW < 320 || winH < 200) { Usage(); return 2; } }
        else if (a == L"--aspect" && i + 1 < argc) aspect = ToUtf8(argv[++i]);
        else if (a == L"--custom-aspect" && i + 1 < argc) customAspect = (float)_wtof(argv[++i]);
        else if (a == L"--fov" && i + 1 < argc) fov = (float)_wtof(argv[++i]);
        else if (a == L"--show-noactivate") showNoActivate = true;
        else if (a == L"--prepare-only") prepareOnly = true;
        else if (a == L"--discord") discord = true;
        else if (a.rfind(L"--", 0) == 0 && flags.Set(ToUtf8(a.substr(2)))) {}
        else { std::fwprintf(stderr, L"Onbekende optie: %ls\n", a.c_str()); Usage(); return 2; }
    }
    if (loaderName != L"iw4x" && loaderName != L"iw4x-plain" && loaderName != L"placeholder") { Usage(); return 2; }
    if (!aspect.empty() && aspect != "auto" && aspect != "standard" && aspect != "custom") { Usage(); return 2; }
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
    ctx.winW = winW; ctx.winH = winH; ctx.aspect = aspect; ctx.customAspect = customAspect; ctx.fov = fov;
    ctx.showNoActivate = showNoActivate;
    ctx.discord = discord;
    if (customAspect > 0.0f && aspect.empty()) ctx.aspect = "custom";

    AppendLog(ctx.logFile, std::string("mw2-launcher v") + MW2_VERSION_FULL + " gestart");
    AppendLog(ctx.logFile, "Opties: " + (flags.ToString().empty() ? std::string("(geen)") : flags.ToString()) +
                               ", game-dir: " + (gameDir.empty() ? std::string("(niet gevonden)") : ToUtf8(gameDir.wstring())) +
                               ", iw4x-dir: " + ToUtf8(iw4xDir.wstring()));
    AppendLog(ctx.logFile, "My Games: " + ToUtf8(myGames.wstring()));
    // ---- Updates (AGENTS.md 6): nooit blokkeren, bij elke fout gewoon met de huidige versie starten ----
    auto ulog = [&](const std::string& s) { AppendLog(ctx.logFile, s); };
    fs::path exeFile = exePath;
    fs::path exeDir = exeFile.parent_path(), modRoot = exeDir.parent_path();
    fs::path overlay = myGames / L"cache" / L"mod-overlay";
    if (postponeOn || postponeOff) {
        mw2upd::WritePostpone(myGames, postponeOn && !postponeOff);
        ulog(std::string("update: 'updates uitstellen' staat nu ") + (postponeOn && !postponeOff ? "aan" : "uit") + " (config\\update.cfg)");
    }
    mw2upd::CleanupOld(myGames, ulog);
    std::string curMod = MW2_VERSION_FULL;
    if (auto iv = InstalledVersion(modRoot); !iv.empty() && mw2upd::CompareVersionStrings(iv, curMod) > 0) curMod = iv;
    if (auto ov = InstalledVersion(overlay); !ov.empty() && mw2upd::CompareVersionStrings(ov, curMod) > 0 && fs::exists(overlay / L"launcher" / L"mw2mod.dll", ec)) {
        curMod = ov;
        ctx.modDir = overlay / L"launcher";
        ulog("update: mod " + ov + " wordt geladen uit " + ToUtf8(ctx.modDir.wstring()) + " (installatiemap was alleen-lezen)");
    }
    if (flags.noUpdate) ulog("update: uitgesteld (--no-update)");
    else if (updated) ulog("update: herstart na een update, geen nieuwe controle");
    else if (mw2upd::ReadPostpone(myGames)) ulog("update: uitgesteld ('updates uitstellen' staat aan in config\\update.cfg)");
    else {
        mw2upd::Params pp; pp.myGames = myGames; pp.curMod = curMod; pp.log = ulog;
        mw2upd::Prepared pr = mw2upd::CheckAndDownload(pp);
        ulog(std::string("update: status ") + mw2upd::StatusName(pr.st));
        if (pr.st == mw2upd::Status::Ready && pr.hasMod) {
            mw2upd::InstallResult ir; bool inRoot = false;
            fs::path stage = pr.dir / L"files";
            if (mw2upd::IsWritableDir(modRoot) && mw2upd::IsWritableDir(exeDir)) {
                ir = mw2upd::InstallZipInto(pr.modZip, stage, modRoot, exeFile, myGames, ulog);
                inRoot = ir.ok;
                if (!ir.ok) ulog("update: installeren in " + ToUtf8(modRoot.wstring()) + " mislukt: " + ir.err);
            } else ulog("update: installatiemap " + ToUtf8(modRoot.wstring()) + " is alleen-lezen, nieuwe mod gaat naar de cache");
            if (inRoot) {
                mw2upd::WriteFileAtomic(modRoot / L"mw2mod-installed.txt", pr.version + "\n");
                ulog("update: mod " + pr.version + " geinstalleerd");
            } else {
                ir = mw2upd::InstallZipInto(pr.modZip, stage, overlay, {}, myGames, ulog);
                if (ir.ok) {
                    mw2upd::WriteFileAtomic(overlay / L"mw2mod-installed.txt", pr.version + "\n");
                    ctx.modDir = overlay / L"launcher";
                    ulog("update: mod " + pr.version + " staat in de cache en wordt van daar geladen: " + ToUtf8(overlay.wstring()));
                } else ulog("update: installeren in de cache mislukt: " + ir.err + ", start met de huidige versie");
            }
            std::error_code ec2; fs::remove_all(pr.dir, ec2);
            if (inRoot && ir.selfReplaced) return Restart(exeFile, ctx.logFile);
        }
    }

    // Geef de testflags door aan de mod-DLL via een klein configbestand (de iw4x-loader zet ze ook in de env).
    {
        std::ofstream cfg(myGames / L"config" / L"testmode.cfg", std::ios::binary | std::ios::trunc);
        std::string s = flags.ToString();
        for (char& c : s) if (c == ';') c = '\n';
        cfg << s << "\n";
    }

    if (dryRun) { AppendLog(ctx.logFile, "dry-run: stop voor het starten van het spel (mod-map: " + ToUtf8(ctx.modDir.wstring()) + ")"); return 0; }

    // Met een eigen --iw4x-dir beheert de launcher die map niet.
    const bool managedIw4x = loaderName != L"placeholder" && iw4xDir == myGames / L"cache" / L"iw4x";
    if (managedIw4x && !fs::exists(gameDir / L"iw4mp.exe", ec))
        return Fail(ctx, 4, L"Modern Warfare 2 (multiplayer) is niet gevonden in Steam.\n\nInstalleer het spel eerst in Steam en start daarna opnieuw.\n\nGezocht in: " +
                                (gameDir.empty() ? std::wstring(L"(Steam niet gevonden)") : gameDir.wstring()));
    if (managedIw4x) {
        auto r = iw4x::Ensure(ctx.modDir.parent_path() / L"iw4x-pin.txt", myGames, !flags.noUpdate, !mw2upd::ReadPostpone(myGames),
                              [&](const std::string& s) { AppendLog(ctx.logFile, "iw4x: " + s); });
        if (!r.ok) return Fail(ctx, 5, r.message);
    }

    auto loader = loaderName == L"placeholder"  ? CreatePlaceholderLoader()
                : loaderName == L"iw4x-plain" ? CreateIw4xPlainLoader()
                                              : CreateIw4xLoader();
    AppendLog(ctx.logFile, std::string("Loader: ") + loader->Name() + ", injectie: " + (loaderName == L"iw4x" ? ToUtf8(inject) : std::string("geen")));
    if (prepareOnly) {
        bool p = loader->Prepare(ctx);
        if (managedIw4x) iw4x::RefreshManifestEntry(myGames, "iw4x.dll");
        AppendLog(ctx.logFile, std::string("prepare-only: ") + (p ? "klaar, spel niet gestart" : "mislukt"));
        return p ? 0 : 1;
    }
    bool ok = loader->Prepare(ctx);
    if (managedIw4x) iw4x::RefreshManifestEntry(myGames, "iw4x.dll");  // Discord-omzetting telt niet als wijziging
    ok = ok && loader->Launch(ctx);
    if (ok && ctx.pid && !ctx.pidReported) std::printf("pid=%lu\n", ctx.pid);
    if (!ok) return Fail(ctx, 1, L"Het spel kon niet gestart worden.");
    AppendLog(ctx.logFile, "Klaar");
    return 0;
}
