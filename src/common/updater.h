// Gedeelde updater (AGENTS.md 6 en 6.1) voor de mod-launcher en de repack-stub. Alleen headers, eigen code.
// De canonieke versie staat in de mod-repo (mod\src\common\updater.h); repack\build.ps1 kopieert hem naar
// repack\src\common\updater.h. Pas hem alleen hier aan.
//
// Wat het doet:
//   1. GET <api>/repos/patatties/call-of-duty-mw2-online/releases/latest  (3 s timeout, generieke User-Agent)
//   2. Semver-tag vergelijken met de huidige versie.
//   3. Nieuwere release: mw2mod-<versie>.zip (en eventueel mw2-repack-stub-<versie>.exe) plus checksums.txt
//      downloaden naar My Games\...\cache\update\<versie>\ en de SHA-256 controleren. Klopt iets niet: niets installeren.
//   4. Helpers om een zip veilig uit te pakken en bestanden te vervangen met de ".old"-truc
//      (draaiende exe hernoemen, nieuwe op zijn plek, .old bij de volgende start opruimen).
// Nooit blokkeren: elke fout geeft een Status terug en de aanroeper start gewoon met de huidige versie.
//
// Alleen voor tests: omgevingsvariabele MW2_UPDATE_API (bv. http://127.0.0.1:8123) vervangt https://api.github.com.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <cctype>
#include <set>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace mw2upd {

namespace fs = std::filesystem;
using LogFn = std::function<void(const std::string&)>;

inline constexpr char kRepo[] = "patatties/call-of-duty-mw2-online";
inline constexpr char kDefaultApi[] = "https://api.github.com";
inline constexpr wchar_t kEnvApi[] = L"MW2_UPDATE_API";
inline constexpr char kUserAgent[] = "mw2-updater";
inline constexpr int kApiTimeoutMs = 3000;
inline constexpr uint64_t kMaxModZip = 512ull << 20;
inline constexpr uint64_t kMaxStubExe = 64ull << 20;
inline constexpr uint64_t kMaxZipUnpacked = 1024ull << 20;

// ---------------------------------------------------------------- tekst
inline std::wstring WidenU(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
inline std::string NarrowU(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
inline std::string P8(const fs::path& p) { return NarrowU(p.wstring()); }

inline std::string GetEnvA(const wchar_t* name) {
    wchar_t buf[2048];
    DWORD n = GetEnvironmentVariableW(name, buf, 2048);
    if (n == 0 || n >= 2048) return {};
    return NarrowU(std::wstring(buf, n));
}

// ---------------------------------------------------------------- SHA-256 (BCrypt) en CRC-32
class Sha256 {
public:
    Sha256() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) alg_ = nullptr;
        if (alg_ && BCryptCreateHash(alg_, &h_, nullptr, 0, nullptr, 0, 0) != 0) h_ = nullptr;
    }
    ~Sha256() {
        if (h_) BCryptDestroyHash(h_);
        if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
    }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    void Update(const void* p, size_t n) {
        const uint8_t* b = static_cast<const uint8_t*>(p);
        while (n && h_) {
            ULONG c = n > 0x40000000 ? 0x40000000 : (ULONG)n;
            BCryptHashData(h_, (PUCHAR)b, c, 0);
            b += c; n -= c;
        }
    }
    std::string HexFinal() {
        uint8_t d[32] = {};
        if (h_) BCryptFinishHash(h_, d, 32, 0);
        static const char* x = "0123456789abcdef";
        std::string s(64, '0');
        for (int i = 0; i < 32; ++i) { s[i * 2] = x[d[i] >> 4]; s[i * 2 + 1] = x[d[i] & 15]; }
        return s;
    }
private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE h_ = nullptr;
};

inline std::string Sha256Hex(const std::string& data) { Sha256 h; h.Update(data.data(), data.size()); return h.HexFinal(); }
inline std::string Sha256File(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    Sha256 h; std::string buf(1 << 20, '\0');
    while (f.read(buf.data(), (std::streamsize)buf.size()) || f.gcount()) h.Update(buf.data(), (size_t)f.gcount());
    return h.HexFinal();
}

inline uint32_t Crc32(const void* p, size_t n, uint32_t crc = 0) {
    static uint32_t table[256]; static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) { uint32_t c = i; for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; table[i] = c; }
        init = true;
    }
    const uint8_t* b = static_cast<const uint8_t*>(p);
    crc = ~crc;
    while (n--) crc = table[(crc ^ *b++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

// ---------------------------------------------------------------- semver
struct SemVer {
    bool ok = false;
    unsigned long major = 0, minor = 0, patch = 0;
    std::string pre;  // zonder '-'
};

inline SemVer ParseSemVer(std::string s) {
    SemVer v;
    while (!s.empty() && (s.front() == ' ')) s.erase(s.begin());
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(s.begin());
    auto plus = s.find('+'); if (plus != std::string::npos) s.resize(plus);
    auto dash = s.find('-');
    if (dash != std::string::npos) { v.pre = s.substr(dash + 1); s.resize(dash); }
    unsigned long n[3] = {0, 0, 0}; int idx = 0; bool digits = false;
    for (char c : s) {
        if (c >= '0' && c <= '9') { n[idx] = n[idx] * 10 + (unsigned long)(c - '0'); digits = true; if (n[idx] > 100000000ul) return v; }
        else if (c == '.' && digits && idx < 2) { ++idx; digits = false; }
        else return v;
    }
    if (!digits || idx < 1) return v;  // minstens MAJOR.MINOR
    v.major = n[0]; v.minor = n[1]; v.patch = n[2]; v.ok = true;
    return v;
}

// -1: a < b, 0: gelijk, 1: a > b. Een versie zonder pre-release is nieuwer dan dezelfde met pre-release.
inline int CompareSemVer(const SemVer& a, const SemVer& b) {
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
    if (a.pre.empty() && b.pre.empty()) return 0;
    if (a.pre.empty()) return 1;
    if (b.pre.empty()) return -1;
    auto split = [](const std::string& s) { std::vector<std::string> o; std::string c; for (char ch : s) { if (ch == '.') { o.push_back(c); c.clear(); } else c += ch; } o.push_back(c); return o; };
    auto isnum = [](const std::string& s) { return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; }); };
    auto x = split(a.pre), y = split(b.pre);
    for (size_t i = 0; i < x.size() && i < y.size(); ++i) {
        bool nx = isnum(x[i]), ny = isnum(y[i]);
        if (nx && ny) {
            unsigned long long p = std::strtoull(x[i].c_str(), nullptr, 10), q = std::strtoull(y[i].c_str(), nullptr, 10);
            if (p != q) return p < q ? -1 : 1;
        } else if (nx != ny) return nx ? -1 : 1;
        else if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    }
    if (x.size() != y.size()) return x.size() < y.size() ? -1 : 1;
    return 0;
}
inline int CompareVersionStrings(const std::string& a, const std::string& b) { return CompareSemVer(ParseSemVer(a), ParseSemVer(b)); }
inline std::string StripV(const std::string& tag) { return (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) ? tag.substr(1) : tag; }

