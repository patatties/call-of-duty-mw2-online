// Loader voor IW4x x64: start iw4x.exe suspended met IW4x_INSTALL/BASE_INSTALL en laadt
// mw2mod.dll in het proces vÃ³Ã³r het entrypoint (early-bird APC op LoadLibraryW).
//
// Waarom standaard APC en geen CreateRemoteThread: in een net CREATE_SUSPENDED-gestart
// proces is alleen ntdll gemapt; kernel32 (LoadLibraryW) en de statische imports worden pas
// geladen als de hoofdthread loopt. Een APC op de hoofdthread draait aan het eind van de
// loader-init (na alle imports, dus na iw4x.dll's DllMain) en vÃ³Ã³r het entrypoint, dus vÃ³Ã³r
// IW4x' Loader::Initialize. Met --inject remote-thread wordt eerst hervat, gewacht tot kernel32
// er is en dan LoadLibraryW via CreateRemoteThread aangeroepen (later en racegevoelig).
#include "loader.h"
#include "iw4x_plain.h"

#include <bcrypt.h>
#include <psapi.h>

#include <vector>

namespace mw2 {
namespace {

// Geteste IW4x-versie (zie work\notes\iw4x-pin.md): iw4x-client r5550 + iw4x-rawfiles v0.3.8.
constexpr char kPinnedIw4xExe[] = "76218b4965cb91de4577883effd77086dc6a51a7317e77275301a10b7b39bfde";
constexpr char kPinnedIw4xDll[] = "107f79604bd448cdab743fda361439d9ac1e9d8e5dc60056009c119c376f88d7";
// Dezelfde iw4x.dll met Discord rich presence uit (plain::SetDiscordIpc: alleen de pijpnaam in .rdata).
constexpr char kPinnedIw4xDllNoDiscord[] = "a8b005df3a7f25b1cfeed9b67b1f902cfbd8c96b2b026bab01f0f1f6da507588";
bool DllPinned(const std::string& h) { return h == kPinnedIw4xDll || h == kPinnedIw4xDllNoDiscord; }

std::string Sha256File(const fs::path& file) {
    std::ifstream f(file, std::ios::binary);
    if (!f) return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    std::string out;
    if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
        std::vector<char> buf(1 << 20);
        while (f) {
            f.read(buf.data(), buf.size());
            if (f.gcount() > 0) BCryptHashData(h, (PUCHAR)buf.data(), (ULONG)f.gcount(), 0);
        }
        unsigned char d[32];
        if (BCryptFinishHash(h, d, 32, 0) == 0) {
            static const char* hex = "0123456789abcdef";
            for (unsigned char c : d) { out += hex[c >> 4]; out += hex[c & 15]; }
        }
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}

std::wstring GetEnv(const wchar_t* name) {
    DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (!n) return {};
    std::wstring s(n, L'\0');
    n = GetEnvironmentVariableW(name, s.data(), n);
    s.resize(n);
    return s;
}

// Omgevingsblok: huidige omgeving + onze variabelen (overschrijven, hoofdletterongevoelig).
std::vector<wchar_t> BuildEnvBlock(const std::vector<std::pair<std::wstring, std::wstring>>& set) {
    std::vector<std::wstring> vars;
    if (wchar_t* env = GetEnvironmentStringsW()) {
        for (wchar_t* p = env; *p; p += wcslen(p) + 1) {
            std::wstring v = p;
            size_t eq = v.find(L'=', 1);
            std::wstring key = eq == std::wstring::npos ? v : v.substr(0, eq);
            bool replaced = false;
            for (auto& [k, _] : set) if (_wcsicmp(k.c_str(), key.c_str()) == 0) replaced = true;
            if (!replaced) vars.push_back(v);
        }
        FreeEnvironmentStringsW(env);
    }
    for (auto& [k, v] : set) vars.push_back(k + L"=" + v);
    std::vector<wchar_t> block;
    for (auto& v : vars) { block.insert(block.end(), v.begin(), v.end()); block.push_back(0); }
    block.push_back(0);
    return block;
}

bool HasModule(HANDLE proc, const wchar_t* name) {
    HMODULE mods[1024];
    DWORD needed = 0;
    if (!EnumProcessModulesEx(proc, mods, sizeof(mods), &needed, LIST_MODULES_ALL)) return false;
    for (DWORD i = 0; i < needed / sizeof(HMODULE) && i < 1024; ++i) {
        wchar_t base[MAX_PATH];
        if (GetModuleBaseNameW(proc, mods[i], base, MAX_PATH) && _wcsicmp(base, name) == 0) return true;
    }
    return false;
}

bool IsInside(const fs::path& child, const fs::path& parent) {
    std::error_code ec;
    auto c = fs::weakly_canonical(child, ec).wstring();
    auto p = fs::weakly_canonical(parent, ec).wstring();
    if (p.empty() || c.size() < p.size()) return false;
    return _wcsnicmp(c.c_str(), p.c_str(), p.size()) == 0 && (c.size() == p.size() || c[p.size()] == L'\\');
}

class Iw4xLoader final : public ILoader {
public:
    const char* Name() const override { return "iw4x"; }

