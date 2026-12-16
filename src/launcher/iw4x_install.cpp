#include "iw4x_install.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <thread>

#include "../common/updater.h"

namespace mw2::iw4x {
namespace {

struct Entry { std::string sha; uint64_t size = 0, mtime = 0; };
using Manifest = std::map<std::string, Entry>;

std::string Lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a'); return s; }
uint64_t Num(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 10); }
std::wstring W(const std::string& s) { return mw2upd::WidenU(s); }
std::vector<std::string> Tabs(const std::string& l) {
    std::vector<std::string> v; size_t a = 0, b;
    while ((b = l.find('\t', a)) != std::string::npos) { v.push_back(l.substr(a, b - a)); a = b + 1; }
    v.push_back(l.substr(a));
    return v;
}

fs::path Dir(const fs::path& my) { return my / L"cache" / L"iw4x"; }
fs::path ManifestPath(const fs::path& my) { return my / L"cache" / L"iw4x.manifest"; }

bool Stat(const fs::path& p, uint64_t& size, uint64_t& mtime) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    mtime = ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return true;
}

Manifest Load(const fs::path& p, std::string* pin = nullptr) {
    Manifest m; std::ifstream f(p, std::ios::binary); std::string l;
    while (std::getline(f, l)) {
        auto c = Tabs(l);
        if (c.size() == 5 && c[0] == "f") m[c[4]] = {c[1], Num(c[2]), Num(c[3])};
        else if (pin && c.size() == 2 && c[0] == "pin") *pin = c[1];
    }
    return m;
}
bool Save(const fs::path& p, const Manifest& m, const std::string& pin) {
    std::ostringstream o;
    o << "# repack-cache-manifest v1\n";
    if (!pin.empty()) o << "pin\t" << pin << "\n";
    for (auto& [k, e] : m) o << "f\t" << e.sha << "\t" << e.size << "\t" << e.mtime << "\t" << k << "\n";
    return mw2upd::WriteFileAtomic(p, o.str());
}

bool QuickCheck(const fs::path& dir, const Manifest& m) {
    if (!m.count("iw4x.exe")) return false;
    for (auto& [rel, e] : m) {
        uint64_t s = 0, t = 0;
        if (!Stat(dir / W(rel), s, t) || s != e.size || t != e.mtime) return false;
    }
    return true;
}

// Genoeg om te starten (zelfde controle als de loader).
bool Usable(const fs::path& dir) {
    std::error_code ec;
    return fs::exists(dir / L"iw4x.exe", ec) && fs::exists(dir / L"iw4x.dll", ec) && fs::exists(dir / L"iw4x", ec);
}

// Klopt een geinstalleerd bestand met de pin? iw4x.dll ook als alleen onze Discord-omzetting erin zit
// ("discord-off-" i.p.v. "discord-ipc-", UTF-16; zie plain::SetDiscordIpc).
bool Matches(const fs::path& p, const PinFile& f) {
    uint64_t s = 0, t = 0;
    if (!Stat(p, s, t) || s != f.size) return false;
    if (mw2upd::Sha256File(p) == f.sha256) return true;
    if (Lower(f.rel) != "iw4x.dll") return false;
    std::string d = mw2upd::ReadFileAll(p);
    auto u16 = [](const char* a) { std::string r; for (; *a; ++a) { r += *a; r += '\0'; } return r; };
    const std::string off = u16("discord-off-"), ipc = u16("discord-ipc-");
    size_t at = d.find(off);
    if (at == std::string::npos) return false;
    d.replace(at, off.size(), ipc);
    return mw2upd::Sha256Hex(d) == f.sha256;
}

