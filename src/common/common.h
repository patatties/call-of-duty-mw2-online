// Gedeelde hulpfuncties voor launcher, mod-DLL en tests. Alleen headers.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <KnownFolders.h>
#include <shlobj.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace mw2 {

namespace fs = std::filesystem;

inline constexpr wchar_t kGameTitle[] = L"Call of Duty Modern Warfare 2";

// Test-modus: omgevingsvariabele of configbestand (config\testmode.cfg).
inline constexpr wchar_t kEnvFlags[] = L"MW2MOD_FLAGS";       // bv. "test;windowed;mute"
inline constexpr wchar_t kEnvMyGames[] = L"MW2_MYGAMES_DIR";   // alleen voor tests: overschrijft de My Games-map

struct TestFlags {
    bool test = false;
    bool windowed = false;
    bool mute = false;
    bool noInputCapture = false;
    bool noUpdate = false;

    bool Set(const std::string& key) {
        if (key == "test") test = true;
        else if (key == "windowed") windowed = true;
        else if (key == "mute") mute = true;
        else if (key == "no-input-capture") noInputCapture = true;
        else if (key == "no-update") noUpdate = true;
        else return false;
        return true;
    }
    std::string ToString() const {
        std::string s;
        auto add = [&](bool b, const char* n) { if (b) { if (!s.empty()) s += ';'; s += n; } };
        add(test, "test"); add(windowed, "windowed"); add(mute, "mute");
        add(noInputCapture, "no-input-capture"); add(noUpdate, "no-update");
        return s;
    }
    static TestFlags Parse(const std::string& list) {  // "a;b;c" of "a,b,c" of regels
        TestFlags f; std::string cur;
        auto flush = [&] { if (!cur.empty()) f.Set(cur); cur.clear(); };
        for (char c : list) {
            if (c == ';' || c == ',' || c == '\n' || c == '\r' || c == ' ') flush(); else cur += c;
        }
        flush();
        return f;
    }
};

// My Games\Call of Duty Modern Warfare 2 via SHGetKnownFolderPath(FOLDERID_Documents).
// MW2_MYGAMES_DIR overschrijft dit, uitsluitend voor geautomatiseerde tests.
inline fs::path MyGamesDir() {
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetEnvironmentVariableW(kEnvMyGames, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (n > 0 && n < sizeof(buf) / sizeof(buf[0])) return fs::path(buf);
    PWSTR docs = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &docs)) && docs) {
        fs::path p = fs::path(docs) / L"My Games" / kGameTitle;
        CoTaskMemFree(docs);
        return p;
    }
    return {};
}

inline bool EnsureMyGamesLayout(const fs::path& root) {
    if (root.empty()) return false;
    std::error_code ec;
    for (const wchar_t* sub : { L"config", L"saves", L"logs", L"cache" })
        fs::create_directories(root / sub, ec);
    return !ec;
}

inline std::string Timestamp() {
    SYSTEMTIME t; GetLocalTime(&t);
    char b[32];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return b;
}

// Voegt een regel (UTF-8) toe aan een logbestand. Geeft false terug bij een fout.
inline bool AppendLog(const fs::path& file, const std::string& line) {
    // Het logbestand blijft voor de levensduur van het proces open (FILE_APPEND_DATA = atomische appends, ruime deelmodus):
    // dat voorkomt dat een virusscanner bij elk open/sluit-paar tussenin schrijft of regels laat verdwijnen.
    static fs::path cachedPath; static HANDLE cachedH = INVALID_HANDLE_VALUE;
    std::string text = Timestamp() + ' ' + line + "\r\n";
    for (int i = 0; i < 100; ++i) {
        if (cachedH == INVALID_HANDLE_VALUE || cachedPath != file) {
            if (cachedH != INVALID_HANDLE_VALUE) CloseHandle(cachedH);
            cachedH = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            cachedPath = file;
        }
        if (cachedH != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            if (WriteFile(cachedH, text.data(), (DWORD)text.size(), &w, nullptr) && w == text.size()) return true;
            CloseHandle(cachedH); cachedH = INVALID_HANDLE_VALUE;
        }
        Sleep(20);
    }
    return false;
}

inline std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::string ReadAll(const fs::path& file) {
    std::ifstream f(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

// Leest testflags: eerst env MW2MOD_FLAGS, anders config\testmode.cfg.
inline TestFlags LoadTestFlags(const fs::path& myGames, std::string* source = nullptr) {
    wchar_t buf[512];
    DWORD n = GetEnvironmentVariableW(kEnvFlags, buf, 512);
    if (n > 0 && n < 512) { if (source) *source = "env"; return TestFlags::Parse(ToUtf8(buf)); }
    fs::path cfg = myGames / L"config" / L"testmode.cfg";
    std::error_code ec;
    if (!myGames.empty() && fs::exists(cfg, ec)) { if (source) *source = "config"; return TestFlags::Parse(ReadAll(cfg)); }
    if (source) *source = "geen";
    return {};
}

}  // namespace mw2