    bool Prepare(LoaderContext& ctx) override {
        auto log = [&](const std::string& s) { AppendLog(ctx.logFile, "[loader:iw4x] " + s); };
        std::error_code ec;
        bool ok = true;
        auto need = [&](const fs::path& p, const char* what) {
            if (!fs::exists(p, ec)) { log(std::string("ontbreekt (") + what + "): " + ToUtf8(p.wstring())); ok = false; }
        };
        if (ctx.gameDir.empty()) { log("geen game-dir (gebruik --game-dir)"); return false; }
        if (ctx.iw4xDir.empty()) { log("geen iw4x-dir (gebruik --iw4x-dir)"); return false; }
        need(ctx.gameDir / L"iw4mp.exe", "Steam-MW2");
        need(ctx.gameDir / L"bink2w64.dll", "Steam-MW2");
        need(ctx.iw4xDir / L"iw4x.exe", "IW4x rawfiles");
        need(ctx.iw4xDir / L"iw4x.dll", "IW4x client");
        need(ctx.iw4xDir / L"iw4x", "IW4x rawfiles");
        need(ctx.modDir / L"mw2mod.dll", "mod");
        if (IsInside(ctx.iw4xDir, ctx.gameDir)) {
            log("weigering: iw4x-dir ligt in de Steam-map; vanilla blijft onaangeroerd");
            ok = false;
        }
        if (!ok) return false;

        plain::SetDiscordIpc(ctx.iw4xDir / L"iw4x.dll", ctx.discord, plain::LogFn(log));
        std::string he = Sha256File(ctx.iw4xDir / L"iw4x.exe"), hd = Sha256File(ctx.iw4xDir / L"iw4x.dll");
        bool pinned = he == kPinnedIw4xExe && DllPinned(hd);
        log("iw4x.exe sha256 " + he + (he == kPinnedIw4xExe ? " (gepind)" : " (ONBEKEND)"));
        log("iw4x.dll sha256 " + hd + (DllPinned(hd) ? " (gepind)" : " (ONBEKEND)"));
        if (!pinned) log("waarschuwing: IW4x-versie wijkt af van de geteste pin (r5550 / v0.3.8); toch starten");
        pinned_ = pinned;
        return true;
    }

