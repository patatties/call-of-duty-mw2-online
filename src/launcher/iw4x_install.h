// Zet de gepinde IW4x-versie klaar in My Games\...\cache\iw4x. De pin (iw4x-pin.txt, in de root van het mod-pakket)
// noemt de assets van de officiële releases (github.com/iw4x) en elk bestand daarna, steeds met grootte en SHA-256.
// Het manifest (cache\iw4x.manifest) heeft hetzelfde formaat als dat van de repack-stub: beide delen deze map.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../common/common.h"

namespace mw2::iw4x {

using LogFn = std::function<void(const std::string&)>;

struct PinAsset { std::string repo, tag, name, kind; uint64_t size = 0; std::string sha256; };
struct PinFile { std::string sha256; uint64_t size = 0; std::string rel; };
struct Pin {
    std::string version;
    std::vector<PinAsset> assets;
    std::vector<std::string> skips;
    std::vector<PinFile> files;
    bool Parse(const std::string& text, std::string& err);
    std::string Id() const;  // inhouds-id, gelijk aan die van de repack
    bool Skipped(const std::string& rel) const;
};

struct Result {
    bool ok = false;          // er staat een bruikbare IW4x-set
    std::string version;
    std::wstring message;     // bij !ok: melding voor de speler
};

// Zorgt dat de set van de pin klaarstaat: al goed -> niets doen; anders nakijken en alleen downloaden wat nodig is.
// Lukt dat niet en staat er nog een bruikbare set, dan blijft die in gebruik.
//  mayInstall: false bij --no-update (nooit downloaden);  mayUpdate: false bij 'updates uitstellen' (een ontbrekende
//  set wordt dan wel gedownload, een andere versie niet).
Result Ensure(const fs::path& pinFile, const fs::path& myGames, bool mayInstall, bool mayUpdate, const LogFn& log);

// Na het omzetten van de Discord-pijpnaam in iw4x.dll: grootte/tijd in het manifest bijwerken.
void RefreshManifestEntry(const fs::path& myGames, const std::string& rel);

}  // namespace mw2::iw4x
