#include "iw4x_plain.h"

#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <vector>

namespace mw2::plain {

DisplayInfo PrimaryDisplay() {
    DisplayInfo d;
    HMONITOR mon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    if (mon && GetMonitorInfoW(mon, &mi)) {
        d.device = mi.szDevice;
        d.width = mi.rcMonitor.right - mi.rcMonitor.left;  // launcher is PerMonitorV2: fysieke pixels
        d.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(d.device.empty() ? nullptr : d.device.c_str(), ENUM_CURRENT_SETTINGS, &dm)) {
        d.width = (int)dm.dmPelsWidth;
        d.height = (int)dm.dmPelsHeight;
        d.hz = (int)dm.dmDisplayFrequency;
    }
    // Alleen voor tests van de standaardwaarden (bv. de 3440x1440 van thuis nabootsen op een 1920x1080-laptop).
    wchar_t sim[32];
    int w = 0, h = 0;
    if (GetEnvironmentVariableW(L"MW2_TEST_MONITOR", sim, 32) && swscanf(sim, L"%dx%d", &w, &h) == 2 && w >= 640 && h >= 480) {
        d.width = w;
        d.height = h;
        d.device = L"(MW2_TEST_MONITOR)";
    }
    return d;
}

bool ModeInAdapterList(const std::wstring& device, int width, int height) {
    if (device.rfind(L"\\\\.\\", 0) != 0) return true;  // gesimuleerd scherm: de eigen resolutie staat altijd in de lijst
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    for (DWORD i = 0; EnumDisplaySettingsW(device.c_str(), i, &dm); ++i)
        if ((int)dm.dmPelsWidth == width && (int)dm.dmPelsHeight == height) return true;
    return false;
}

std::wstring SafeShortPath(const fs::path& p) {
    wchar_t buf[1024];
    DWORD n = GetShortPathNameW(p.c_str(), buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return {};
    std::wstring s(buf, n);
    for (auto& c : s) if (c == L'/') c = L'\\';
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    for (wchar_t c : s)
        if (c == L' ' || c == L'"' || c == L'+' || c == L';' || c == L'\t' || c > 0x7e) return {};
    return s;
}

namespace {

bool WriteText(const fs::path& file, const std::string& text) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    fs::path tmp = file;
    tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << text;
        if (!f) return false;
    }
    return MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

std::string F(const char* fmt, double v) {
    char b[64];
    std::snprintf(b, sizeof b, fmt, v);
    return b;
}

bool IEq(const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) == 0; }

// Een config van het spel: regels "seta <naam> "<waarde>"" (en andere regels, die blijven staan).
struct Cfg {
    std::vector<std::string> lines;

    static Cfg Parse(const std::string& text) {
        Cfg c;
        std::istringstream in(text);
        std::string l;
        while (std::getline(in, l)) {
            if (!l.empty() && l.back() == '\r') l.pop_back();
            c.lines.push_back(l);
        }
        return c;
    }
    // Index van de regel "seta <naam> ..." of -1.
    int Find(const std::string& name) const {
        for (size_t i = 0; i < lines.size(); ++i) {
            std::istringstream in(lines[i]);
            std::string cmd, n;
            in >> cmd >> n;
            if ((IEq(cmd, "seta") || IEq(cmd, "set")) && IEq(n, name)) return (int)i;
        }
        return -1;
    }
    bool Has(const std::string& name) const { return Find(name) >= 0; }
    std::string Get(const std::string& name) const {
        int i = Find(name);
        if (i < 0) return {};
        const std::string& l = lines[i];
        size_t q1 = l.find('"');
        if (q1 == std::string::npos) {  // seta naam waarde (zonder aanhalingstekens)
            std::istringstream in(l);
            std::string a, b, v;
            in >> a >> b >> v;
            return v;
        }
        size_t q2 = l.find('"', q1 + 1);
        return l.substr(q1 + 1, q2 == std::string::npos ? std::string::npos : q2 - q1 - 1);
    }
    void Set(const std::string& name, const std::string& value) {
        std::string l = "seta " + name + " \"" + value + "\"";
        int i = Find(name);
        if (i >= 0) lines[i] = l;
        else lines.push_back(l);
    }
    std::string Text() const {
        std::string s;
        for (auto& l : lines) s += l + "\r\n";
        return s;
    }
};

using Kv = std::map<std::string, std::string>;

Kv ReadKv(const fs::path& file) {
    Kv kv;
    std::istringstream in(ReadAll(file));
    std::string l;
    while (std::getline(in, l)) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        size_t eq = l.find('=');
        if (eq != std::string::npos && l[0] != '#') kv[l.substr(0, eq)] = l.substr(eq + 1);
    }
    return kv;
}

