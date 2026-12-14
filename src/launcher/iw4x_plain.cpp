#include "iw4x_plain.h"

#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>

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
    return d;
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

}  // namespace

bool WriteFirstRunConfig(const fs::path& home, const DisplayInfo& d, const LogFn& log) {
    fs::path cfg = home / L"players" / L"iw4x_config.cfg";
    std::error_code ec;
    if (fs::exists(cfg, ec)) {
        log("config: " + ToUtf8(cfg.wstring()) + " bestaat al; keuzes van de speler blijven staan");
        return true;
    }
    std::ostringstream o;
    o << "// Standaardwaarden van mw2-launcher bij de eerste start. Het spel schrijft dit bestand\r\n"
         "// zelf opnieuw weg; wat je in het menu kiest, blijft daarna bewaard.\r\n";
    // Randloos venster op de eigen resolutie: geen wisseling van de beeldschermmodus.
    o << "seta r_displayMode \"windowed (no border)\"\r\n"
         "seta r_fullscreen \"0\"\r\n"
         "seta r_noborder \"1\"\r\n";
    if (d.width > 0 && d.height > 0)
        o << "seta r_mode \"" << d.width << "x" << d.height << "\"\r\n";
    o << "seta vid_xpos \"0\"\r\n"
         "seta vid_ypos \"0\"\r\n";
    // IW4x' "auto" meet het venster en geeft ultrawide (21:9, 32:9) de echte verhouding (Hor+).
    o << "seta r_aspectRatio \"auto\"\r\n";
    // cg_fov 65 is de console-standaard; 80 is een gangbare pc-waarde (IW4x staat tot 160 toe).
    o << "seta cg_fov \"80\"\r\n"
         "seta cg_fovScale \"1\"\r\n";
    if (!WriteText(cfg, o.str())) {
        log("config: schrijven mislukt: " + ToUtf8(cfg.wstring()));
        return false;
    }
    log("config: eerste start, standaardwaarden geschreven naar " + ToUtf8(cfg.wstring()) + " (randloos " +
        std::to_string(d.width) + "x" + std::to_string(d.height) + ", r_aspectRatio auto, cg_fov 80)");
    return true;
}

bool WriteTestConfig(const fs::path& home, const TestConfig& t, const LogFn& log) {
    fs::path cfg = home / L"players" / L"iw4x_config.cfg";
    std::ostringstream o;
    o << "// Testconfig van mw2-launcher (--test): venster, geen geluid. Wordt bij elke testrun overschreven.\r\n"
         "seta r_displayMode \"windowed\"\r\n"
         "seta r_fullscreen \"0\"\r\n"
         "seta r_noborder \"0\"\r\n"
      << "seta r_mode \"" << t.width << "x" << t.height << "\"\r\n"
      << "seta vid_xpos \"" << t.x << "\"\r\n"
      << "seta vid_ypos \"" << t.y << "\"\r\n"
      << "seta r_aspectRatio \"" << t.aspect << "\"\r\n";
    if (t.customAspect > 0.0f) o << "seta r_customAspectRatio \"" << F("%.4f", t.customAspect) << "\"\r\n";
    o << "seta cg_fov \"" << F("%.1f", t.fov) << "\"\r\n"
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
    log("testconfig: " + ToUtf8(cfg.wstring()) + " (venster " + std::to_string(t.width) + "x" + std::to_string(t.height) +
        ", r_aspectRatio " + t.aspect + ", cg_fov " + F("%.1f", t.fov) + ", geluid uit)");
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