// ---------------------------------------------------------------- JSON (klein, genoeg voor de releases-API)
struct Json {
    enum T { Null, Bool, Num, Str, Arr, Obj } t = Null;
    std::string s; double n = 0; bool b = false;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;
    const Json* Get(const std::string& k) const {
        if (t != Obj) return nullptr;
        for (auto& kv : o) if (kv.first == k) return &kv.second;
        return nullptr;
    }
    std::string Str_(const std::string& k) const { auto* j = Get(k); return (j && j->t == Str) ? j->s : std::string(); }
};

namespace detail {
struct JP {
    const std::string& s; size_t i = 0; int depth = 0;
    explicit JP(const std::string& x) : s(x) {}
    void Ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i; }
    static void Utf8(std::string& out, unsigned cp) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    }
    bool Hex4(unsigned& v) {
        if (i + 4 > s.size()) return false;
        v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = s[i++]; v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0'); else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10); else return false;
        }
        return true;
    }
    bool String(std::string& out) {
        if (i >= s.size() || s[i] != '"') return false;
        ++i;
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (i >= s.size()) return false;
            char e = s[i++];
            switch (e) {
                case '"': out += '"'; break; case '\\': out += '\\'; break; case '/': out += '/'; break;
                case 'b': out += '\b'; break; case 'f': out += '\f'; break; case 'n': out += '\n'; break;
                case 'r': out += '\r'; break; case 't': out += '\t'; break;
                case 'u': {
                    unsigned cp; if (!Hex4(cp)) return false;
                    if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                        i += 2; unsigned lo; if (!Hex4(lo)) return false;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    Utf8(out, cp); break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool Value(Json& j) {
        if (++depth > 32) return false;
        Ws();
        if (i >= s.size()) return false;
        char c = s[i]; bool ok = false;
        if (c == '{') {
            ++i; j.t = Json::Obj; Ws();
            if (i < s.size() && s[i] == '}') { ++i; ok = true; }
            else for (;;) {
                Ws(); std::string k; if (!String(k)) break;
                Ws(); if (i >= s.size() || s[i] != ':') break; ++i;
                Json v; if (!Value(v)) break;
                j.o.emplace_back(std::move(k), std::move(v));
                Ws(); if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; ok = true; }
                break;
            }
        } else if (c == '[') {
            ++i; j.t = Json::Arr; Ws();
            if (i < s.size() && s[i] == ']') { ++i; ok = true; }
            else for (;;) {
                Json v; if (!Value(v)) break;
                j.a.push_back(std::move(v));
                Ws(); if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; ok = true; }
                break;
            }
        } else if (c == '"') { j.t = Json::Str; ok = String(j.s); }
        else if (s.compare(i, 4, "true") == 0) { j.t = Json::Bool; j.b = true; i += 4; ok = true; }
        else if (s.compare(i, 5, "false") == 0) { j.t = Json::Bool; i += 5; ok = true; }
        else if (s.compare(i, 4, "null") == 0) { i += 4; ok = true; }
        else {
            size_t st = i;
            while (i < s.size() && (std::isdigit((unsigned char)s[i]) || s[i] == '-' || s[i] == '+' || s[i] == '.' || s[i] == 'e' || s[i] == 'E')) ++i;
            if (i > st) { j.t = Json::Num; j.n = std::strtod(s.substr(st, i - st).c_str(), nullptr); ok = true; }
        }
        --depth;
        return ok;
    }
};
}  // namespace detail

inline bool ParseJson(const std::string& text, Json& out) {
    detail::JP p(text);
    if (!p.Value(out)) return false;
    p.Ws();
    return p.i == text.size();
}

// ---------------------------------------------------------------- release en checksums.txt
struct Asset { std::string name, url; uint64_t size = 0; };
struct Release {
    std::string tag, version;  // tag "v1.2.3" -> version "1.2.3"
    std::vector<Asset> assets;
    const Asset* Find(const std::string& name) const { for (auto& a : assets) if (a.name == name) return &a; return nullptr; }
};

inline bool ParseRelease(const std::string& body, Release& r, std::string& err) {
    Json j;
    if (!ParseJson(body, j) || j.t != Json::Obj) { err = "antwoord is geen geldige JSON"; return false; }
    r.tag = j.Str_("tag_name");
    if (r.tag.empty()) { err = "release zonder tag_name"; return false; }
    r.version = StripV(r.tag);
    if (!ParseSemVer(r.version).ok) { err = "tag is geen semver: " + r.tag; return false; }
    if (auto* as = j.Get("assets"); as && as->t == Json::Arr)
        for (auto& a : as->a) {
            Asset x; x.name = a.Str_("name"); x.url = a.Str_("browser_download_url");
            if (auto* sz = a.Get("size"); sz && sz->t == Json::Num && sz->n >= 0) x.size = (uint64_t)sz->n;
            if (!x.name.empty() && !x.url.empty()) r.assets.push_back(std::move(x));
        }
    return true;
}