// Pakt alleen de bestanden uit 'want' uit, entry voor entry (release.zip is ± 830 MB). Pad, grootte en CRC-32 gecontroleerd.
bool Extract(const fs::path& zip, const fs::path& dest, const Pin& pin, const std::set<std::string>& want, std::string& err) {
    std::ifstream f(zip, std::ios::binary);
    std::error_code ec;
    const uint64_t size = fs::file_size(zip, ec);
    if (!f || ec || size < 22) { err = "zip niet leesbaar"; return false; }
    auto readAt = [&](uint64_t off, std::string& b, size_t n) {
        b.assign(n, '\0');
        f.clear(); f.seekg((std::streamoff)off);
        return n == 0 || (bool)f.read(b.data(), (std::streamsize)n);
    };
    using mw2upd::Rd16; using mw2upd::Rd32;
    const size_t tailN = (size_t)std::min<uint64_t>(size, 22 + 65535);
    std::string tail, cd;
    if (!readAt(size - tailN, tail, tailN)) { err = "zip: einde niet leesbaar"; return false; }
    size_t e = std::string::npos;
    for (size_t i = tail.size() - 21; i-- > 0;) if (Rd32(tail, i) == 0x06054b50) { e = i; break; }
    if (e == std::string::npos) { err = "zip: geen geldig einde"; return false; }
    const unsigned count = Rd16(tail, e + 10);
    const uint32_t cdSize = Rd32(tail, e + 12), cdOff = Rd32(tail, e + 16);
    if (count == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOff == 0xFFFFFFFFu) { err = "zip64 wordt niet ondersteund"; return false; }
    if ((uint64_t)cdOff + cdSize > size || !readAt(cdOff, cd, cdSize)) { err = "zip beschadigd (centrale map)"; return false; }
    size_t p = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (p + 46 > cd.size() || Rd32(cd, p) != 0x02014b50) { err = "zip beschadigd (centrale map)"; return false; }
        const unsigned flags = Rd16(cd, p + 8), method = Rd16(cd, p + 10), nl = Rd16(cd, p + 28), xl = Rd16(cd, p + 30), cl = Rd16(cd, p + 32);
        const uint32_t crc = Rd32(cd, p + 16), csize = Rd32(cd, p + 20), usize = Rd32(cd, p + 24), lo = Rd32(cd, p + 42);
        if (p + 46 + nl + xl + cl > cd.size()) { err = "zip beschadigd (naam)"; return false; }
        const std::string name = cd.substr(p + 46, nl);
        p += 46 + nl + xl + cl;
        if (!name.empty() && (name.back() == '/' || name.back() == '\\')) continue;
        const std::string rel = mw2upd::SafeRelPath(name);
        if (rel.empty()) { err = "onveilig pad in zip: " + name; return false; }
        if (pin.Skipped(rel) || !want.count(Lower(rel))) continue;
        if ((flags & 1) || csize == 0xFFFFFFFFu || usize == 0xFFFFFFFFu) { err = "niet-ondersteunde zip-entry: " + name; return false; }
        std::string lh, comp, out;
        if (!readAt(lo, lh, 30) || Rd32(lh, 0) != 0x04034b50) { err = "zip beschadigd: " + name; return false; }
        const uint64_t data = (uint64_t)lo + 30 + Rd16(lh, 26) + Rd16(lh, 28);
        if (data + csize > size || !readAt(data, comp, csize)) { err = "zip beschadigd (data): " + name; return false; }
        if (method == 0 && csize == usize) out.swap(comp);
        else {
            std::string ie;
            if (method != 8 || !mw2upd::Inflate((const uint8_t*)comp.data(), comp.size(), usize, out, ie)) { err = "uitpakken mislukt: " + name; return false; }
        }
        if (out.size() != usize || mw2upd::Crc32(out.data(), out.size()) != crc) { err = "CRC-32 klopt niet: " + name; return false; }
        if (!mw2upd::WriteFileAtomic(dest / W(rel), out)) { err = "schrijven mislukt: " + rel; return false; }
    }
    return true;
}

// Alleen de officiële iw4x-releases; voor tests vervangt MW2_UPDATE_API de basis.
std::string Url(const PinAsset& a) {
    std::string base = mw2upd::GetEnvA(mw2upd::kEnvApi);
    while (!base.empty() && base.back() == '/') base.pop_back();
    if (base.empty()) base = "https://github.com";
    return base + "/" + a.repo + "/releases/download/" + a.tag + "/" + a.name;
}

// Voortgang in het consolevenster, afgelezen aan het groeiende .part-bestand.
class Progress {
public:
    Progress(fs::path part, std::string name, uint64_t total) : t_([this, part, name, total] {
        DWORD mode = 0;
        if (!GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode)) return;
        while (!stop_) {
            std::error_code ec; uint64_t n = fs::file_size(part, ec); if (ec) n = 0;
            std::printf("\r  %s: %llu van %llu MB (%d%%)   ", name.c_str(), n >> 20, total >> 20, (int)(n * 100 / total));
            std::fflush(stdout);
            for (int i = 0; i < 5 && !stop_; ++i) Sleep(100);
        }
        std::printf("\r  %s: klaar                              \n", name.c_str());
    }) {}
    ~Progress() { stop_ = true; t_.join(); }
