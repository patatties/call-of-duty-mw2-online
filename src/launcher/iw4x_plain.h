// Hulpmiddelen voor de IW4x-loader zonder injectie (--loader iw4x-plain):
//  - eigen fs_homepath in My Games (8.3-pad, want IW4x haalt aanhalingstekens uit de opdrachtregel)
//  - players\iw4x_config.cfg (IW4x leest en schrijft dit i.p.v. config_mp.cfg, CLIENT_CONFIG): beeld afgestemd op
//    het beeldscherm waarop het spel opent (ook na een monitorwissel, zolang de speler niets zelf koos), en een aparte testconfig
//  - Discord rich presence uit (iw4x.dll heeft er geen dvar of vlag voor; zie SetDiscordIpc)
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

// Resolutie (fysieke pixels) en verversingsfrequentie van het primaire beeldscherm. Daarop opent het spel:
// r_monitor 0 = D3DADAPTER_DEFAULT = het primaire scherm. Voor tests: MW2_TEST_MONITOR=BxH simuleert een maat.
DisplayInfo PrimaryDisplay();

// Staat BxH in de modelijst van de adapter (EnumDisplaySettings)? Alleen die modi accepteert r_mode;
// voor andere maten is r_customMode nodig.
bool ModeInAdapterList(const std::wstring& device, int width, int height);

// 8.3-pad zonder spaties, aanhalingstekens of '+'/';' (veilig voor "+set <dvar> <pad>"). Leeg als dat niet lukt.
std::wstring SafeShortPath(const fs::path& p);

// Standaard-FOV. IW4 rekent cg_fov als horizontale FOV op 4:3 en verbreedt hem op bredere schermen (Hor+):
// 80 geeft ± 96 graden horizontaal op 16:9 en ± 113 op 21:9 (3440x1440), met dezelfde verticale FOV.
constexpr float kDefaultFov = 80.0f;

// Beeld voor de gewone start, in <home>\players\iw4x_config.cfg:
//  - bestaat de config nog niet (eerste start): randloos venster op de eigen resolutie van het beeldscherm,
//    r_aspectRatio auto (IW4x: echte verhouding, Hor+, ook 21:9/32:9), cg_fov kDefaultFov;
//  - staat de markering 'managed' (marker = My Games\config\iw4x-display.cfg) en heeft de speler het beeld
//    niet zelf veranderd, dan wordt het opnieuw afgestemd op het huidige beeldscherm (bv. de ultrawide thuis);
//  - heeft de speler het in het spel veranderd, dan blijft zijn keuze staan (managed=0).
// Geeft true als de config er daarna is.
bool ApplyDisplayDefaults(const fs::path& home, const fs::path& marker, const DisplayInfo& d, const LogFn& log);

struct TestConfig {
    int width = 1280, height = 720;  // vensterafmeting
    bool customMode = false;         // maat staat niet in de adapterlijst: r_customMode i.p.v. r_mode
    int x = 64, y = 64;              // vensterpositie
    std::string aspect = "auto";     // r_aspectRatio
    float customAspect = 0.0f;       // r_customAspectRatio (alleen bij aspect "custom")
    float fov = kDefaultFov;         // cg_fov
};
// Schrijft (overschrijft) de config voor een testrun: venster, geen geluid, geen first-launch-gedrag.
bool WriteTestConfig(const fs::path& home, const TestConfig& t, const LogFn& log);

// IW4x x64 (r5550) schrijft zijn config naar <fs_homepath>\players\iw4x_config.cfg, maar leest hem bij het
// starten via het zoekpad, en daarin staat players\ niet: wel <fs_homepath>\userraw\ (getest met canary-configs,
// zie work\notes\iw4x-plain.md). Zonder hulp leest het spel dus nooit wat het zelf bewaarde (cg_fov viel terug
// naar 65, net als elke andere instelling). Daarom zet de launcher vÃ³Ã³r elke start een kopie van
// players\iw4x_config.cfg in userraw\iw4x_config.cfg. Geeft false als kopiÃ«ren mislukt.
bool SyncConfigForReading(const fs::path& home, const LogFn& log);

// Discord rich presence aan/uit in iw4x.dll. IW4x (r5550) heeft er geen dvar of opdrachtregelvlag voor:
// Components::Discord start altijd (behalve op een dedicated server) en publiceert ook het serveradres
// als 'join secret'. Uit = de pijpnaam "\\?\pipe\discord-ipc-N" in de .rdata van iw4x.dll (UTF-16, komt
// precies één keer voor) wordt "discord-off-N": discord-rpc vindt de Discord-client dan nooit (geen verbinding,
// geen presence). Aan = terugzetten. Geen injectie of hook; alleen dit ene stukje data in ons eigen
// IW4x-exemplaar, nooit in de Steam-map. Geeft false als het patroon niet (eenduidig) gevonden wordt of
// schrijven mislukt; het spel start dan gewoon.
bool SetDiscordIpc(const fs::path& iw4xDll, bool enabled, const LogFn& log);

// Dempt alle audiosessies van proces 'pid' (op alle actieve afspeelapparaten). Geeft het aantal
// sessies dat nu gedempt is terug, of -1 bij een fout.
int MuteProcessSessions(unsigned long pid);

// Blijft dempen zolang het proces leeft (nieuwe sessies komen pas als het spel zijn geluid start).
// Geeft de exitcode van het proces terug.
unsigned long MuteUntilExit(void* process, unsigned long pid, const LogFn& log);

}  // namespace mw2::plain