// "<sha256>  <naam>" (sha256sum-stijl, ook "*naam" voor binair). Geeft naam -> hash (kleine letters).
inline std::map<std::string, std::string> ParseChecksums(const std::string& text) {
    std::map<std::string, std::string> m;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t e = text.find('\n', pos);
        std::string line = text.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        pos = e == std::string::npos ? text.size() + 1 : e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.size() > 3 && (uint8_t)line[0] == 0xEF && (uint8_t)line[1] == 0xBB && (uint8_t)line[2] == 0xBF) line.erase(0, 3);
        if (line.size() < 66) continue;
        std::string h = line.substr(0, 64);
        bool hex = std::all_of(h.begin(), h.end(), [](char c) { return std::isxdigit((unsigned char)c) != 0; });
        if (!hex || (line[64] != ' ' && line[64] != '\t')) continue;
        size_t k = 64; while (k < line.size() && (line[k] == ' ' || line[k] == '\t' || line[k] == '*')) ++k;
        std::string name = line.substr(k);
        if (name.empty()) continue;
        for (char& c : h) c = (char)std::tolower((unsigned char)c);
        m[name] = h;
    }
    return m;
}

// ---------------------------------------------------------------- HTTP (WinHTTP)
struct HttpResult {
    bool netOk = false;   // verbinding en antwoord ontvangen
    DWORD status = 0;     // HTTP-status
    DWORD winErr = 0;     // WinHTTP-fout als netOk == false
    std::string body;     // bij toFile leeg
    bool tooBig = false;
    bool ioError = false;
};