bool WriteKv(const fs::path& file, const Kv& kv) {
    std::string s = "# mw2-launcher (iw4x-plain): beeld automatisch afgestemd op het beeldscherm zolang managed=1.\r\n"
                    "# Verander je het beeld in het spel, dan wordt dat jouw keuze (managed=0).\r\n"
                    "# Terug naar automatisch: zet managed=reset en start opnieuw.\r\n";
    for (auto& [k, v] : kv) s += k + "=" + v + "\r\n";
    return WriteText(file, s);
}

// De beeld-dvars die de launcher beheert. Waarden zoals het spel ze terugschrijft (enum-namen uit iw4x.exe).
const char* const kManaged[] = { "r_displayMode", "r_mode", "r_customMode", "r_aspectRatio" };

Kv DesiredDisplay(const Cfg& cur, const DisplayInfo& d) {
    Kv v;
    v["r_displayMode"] = "windowed (no border)";  // randloos venster: geen wisseling van de beeldschermmodus, alt-tab blijft snel
    v["r_aspectRatio"] = "auto";                  // IW4x: echte breedte/hoogte bij > ± 1,88:1 (Hor+), stock bij 16:9/16:10
    std::string res = std::to_string(d.width) + "x" + std::to_string(d.height);
    if (ModeInAdapterList(d.device, d.width, d.height)) {
        v["r_mode"] = res;
        v["r_customMode"] = "";
    } else {
        // Bijzondere maat (bv. een virtueel scherm): r_mode zou terugvallen op 640x480, r_customMode werkt voor elke BxH.
        // r_mode blijft dan wat het is (en wordt niet bijgehouden in de markering).
        (void)cur;
        v["r_customMode"] = res;
    }
    return v;
}

void ApplyKv(Cfg& c, const Kv& v) {
    for (auto& [k, val] : v) c.Set(k, val);
    c.Set("r_fullscreen", "0");
    c.Set("r_noborder", "1");
    c.Set("vid_xpos", "0");
    c.Set("vid_ypos", "0");
    c.Set("r_monitor", "0");
}

std::string Describe(const Kv& v) {
    std::string s;
    for (auto& [k, val] : v) s += (s.empty() ? "" : ", ") + k + " \"" + val + "\"";
    return s;
}

}  // namespace

bool ApplyDisplayDefaults(const fs::path& home, const fs::path& marker, const DisplayInfo& d, const LogFn& log) {
    fs::path cfgFile = home / L"players" / L"iw4x_config.cfg";
    std::error_code ec;
    std::string where = ToUtf8(d.device) + " " + std::to_string(d.width) + "x" + std::to_string(d.height);
    if (d.width <= 0 || d.height <= 0) {
        log("beeld: beeldscherm onbekend; config blijft zoals hij is");
        return fs::exists(cfgFile, ec);
    }
    if (!fs::exists(cfgFile, ec)) {
        Cfg c;
        c.lines.push_back("// Standaardwaarden van mw2-launcher bij de eerste start, afgestemd op het beeldscherm. Het spel");
        c.lines.push_back("// schrijft dit bestand zelf opnieuw weg; wat je in het menu kiest, blijft daarna bewaard.");
        Kv v = DesiredDisplay(c, d);
        ApplyKv(c, v);
        c.Set("cg_fov", F("%g", kDefaultFov));
        c.Set("cg_fovScale", "1");
        if (!WriteText(cfgFile, c.Text())) { log("config: schrijven mislukt: " + ToUtf8(cfgFile.wstring())); return false; }
        Kv m = v;
        m["managed"] = "1";
        WriteKv(marker, m);
        log("config: eerste start, beeld voor " + where + ": " + Describe(v) + ", cg_fov " + F("%g", kDefaultFov) +
            " -> " + ToUtf8(cfgFile.wstring()));
        return true;
    }
    Kv m = ReadKv(marker);
    const bool reset = m["managed"] == "reset";
    if (m["managed"] != "1" && !reset) {
        log("config: " + ToUtf8(cfgFile.wstring()) + " bestaat al; beeld is de keuze van de speler (niet automatisch)");
        return true;
    }
    Cfg c = Cfg::Parse(ReadAll(cfgFile));
    for (const char* k : kManaged) {
        if (reset || !m.count(k)) continue;
        if (m[k] != c.Get(k)) {
            m["managed"] = "0";
            WriteKv(marker, m);
            log(std::string("beeld: de speler heeft ") + k + " zelf veranderd (\"" + m[k] + "\" -> \"" + c.Get(k) +
                "\"); dat is voortaan zijn keuze (managed=0)");
            return true;
        }
    }
    Kv v = DesiredDisplay(c, d);
    bool same = true;
    for (auto& [k, val] : v) if (c.Get(k) != val) same = false;
    if (same) {
        log("beeld: automatisch, al afgestemd op " + where + " (" + Describe(v) + ")");
        return true;
    }
    ApplyKv(c, v);
    if (!WriteText(cfgFile, c.Text())) { log("config: schrijven mislukt: " + ToUtf8(cfgFile.wstring())); return false; }
    v["managed"] = "1";
    WriteKv(marker, v);
    v.erase("managed");
    log("beeld: ander beeldscherm (" + where + "), opnieuw afgestemd: " + Describe(v));
    return true;
}