    bool Launch(LoaderContext& ctx) override {
        auto log = [&](const std::string& s) { AppendLog(ctx.logFile, "[loader:iw4x] " + s); };

        // Spelargumenten. Let op: IW4x haalt alle aanhalingstekens uit de opdrachtregel
        // (Flags::ParseFlags), dus geen waarden met spaties; paden gaan via de omgeving.
        std::wstring args = L"iw4x.exe -nointro";
        if (ctx.flags.windowed || ctx.flags.test) {
            args += L" +set r_displayMode 2 +set r_fullscreen 0 +set r_noborder 0"
                    L" +set r_mode 1280x720 +set vid_xpos 64 +set vid_ypos 64";
        }
        if (ctx.flags.noInputCapture || ctx.flags.test) args += L" +set m_rawinput 0";
        if (!ctx.extraArgs.empty()) args += L" " + ctx.extraArgs;

        std::wstring path = GetEnv(L"PATH");
        const std::string flagStr = ctx.flags.ToString();
        auto env = BuildEnvBlock({
            { L"IW4x_INSTALL", ctx.iw4xDir.wstring() },
            { L"BASE_INSTALL", ctx.gameDir.wstring() },
            // statische imports van iw4x.exe (bink2w64.dll) staan in de Steam-map
            { L"PATH", ctx.gameDir.wstring() + L";" + path },
            { kEnvFlags, std::wstring(flagStr.begin(), flagStr.end()) },
            { L"MW2MOD_IW4X_PINNED", pinned_ ? L"1" : L"0" },
            // overlay voor schrijfpogingen naar BASE_INSTALL (fs_homepath van IW4x): My Games
            { L"MW2MOD_HOME", ctx.myGames.wstring() },
        });

        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_SHOWMINNOACTIVE;  // geen focus stelen
        PROCESS_INFORMATION pi{};
        std::wstring exe = (ctx.iw4xDir / L"iw4x.exe").wstring();
        std::wstring cwd = ctx.iw4xDir.wstring();  // IW4x zet zelf ook cwd = IW4x_INSTALL
        std::vector<wchar_t> cmd(args.begin(), args.end());
        cmd.push_back(0);
        log("start: " + ToUtf8(exe) + " | args: " + ToUtf8(args));
        log("env: IW4x_INSTALL=" + ToUtf8(ctx.iw4xDir.wstring()) + " BASE_INSTALL=" + ToUtf8(ctx.gameDir.wstring()));
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                            CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, env.data(), cwd.c_str(), &si, &pi)) {
            log("CreateProcess mislukt: " + std::to_string(GetLastError()));
            return false;
        }
        ctx.pid = pi.dwProcessId;
        log("proces gemaakt (suspended), pid " + std::to_string(pi.dwProcessId));

        bool injected = Inject(ctx, pi, log);
        if (!injected) {
            log("injectie mislukt: proces wordt beeindigd");
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return false;
        }

        // Controle: staat mw2mod.dll in de modulelijst?
        bool loaded = false;
        for (int i = 0; i < 200 && !loaded; ++i) {
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) break;
            loaded = HasModule(pi.hProcess, L"mw2mod.dll");
            if (!loaded) Sleep(100);
        }
        DWORD code = STILL_ACTIVE;
        GetExitCodeProcess(pi.hProcess, &code);
        if (code != STILL_ACTIVE) log("spel is al gestopt, exitcode " + std::to_string(code));
        log(loaded ? "mw2mod.dll staat in de modulelijst van het spel" : "mw2mod.dll NIET gevonden in het spel");
        if (remoteMem_) VirtualFreeEx(pi.hProcess, remoteMem_, 0, MEM_RELEASE);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return loaded;
    }