private:
    std::atomic<bool> stop_{false};
    std::thread t_;
};

enum class Fail { None, Net, Bad, Disk, Place };

Fail Install(const Pin& pin, const std::vector<const PinFile*>& bad, const fs::path& my, std::string& err, const LogFn& log) {
    std::error_code ec;
    std::set<std::string> want;
    uint64_t need = 100ull << 20;
    for (auto* f : bad) { want.insert(Lower(f->rel)); need += f->size; }
    // Losse assets overschrijven een gelijknamig bestand uit de zip; de zip is alleen nodig voor de rest.
    std::set<std::string> loose, rest = want;
    for (auto& a : pin.assets) if (a.kind == "file") { loose.insert(Lower(a.name)); rest.erase(Lower(a.name)); }
    std::vector<const PinAsset*> get;
    for (auto& a : pin.assets)
        if (a.kind == "file" ? want.count(Lower(a.name)) > 0 : !rest.empty()) { get.push_back(&a); need += a.size; }

    const fs::path work = mw2upd::UpdateCacheDir(my) / W("iw4x-" + pin.Id().substr(0, 16)), stage = work / L"files";
    fs::remove_all(work, ec);
    fs::create_directories(stage, ec);
    if (ec) { err = "kan " + mw2upd::P8(stage) + " niet aanmaken"; return Fail::Disk; }
    struct Cleanup { fs::path d; ~Cleanup() { std::error_code e; fs::remove_all(d, e); } } cleanup{work};
    ULARGE_INTEGER freeBytes{};
    if (GetDiskFreeSpaceExW(work.c_str(), &freeBytes, nullptr, nullptr) && freeBytes.QuadPart < need) {
        err = "te weinig schijfruimte: " + std::to_string(need >> 20) + " MB nodig, " + std::to_string(freeBytes.QuadPart >> 20) + " MB vrij";
        return Fail::Disk;
    }

    uint64_t total = 0;
    for (auto* a : get) total += a->size;
    std::printf("IW4x %s downloaden van github.com/iw4x (%llu MB, eenmalig)...\n", pin.version.c_str(), (total + (1 << 20) - 1) >> 20);
    for (auto* a : get) {
        const std::string url = Url(*a);
        const fs::path part = work / W(a->name + ".part");
        log("download " + url + " (" + std::to_string(a->size) + " bytes)");
        mw2upd::HttpResult r;
        { Progress pr(part, a->name, a->size); r = mw2upd::HttpGet(url, 30000, a->size, &part, "application/octet-stream"); }
        if (r.ioError) { err = a->name + ": schrijven mislukt"; return Fail::Disk; }
        if (r.tooBig) { err = a->name + " is groter dan de pin"; return Fail::Bad; }
        if (!r.netOk || r.status != 200) {
            err = a->name + ": HTTP " + std::to_string(r.status) + ", fout " + std::to_string(r.winErr);
            return Fail::Net;
        }
        const std::string sha = mw2upd::Sha256File(part);
        if (fs::file_size(part, ec) != a->size || sha != a->sha256) {
            err = a->name + ": SHA-256/grootte klopt niet (verwacht " + a->sha256.substr(0, 16) + ", kreeg " + sha.substr(0, 16) + ")";
            return Fail::Bad;
        }
        log(a->name + " OK (SHA-256 klopt)");
        if (a->kind == "zip") {
            std::puts("  uitpakken...");
            if (!Extract(part, stage, pin, rest, err)) return Fail::Bad;
            fs::remove(part, ec);
        } else if (!MoveFileExW(part.c_str(), (stage / W(a->name)).c_str(), MOVEFILE_REPLACE_EXISTING)) {
            err = a->name + ": verplaatsen mislukt"; return Fail::Disk;
        }
    }
    for (auto* f : bad)
        if (!Matches(stage / W(f->rel), *f)) { err = "bestand klopt niet met de pin: " + f->rel; return Fail::Bad; }

    const fs::path dir = Dir(my), mp = ManifestPath(my);
    const Manifest old = Load(mp);
    Save(mp, old, "");  // tijdens het plaatsen is de set niet geldig; een afgebroken installatie wordt zo hersteld
    for (auto* f : bad) {
        const fs::path dst = dir / W(f->rel);
        fs::create_directories(dst.parent_path(), ec);
        if (!MoveFileExW((stage / W(f->rel)).c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            err = "plaatsen mislukt (fout " + std::to_string(GetLastError()) + "): " + f->rel;
            return Fail::Place;
        }
    }
    return Fail::None;
}

// Alles staat goed: verouderde beheerde bestanden weg en het manifest schrijven.
void Finish(const Pin& pin, const fs::path& my, const LogFn& log) {
    const fs::path dir = Dir(my), mp = ManifestPath(my);
    std::set<std::string> keep;
    for (auto& f : pin.files) keep.insert(Lower(f.rel));
    for (auto& [rel, e] : Load(mp)) {
        if (keep.count(Lower(rel)) || mw2upd::SafeRelPath(rel) != rel) continue;
        if (DeleteFileW((dir / W(rel)).c_str())) log("verouderd bestand verwijderd: " + rel);
    }
    Manifest m;
    for (auto& f : pin.files) { Entry e; e.sha = f.sha256; Stat(dir / W(f.rel), e.size, e.mtime); m[f.rel] = e; }
    Save(mp, m, pin.Id());
}

}  // namespace

