// Virtual filesystem voor de repack (MW2PAK01-formaat, ruwe opslag, bestanden liggen volledig
// in een .bin-deel). Twee wortels: de vanilla-map (BASE_INSTALL, uit "<naam>.bin(.001...)") en
// de IW4x-map (IW4x_INSTALL, uit "<naam>.iw4x.bin"). Mod-bestanden uit het mod-deel in de exe
// gaan vóór vanilla. Writes gaan naar het fysieke bestand in de (%TEMP%-)loader-map.
#include "vfs.h"
#include "hooks.h"
#include "../common/common.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mw2 {
namespace {

struct Entry {
    std::wstring path;   // originele schrijfwijze, relatief
    std::wstring lower;
    uint64_t size = 0, off = 0;
    int srcPack = 0;     // 0 vanilla .bins, 1 iw4x .iw4x.bin, 2 mod-deel in de exe
};
struct Seg {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t fileBase = 0;  // waar de logische stroom in dit bestand begint (mod-deel: in de exe)
    uint64_t start = 0;     // logische stroom-offset waar dit segment begint
    uint64_t size = 0;
};
struct Pack {
    std::vector<Entry> entries;
    std::unordered_map<std::wstring, size_t> fileMap;
    std::unordered_map<std::wstring, size_t> aliasMap;  // virtuele paden -> index in entries (zie BuildAliases)
    std::unordered_set<std::wstring> dirs;
    std::vector<Seg> segs;
};
struct Root {
    std::wstring path;  // lowercase, zonder afsluitende backslash
    size_t len = 0;
    int pack = -1;
};
struct VFile { const Entry* e = nullptr; uint64_t pos = 0; };
struct VMap { const Entry* e = nullptr; uint64_t size = 0; };
struct VView { void* ptr = nullptr; size_t size = 0; };
struct VFind { std::vector<WIN32_FIND_DATAW> items; size_t idx = 0; };

HANDLE(WINAPI* pCreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) = nullptr;
BOOL(WINAPI* pReadFile)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED) = nullptr;
BOOL(WINAPI* pWriteFile)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED) = nullptr;
BOOL(WINAPI* pSetFilePointerEx)(HANDLE, LARGE_INTEGER, PLARGE_INTEGER, DWORD) = nullptr;
BOOL(WINAPI* pCloseHandle)(HANDLE) = nullptr;
DWORD(WINAPI* pGetFileAttributesW)(LPCWSTR) = nullptr;
BOOL(WINAPI* pCreateDirectoryW)(LPCWSTR, LPSECURITY_ATTRIBUTES) = nullptr;
HANDLE(WINAPI* pFindFirstFileW)(LPCWSTR, LPWIN32_FIND_DATAW) = nullptr;
BOOL(WINAPI* pFindNextFileW)(HANDLE, LPWIN32_FIND_DATAW) = nullptr;
BOOL(WINAPI* pFindClose)(HANDLE) = nullptr;
DWORD(WINAPI* pGetLastError)() = nullptr;
VOID(WINAPI* pSetLastError)(DWORD) = nullptr;

std::atomic<bool> g_active{false};
std::wstring g_selfPath;
Pack g_packs[3];           // 0 = vanilla (.bins), 1 = iw4x (.iw4x.bin), 2 = mod-deel (exe)
std::vector<Root> g_roots;
std::recursive_mutex g_mx;
std::unordered_map<HANDLE, VFile> g_files;
std::unordered_map<HANDLE, VMap> g_maps;
std::unordered_map<void*, VView> g_views;
std::unordered_map<HANDLE, VFind> g_finds;
std::unordered_set<std::wstring> g_logged;
long g_opens = 0, g_reads = 0, g_misses = 0, g_debug = 0;

std::wstring Lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
bool StartsWithI(const std::wstring& s, const std::wstring& p) {
    return s.size() >= p.size() && _wcsnicmp(s.c_str(), p.c_str(), p.size()) == 0;
}
std::wstring FullPath(const wchar_t* p) {
    if (!p || !*p) return L"";
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(p, MAX_PATH * 2, buf, nullptr);
    if (!n || n >= MAX_PATH * 2) return p;
    std::wstring s(buf, n);
    if (s.rfind(L"\\\\?\\", 0) == 0) s = s.substr(4);
    return s;
}
std::wstring StripTrail(std::wstring s) {
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}
std::wstring ParentOf(const std::wstring& p) {
    size_t i = p.find_last_of(L'\\');
    return i == std::wstring::npos ? L"" : p.substr(0, i);
}
std::wstring ExeDirOf(const std::wstring& exe) {
    size_t i = exe.find_last_of(L'\\');
    return i == std::wstring::npos ? L"" : exe.substr(0, i);
}
std::wstring StemOf(const std::wstring& exe) {
    size_t a = exe.find_last_of(L"\\/");
    std::wstring n = a == std::wstring::npos ? exe : exe.substr(a + 1);
    size_t d = n.find_last_of(L'.');
    return d == std::wstring::npos ? n : n.substr(0, d);
}