private:
    template <class Log>
    bool Inject(const LoaderContext& ctx, const PROCESS_INFORMATION& pi, Log&& log) {
        std::wstring dll = (ctx.modDir / L"mw2mod.dll").wstring();
        SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
        remoteMem_ = VirtualAllocEx(pi.hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!remoteMem_ || !WriteProcessMemory(pi.hProcess, remoteMem_, dll.c_str(), bytes, nullptr)) {
            log("schrijven DLL-pad mislukt: " + std::to_string(GetLastError()));
            return false;
        }
        // kernel32 staat per boot op hetzelfde adres in elk x64-proces.
        auto loadLib = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");

        if (ctx.inject == L"remote-thread") {
            ResumeThread(pi.hThread);
            for (int i = 0; i < 100 && !HasModule(pi.hProcess, L"kernel32.dll"); ++i) Sleep(10);
            HANDLE t = CreateRemoteThread(pi.hProcess, nullptr, 0, loadLib, remoteMem_, 0, nullptr);
            if (!t) { log("CreateRemoteThread mislukt: " + std::to_string(GetLastError())); return false; }
            WaitForSingleObject(t, 15000);
            DWORD rc = 0;
            GetExitCodeThread(t, &rc);
            CloseHandle(t);
            log(std::string("remote-thread LoadLibraryW: ") + (rc ? "ok" : "mislukt"));
            return rc != 0;
        }

        if (!QueueUserAPC((PAPCFUNC)(void*)loadLib, pi.hThread, (ULONG_PTR)remoteMem_)) {
            log("QueueUserAPC mislukt: " + std::to_string(GetLastError()));
            return false;
        }
        log("early-bird APC LoadLibraryW(mw2mod.dll) in de wachtrij; hoofdthread hervat");
        ResumeThread(pi.hThread);
        return true;
    }

    bool pinned_ = false;
    void* remoteMem_ = nullptr;
};

// IW4x zonder injectie (--loader iw4x-plain): iw4x.exe gewoon starten (niet suspended, geen APC,
// geen remote thread, geen DLL van ons). Omdat we schrijfacties niet meer kunnen omleiden, krijgt
// IW4x zelf andere zoekpaden (zie work\notes\iw4x-plain.md en iw4x-client src/Components/Modules/FileSystem.cpp):
//  - BASE_INSTALL = Steam-map: IW4x leest de fastfiles (zone\) direct van Sys_HomePath() = BASE_INSTALL;
//  - +set fs_cdpath <Steam-map, 8.3>: zoekpad voor main\*.iwd van het spel (alleen lezen);
//  - fs_basepath blijft de cwd = IW4x_INSTALL (onze IW4x-map: players\*.stat, mods, zone-conversie);
//  - +set fs_homepath <My Games\...\saves\iw4x, 8.3>: hier schrijft het spel (players\iw4x_config.cfg,
//    userraw\logs\console_mp.log). IW4x zet die dvars vóór de FS-start (FS_InitFilesystem_SEH_InitLanguage_Hk).
// Paden moeten zonder spaties: IW4x haalt alle aanhalingstekens uit de opdrachtregel (Flags::ParseFlags).
class Iw4xPlainLoader final : public ILoader {
public:
    const char* Name() const override { return "iw4x-plain"; }