inline HttpResult HttpGet(const std::string& url, int timeoutMs, uint64_t maxBytes, const fs::path* toFile, const char* accept) {
    HttpResult res;
    std::wstring wurl = WidenU(url);
    URL_COMPONENTS uc{}; uc.dwStructSize = sizeof uc;
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) { res.winErr = GetLastError(); return res; }
    std::wstring target(path, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength) target.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    bool secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
    std::wstring h(host, uc.dwHostNameLength);
    bool local = h == L"127.0.0.1" || h == L"localhost" || h == L"[::1]" || h == L"::1";
    HINTERNET s = WinHttpOpen(WidenU(kUserAgent).c_str(), local ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) { res.winErr = GetLastError(); return res; }
    WinHttpSetTimeouts(s, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    HINTERNET c = WinHttpConnect(s, h.c_str(), uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         secure ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    std::wstring hdr = L"Accept: " + WidenU(accept) + L"\r\n";
    HANDLE out = INVALID_HANDLE_VALUE;
    if (r && WinHttpSendRequest(r, hdr.c_str(), (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
        res.netOk = true;
        DWORD len = sizeof res.status;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &res.status, &len, WINHTTP_NO_HEADER_INDEX);
        if (res.status == 200) {
            if (toFile) {
                std::error_code ec; fs::create_directories(toFile->parent_path(), ec);
                out = CreateFileW(toFile->c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (out == INVALID_HANDLE_VALUE) res.ioError = true;
            }
            uint64_t total = 0; DWORD avail = 0;
            std::string chunk;
            while (!res.ioError && WinHttpQueryDataAvailable(r, &avail) && avail) {
                chunk.resize(avail); DWORD got = 0;
                if (!WinHttpReadData(r, chunk.data(), avail, &got) || !got) { res.netOk = false; res.winErr = GetLastError(); break; }
                total += got;
                if (total > maxBytes) { res.tooBig = true; break; }
                if (out != INVALID_HANDLE_VALUE) { DWORD w = 0; if (!WriteFile(out, chunk.data(), got, &w, nullptr) || w != got) res.ioError = true; }
                else res.body.append(chunk.data(), got);
            }
            if (!res.tooBig && !res.ioError && res.netOk && WinHttpQueryDataAvailable(r, &avail) == FALSE) { res.netOk = false; res.winErr = GetLastError(); }
        }
    } else {
        res.winErr = GetLastError();
    }
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    if (toFile && (!res.netOk || res.status != 200 || res.tooBig || res.ioError)) { std::error_code ec; fs::remove(*toFile, ec); }
    return res;
}

// Als HttpGet, maar geeft na hooguit deadlineMs op (WinHTTP kan een hangende server nog een keer proberen);
// de achtergebleven thread stoort niets: de toestand is gedeeld en wordt door de thread zelf opgeruimd.
inline HttpResult HttpGetDeadline(const std::string& url, int timeoutMs, int deadlineMs, uint64_t maxBytes, const char* accept) {
    struct State { std::mutex m; std::condition_variable cv; bool done = false; HttpResult r; };
    auto st = std::make_shared<State>();
    std::thread([st, url, timeoutMs, maxBytes, accept] {
        HttpResult r = HttpGet(url, timeoutMs, maxBytes, nullptr, accept);
        std::lock_guard<std::mutex> lk(st->m); st->r = std::move(r); st->done = true; st->cv.notify_all();
    }).detach();
    std::unique_lock<std::mutex> lk(st->m);
    if (st->cv.wait_for(lk, std::chrono::milliseconds(deadlineMs), [&] { return st->done; })) return st->r;
    HttpResult r; r.winErr = ERROR_WINHTTP_TIMEOUT;
    return r;
}

// ---------------------------------------------------------------- bestanden en mappen
inline bool WriteFileAtomic(const fs::path& p, const std::string& data) {
    std::error_code ec; fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p; tmp += L".tmp";
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); f.write(data.data(), (std::streamsize)data.size()); if (!f) return false; }
    return MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}
inline std::string ReadFileAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

// Kan er in deze map een bestand worden aangemaakt (en dus hernoemd/vervangen)?
inline bool IsWritableDir(const fs::path& dir) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return false;
    fs::path t = dir / (L".mw2-schrijftest-" + std::to_wstring(GetCurrentProcessId()));
    HANDLE h = CreateFileW(t.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

inline fs::path UpdateCacheDir(const fs::path& myGames) { return myGames / L"cache" / L"update"; }

// Persistente optie "updates uitstellen": config\update.cfg met de regel "postpone=1".
inline bool ReadPostpone(const fs::path& myGames) {
    std::string t = ReadFileAll(myGames / L"config" / L"update.cfg");
    size_t pos = 0; bool v = false;
    while (pos < t.size()) {
        size_t e = t.find('\n', pos); if (e == std::string::npos) e = t.size();
        std::string line = t.substr(pos, e - pos); pos = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("postpone=", 0) == 0) { std::string x = line.substr(9); v = (x == "1" || x == "true" || x == "ja"); }
    }
    return v;
}
inline bool WritePostpone(const fs::path& myGames, bool on) {
    return WriteFileAtomic(myGames / L"config" / L"update.cfg",
                           std::string("# updates uitstellen (1 = geen update-controle bij het starten)\r\npostpone=") + (on ? "1" : "0") + "\r\n");
}

// ---------------------------------------------------------------- inflate (RFC 1951), naar het voorbeeld van zlib's puff
namespace detail {
struct Huff { short count[16]; short symbol[288]; };
struct Inflater {
    const uint8_t* in; size_t inLen, inPos = 0; uint32_t bitbuf = 0; int bitcnt = 0;
    std::string& out; size_t maxOut;
    Inflater(const uint8_t* i, size_t n, std::string& o, size_t m) : in(i), inLen(n), out(o), maxOut(m) {}
    [[noreturn]] void Fail(const char* m) { throw std::runtime_error(m); }
    int Bits(int need) {
        long val = bitbuf;
        while (bitcnt < need) {
            if (inPos >= inLen) Fail("onverwacht einde van gecomprimeerde data");
            val |= (long)in[inPos++] << bitcnt; bitcnt += 8;
        }
        bitbuf = (uint32_t)(val >> need); bitcnt -= need;
        return (int)(val & ((1L << need) - 1));
    }
    static int Construct(Huff* h, const short* length, int n) {
        for (int l = 0; l <= 15; ++l) h->count[l] = 0;
        for (int s = 0; s < n; ++s) h->count[length[s]]++;
        if (h->count[0] == n) return 0;
        int left = 1;
        for (int l = 1; l <= 15; ++l) { left <<= 1; left -= h->count[l]; if (left < 0) return left; }
        short offs[16]; offs[1] = 0;
        for (int l = 1; l < 15; ++l) offs[l + 1] = (short)(offs[l] + h->count[l]);
        for (int s = 0; s < n; ++s) if (length[s]) h->symbol[offs[length[s]]++] = (short)s;
        return left;
    }
    int Decode(const Huff* h) {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l <= 15; ++l) {
            code |= Bits(1);
            int count = h->count[l];
            if (code - count < first) return h->symbol[index + (code - first)];
            index += count; first += count; first <<= 1; code <<= 1;
        }
        Fail("ongeldige Huffman-code");
    }
    void Put(uint8_t c) { if (out.size() >= maxOut) Fail("uitgepakte data groter dan opgegeven"); out += (char)c; }
    void Codes(const Huff* lc, const Huff* dc) {
        static const short lens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const short dists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int sym = Decode(lc);
            if (sym < 256) Put((uint8_t)sym);
            else if (sym == 256) return;
            else {
                sym -= 257; if (sym >= 29) Fail("ongeldig lengte-symbool");
                int len = lens[sym] + Bits(lext[sym]);
                int ds = Decode(dc); if (ds >= 30) Fail("ongeldig afstand-symbool");
                size_t dist = (size_t)dists[ds] + (size_t)Bits(dext[ds]);
                if (dist > out.size()) Fail("afstand voorbij begin van de data");
                for (int k = 0; k < len; ++k) Put((uint8_t)out[out.size() - dist]);
            }
        }
    }
    void Run() {
        int last;
        do {
            last = Bits(1);
            int type = Bits(2);
            if (type == 0) {
                bitbuf = 0; bitcnt = 0;
                if (inPos + 4 > inLen) Fail("afgebroken stored-blok");
                unsigned len = in[inPos] | (in[inPos + 1] << 8), nlen = in[inPos + 2] | (in[inPos + 3] << 8);
                inPos += 4;
                if (len != (~nlen & 0xFFFF)) Fail("stored-blok: lengte klopt niet");
                if (inPos + len > inLen) Fail("stored-blok voorbij einde");
                if (out.size() + len > maxOut) Fail("uitgepakte data groter dan opgegeven");
                out.append((const char*)in + inPos, len); inPos += len;
            } else if (type == 1) {
                Huff lc, dc; short l[288];
                int s = 0; for (; s < 144; ++s) l[s] = 8; for (; s < 256; ++s) l[s] = 9; for (; s < 280; ++s) l[s] = 7; for (; s < 288; ++s) l[s] = 8;
                Construct(&lc, l, 288);
                for (s = 0; s < 30; ++s) l[s] = 5;
                Construct(&dc, l, 30);
                Codes(&lc, &dc);
            } else if (type == 2) {
                static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                int nlen = Bits(5) + 257, ndist = Bits(5) + 1, ncode = Bits(4) + 4;
                if (nlen > 286 || ndist > 30) Fail("te veel codes");
                short l[320]; int idx;
                for (idx = 0; idx < ncode; ++idx) l[order[idx]] = (short)Bits(3);
                for (; idx < 19; ++idx) l[order[idx]] = 0;
                Huff lc, dc;
                if (Construct(&lc, l, 19) != 0) Fail("onvolledige code-lengtecode");
                idx = 0;
                while (idx < nlen + ndist) {
                    int sym = Decode(&lc);
                    if (sym < 16) l[idx++] = (short)sym;
                    else {
                        int len = 0, rep;
                        if (sym == 16) { if (idx == 0) Fail("herhaling zonder begin"); len = l[idx - 1]; rep = 3 + Bits(2); }
                        else if (sym == 17) rep = 3 + Bits(3); else rep = 11 + Bits(7);
                        if (idx + rep > nlen + ndist) Fail("te veel lengtes");
                        while (rep--) l[idx++] = (short)len;
                    }
                }
                if (l[256] == 0) Fail("geen einde-blok-code");
                int e1 = Construct(&lc, l, nlen);
                if (e1 < 0 || (e1 > 0 && nlen - lc.count[0] != 1)) Fail("ongeldige lengtecode");
                int e2 = Construct(&dc, l + nlen, ndist);
                if (e2 < 0 || (e2 > 0 && ndist - dc.count[0] != 1)) Fail("ongeldige afstandscode");
                Codes(&lc, &dc);
            } else Fail("ongeldig bloktype");
        } while (!last);
    }
};
}  // namespace detail

