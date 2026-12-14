// Hulpmiddelen voor de IW4x-loader zonder injectie (--loader iw4x-plain):
//  - eigen fs_homepath in My Games (8.3-pad, want IW4x haalt aanhalingstekens uit de opdrachtregel)
//  - players\iw4x_config.cfg (IW4x leest en schrijft dit i.p.v. config_mp.cfg, CLIENT_CONFIG) met standaardwaarden bij de eerste start, en een aparte testconfig
//  - het geluid van het spel dempen via de Windows-audiosessie-API (vanuit de launcher, geen injectie)
#pragma once
#include <functional>
#include <string>

#include "../common/common.h"

namespace mw2::plain {

using LogFn = std::function<void(const std::string&)>;

struct DisplayInfo {
    int width = 0, height = 0, hz = 0;
    std::wstring device;  // bv. \\.\DISPLAY1
};

// Resolutie (fysieke pixels) en verversingsfrequentie van het primaire beeldscherm.
DisplayInfo PrimaryDisplay();

// 8.3-pad zonder spaties, aanhalingstekens of '+'/';' (veilig voor "+set <dvar> <pad>"). Leeg als dat niet lukt.
std::wstring SafeShortPath(const fs::path& p);

// Schrijft <home>\players\iw4x_config.cfg met onze standaardwaarden, alleen als dat bestand nog niet bestaat
// (de speler heeft dan nog niets gekozen). Geeft true als het bestand er daarna is.
bool WriteFirstRunConfig(const fs::path& home, const DisplayInfo& d, const LogFn& log);

struct TestConfig {
    int width = 1280, height = 720;  // vensterafmeting (r_mode)
    int x = 64, y = 64;              // vensterpositie
    std::string aspect = "auto";     // r_aspectRatio
    float customAspect = 0.0f;       // r_customAspectRatio (alleen bij aspect "custom")
    float fov = 80.0f;               // cg_fov
};
// Schrijft (overschrijft) de config voor een testrun: venster, geen geluid, geen first-launch-gedrag.
bool WriteTestConfig(const fs::path& home, const TestConfig& t, const LogFn& log);

// Dempt alle audiosessies van proces 'pid' (op alle actieve afspeelapparaten). Geeft het aantal
// sessies dat nu gedempt is terug, of -1 bij een fout.
int MuteProcessSessions(unsigned long pid);

// Blijft dempen zolang het proces leeft (nieuwe sessies komen pas als het spel zijn geluid start).
// Geeft de exitcode van het proces terug.
unsigned long MuteUntilExit(void* process, unsigned long pid, const LogFn& log);

}  // namespace mw2::plain