void LoadRealFns() {
    if (pCreateFileW) return;
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    pCreateFileW = reinterpret_cast<decltype(pCreateFileW)>(GetProcAddress(k, "CreateFileW"));
    pReadFile = reinterpret_cast<decltype(pReadFile)>(GetProcAddress(k, "ReadFile"));
    pWriteFile = reinterpret_cast<decltype(pWriteFile)>(GetProcAddress(k, "WriteFile"));
    pSetFilePointerEx = reinterpret_cast<decltype(pSetFilePointerEx)>(GetProcAddress(k, "SetFilePointerEx"));
    pCloseHandle = reinterpret_cast<decltype(pCloseHandle)>(GetProcAddress(k, "CloseHandle"));
    pGetFileAttributesW = reinterpret_cast<decltype(pGetFileAttributesW)>(GetProcAddress(k, "GetFileAttributesW"));
    pCreateDirectoryW = reinterpret_cast<decltype(pCreateDirectoryW)>(GetProcAddress(k, "CreateDirectoryW"));
    pFindFirstFileW = reinterpret_cast<decltype(pFindFirstFileW)>(GetProcAddress(k, "FindFirstFileW"));
    pFindNextFileW = reinterpret_cast<decltype(pFindNextFileW)>(GetProcAddress(k, "FindNextFileW"));
    pFindClose = reinterpret_cast<decltype(pFindClose)>(GetProcAddress(k, "FindClose"));
    pGetLastError = reinterpret_cast<decltype(pGetLastError)>(GetProcAddress(k, "GetLastError"));
    pSetLastError = reinterpret_cast<decltype(pSetLastError)>(GetProcAddress(k, "SetLastError"));
}

bool RealReadAt(HANDLE h, uint64_t off, void* buf, size_t n) {
    LARGE_INTEGER li{}; li.QuadPart = (LONGLONG)off;
    if (!pSetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    auto* p = static_cast<uint8_t*>(buf);
    size_t done = 0;
    while (done < n) {
        DWORD k = (DWORD)std::min<size_t>(n - done, 64u << 20), got = 0;
        if (!pReadFile(h, p + done, k, &got, nullptr) || !got) return false;
        done += got;
    }
    return true;
}
bool RealWriteAll(HANDLE h, const void* buf, size_t n) {
    auto* p = static_cast<const uint8_t*>(buf);
    size_t done = 0;
    while (done < n) {
        DWORD w = 0;
        if (!pWriteFile(h, p + done, (DWORD)std::min<size_t>(n - done, 64u << 20), &w, nullptr) || !w) return false;
        done += w;
    }
    return true;
}
uint64_t FileSizeOf(HANDLE h) {
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    return (uint64_t)sz.QuadPart;
}

// Parse de MW2PAK01-TOC uit een pack (segments al geopend).
bool ReadPackToc(Pack& pk, std::wstring& err, int srcPack = 0) {
    if (pk.segs.empty()) { err = L"geen delen"; return false; }
    char hdr[16];
    auto readStream = [&](uint64_t off, void* dst, size_t n) -> bool {
        auto* out = static_cast<uint8_t*>(dst);
        size_t done = 0;
        while (done < n) {
            int si = -1;
            for (size_t i = 0; i < pk.segs.size(); ++i) {
                const Seg& s = pk.segs[i];
                if (off >= s.start && off < s.start + s.size) { si = (int)i; break; }
            }
            if (si < 0) return false;
            const Seg& s = pk.segs[si];
            uint64_t inSeg = off - s.start;
            uint64_t room = s.size - inSeg;
            size_t k = (size_t)std::min<uint64_t>(room, n - done);
            if (!RealReadAt(s.h, s.fileBase + inSeg, out + done, k)) return false;
            done += k; off += k;
        }
        return true;
    };
    if (!readStream(0, hdr, 16) || memcmp(hdr, "MW2PAK01", 8) != 0) { err = L"magic"; return false; }
    uint64_t tn = 0; memcpy(&tn, hdr + 8, 8);
    if (tn == 0 || tn > (64ull << 20)) { err = L"TOC-grootte"; return false; }
    std::string toc((size_t)tn, '\0');
    if (!readStream(16, toc.data(), (size_t)tn)) { err = L"TOC lezen"; return false; }
    // TOC-regels: pack, version, source, parts, part, file, end
    pk.entries.clear(); pk.fileMap.clear(); pk.dirs.clear();
    size_t pos = 0;
    bool sawEnd = false;
    while (pos < toc.size()) {
        size_t nl = toc.find('\n', pos);
        if (nl == std::string::npos) nl = toc.size();
        std::string line = toc.substr(pos, nl - pos);
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::vector<std::string> c; std::string cur;
        for (char ch : line) { if (ch == '\t') { c.push_back(cur); cur.clear(); } else cur += ch; }
        c.push_back(cur);
        if (c[0] == "end") { sawEnd = true; break; }
        if (c[0] == "file" && c.size() == 5) {
            Entry e;
            e.srcPack = srcPack;
            e.off = strtoull(c[1].c_str(), nullptr, 10);
            e.size = strtoull(c[2].c_str(), nullptr, 10);
            // hex sha c[3] overslaan
            std::wstring w; int n = MultiByteToWideChar(CP_UTF8, 0, c[4].data(), (int)c[4].size(), nullptr, 0);
            w.resize(n); MultiByteToWideChar(CP_UTF8, 0, c[4].data(), (int)c[4].size(), w.data(), n);
            e.path = w; e.lower = Lower(w);
            pk.fileMap[e.lower] = pk.entries.size();
            pk.entries.push_back(std::move(e));
            // mappen
            std::wstring d; size_t p2 = 0;
            while (true) {
                size_t bs = w.find(L'\\', p2);
                if (bs == std::wstring::npos) break;
                d += (d.empty() ? L"" : L"\\") + w.substr(p2, bs - p2);
                pk.dirs.insert(Lower(d));
                p2 = bs + 1;
            }
        } else if (c[0] == "pack" || c[0] == "version" || c[0] == "source" || c[0] == "parts" || c[0] == "part") {
            // bekend, niet nodig in de VFS
        }
    }
    if (!sawEnd) { err = L"TOC niet afgesloten"; return false; }
    if (pk.entries.empty()) { err = L"lege TOC"; return false; }
    return true;
}

// Leest de trailer (MW2RTRL1) uit de exe.
bool ReadTrailer(const std::wstring& exe, std::unordered_map<std::string, std::string>& kv) {
    HANDLE f = pCreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    uint64_t sz = FileSizeOf(f);
    char tail[16];
    bool ok = sz >= 16 && RealReadAt(f, sz - 16, tail, 16) && memcmp(tail + 8, "MW2RTRL1", 8) == 0;
    if (ok) {
        uint64_t tn = 0; memcpy(&tn, tail, 8);
        std::string tt;
        if (tn > 0 && tn <= 65536 && tn + 16 <= sz) {
            tt.assign((size_t)tn, '\0');
            ok = RealReadAt(f, sz - 16 - tn, tt.data(), (size_t)tn);
        } else ok = false;
        if (ok) {
            kv.clear();
            size_t pos = 0;
            while (pos < tt.size()) {
                size_t nl = tt.find('\n', pos);
                if (nl == std::string::npos) nl = tt.size();
                std::string line = tt.substr(pos, nl - pos);
                pos = nl + 1;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                size_t tab = line.find('\t');
                if (tab != std::string::npos) kv[line.substr(0, tab)] = line.substr(tab + 1);
            }
        }
    }
    pCloseHandle(f);
    return ok;
}

bool OpenParts(Pack& pk, const std::wstring& base, size_t parts, std::wstring& err) {
    uint64_t start = 0;
    for (size_t i = 0; i < parts; ++i) {
        wchar_t suf[16] = L"";
        if (i) swprintf_s(suf, L".%03u", (unsigned)i);
        std::wstring p = base + suf;
        HANDLE h = pCreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                FILE_FLAG_RANDOM_ACCESS, nullptr);
        if (h == INVALID_HANDLE_VALUE) { err = L"kan " + p + L" niet openen"; return false; }
        uint64_t fsz = FileSizeOf(h);
        pk.segs.push_back({h, 0, start, fsz});
        start += fsz;
    }
    return true;
}