    bool Prepare(LoaderContext& ctx) override {
        auto log = [&](const std::string& s) { AppendLog(ctx.logFile, "[loader:iw4x-plain] " + s); };
        std::error_code ec;
        bool ok = true;
        auto need = [&](const fs::path& p, const char* what) {
            if (!fs::exists(p, ec)) { log(std::string("ontbreekt (") + what + "): " + ToUtf8(p.wstring())); ok = false; }
        };
        if (ctx.gameDir.empty()) { log("geen game-dir (gebruik --game-dir)"); return false; }
        if (ctx.iw4xDir.empty()) { log("geen iw4x-dir (gebruik --iw4x-dir)"); return false; }
        need(ctx.gameDir / L"iw4mp.exe", "Steam-MW2");
        need(ctx.gameDir / L"bink2w64.dll", "Steam-MW2");
        need(ctx.gameDir / L"main", "Steam-MW2");
        need(ctx.iw4xDir / L"iw4x.exe", "IW4x rawfiles");
        need(ctx.iw4xDir / L"iw4x.dll", "IW4x client");
        need(ctx.iw4xDir / L"iw4x", "IW4x rawfiles");
        if (IsInside(ctx.iw4xDir, ctx.gameDir)) { log("weigering: iw4x-dir ligt in de Steam-map"); ok = false; }
        home_ = ctx.flags.test ? ctx.myGames / L"cache" / L"iw4x-testhome" : ctx.myGames / L"saves" / L"iw4x";
        if (IsInside(home_, ctx.gameDir) || IsInside(ctx.gameDir, home_)) { log("weigering: homepath en Steam-map overlappen"); ok = false; }
        if (!ok) return false;

        fs::create_directories(home_ / L"players", ec);
        shortHome_ = plain::SafeShortPath(home_);
        shortGame_ = plain::SafeShortPath(ctx.gameDir);
        if (shortHome_.empty() || shortGame_.empty()) {
            // Zonder spatievrij pad zou IW4x terugvallen op fs_homepath = BASE_INSTALL = de Steam-map.
            log("weigering: geen 8.3-pad zonder spaties voor " + std::string(shortHome_.empty() ? "homepath " + ToUtf8(home_.wstring()) : "") +
                (shortGame_.empty() ? " Steam-map " + ToUtf8(ctx.gameDir.wstring()) : "") +
                "; IW4x zou anders in de Steam-map schrijven");
            return false;
        }
        log("homepath " + ToUtf8(home_.wstring()) + " -> " + ToUtf8(shortHome_));
        log("cdpath (Steam, alleen lezen) " + ToUtf8(ctx.gameDir.wstring()) + " -> " + ToUtf8(shortGame_));

        // Discord rich presence standaard uit (--discord zet hem aan); IW4x heeft er geen dvar voor.
        plain::SetDiscordIpc(ctx.iw4xDir / L"iw4x.dll", ctx.discord, plain::LogFn(log));
        std::string he = Sha256File(ctx.iw4xDir / L"iw4x.exe"), hd = Sha256File(ctx.iw4xDir / L"iw4x.dll");
        log("iw4x.exe sha256 " + he + (he == kPinnedIw4xExe ? " (gepind)" : " (ONBEKEND)"));
        log("iw4x.dll sha256 " + hd + (DllPinned(hd) ? " (gepind)" : " (ONBEKEND)"));
        if (he != kPinnedIw4xExe || !DllPinned(hd))
            log("waarschuwing: IW4x-versie wijkt af van de geteste pin (r5550 / v0.3.8); toch starten");

        plain::LogFn lf = log;
        bool test = ctx.flags.test || ctx.flags.windowed;
        if (test) {
            plain::TestConfig t;
            if (ctx.winW > 0 && ctx.winH > 0) { t.width = ctx.winW; t.height = ctx.winH; }
            {   // venster binnen het bureaublad houden (bv. 1920x540 op een 1920-breed scherm: x = 0)
                plain::DisplayInfo d = plain::PrimaryDisplay();
                // Maat buiten de modelijst (bv. 1920x822 = 21:9): r_mode zou terugvallen op 640x480, dus r_customMode.
                t.customMode = !plain::ModeInAdapterList(d.device, t.width, t.height);
                if (d.width > 0 && t.width + 64 + 16 > d.width) t.x = 0;
                if (d.height > 0 && t.height + 64 + 40 > d.height) t.y = 0;
            }
            winX_ = t.x; winY_ = t.y; customMode_ = t.customMode;
            if (!ctx.aspect.empty()) t.aspect = ctx.aspect;
            t.customAspect = ctx.customAspect;
            if (ctx.fov > 0) t.fov = ctx.fov;
            return plain::WriteTestConfig(home_, t, lf) && plain::SyncConfigForReading(home_, lf);
        }
        plain::DisplayInfo d = plain::PrimaryDisplay();
        log("primair beeldscherm: " + ToUtf8(d.device) + " " + std::to_string(d.width) + "x" + std::to_string(d.height) +
            " @ " + std::to_string(d.hz) + " Hz");
        return plain::ApplyDisplayDefaults(home_, ctx.myGames / L"config" / L"iw4x-display.cfg", d, lf) &&
               plain::SyncConfigForReading(home_, lf);
    }