bool WriteTestConfig(const fs::path& home, const TestConfig& t, const LogFn& log) {
    fs::path cfg = home / L"players" / L"iw4x_config.cfg";
    std::string res = std::to_string(t.width) + "x" + std::to_string(t.height);
    std::ostringstream o;
    o << "// Testconfig van mw2-launcher (--test): venster, geen geluid. Wordt bij elke testrun overschreven.\r\n"
         "seta r_displayMode \"windowed\"\r\n"
         "seta r_fullscreen \"0\"\r\n"
         "seta r_noborder \"0\"\r\n"
      << "seta r_mode \"" << (t.customMode ? std::string("640x480") : res) << "\"\r\n"
      << "seta r_customMode \"" << (t.customMode ? res : std::string()) << "\"\r\n"
      << "seta vid_xpos \"" << t.x << "\"\r\n"
      << "seta vid_ypos \"" << t.y << "\"\r\n"
      << "seta r_aspectRatio \"" << t.aspect << "\"\r\n";
    if (t.customAspect > 0.0f) o << "seta r_customAspectRatio \"" << F("%.4f", t.customAspect) << "\"\r\n";
    o << "seta cg_fov \"" << F("%g", t.fov) << "\"\r\n"
         "seta cg_fovScale \"1\"\r\n"
         "seta snd_volume \"0\"\r\n"
         "seta snd_enable2D \"0\"\r\n"
         "seta snd_enable3D \"0\"\r\n"
         "seta snd_enableStream \"0\"\r\n"
         "seta m_rawinput \"0\"\r\n"
         "seta g_firstLaunch \"0\"\r\n";
    if (!WriteText(cfg, o.str())) {
        log("testconfig: schrijven mislukt: " + ToUtf8(cfg.wstring()));
        return false;
    }
    log("testconfig: " + ToUtf8(cfg.wstring()) + " (venster " + res + (t.customMode ? " via r_customMode" : "") +
        ", r_aspectRatio " + t.aspect + ", cg_fov " + F("%g", t.fov) + ", geluid uit)");
    return true;
}

bool SyncConfigForReading(const fs::path& home, const LogFn& log) {
    fs::path src = home / L"players" / L"iw4x_config.cfg", dst = home / L"userraw" / L"iw4x_config.cfg";
    std::error_code ec;
    if (!fs::exists(src, ec)) { log("config: " + ToUtf8(src.wstring()) + " ontbreekt; niets te kopieren"); return true; }
    fs::create_directories(dst.parent_path(), ec);
    std::string text = ReadAll(src);
    if (!WriteText(dst, text)) { log("config: kopie naar " + ToUtf8(dst.wstring()) + " mislukt"); return false; }
    log("config: players\\iw4x_config.cfg -> userraw\\iw4x_config.cfg (" + std::to_string(text.size()) +
        " bytes; daar leest IW4x x64 hem bij het starten)");
    return true;
}