HANDLE MakeFakeHandle() {
    // Echte schijfhandle (naar de repack-exe): CRT/engine-validatie ziet een bestand.
    HANDLE h = pCreateFileW(g_selfPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
    return h;
}
int FindSegOf(const Pack& pk, uint64_t off) {
    for (size_t i = 0; i < pk.segs.size(); ++i)
        if (off >= pk.segs[i].start && off < pk.segs[i].start + pk.segs[i].size) return (int)i;
    return -1;
}
bool ReadEntryAt(const Entry* e, uint64_t off, void* buf, size_t n) {
    if (off + n > e->size) return false;
    if (n == 0) return true;
    const Pack& pk = g_packs[e->srcPack];
    uint64_t abs = e->off + off;
    int si = FindSegOf(pk, abs);
    if (si < 0) return false;
    const Seg& s = pk.segs[si];
    if (abs + n > s.start + s.size) return false;  // bestand ligt volledig in een deel
    return RealReadAt(s.h, s.fileBase + (abs - s.start), buf, n);
}
bool FindEntryIn(int pi, const std::wstring& relLower, const Entry** out) {
    Pack& pk = g_packs[pi];
    auto it = pk.fileMap.find(relLower);
    if (it == pk.fileMap.end()) {
        auto at = pk.aliasMap.find(relLower);
        if (at == pk.aliasMap.end()) return false;
        *out = &pk.entries[at->second];
        return true;
    }
    *out = &pk.entries[it->second];
    return true;
}
bool UnderRoot(const wchar_t* path, int* pack, std::wstring& relLower, bool* isDir, bool* isFile) {
    std::wstring full = FullPath(path);
    std::wstring low = Lower(StripTrail(full));
    for (const Root& r : g_roots) {
        if (low.size() < r.len || !StartsWithI(low, r.path)) continue;
        if (low.size() == r.len) {
            if (isDir) *isDir = true;
            if (isFile) *isFile = false;
            relLower.clear();
            if (pack) *pack = r.pack;
            return true;
        }
        if (low[r.len] != L'\\') continue;
        std::wstring rel = low.substr(r.len + 1);
        const Entry* e = nullptr;
        bool isF = FindEntryIn(r.pack, rel, &e);
        bool isD = g_packs[r.pack].dirs.count(rel) != 0;
        int pk = r.pack;
        // In de repack staan de vanilla-bestanden (game\) en de IW4x-bestanden (iw4x\) in twee bomen
        // onder dezelfde tijdelijke map. IW4x zoekt sommige bestanden met een pad relatief aan zijn
        // eigen map (fs_basepath), bv. zone\english\mp_*.ff in FastFiles::Exists() bij het joinen van
        // een server; die staan in het vanilla-deel. Zit het niet in het deel van deze wortel, kijk
        // dan in het andere deel (mod-bestanden blijven zo vóór vanilla gaan).
        if (!isF && !isD) {
            const int other = r.pack == 0 ? 1 : 0;
            if (FindEntryIn(other, rel, &e)) { isF = true; pk = other; }
            else if (g_packs[other].dirs.count(rel)) { isD = true; pk = other; }
        }
        if (isDir) *isDir = isD;
        if (isFile) *isFile = isF;
        if (pack) *pack = pk;
        relLower = rel;
        return true;
    }
    return false;
}
bool PhysExists(const std::wstring& full) {
    DWORD a = pGetFileAttributesW(full.c_str());
    return a != INVALID_FILE_ATTRIBUTES;
}
bool EnsureDirChain(const std::wstring& dir) {
    if (dir.empty()) return true;
    DWORD a = pGetFileAttributesW(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring parent = ParentOf(dir);
    if (!parent.empty()) EnsureDirChain(parent);
    pCreateDirectoryW(dir.c_str(), nullptr);
    return true;
}
bool Materialize(const Entry* e, const std::wstring& full) {
    EnsureDirChain(ParentOf(full));
    HANDLE o = pCreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (o == INVALID_HANDLE_VALUE) return false;
    std::vector<uint8_t> buf(4u << 20);
    uint64_t off = 0;
    bool ok = true;
    while (off < e->size) {
        DWORD k = (DWORD)std::min<uint64_t>(e->size - off, buf.size());
        if (!ReadEntryAt(e, off, buf.data(), k) || !RealWriteAll(o, buf.data(), k)) { ok = false; break; }
        off += k;
    }
    pCloseHandle(o);
    return ok;
}
void NoteOpen(const std::wstring& rel, uint64_t size) {
    if (g_logged.size() < 300 && g_logged.insert(rel).second) {
        wchar_t b[512];
        swprintf_s(b, L"vfs open %s (%llu bytes)", rel.c_str(), (unsigned long long)size);
        hooks::Log(std::string("vfs open ") + ToUtf8(rel) + " (" + std::to_string(size) + " bytes)");
    }
    ++g_opens;
}
bool WildMatch(const wchar_t* pat, const wchar_t* name, bool* matched) {
    if (!*pat) { *matched = (*name == 0); return true; }
    if (*pat == L'*') {
        for (const wchar_t* n = name;; ++n) {
            bool sub = false;
            WildMatch(pat + 1, n, &sub);
            if (sub) { *matched = true; return true; }
            if (!*n) break;
        }
        *matched = false;
        return true;
    }
    if (!*name) { *matched = false; return true; }
    if (*pat == L'?' || towlower(*pat) == towlower(*name)) return WildMatch(pat + 1, name + 1, matched);
    *matched = false;
    return true;
}
bool IsWriteOpen(DWORD access, DWORD disp) {
    return (access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_ALL)) ||
           disp == CREATE_ALWAYS || disp == CREATE_NEW || disp == TRUNCATE_EXISTING;
}
void FindRootForDir(const std::wstring& full, int* pack, std::wstring& rel) {
    *pack = -1; rel.clear();
    bool d = false, f = false;
    UnderRoot(full.c_str(), pack, rel, &d, &f);
}

// Vaste bestandstijd voor alles uit de packs (2022-01-01 00:00:00 UTC, FILETIME).
constexpr uint64_t kFileTime = 132854688000000000ull;

void AddDirsFor(Pack& pk, const std::wstring& pathLower) {
    std::wstring d; size_t p = 0;
    while (true) {
        size_t bs = pathLower.find(L'\\', p);
        if (bs == std::wstring::npos) break;
        d += (d.empty() ? L"" : L"\\") + pathLower.substr(p, bs - p);
        pk.dirs.insert(Lower(d));
        p = bs + 1;
    }
}

// IW4x verwacht de losse IW4x-bestanden onder BASEGAME = main\iw4x\stage (zone-conversie kopieert
// iw4x\* daarheen). De VFS laat dat virtueel naar de echte iw4x\-bestanden in de .iw4x.bin wijzen,
// zodat er bij de start niets gekopieerd wordt.
void BuildAliases(Pack& pk) {
    const std::wstring src = L"iw4x\\", dst = L"main\\iw4x\\stage\\";
    for (size_t i = 0; i < pk.entries.size(); ++i) {
        const std::wstring& lo = pk.entries[i].lower;
        if (lo.rfind(src, 0) != 0) continue;
        std::wstring a = dst + lo.substr(src.size());
        pk.aliasMap[a] = i;
        AddDirsFor(pk, a);
    }
    pk.dirs.insert(L"main");
    pk.dirs.insert(L"main\\iw4x");
    pk.dirs.insert(L"main\\iw4x\\stage");
}

}  // namespace