    bool Launch(LoaderContext& ctx) override {
        auto log = [&](const std::string& s) { AppendLog(ctx.logFile, "[loader:iw4x-plain] " + s); };
        const bool test = ctx.flags.test || ctx.flags.windowed;

        std::wstring args = L"iw4x.exe -nointro +set fs_cdpath " + shortGame_ + L" +set fs_homepath " + shortHome_;
        if (test) {
            int w = ctx.winW > 0 ? ctx.winW : 1280, h = ctx.winH > 0 ? ctx.winH : 720;
            // +set wint na de configs (IW4x zet de x86-passes terug), dus dit gaat vóór iw4x_config.cfg.
            std::wstring res = std::to_wstring(w) + L"x" + std::to_wstring(h);
            args += L" +set r_displayMode windowed +set r_fullscreen 0 +set r_noborder 0" +
                    (customMode_ ? L" +set r_customMode " + res : L" +set r_mode " + res) +
                    L" +set vid_xpos " + std::to_wstring(winX_) +
                    L" +set vid_ypos " + std::to_wstring(winY_) + L" +set g_firstLaunch 0";
        }
        if (ctx.flags.mute || ctx.flags.test) args += L" +set snd_volume 0";
        if (ctx.flags.noInputCapture || ctx.flags.test) args += L" +set m_rawinput 0";
        if (!ctx.extraArgs.empty()) args += L" " + ctx.extraArgs;

        auto env = BuildEnvBlock({
            { L"IW4x_INSTALL", ctx.iw4xDir.wstring() },
            { L"BASE_INSTALL", ctx.gameDir.wstring() },
            { L"PATH", ctx.gameDir.wstring() + L";" + GetEnv(L"PATH") },  // bink2w64.dll uit de Steam-map
        });

        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESHOWWINDOW;
        // Test: geminimaliseerd en zonder focus (of zichtbaar zonder focus voor screenshots).
        si.wShowWindow = (WORD)(test ? (ctx.showNoActivate ? SW_SHOWNOACTIVATE : SW_SHOWMINNOACTIVE) : SW_SHOWNORMAL);
        PROCESS_INFORMATION pi{};
        std::wstring exe = (ctx.iw4xDir / L"iw4x.exe").wstring();
        std::wstring cwd = ctx.iw4xDir.wstring();
        std::vector<wchar_t> cmd(args.begin(), args.end());
        cmd.push_back(0);
        log("start (geen injectie): " + ToUtf8(exe) + " | args: " + ToUtf8(args));
        log("env: IW4x_INSTALL=" + ToUtf8(ctx.iw4xDir.wstring()) + " BASE_INSTALL=" + ToUtf8(ctx.gameDir.wstring()) + " | cwd: " + ToUtf8(cwd));
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT,
                            env.data(), cwd.c_str(), &si, &pi)) {
            log("CreateProcess mislukt: " + std::to_string(GetLastError()));
            return false;
        }
        CloseHandle(pi.hThread);
        ctx.pid = pi.dwProcessId;
        std::printf("pid=%lu\n", ctx.pid);
        std::fflush(stdout);
        ctx.pidReported = true;
        log("gestart, pid " + std::to_string(pi.dwProcessId));

        if (ctx.flags.mute || ctx.flags.test) {
            // Ons eigen proces dempt de audiosessie van het spel via de Windows-API (geen injectie)
            // en blijft daarvoor draaien tot het spel stopt.
            unsigned long code = plain::MuteUntilExit(pi.hProcess, pi.dwProcessId, plain::LogFn(log));
            log("spel gestopt, exitcode " + std::to_string(code));
        }
        CloseHandle(pi.hProcess);
        return true;
    }

private:
    fs::path home_;
    std::wstring shortHome_, shortGame_;
    int winX_ = 64, winY_ = 64;
    bool customMode_ = false;
};

}  // namespace

std::unique_ptr<ILoader> CreateIw4xLoader() { return std::make_unique<Iw4xLoader>(); }
std::unique_ptr<ILoader> CreateIw4xPlainLoader() { return std::make_unique<Iw4xPlainLoader>(); }

fs::path DefaultSteamGameDir() {
    wchar_t buf[1024];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS)
        return {};
    std::wstring p = buf;
    for (auto& c : p) if (c == L'/') c = L'\\';
    return fs::path(p) / L"steamapps" / L"common" / L"Call of Duty Modern Warfare 2";
}

}  // namespace mw2
