// Abstracte loader: hoe de mod-DLL in het spel komt. Elke methode is een
// implementatie van ILoader; de launcher kiest er een (--loader).
//  - iw4x:        iw4x.exe (IW4x x64) suspended starten en mw2mod.dll injecteren (standaard)
//  - iw4x-plain:  iw4x.exe gewoon starten, zonder injectie en zonder mw2mod.dll (schrijft via fs_homepath in My Games)
//  - placeholder: logt alleen wat er zou gebeuren (voor smoke-tests zonder game)
#pragma once
#include <filesystem>
#include <memory>
#include <string>

#include "../common/common.h"

namespace mw2 {

struct LoaderContext {
    fs::path gameDir;      // Steam-map van MW2 (vanilla, alleen lezen) -> BASE_INSTALL
    fs::path iw4xDir;      // map met iw4x.exe + iw4x.dll + rawfiles -> IW4x_INSTALL
    fs::path modDir;       // map van de launcher / mod (bevat mw2mod.dll)
    fs::path myGames;      // My Games\Call of Duty Modern Warfare 2
    fs::path logFile;      // launcher.log
    TestFlags flags;
    std::wstring inject = L"apc";  // "apc" (early-bird APC, standaard) of "remote-thread"
    std::wstring extraArgs;        // extra spelargumenten (--game-args)
    unsigned long pid = 0;         // na Launch: pid van het gestarte spel
    bool pidReported = false;      // loader heeft "pid=" al op stdout gezet
    // Alleen iw4x-plain, testmodus: venster en beeldverhouding (--window, --aspect, --custom-aspect, --fov)
    int winW = 0, winH = 0;
    std::string aspect;            // r_aspectRatio: auto | standard | "wide 16:9" | custom
    float customAspect = 0.0f;     // r_customAspectRatio
    float fov = 0.0f;              // cg_fov
    bool showNoActivate = false;   // --show-noactivate: venster zichtbaar maar zonder focus (screenshots)
    bool discord = false;          // --discord: Discord rich presence van IW4x aan (standaard uit)
};

class ILoader {
public:
    virtual ~ILoader() = default;
    virtual const char* Name() const = 0;
    // Controleert of starten mogelijk is (bestanden, versies).
    virtual bool Prepare(LoaderContext& ctx) = 0;
    // Start het spel met de mod.
    virtual bool Launch(LoaderContext& ctx) = 0;
};

std::unique_ptr<ILoader> CreatePlaceholderLoader();
std::unique_ptr<ILoader> CreateIw4xLoader();
std::unique_ptr<ILoader> CreateIw4xPlainLoader();

// Standaard Steam-installatiemap van MW2 (registry SteamPath), of leeg.
fs::path DefaultSteamGameDir();

}  // namespace mw2