bool VfsActive() { return g_active.load(std::memory_order_acquire); }
void VfsShutdown() { g_active.store(false, std::memory_order_release); }

bool VfsInit(const std::wstring& vfsExe, const std::wstring& vanillaRoot, const std::wstring& iw4xRoot) {
    if (vfsExe.empty()) return false;
    LoadRealFns();
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    g_selfPath = FullPath(vfsExe.c_str());
    std::wstring exeDir = ExeDirOf(g_selfPath), stem = StemOf(g_selfPath);
    std::unordered_map<std::string, std::string> kv;
    if (!ReadTrailer(g_selfPath, kv)) { hooks::Log("vfs: geen geldige trailer in de exe"); return false; }
    if (!kv.count("vanilla_parts") || !kv.count("mod_offset") || !kv.count("mod_size")) {
        hooks::Log("vfs: trailer mist gegevens"); return false;
    }
    // mod-deel in de exe: eigen handle, één segment
    HANDLE exeH = INVALID_HANDLE_VALUE;
    {
        HANDLE f = pCreateFileW(g_selfPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) { hooks::Log("vfs: kan eigen exe niet openen"); return false; }
        exeH = f;
    }
    // vanilla-deel
    size_t vparts = (size_t)strtoull(kv["vanilla_parts"].c_str(), nullptr, 10);
    std::wstring err;
    g_packs[0] = Pack{};
    if (!OpenParts(g_packs[0], exeDir + L"\\" + stem + L".bin", vparts, err)) {
        hooks::Log("vfs: " + ToUtf8(err)); return false;
    }
    if (!ReadPackToc(g_packs[0], err)) { hooks::Log("vfs: vanilla-TOC ongeldig"); return false; }
    // mod-deel als overlay bovenop vanilla
    g_packs[2] = Pack{};
    g_packs[2].segs.push_back({exeH, (uint64_t)strtoull(kv["mod_offset"].c_str(), nullptr, 10), 0,
                               (uint64_t)strtoull(kv["mod_size"].c_str(), nullptr, 10)});
    if (ReadPackToc(g_packs[2], err, 2)) {
        for (Entry e : g_packs[2].entries) {
            // modbestanden overschrijven vanilla bij hetzelfde pad
            auto it = g_packs[0].fileMap.find(e.lower);
            if (it != g_packs[0].fileMap.end()) {
                g_packs[0].entries[it->second] = e;
            } else {
                g_packs[0].fileMap[e.lower] = g_packs[0].entries.size();
                g_packs[0].entries.push_back(std::move(e));
            }
            std::wstring d; size_t p2 = 0;
            while (true) {
                size_t bs = e.path.find(L'\\', p2);
                if (bs == std::wstring::npos) break;
                d += (d.empty() ? L"" : L"\\") + e.path.substr(p2, bs - p2);
                g_packs[0].dirs.insert(Lower(d));
                p2 = bs + 1;
            }
        }
    }
    // iw4x-deel (optioneel)
    g_packs[1] = Pack{};
    bool haveIw = kv.count("iw4x_id") && kv.count("iw4x_parts");
    if (haveIw) {
        size_t iparts = (size_t)strtoull(kv["iw4x_parts"].c_str(), nullptr, 10);
        if (!OpenParts(g_packs[1], exeDir + L"\\" + stem + L".iw4x.bin", iparts, err) ||
            !ReadPackToc(g_packs[1], err, 1)) {
            hooks::Log("vfs: iw4x-deel ongeldig (" + ToUtf8(err) + ")");
            haveIw = false;
        } else {
            BuildAliases(g_packs[1]);
        }
    }
    g_roots.clear();
    auto addRoot = [&](const std::wstring& p, int pack) {
        if (p.empty()) return;
        std::wstring full = StripTrail(FullPath(p.c_str()));
        std::wstring r = Lower(full);
        g_roots.push_back({r, r.size(), pack});
        // IW4x gebruikt 8.3-korte paden (via +set fs_cdpath): ook die variant herkennen.
        wchar_t sb[32768];
        DWORD sn = GetShortPathNameW(full.c_str(), sb, 32768);
        if (sn > 0 && sn < 32768) {
            std::wstring sr = Lower(StripTrail(std::wstring(sb, sn)));
            if (sr != r) g_roots.push_back({sr, sr.size(), pack});
        }
    };
    addRoot(vanillaRoot, 0);
    if (haveIw) addRoot(iw4xRoot, 1);
    if (g_roots.empty()) { hooks::Log("vfs: geen wortels"); return false; }
    g_active.store(true, std::memory_order_release);
    {
        wchar_t b[512];
        swprintf_s(b, L"vfs active: %zu vanilla-bestanden, %zu iw4x-bestanden, %zu delen (vanilla %zu, iw4x %zu)",
                   g_packs[0].entries.size(), g_packs[1].entries.size(), g_packs[0].segs.size() + g_packs[1].segs.size(),
                   g_packs[0].segs.size(), g_packs[1].segs.size());
        std::wstring w(b);
        hooks::Log(ToUtf8(w));
        for (const Root& r : g_roots) {
            swprintf_s(b, L"vfs root: %s (%s)", r.path.c_str(), r.pack == 0 ? L"vanilla" : L"iw4x");
            w = b;
            hooks::Log(ToUtf8(w));
        }
    }
    return true;
}