inline bool Inflate(const uint8_t* in, size_t n, size_t expectOut, std::string& out, std::string& err) {
    out.clear(); out.reserve(expectOut);
    try { detail::Inflater f(in, n, out, expectOut); f.Run(); }
    catch (const std::exception& e) { err = e.what(); return false; }
    return true;
}

// ---------------------------------------------------------------- zip (alleen lezen; stored en deflate, geen zip64/versleuteling)
struct ZipEntry {
    std::string name;  // zoals in de zip
    uint16_t method = 0, flags = 0;
    uint32_t crc = 0, csize = 0, usize = 0, localOff = 0;
    bool IsDir() const { return !name.empty() && (name.back() == '/' || name.back() == '\\'); }
};

inline uint16_t Rd16(const std::string& d, size_t o) { return (uint16_t)((uint8_t)d[o] | ((uint8_t)d[o + 1] << 8)); }
inline uint32_t Rd32(const std::string& d, size_t o) { return (uint32_t)Rd16(d, o) | ((uint32_t)Rd16(d, o + 2) << 16); }

inline bool ZipList(const std::string& d, std::vector<ZipEntry>& out, std::string& err) {
    out.clear();
    if (d.size() < 22) { err = "zip te klein"; return false; }
    size_t eocd = std::string::npos;
    size_t lo = d.size() > 22 + 65535 ? d.size() - 22 - 65535 : 0;
    for (size_t i = d.size() - 22 + 1; i-- > lo;) if (Rd32(d, i) == 0x06054b50) { eocd = i; break; }
    if (eocd == std::string::npos) { err = "geen zip (end-of-central-directory ontbreekt)"; return false; }
    unsigned count = Rd16(d, eocd + 10); uint32_t cdSize = Rd32(d, eocd + 12), cdOff = Rd32(d, eocd + 16);
    if (count == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOff == 0xFFFFFFFFu) { err = "zip64 wordt niet ondersteund"; return false; }
    if ((uint64_t)cdOff + cdSize > d.size()) { err = "zip beschadigd (central directory)"; return false; }
    size_t p = cdOff;
    for (unsigned i = 0; i < count; ++i) {
        if (p + 46 > d.size() || Rd32(d, p) != 0x02014b50) { err = "zip beschadigd (centrale map)"; return false; }
        ZipEntry e;
        e.flags = Rd16(d, p + 8); e.method = Rd16(d, p + 10); e.crc = Rd32(d, p + 16); e.csize = Rd32(d, p + 20); e.usize = Rd32(d, p + 24);
        unsigned nl = Rd16(d, p + 28), xl = Rd16(d, p + 30), cl = Rd16(d, p + 32);
        e.localOff = Rd32(d, p + 42);
        if (p + 46 + nl + xl + cl > d.size()) { err = "zip beschadigd (naam)"; return false; }
        e.name = d.substr(p + 46, nl);
        if (e.csize == 0xFFFFFFFFu || e.usize == 0xFFFFFFFFu) { err = "zip64 wordt niet ondersteund"; return false; }
        out.push_back(std::move(e));
        p += 46 + nl + xl + cl;
    }
    return true;
}

inline bool ZipRead(const std::string& d, const ZipEntry& e, std::string& out, std::string& err) {
    if (e.flags & 1) { err = "versleutelde zip-entry: " + e.name; return false; }
    if (e.usize > kMaxZipUnpacked) { err = "entry te groot: " + e.name; return false; }
    if ((uint64_t)e.localOff + 30 > d.size() || Rd32(d, e.localOff) != 0x04034b50) { err = "zip beschadigd (lokale header): " + e.name; return false; }
    size_t data = (size_t)e.localOff + 30 + Rd16(d, e.localOff + 26) + Rd16(d, e.localOff + 28);
    if ((uint64_t)data + e.csize > d.size()) { err = "zip beschadigd (data voorbij einde): " + e.name; return false; }
    if (e.method == 0) {
        if (e.csize != e.usize) { err = "stored-entry met ongelijke groottes: " + e.name; return false; }
        out.assign(d, data, e.csize);
    } else if (e.method == 8) {
        std::string ierr;
        if (!Inflate((const uint8_t*)d.data() + data, e.csize, e.usize, out, ierr)) { err = "uitpakken mislukt (" + ierr + "): " + e.name; return false; }
        if (out.size() != e.usize) { err = "uitgepakte grootte klopt niet: " + e.name; return false; }
    } else { err = "niet-ondersteunde compressiemethode " + std::to_string(e.method) + ": " + e.name; return false; }
    if (Crc32(out.data(), out.size()) != e.crc) { err = "CRC-32 klopt niet: " + e.name; return false; }
    return true;
}