bool Pin::Parse(const std::string& text, std::string& err) {
    auto safeName = [](const std::string& s) {
        return !s.empty() && s.size() <= 200 && s.find("..") == std::string::npos && s != "." &&
               std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '.' || c == '-' || c == '_' || c == '+'; });
    };
    std::istringstream in(text);
    std::string l;
    while (std::getline(in, l)) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.empty() || l[0] == '#') continue;
        auto c = Tabs(l);
        if (c[0] == "version" && c.size() == 2) version = c[1];
        else if (c[0] == "skip" && c.size() == 2 && !c[1].empty()) skips.push_back(Lower(c[1]));
        else if (c[0] == "asset" && c.size() == 7) {
            PinAsset a{c[1], c[2], c[3], c[4], Num(c[5]), Lower(c[6])};
            if ((a.repo != "iw4x/iw4x-client" && a.repo != "iw4x/iw4x-rawfiles") || !safeName(a.tag) || !safeName(a.name) ||
                (a.kind != "file" && a.kind != "zip") || !a.size || a.sha256.size() != 64) { err = "ongeldige asset-regel: " + l; return false; }
            assets.push_back(a);
        } else if (c[0] == "file" && c.size() == 4) {
            PinFile f{Lower(c[2]), Num(c[1]), c[3]};
            if (f.sha256.size() != 64 || f.rel.empty() || mw2upd::SafeRelPath(f.rel) != f.rel) { err = "ongeldige file-regel: " + l; return false; }
            files.push_back(f);
        } else { err = "onbekende regel: " + l; return false; }
    }
    if (assets.empty() || files.empty()) { err = "geen assets of bestanden"; return false; }
    return true;
}

std::string Pin::Id() const {
    std::vector<std::pair<std::string, std::string>> v;
    for (auto& f : files) v.push_back({Lower(f.rel), f.sha256 + "\t" + std::to_string(f.size) + "\t" + Lower(f.rel) + "\n"});
    std::sort(v.begin(), v.end());
    std::string t;
    for (auto& x : v) t += x.second;
    return mw2upd::Sha256Hex(t);
}

bool Pin::Skipped(const std::string& rel) const {
    const std::string l = Lower(rel);
    return std::any_of(skips.begin(), skips.end(), [&](auto& s) { return l.rfind(s, 0) == 0; });
}

void RefreshManifestEntry(const fs::path& my, const std::string& rel) {
    std::string pin;
    Manifest m = Load(ManifestPath(my), &pin);
    auto it = m.find(rel);
    uint64_t s = 0, t = 0;
    if (it == m.end() || !Stat(Dir(my) / W(rel), s, t) || (s == it->second.size && t == it->second.mtime)) return;
    it->second.size = s; it->second.mtime = t;
    Save(ManifestPath(my), m, pin);
}