bool VfsTryOpen(const wchar_t* path, DWORD access, DWORD disposition, DWORD flags, HANDLE* out) {
    if (!g_active) return false;
    std::wstring rel; bool isDir = false, isFile = false; int pi = -1;
    if (!UnderRoot(path, &pi, rel, &isDir, &isFile) || pi < 0) return false;
    std::wstring full = FullPath(path);
    if (PhysExists(full)) return false;  // uitgepakt loaderbestand: echte schijf wint
    if (IsWriteOpen(access, disposition)) return false;
    const Entry* e = nullptr;
    if (false && g_debug++ < 300) hooks::Log("vfs req " + ToUtf8(rel) + " pack=" + std::to_string(pi) + " file=" + std::to_string((int)isFile) +
                                    " dir=" + std::to_string((int)isDir) + " disp=" + std::to_string(disposition));
    if (!isFile || !FindEntryIn(pi, rel, &e)) {
        if (!isDir && ++g_misses < 100 && g_logged.insert(L"M:" + rel).second) {
            std::wstring m = L"vfs MISS " + rel;
            hooks::Log(ToUtf8(m));
        }
        return false;
    }
    if (disposition != OPEN_EXISTING && disposition != OPEN_ALWAYS) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    HANDLE h = MakeFakeHandle();
    if (h == INVALID_HANDLE_VALUE) return false;
    g_files[h] = VFile{e, 0};
    NoteOpen(rel, e->size);
    if (g_opens % 200 == 0) hooks::Log("vfs: " + std::to_string(g_opens) + " virtuele opens");
    *out = h;
    return true;
}

