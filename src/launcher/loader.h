// Abstracte loader: hoe de mod-DLL in het spel komt staat bewust nog open
// (bv. proxy-DLL, injectie of een IW4x-achtige aanpak). Elke methode is een
// implementatie van ILoader; de launcher kiest er een.
#pragma once
#include <filesystem>
#include <memory>
#include <string>

#include "../common/common.h"

namespace mw2 {

struct LoaderContext {
    fs::path gameDir;      // map met iw4mp.exe (vanilla, alleen lezen)
    fs::path modDir;       // map van de launcher / mod
    fs::path myGames;      // My Games\Call of Duty Modern Warfare 2
    fs::path logFile;      // launcher.log
    TestFlags flags;
};

class ILoader {
public:
    virtual ~ILoader() = default;
    virtual const char* Name() const = 0;
    // Controleert of starten mogelijk is (bestanden, versies).
    virtual bool Prepare(const LoaderContext& ctx) = 0;
    // Start het spel met de mod. Nog niet in gebruik: placeholders loggen alleen.
    virtual bool Launch(const LoaderContext& ctx) = 0;
};

std::unique_ptr<ILoader> CreatePlaceholderLoader();

}  // namespace mw2