Result Ensure(const fs::path& pinFile, const fs::path& my, bool mayInstall, bool mayUpdate, const LogFn& log) {
    Result r;
    const fs::path dir = Dir(my);
    Pin pin;
    std::string err, text = mw2upd::ReadFileAll(pinFile);
    if (text.empty() || !pin.Parse(text, err)) {
        log("pin " + mw2upd::P8(pinFile) + (text.empty() ? " ontbreekt" : ": " + err));
        r.ok = Usable(dir);
        r.message = L"Het mod-pakket is niet compleet: iw4x-pin.txt ontbreekt of is beschadigd.\n\nPak de hele zip van de mod opnieuw uit.";
        return r;
    }
    r.version = pin.version;
    const std::string want = pin.Id();

    // Twee launchers tegelijk mogen niet in dezelfde map installeren.
    HANDLE mx = CreateMutexW(nullptr, FALSE, L"Local\\mw2-online-iw4x-install");
    struct Unlock { HANDLE h; bool own = false; ~Unlock() { if (own) ReleaseMutex(h); if (h) CloseHandle(h); } } lock{mx};
    if (mx) {
        DWORD w = WaitForSingleObject(mx, 2000);
        lock.own = w == WAIT_OBJECT_0 || w == WAIT_ABANDONED;
        if (!lock.own) {
            log("een andere launcher is IW4x al aan het installeren");
            r.message = L"IW4x wordt al gedownload door een andere launcher.\n\nWacht tot die klaar is.";
            return r;
        }
    }

    std::string cur;
    Manifest man = Load(ManifestPath(my), &cur);
    if (cur == want && QuickCheck(dir, man)) { log("IW4x " + pin.version + " staat klaar"); r.ok = true; return r; }

    const bool usable = Usable(dir);
    std::vector<const PinFile*> bad;
    for (auto& f : pin.files) if (!Matches(dir / W(f.rel), f)) bad.push_back(&f);
    log("IW4x " + pin.version + " nodig; " + std::to_string(bad.size()) + " van " + std::to_string(pin.files.size()) + " bestanden ontbreken of wijken af");
    if (bad.empty()) { Finish(pin, my, log); r.ok = true; return r; }

    const fs::path failMark = mw2upd::UpdateCacheDir(my) / L"iw4x-pin-failed.txt";
    if (!mayInstall || (usable && !mayUpdate)) {
        log(std::string("download overgeslagen (") + (mayInstall ? "updates uitstellen" : "--no-update") + ")");
        r.ok = usable;
        r.message = L"IW4x ontbreekt en downloaden staat uit (--no-update).\n\nStart de launcher één keer zonder --no-update.";
        return r;
    }
    if (usable) {  // een eerder foute download niet bij elke start opnieuw proberen zolang de oude set werkt
        std::string id; uint64_t when = 0;
        std::istringstream in(mw2upd::ReadFileAll(failMark));
        for (std::string l; std::getline(in, l);) { auto c = Tabs(l); if (c.size() == 2) { if (c[0] == "pin") id = c[1]; if (c[0] == "time") when = Num(c[1]); } }
        if (id == want && (uint64_t)time(nullptr) - when < 24 * 3600) { log("deze pin gaf kort geleden een foute download; huidige set blijft"); r.ok = true; return r; }
    }

    const Fail f = Install(pin, bad, my, err, log);
    if (f == Fail::None) {
        std::error_code ec; fs::remove(failMark, ec);
        Finish(pin, my, log);
        log("IW4x " + pin.version + " geinstalleerd in " + mw2upd::P8(dir));
        r.ok = true;
        return r;
    }
    log("installeren mislukt: " + err);
    if (f == Fail::Bad) mw2upd::WriteFileAtomic(failMark, "error\t" + err + "\npin\t" + want + "\ntime\t" + std::to_string((uint64_t)time(nullptr)) + "\n");
    if (usable && f != Fail::Place) { log("huidige IW4x-set blijft in gebruik"); r.ok = true; return r; }
    r.message = f == Fail::Net   ? L"IW4x kon niet gedownload worden van GitHub.\n\nControleer de internetverbinding en probeer het opnieuw."
              : f == Fail::Bad   ? L"De download van IW4x klopt niet met de verwachte versie en is niet geïnstalleerd.\n\nProbeer het later opnieuw."
              : f == Fail::Disk  ? L"IW4x kon niet opgeslagen worden. Is er genoeg schijfruimte?"
                                 : L"IW4x kon niet geïnstalleerd worden. Sluit het spel als het nog draait, en probeer het opnieuw.";
    r.message += L"\n\nDetails: " + W(err);
    return r;
}

}  // namespace mw2::iw4x