bool VfsPrepareWrite(const wchar_t* path) {
    if (!g_active) return false;
    std::wstring rel; bool isDir = false, isFile = false; int pi = -1;
    if (!UnderRoot(path, &pi, rel, &isDir, &isFile) || pi < 0) return false;
    std::wstring full = FullPath(path);
    if (PhysExists(full)) return true;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    const Entry* e = nullptr;
    if (isFile && FindEntryIn(pi, rel, &e)) {
        if (!Materialize(e, full)) { hooks::Log("vfs: materialiseren mislukt"); return false; }
        std::wstring m = L"vfs: " + rel + L" uitgepakt voor schrijven";
        hooks::Log(ToUtf8(m));
        return true;
    }
    EnsureDirChain(ParentOf(full));
    return true;
}

bool VfsEnsureParents(const wchar_t* path) {
    if (!g_active) return false;
    std::wstring rel; bool d = false, f = false; int pi = -1;
    if (!UnderRoot(path, &pi, rel, &d, &f) || pi < 0) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    EnsureDirChain(ParentOf(FullPath(path)));
    return true;
}

bool VfsCopyFile(const wchar_t* src, const wchar_t* dst, BOOL failIfExists) {
    if (!g_active) return false;
    std::wstring rel; bool isDir = false, isFile = false; int pi = -1;
    if (!UnderRoot(src, &pi, rel, &isDir, &isFile) || pi < 0) return false;
    if (PhysExists(FullPath(src))) return false;  // echte schijf
    const Entry* e = nullptr;
    if (!isFile || !FindEntryIn(pi, rel, &e)) return false;
    std::wstring dfull = FullPath(dst);
    if (failIfExists && PhysExists(dfull)) return false;
    EnsureDirChain(ParentOf(dfull));
    HANDLE o = pCreateFileW(dfull.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (o == INVALID_HANDLE_VALUE) { hooks::Log("vfs copy: kan doel niet maken"); return true; }
    std::vector<uint8_t> buf(4u << 20);
    uint64_t off = 0; bool ok = true;
    while (off < e->size) {
        DWORD k = (DWORD)std::min<uint64_t>(e->size - off, buf.size());
        if (!ReadEntryAt(e, off, buf.data(), k) || !RealWriteAll(o, buf.data(), k)) { ok = false; break; }
        off += k;
    }
    pCloseHandle(o);
    if (!ok) { hooks::Log("vfs copy: lees/schrijffout"); pSetLastError(ERROR_READ_FAULT); return false; }
    return true;
}

bool VfsGetAttributes(const wchar_t* path, DWORD* attrs, uint64_t* size) {
    if (!g_active) return false;
    std::wstring rel; bool isDir = false, isFile = false; int pi = -1;
    if (!UnderRoot(path, &pi, rel, &isDir, &isFile) || pi < 0) return false;
    if (PhysExists(FullPath(path))) return false;
    if (isFile) {
        const Entry* e = nullptr;
        if (!FindEntryIn(pi, rel, &e)) return false;
        if (attrs) *attrs = FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE;
        if (size) *size = e->size;
        return true;
    }
    if (isDir) {
        if (attrs) *attrs = FILE_ATTRIBUTE_DIRECTORY;
        if (size) *size = 0;
        return true;
    }
    return false;
}
uint64_t VfsFileTime() { return kFileTime; }

bool VfsIsHandle(HANDLE h) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    return g_files.count(h) != 0;
}
bool VfsRead(HANDLE h, void* buf, DWORD n, DWORD* got) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h);
    if (it == g_files.end()) return false;
    VFile& f = it->second;
    uint64_t avail = f.pos < f.e->size ? f.e->size - f.pos : 0;
    DWORD k = (DWORD)std::min<uint64_t>(n, avail);
    bool ok = k == 0 || ReadEntryAt(f.e, f.pos, buf, k);
    if (ok) { f.pos += k; ++g_reads; }
    if (got) *got = ok ? k : 0;
    if (!ok) pSetLastError(ERROR_READ_FAULT);
    return ok;
}
bool VfsSeek(HANDLE h, int64_t dist, DWORD method, int64_t* newPos) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h);
    if (it == g_files.end()) return false;
    VFile& f = it->second;
    int64_t base = method == FILE_BEGIN ? 0 : method == FILE_CURRENT ? (int64_t)f.pos : (int64_t)f.e->size;
    int64_t np = base + dist;
    if (np < 0) { pSetLastError(ERROR_NEGATIVE_SEEK); return false; }
    f.pos = (uint64_t)np;
    if (newPos) *newPos = np;
    return true;
}
bool VfsSize(HANDLE h, uint64_t* size) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h);
    if (it == g_files.end()) return false;
    *size = it->second.e->size;
    return true;
}
bool VfsInfo(HANDLE h, BY_HANDLE_FILE_INFORMATION* info) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h);
    if (it == g_files.end()) return false;
    memset(info, 0, sizeof *info);
    info->dwFileAttributes = FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE;
    info->nFileSizeHigh = (DWORD)(it->second.e->size >> 32);
    info->nFileSizeLow = (DWORD)it->second.e->size;
    info->ftCreationTime.dwHighDateTime = info->ftLastAccessTime.dwHighDateTime = info->ftLastWriteTime.dwHighDateTime = (DWORD)(kFileTime >> 32);
    info->ftCreationTime.dwLowDateTime = info->ftLastAccessTime.dwLowDateTime = info->ftLastWriteTime.dwLowDateTime = (DWORD)(kFileTime & 0xFFFFFFFFu);
    info->nNumberOfLinks = 1;
    info->nFileIndexHigh = 0x4D57;
    info->nFileIndexLow = (DWORD)(uintptr_t)it->second.e;
    return true;
}
bool VfsClose(HANDLE h) {
    if (!g_active) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (g_files.erase(h)) { pCloseHandle(h); return true; }
    if (g_finds.erase(h)) { pCloseHandle(h); return true; }
    if (g_maps.erase(h)) { pCloseHandle(h); return true; }
    return false;
}
bool VfsCreateMapping(HANDLE hFile, HANDLE* outMap) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(hFile);
    if (it == g_files.end()) return false;
    HANDLE m = MakeFakeHandle();
    if (m == INVALID_HANDLE_VALUE) return false;
    g_maps[m] = VMap{it->second.e, it->second.e->size};
    *outMap = m;
    return true;
}
bool VfsMapView(HANDLE hMap, uint64_t off, uint64_t bytes, void** outPtr) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_maps.find(hMap);
    if (it == g_maps.end()) return false;
    VMap& m = it->second;
    if (off > m.size) return false;
    uint64_t avail = m.size - off;
    uint64_t n = (bytes == 0 || bytes > avail) ? avail : bytes;
    void* p = VirtualAlloc(nullptr, (size_t)n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) return false;
    if (n && !ReadEntryAt(m.e, off, p, (size_t)n)) { VirtualFree(p, 0, MEM_RELEASE); return false; }
    g_views[p] = VView{p, (size_t)n};
    *outPtr = p;
    return true;
}
bool VfsUnmapView(void* ptr) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_views.find(ptr);
    if (it == g_views.end()) return false;
    VirtualFree(it->second.ptr, 0, MEM_RELEASE);
    g_views.erase(it);
    return true;
}