bool SetDiscordIpc(const fs::path& iw4xDll, bool enabled, const LogFn& log) {
    std::string bytes = ReadAll(iw4xDll);
    if (bytes.empty()) { log("discord: " + ToUtf8(iw4xDll.wstring()) + " niet te lezen"); return false; }
    auto u16 = [](const char* s) { std::string r; for (; *s; ++s) { r += *s; r += '\0'; } return r; };
    const std::string on = u16("\\\\?\\pipe\\discord-ipc-0"), off = u16("\\\\?\\pipe\\discord-off-0");
    auto count = [&](const std::string& pat, size_t& at) {
        int n = 0;
        for (size_t p = bytes.find(pat); p != std::string::npos; p = bytes.find(pat, p + 1)) { at = p; ++n; }
        return n;
    };
    size_t atOn = 0, atOff = 0;
    int nOn = count(on, atOn), nOff = count(off, atOff);
    if (nOn + nOff != 1) {
        log("discord: pijpnaam " + std::to_string(nOn) + "x/" + std::to_string(nOff) +
            "x gevonden in iw4x.dll (verwacht precies 1); niets veranderd. Andere IW4x-versie? Discord-status blijft zoals IW4x hem doet");
        return false;
    }
    if ((enabled && nOn) || (!enabled && nOff)) {
        log(std::string("discord: rich presence staat al ") + (enabled ? "aan" : "uit") + " in iw4x.dll");
        return true;
    }
    size_t at = enabled ? atOff : atOn;
    bytes.replace(at, on.size(), enabled ? on : off);
    fs::path tmp = iw4xDll;
    tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { log("discord: kan " + ToUtf8(tmp.wstring()) + " niet schrijven"); return false; }
        f.write(bytes.data(), (std::streamsize)bytes.size());
        if (!f) { log("discord: schrijven mislukt"); return false; }
    }
    if (!MoveFileExW(tmp.c_str(), iw4xDll.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        log("discord: vervangen van iw4x.dll mislukt (fout " + std::to_string(GetLastError()) + "; draait het spel nog?)");
        std::error_code ec;
        fs::remove(tmp, ec);
        return false;
    }
    log(std::string("discord: rich presence ") + (enabled ? "AAN (pijpnaam hersteld)" : "UIT (pijpnaam discord-ipc -> discord-off)") +
        " in " + ToUtf8(iw4xDll.wstring()));
    return true;
}

int MuteProcessSessions(unsigned long pid) {
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int muted = 0;
    bool fail = false;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en))) {
        fail = true;
    } else {
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
            UINT nd = 0;
            col->GetCount(&nd);
            for (UINT i = 0; i < nd; ++i) {
                IMMDevice* dev = nullptr;
                if (FAILED(col->Item(i, &dev))) continue;
                IAudioSessionManager2* mgr = nullptr;
                if (SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**)&mgr))) {
                    IAudioSessionEnumerator* se = nullptr;
                    if (SUCCEEDED(mgr->GetSessionEnumerator(&se))) {
                        int ns = 0;
                        se->GetCount(&ns);
                        for (int k = 0; k < ns; ++k) {
                            IAudioSessionControl* c = nullptr;
                            if (FAILED(se->GetSession(k, &c))) continue;
                            IAudioSessionControl2* c2 = nullptr;
                            if (SUCCEEDED(c->QueryInterface(__uuidof(IAudioSessionControl2), (void**)&c2))) {
                                DWORD sp = 0;
                                if (SUCCEEDED(c2->GetProcessId(&sp)) && sp == pid) {
                                    ISimpleAudioVolume* vol = nullptr;
                                    if (SUCCEEDED(c->QueryInterface(__uuidof(ISimpleAudioVolume), (void**)&vol))) {
                                        BOOL m = FALSE;
                                        vol->GetMute(&m);
                                        if (!m) vol->SetMute(TRUE, nullptr);
                                        ++muted;
                                        vol->Release();
                                    }
                                }
                                c2->Release();
                            }
                            c->Release();
                        }
                        se->Release();
                    }
                    mgr->Release();
                }
                dev->Release();
            }
            col->Release();
        }
        en->Release();
    }
    if (SUCCEEDED(hrInit)) CoUninitialize();
    return fail ? -1 : muted;
}

unsigned long MuteUntilExit(void* process, unsigned long pid, const LogFn& log) {
    int last = 0;
    for (;;) {
        int n = MuteProcessSessions(pid);
        if (n < 0) { log("dempen: audio-API niet beschikbaar"); break; }
        if (n != last) { log("dempen: " + std::to_string(n) + " audiosessie(s) van pid " + std::to_string(pid) + " gedempt"); last = n; }
        if (WaitForSingleObject((HANDLE)process, 250) == WAIT_OBJECT_0) break;
    }
    WaitForSingleObject((HANDLE)process, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess((HANDLE)process, &code);
    return code;
}

}  // namespace mw2::plain