// Veilig relatief pad ('\' als scheiding) of leeg bij een onveilig pad (.., absoluut, schijfletter, stream-naam).
inline std::string SafeRelPath(const std::string& name) {
    std::string out, comp;
    auto flush = [&]() -> bool {
        if (comp.empty()) return true;               // dubbele of voorste '/' negeren
        if (comp == "." ) { comp.clear(); return true; }
        if (comp == "..") return false;
        if (comp.back() == '.' || comp.back() == ' ') return false;
        if (!out.empty()) out += '\\';
        out += comp; comp.clear(); return true;
    };
    if (!name.empty() && (name[0] == '/' || name[0] == '\\')) return {};
    for (char c : name) {
        if ((unsigned char)c < 32 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return {};
        if (c == '/' || c == '\\') { if (!flush()) return {}; } else comp += c;
    }
    if (!flush()) return {};
    return out;
}

// Pakt de zip uit in destDir (die eerst leeg wordt gemaakt). Alle entries worden gecontroleerd (pad, CRC, totale grootte).
inline bool ExtractZip(const fs::path& zipPath, const fs::path& destDir, std::vector<std::string>* rel, std::string& err) {
    std::string d = ReadFileAll(zipPath);
    if (d.empty()) { err = "zip niet leesbaar: " + P8(zipPath); return false; }
    std::vector<ZipEntry> es;
    if (!ZipList(d, es, err)) return false;
    uint64_t total = 0;
    for (auto& e : es) { total += e.usize; if (total > kMaxZipUnpacked) { err = "zip pakt groter uit dan toegestaan"; return false; } }
    std::error_code ec;
    fs::remove_all(destDir, ec);
    fs::create_directories(destDir, ec);
    if (rel) rel->clear();
    std::vector<std::string> seen;
    for (auto& e : es) {
        std::string rp = SafeRelPath(e.name);
        if (rp.empty()) { err = "onveilig pad in zip: " + e.name; return false; }
        if (e.IsDir()) { fs::create_directories(destDir / WidenU(rp), ec); continue; }
        std::string data;
        if (!ZipRead(d, e, data, err)) return false;
        fs::path dst = destDir / WidenU(rp);
        fs::create_directories(dst.parent_path(), ec);
        std::ofstream f(dst, std::ios::binary | std::ios::trunc);
        f.write(data.data(), (std::streamsize)data.size());
        if (!f) { err = "schrijven mislukt: " + P8(dst); return false; }
        if (rel) rel->push_back(rp);
    }
    if (rel) std::sort(rel->begin(), rel->end());
    return true;
}

// ---------------------------------------------------------------- installeren met de ".old"-truc
inline fs::path CleanupListPath(const fs::path& myGames) { return UpdateCacheDir(myGames) / L"cleanup.txt"; }

inline void AddCleanup(const fs::path& myGames, const std::vector<fs::path>& files) {
    if (files.empty()) return;
    std::ofstream f(CleanupListPath(myGames), std::ios::app | std::ios::binary);
    for (auto& p : files) f << P8(p) << "\n";
}

// Verwijdert de .old-bestanden van een vorige update. Wat nog in gebruik is, blijft in de lijst staan.
inline void CleanupOld(const fs::path& myGames, const LogFn& log) {
    fs::path lst = CleanupListPath(myGames);
    std::string t = ReadFileAll(lst);
    if (t.empty()) return;
    std::string keep; int removed = 0, kept = 0;
    size_t pos = 0;
    while (pos < t.size()) {
        size_t e = t.find('\n', pos); if (e == std::string::npos) e = t.size();
        std::string line = t.substr(pos, e - pos); pos = e + 1;
        while (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        fs::path p = WidenU(line);
        if (!fs::exists(p) || DeleteFileW(p.c_str())) ++removed;
        else { keep += line + "\n"; ++kept; }
    }
    if (keep.empty()) { DeleteFileW(lst.c_str()); } else WriteFileAtomic(lst, keep);
    if (log) log("update: .old-bestanden opgeruimd: " + std::to_string(removed) + (kept ? ", nog in gebruik: " + std::to_string(kept) : std::string()));
}

// Vervangt één bestand: dst -> dst.old, nieuw -> dst. Geeft het .old-pad terug (leeg als dst nog niet bestond).
struct Replaced { fs::path dst, old; bool hadOld = false; };

inline bool ReplaceFile(const fs::path& src, const fs::path& dst, Replaced& rep, std::string& err) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    fs::path tmp = dst; tmp += L".new";
    DeleteFileW(tmp.c_str());
    if (!CopyFileW(src.c_str(), tmp.c_str(), FALSE)) { err = "kopieren mislukt naar " + P8(tmp) + " (fout " + std::to_string(GetLastError()) + ")"; return false; }
    rep.dst = dst; rep.hadOld = false;
    if (fs::exists(dst, ec)) {
        rep.old = dst; rep.old += L".old";
        DeleteFileW(rep.old.c_str());  // een achtergebleven .old van eerder (niet meer in gebruik)
        if (!MoveFileExW(dst.c_str(), rep.old.c_str(), 0)) {
            err = "kan " + P8(dst) + " niet hernoemen naar .old (fout " + std::to_string(GetLastError()) + ")";
            DeleteFileW(tmp.c_str()); return false;
        }
        rep.hadOld = true;
    }
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), 0)) {
        err = "kan nieuw bestand niet plaatsen: " + P8(dst) + " (fout " + std::to_string(GetLastError()) + ")";
        if (rep.hadOld) MoveFileExW(rep.old.c_str(), dst.c_str(), 0);
        DeleteFileW(tmp.c_str()); return false;
    }
    return true;
}

inline void Rollback(std::vector<Replaced>& done) {
    for (auto it = done.rbegin(); it != done.rend(); ++it) {
        DeleteFileW(it->dst.c_str());
        if (it->hadOld) MoveFileExW(it->old.c_str(), it->dst.c_str(), 0);
    }
    done.clear();
}

struct InstallResult { bool ok = false; bool selfReplaced = false; std::string err; size_t files = 0; size_t removed = 0; };

// Manifest van geinstalleerde bestanden, in de mod-root: per regel "<sha256>  <relatief pad>".
// Bij de volgende update worden bestanden uit het oude manifest die niet meer in de nieuwe zip zitten verwijderd.
inline const wchar_t* ManifestName() { return L"mw2mod-files.txt"; }

struct ManifestEntry { std::string sha, rel; };

// Leest het manifest; found=false als het ontbreekt. Onveilige of ongeldige regels worden overgeslagen en gelogd.
inline std::vector<ManifestEntry> ReadManifest(const fs::path& root, bool& found, const LogFn& log) {
    std::vector<ManifestEntry> v;
    std::error_code ec;
    fs::path mp = root / ManifestName();
    found = fs::is_regular_file(mp, ec);
    if (!found) return v;
    std::string t = ReadFileAll(mp);
    size_t pos = 0;
    while (pos < t.size()) {
        size_t e = t.find('\n', pos); if (e == std::string::npos) e = t.size();
        std::string line = t.substr(pos, e - pos); pos = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty()) continue;
        if (line.size() < 67 || line[64] != ' ' || line[65] != ' ') { if (log) log("update: manifest: regel overgeslagen (ongeldig formaat)"); continue; }
        std::string rp = SafeRelPath(line.substr(66));
        if (rp.empty()) { if (log) log("update: manifest: onveilig pad genegeerd: " + line.substr(66)); continue; }
        v.push_back({ line.substr(0, 64), rp });
    }
    return v;
}

inline std::string LowerPath(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }

// Verwijdert bestanden die in het oude manifest staan maar niet meer in de nieuwe lijst (newRel). Alleen binnen root,
// nooit iets dat niet in het oude manifest staat. Een bestand dat in gebruik is gaat via .old naar de opruimlijst.
inline size_t RemoveStale(const fs::path& root, const std::vector<ManifestEntry>& oldM, const std::vector<std::string>& newRel,
                          const fs::path& myGames, const LogFn& log) {
    std::set<std::string> keep;
    for (auto& r : newRel) keep.insert(LowerPath(r));
    keep.insert(LowerPath(P8(ManifestName()))); keep.insert("mw2mod-installed.txt");
    std::error_code ec;
    fs::path rootC = fs::weakly_canonical(root, ec);
    size_t removed = 0;
    std::vector<fs::path> olds;
    for (auto& m : oldM) {
        if (keep.count(LowerPath(m.rel))) continue;
        fs::path f = root / WidenU(m.rel);
        fs::path fc = fs::weakly_canonical(f, ec);
        auto rel = fc.lexically_relative(rootC);   // moet echt binnen de root liggen
        if (rel.empty() || *rel.begin() == L"..") { if (log) log("update: niet verwijderd (buiten de mod-map): " + m.rel); continue; }
        if (fs::is_symlink(f, ec) || !fs::is_regular_file(f, ec)) continue;   // al weg, een map of een link: niets doen
        std::string why;
        if (DeleteFileW(f.c_str())) why = "verwijderd";
        else {
            fs::path old = f; old += L".old";
            DeleteFileW(old.c_str());
            if (MoveFileExW(f.c_str(), old.c_str(), 0)) { olds.push_back(old); why = "in gebruik, hernoemd naar .old en opgeruimd bij de volgende start"; }
            else { if (log) log("update: kan verouderd bestand niet verwijderen: " + m.rel + " (fout " + std::to_string(GetLastError()) + ")"); continue; }
        }
        ++removed;
        if (log) log("update: verouderd bestand " + why + ": " + m.rel);
        // lege mappen binnen de root opruimen (fs::remove faalt bij een niet-lege map)
        for (fs::path d = f.parent_path(); !d.empty() && fs::weakly_canonical(d, ec) != rootC; d = d.parent_path()) { if (!fs::remove(d, ec)) break; }
    }
    AddCleanup(myGames, olds);
    return removed;
}


// Pakt zipPath uit naar stageDir en zet alle bestanden in root (bestaande bestanden gaan naar .old).
// Na succes: verouderde bestanden (oud manifest minus nieuwe zip) verwijderen en het nieuwe manifest schrijven.
// Bij een fout wordt alles teruggezet. selfExe: pad van de draaiende exe (om te melden dat die vervangen is).
inline InstallResult InstallZipInto(const fs::path& zipPath, const fs::path& stageDir, const fs::path& root, const fs::path& selfExe,
                                    const fs::path& myGames, const LogFn& log) {
    InstallResult r;
    std::vector<std::string> rel;
    if (!ExtractZip(zipPath, stageDir, &rel, r.err)) return r;
    if (rel.empty()) { r.err = "zip bevat geen bestanden"; return r; }
    bool hadManifest = false;
    std::vector<ManifestEntry> oldM = ReadManifest(root, hadManifest, log);
    std::vector<Replaced> done;
    std::error_code ec;
    for (auto& rp : rel) {
        Replaced rep;
        fs::path dst = root / WidenU(rp);
        if (!ReplaceFile(stageDir / WidenU(rp), dst, rep, r.err)) { Rollback(done); fs::remove_all(stageDir, ec); return r; }
        done.push_back(rep);
        if (!selfExe.empty() && fs::equivalent(dst, selfExe, ec)) r.selfReplaced = true;
    }
    std::vector<fs::path> olds;
    for (auto& d : done) if (d.hadOld) olds.push_back(d.old);
    AddCleanup(myGames, olds);
    r.files = done.size(); r.ok = true;
    std::string man;
    for (auto& rp : rel) man += Sha256File(stageDir / WidenU(rp)) + "  " + rp + "\n";
    fs::remove_all(stageDir, ec);
    if (log) log("update: " + std::to_string(r.files) + " bestanden geinstalleerd in " + P8(root));
    if (hadManifest) r.removed = RemoveStale(root, oldM, rel, myGames, log);
    else if (log) log("update: geen oud manifest (" + P8(ManifestName()) + "): niets verwijderd");
    if (!WriteFileAtomic(root / ManifestName(), man) && log) log("update: manifest schrijven mislukt");
    return r;
}

// ---------------------------------------------------------------- controleren en downloaden
enum class Status { UpToDate, NoRelease, Unreachable, RateLimited, HttpError, BadRelease, BadChecksum, DownloadFailed, Ready };

inline const char* StatusName(Status s) {
    switch (s) {
        case Status::UpToDate: return "actueel"; case Status::NoRelease: return "geen release (404)";
        case Status::Unreachable: return "niet bereikbaar"; case Status::RateLimited: return "rate limit";
        case Status::HttpError: return "http-fout"; case Status::BadRelease: return "ongeldige release";
        case Status::BadChecksum: return "checksum onjuist"; case Status::DownloadFailed: return "download mislukt";
        case Status::Ready: return "klaar om te installeren";
    }
    return "?";
}

struct Params {
    fs::path myGames;
    std::string curMod;            // huidige mod-versie
    std::string curStub;           // huidige stub-versie (alleen repack)
    bool wantStub = false;         // repack: ook een nieuwe stub overwegen
    LogFn log;
};

struct Prepared {
    Status st = Status::UpToDate;
    std::string err, tag, version;
    bool hasMod = false, hasStub = false;
    fs::path modZip, stubExe, dir;
    std::string stubVersion;
};

inline std::string ApiBase() {
    std::string b = GetEnvA(kEnvApi);
    while (!b.empty() && b.back() == '/') b.pop_back();
    return b.empty() ? std::string(kDefaultApi) : b;
}

// Een asset-URL moet bij onze repo horen (of, in testmodus, bij de test-API).
inline bool TrustedAssetUrl(const std::string& url) {
    std::string ov = GetEnvA(kEnvApi);
    if (!ov.empty()) { std::string b = ApiBase(); return url.rfind(b + "/", 0) == 0; }
    return url.rfind(std::string("https://github.com/") + kRepo + "/releases/download/", 0) == 0;
}