bool VfsFindFirst(const wchar_t* pattern, WIN32_FIND_DATAW* out, HANDLE* outHandle) {
    if (!g_active) return false;
    std::wstring full = FullPath(pattern);
    size_t sl = full.find_last_of(L'\\');
    if (sl == std::wstring::npos) return false;
    std::wstring dirFull = full.substr(0, sl);
    std::wstring pat = full.substr(sl + 1);
    int pi = -1; std::wstring relDir;
    FindRootForDir(dirFull, &pi, relDir);
    if (pi < 0) return false;
    const Pack& pk = g_packs[pi];
    bool virtDir = relDir.empty() || pk.dirs.count(relDir) != 0;
    DWORD pa = pGetFileAttributesW(dirFull.c_str());
    bool physDir = pa != INVALID_FILE_ATTRIBUTES && (pa & FILE_ATTRIBUTE_DIRECTORY);
    if (!virtDir) return false;  // fysieke map (of niets): laat de echte API het doen
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    std::vector<WIN32_FIND_DATAW> items;
    std::unordered_set<std::wstring> seen;
    auto add = [&](const std::wstring& name, bool isDir, uint64_t size) {
        std::wstring low = Lower(name);
        if (!seen.insert(low).second) return;
        WIN32_FIND_DATAW fd{};
        fd.dwFileAttributes = isDir ? FILE_ATTRIBUTE_DIRECTORY : (FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE);
        fd.nFileSizeHigh = (DWORD)(size >> 32);
        fd.nFileSizeLow = (DWORD)size;
        fd.ftCreationTime.dwHighDateTime = fd.ftLastAccessTime.dwHighDateTime = fd.ftLastWriteTime.dwHighDateTime = (DWORD)(kFileTime >> 32);
        fd.ftCreationTime.dwLowDateTime = fd.ftLastAccessTime.dwLowDateTime = fd.ftLastWriteTime.dwLowDateTime = (DWORD)(kFileTime & 0xFFFFFFFFu);
        wcsncpy_s(fd.cFileName, name.c_str(), _TRUNCATE);
        items.push_back(fd);
    };
    std::wstring prefix = relDir.empty() ? L"" : relDir + L"\\";
    for (const auto& d2 : pk.dirs) {
        if (d2.size() <= prefix.size() || !StartsWithI(d2, prefix)) continue;
        std::wstring rest = d2.substr(prefix.size());
        if (rest.find(L'\\') != std::wstring::npos) continue;
        bool m = false;
        WildMatch(pat.c_str(), rest.c_str(), &m);
        if (m) add(rest, true, 0);
    }
    for (const auto& kv : pk.fileMap) {
        const Entry& e = pk.entries[kv.second];
        if (e.lower.size() <= prefix.size() || !StartsWithI(e.lower, prefix)) continue;
        std::wstring restLow = e.lower.substr(prefix.size());
        if (restLow.find(L'\\') != std::wstring::npos) continue;
        bool m = false;
        WildMatch(pat.c_str(), restLow.c_str(), &m);
        if (m) add(e.path.substr(e.path.find_last_of(L'\\') == std::wstring::npos ? 0 : e.path.find_last_of(L'\\') + 1),
                   false, e.size);
    }
    // virtuele aliassen (main\iw4x\stage\* -> iw4x\*)
    for (const auto& kv : pk.aliasMap) {
        if (kv.first.size() <= prefix.size() || !StartsWithI(kv.first, prefix)) continue;
        std::wstring restLow = kv.first.substr(prefix.size());
        if (restLow.find(L'\\') != std::wstring::npos) continue;
        bool m = false;
        WildMatch(pat.c_str(), restLow.c_str(), &m);
        if (m) add(restLow, false, pk.entries[kv.second].size);
    }
    // fysieke inhoud van dezelfde map erbij (loader-subset, eerder weggeschreven bestanden)
    if (physDir) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = pFindFirstFileW((dirFull + L"\\" + pat).c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) continue;
                if (!seen.count(Lower(fd.cFileName)))
                    items.push_back(fd);
            } while (pFindNextFileW(h, &fd));
            pFindClose(h);
        }
    }
    if (items.empty()) { pSetLastError(ERROR_FILE_NOT_FOUND); return false; }
    HANDLE h = MakeFakeHandle();
    if (h == INVALID_HANDLE_VALUE) return false;
    VFind vf; vf.items = std::move(items); vf.idx = 0;
    *out = vf.items[0];
    g_finds[h] = std::move(vf);
    *outHandle = h;
    return true;
}
bool VfsFindNext(HANDLE h, WIN32_FIND_DATAW* out) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_finds.find(h);
    if (it == g_finds.end()) return false;
    if (++it->second.idx >= it->second.items.size()) { pSetLastError(ERROR_NO_MORE_FILES); return false; }
    *out = it->second.items[it->second.idx];
    return true;
}
bool VfsFindClose(HANDLE h) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_finds.find(h);
    if (it == g_finds.end()) return false;
    pCloseHandle(h);
    g_finds.erase(it);
    return true;
}
bool VfsIsMapHandle(HANDLE h) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    return g_maps.count(h) != 0;
}
bool VfsIsFindHandle(HANDLE h) {
    if (!g_active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    return g_finds.count(h) != 0;
}
void VfsLogStats() {
    if (!g_active) return;
    hooks::Log("vfs: " + std::to_string(g_opens) + " opens, " + std::to_string(g_reads) + " reads, " +
               std::to_string(g_misses) + " misses");
}

}  // namespace mw2