inline Prepared CheckAndDownload(const Params& pp) {
    Prepared out;
    auto L = [&](const std::string& s) { if (pp.log) pp.log(s); };
    std::string base = ApiBase();
    if (base != kDefaultApi) L("update: let op, API-basis overschreven via MW2_UPDATE_API: " + base);
    std::string url = base + "/repos/" + kRepo + "/releases/latest";
    DWORD t0 = GetTickCount();
    HttpResult h = HttpGetDeadline(url, kApiTimeoutMs, kApiTimeoutMs + 500, 1u << 20, "application/vnd.github+json");
    DWORD ms = GetTickCount() - t0;
    if (!h.netOk) {
        out.st = Status::Unreachable; out.err = "fout " + std::to_string(h.winErr) + ", " + std::to_string(ms) + " ms";
        L("update: GitHub niet bereikbaar (" + out.err + "), start met de huidige versie"); return out;
    }
    if (h.status == 404) { out.st = Status::NoRelease; L("update: nog geen release in " + std::string(kRepo) + " (404), start met de huidige versie"); return out; }
    if (h.status == 403 || h.status == 429) { out.st = Status::RateLimited; L("update: rate limit of toegang geweigerd (HTTP " + std::to_string(h.status) + "), start met de huidige versie"); return out; }
    if (h.status != 200 || h.tooBig) { out.st = Status::HttpError; out.err = "HTTP " + std::to_string(h.status); L("update: onverwachte " + out.err + ", start met de huidige versie"); return out; }
    Release rel;
    if (!ParseRelease(h.body, rel, out.err)) { out.st = Status::BadRelease; L("update: " + out.err + ", start met de huidige versie"); return out; }
    out.tag = rel.tag; out.version = rel.version;

    // Wat is er nodig?
    bool newer = CompareVersionStrings(rel.version, pp.curMod) > 0;
    const Asset* modA = newer ? rel.Find("mw2mod-" + rel.version + ".zip") : nullptr;
    const Asset* stubA = nullptr; std::string stubVer;
    if (pp.wantStub)
        for (auto& a : rel.assets) {
            const std::string pre = "mw2-repack-stub-", suf = ".exe";
            if (a.name.size() > pre.size() + suf.size() && a.name.rfind(pre, 0) == 0 && a.name.compare(a.name.size() - suf.size(), suf.size(), suf) == 0) {
                std::string v = a.name.substr(pre.size(), a.name.size() - pre.size() - suf.size());
                if (ParseSemVer(v).ok && CompareVersionStrings(v, pp.curStub) > 0 && (!stubA || CompareVersionStrings(v, stubVer) > 0)) { stubA = &a; stubVer = v; }
            }
        }
    if (newer && !modA) L("update: release " + rel.tag + " heeft geen mw2mod-" + rel.version + ".zip");
    if (!modA && !stubA) {
        out.st = newer ? Status::BadRelease : Status::UpToDate;
        L(newer ? "update: release " + rel.tag + " bevat niets om te installeren, start met de huidige versie"
                : "update: mod " + pp.curMod + " is actueel (laatste release " + rel.tag + ")");
        return out;
    }
    L("update: release " + rel.tag + " gevonden (huidig " + pp.curMod + ")" + (modA ? ", mod-pakket" : "") + (stubA ? ", nieuwe stub " + stubVer : ""));
    for (const Asset* a : {modA, stubA}) if (a && !TrustedAssetUrl(a->url)) { out.st = Status::BadRelease; out.err = "asset-URL hoort niet bij " + std::string(kRepo) + ": " + a->url; L("update: " + out.err); return out; }
    const Asset* sumA = rel.Find("checksums.txt");
    if (!sumA || !TrustedAssetUrl(sumA->url)) { out.st = Status::BadChecksum; out.err = "release heeft geen checksums.txt"; L("update: " + out.err + ", niet installeren"); return out; }

    fs::path dir = UpdateCacheDir(pp.myGames) / WidenU(rel.version);
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    out.dir = dir;
    HttpResult sh = HttpGet(sumA->url, kApiTimeoutMs * 3, 1u << 20, nullptr, "application/octet-stream");
    if (!sh.netOk || sh.status != 200 || sh.tooBig) { out.st = Status::DownloadFailed; out.err = "checksums.txt downloaden mislukt (HTTP " + std::to_string(sh.status) + ", fout " + std::to_string(sh.winErr) + ")"; L("update: " + out.err); return out; }
    auto sums = ParseChecksums(sh.body);

    auto fetch = [&](const Asset& a, uint64_t cap, fs::path& dest) -> bool {
        auto it = sums.find(a.name);
        if (it == sums.end()) { out.st = Status::BadChecksum; out.err = a.name + " staat niet in checksums.txt"; L("update: " + out.err + ", niet installeren"); return false; }
        dest = dir / WidenU(a.name);
        fs::path part = dest; part += L".part";
        HttpResult d = HttpGet(a.url, 15000, cap, &part, "application/octet-stream");
        if (!d.netOk || d.status != 200 || d.tooBig || d.ioError) {
            out.st = Status::DownloadFailed;
            out.err = a.name + " downloaden mislukt (HTTP " + std::to_string(d.status) + ", fout " + std::to_string(d.winErr) + (d.tooBig ? ", te groot" : "") + ")";
            L("update: " + out.err); return false;
        }
        std::string got = Sha256File(part);
        if (got != it->second) {
            DeleteFileW(part.c_str());
            out.st = Status::BadChecksum; out.err = "SHA-256 van " + a.name + " klopt niet (verwacht " + it->second.substr(0, 16) + ", kreeg " + got.substr(0, 16) + ")";
            L("update: " + out.err + ", niet installeren"); return false;
        }
        MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING);
        L("update: " + a.name + " gedownload, SHA-256 OK (" + std::to_string(fs::file_size(dest, ec)) + " bytes)");
        return true;
    };
    if (modA && !fetch(*modA, kMaxModZip, out.modZip)) { fs::remove_all(dir, ec); return out; }
    if (stubA && !fetch(*stubA, kMaxStubExe, out.stubExe)) { fs::remove_all(dir, ec); return out; }
    out.hasMod = modA != nullptr; out.hasStub = stubA != nullptr; out.stubVersion = stubVer;
    out.st = Status::Ready;
    return out;
}

}  // namespace mw2upd
