// IAT-hooks voor bestands-I/O (VFS). Alleen de hoofdmodule en iw4x.dll, expliciet: niet blind
// alle geladen modules patchen (dat crashte in een vergelijkbare game na enkele seconden).
#include "vfshooks.h"
#include "vfs.h"
#include "../common/common.h"
#include "hooks.h"
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace mw2 {
namespace {

struct IatPatch { HMODULE mod; std::string dll, func; void* hook; };
std::vector<IatPatch> g_patches;
std::set<HMODULE> g_done;
std::mutex g_mx;

bool KernelFamily(const char* name) {
    if (_stricmp(name, "KERNEL32.dll") == 0) return true;
    if (_stricmp(name, "KERNELBASE.dll") == 0) return true;
    return _strnicmp(name, "api-ms-win-core-", 16) == 0;
}
ULONG_PTR* FindSlot(HMODULE mod, const char* dll, const char* func) {
    auto base = reinterpret_cast<BYTE*>(mod);
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    HMODULE target = GetModuleHandleA("kernel32.dll");
    void* real = target ? reinterpret_cast<void*>(GetProcAddress(target, func)) : nullptr;
    for (auto imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
        const char* modName = reinterpret_cast<char*>(base + imp->Name);
        bool dllOk = _stricmp(modName, dll) == 0 || (strcmp(dll, "KERNEL32.dll") == 0 && KernelFamily(modName));
        if (!dllOk) continue;
        auto thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        auto orig = imp->OriginalFirstThunk ? reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk) : nullptr;
        for (; thunk->u1.Function; ++thunk, orig = orig ? orig + 1 : nullptr) {
            bool match = false;
            if (orig && !(orig->u1.Ordinal & IMAGE_ORDINAL_FLAG)) {
                auto ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + orig->u1.AddressOfData);
                match = strcmp(reinterpret_cast<char*>(ibn->Name), func) == 0;
            } else if (real) {
                match = reinterpret_cast<void*>(thunk->u1.Function) == real;
            }
            if (match) return reinterpret_cast<ULONG_PTR*>(&thunk->u1.Function);
        }
    }
    return nullptr;
}
void* PatchIat(HMODULE mod, const char* dll, const char* func, void* hook) {
    ULONG_PTR* slot = FindSlot(mod, dll, func);
    if (!slot) return nullptr;
    void* prev = reinterpret_cast<void*>(*slot);
    if (prev == hook) return prev;
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return nullptr;
    *slot = reinterpret_cast<ULONG_PTR>(hook);
    VirtualProtect(slot, sizeof(void*), old, &old);
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_patches.push_back({mod, dll, func, hook});
    }
    return prev;
}

template <typename T>
T HookFn(HMODULE mod, const char* fn, T rep) {
    void* prev = PatchIat(mod, "KERNEL32.dll", fn, reinterpret_cast<void*>(rep));
    if (prev) return reinterpret_cast<T>(prev);
    T orig = reinterpret_cast<T>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), fn));
    if (orig) return orig;
    return rep;
}

using CreateFileW_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileA_t = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using GetFileAttributesW_t = DWORD(WINAPI*)(LPCWSTR);
using GetFileAttributesA_t = DWORD(WINAPI*)(LPCSTR);
using GetFileAttributesExW_t = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using GetFileAttributesExA_t = BOOL(WINAPI*)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using FindFirstFileW_t = HANDLE(WINAPI*)(LPCWSTR, LPWIN32_FIND_DATAW);
using FindFirstFileA_t = HANDLE(WINAPI*)(LPCSTR, LPWIN32_FIND_DATAA);
using FindFirstFileExW_t = HANDLE(WINAPI*)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
using FindNextFileW_t = BOOL(WINAPI*)(HANDLE, LPWIN32_FIND_DATAW);
using FindNextFileA_t = BOOL(WINAPI*)(HANDLE, LPWIN32_FIND_DATAA);
using FindClose_t = BOOL(WINAPI*)(HANDLE);
using ReadFile_t = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
using ReadFileEx_t = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPOVERLAPPED, LPOVERLAPPED_COMPLETION_ROUTINE);
using SetFilePointer_t = DWORD(WINAPI*)(HANDLE, LONG, PLONG, DWORD);
using SetFilePointerEx_t = BOOL(WINAPI*)(HANDLE, LARGE_INTEGER, PLARGE_INTEGER, DWORD);
using GetFileSize_t = DWORD(WINAPI*)(HANDLE, LPDWORD);
using GetFileSizeEx_t = BOOL(WINAPI*)(HANDLE, PLARGE_INTEGER);
using GetFileInfoBH_t = BOOL(WINAPI*)(HANDLE, LPBY_HANDLE_FILE_INFORMATION);
using CloseHandle_t = BOOL(WINAPI*)(HANDLE);
using CreateFileMapping_t = HANDLE(WINAPI*)(HANDLE, LPSECURITY_ATTRIBUTES, DWORD, DWORD, DWORD, LPCWSTR);
using CreateFileMappingA_t = HANDLE(WINAPI*)(HANDLE, LPSECURITY_ATTRIBUTES, DWORD, DWORD, DWORD, LPCSTR);
using MapViewOfFile_t = LPVOID(WINAPI*)(HANDLE, DWORD, DWORD, DWORD, SIZE_T);
using MapViewOfFileEx_t = LPVOID(WINAPI*)(HANDLE, DWORD, DWORD, DWORD, SIZE_T, LPVOID);
using UnmapViewOfFile_t = BOOL(WINAPI*)(LPCVOID);
using CreateDirectoryW_t = BOOL(WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);
using CreateDirectoryA_t = BOOL(WINAPI*)(LPCSTR, LPSECURITY_ATTRIBUTES);
using CopyFileW_t = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, BOOL);
using MoveFileExW_t = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, DWORD);
using CreateProcessW_t = BOOL(WINAPI*)(LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID, LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION);
using CreateProcessA_t = BOOL(WINAPI*)(LPCSTR, LPSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID, LPCSTR, LPSTARTUPINFOA, LPPROCESS_INFORMATION);

CreateFileW_t oCFW = CreateFileW; CreateFileA_t oCFA = CreateFileA;
GetFileAttributesW_t oGAW = GetFileAttributesW; GetFileAttributesA_t oGAA = GetFileAttributesA;
GetFileAttributesExW_t oGAXW = GetFileAttributesExW; GetFileAttributesExA_t oGAXA = GetFileAttributesExA;
FindFirstFileW_t oFFW = FindFirstFileW; FindFirstFileA_t oFFA = FindFirstFileA;
FindFirstFileExW_t oFFEXW = FindFirstFileExW;
FindNextFileW_t oFNW = FindNextFileW; FindNextFileA_t oFNA = FindNextFileA;
FindClose_t oFC = FindClose;
ReadFile_t oRF = ReadFile; ReadFileEx_t oRFX = ReadFileEx; SetFilePointer_t oSFP = SetFilePointer; SetFilePointerEx_t oSFPX = SetFilePointerEx;
GetFileSize_t oGFS = GetFileSize; GetFileSizeEx_t oGFSX = GetFileSizeEx;
GetFileInfoBH_t oGFI = GetFileInformationByHandle; CloseHandle_t oCH = CloseHandle;
CreateFileMapping_t oCFM = CreateFileMappingW; CreateFileMappingA_t oCFMA = CreateFileMappingA;
MapViewOfFile_t oMV = MapViewOfFile; MapViewOfFileEx_t oMVX = MapViewOfFileEx; UnmapViewOfFile_t oUV = UnmapViewOfFile;
CreateDirectoryW_t oCDW = CreateDirectoryW; CreateDirectoryA_t oCDA = CreateDirectoryA;
CopyFileW_t oCopyFW = CopyFileW; MoveFileExW_t oMoveFEXW = MoveFileExW; CreateProcessW_t oCreateProcW = CreateProcessW; CreateProcessA_t oCreateProcA = CreateProcessA;

bool IsWrite(DWORD access, DWORD disp) {
    return (access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_ALL)) ||
           disp == CREATE_ALWAYS || disp == CREATE_NEW || disp == TRUNCATE_EXISTING;
}
std::wstring WidenA(const char* s) {
    if (!s) return L"";
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n) MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), n);
    return w;
}
static long g_cfLog = 0;
// Diagnostiek: welke bestanden onder players\ opent het spel (lezen/schrijven), bv. iw4x.stat
// (het profiel) en iw4x_config.cfg. Eenmalig per pad+modus, zodat het log klein blijft.
std::mutex g_stateLogMx;
std::set<std::wstring> g_stateLog;
void LogStateOpen(const wchar_t* n, DWORD access, DWORD disp) {
    if (!n) return;
    std::wstring w(n), low = w;
    for (auto& c : low) c = towlower(c);
    size_t p = low.find(L"players\\");
    if (p == std::wstring::npos) return;
    std::wstring key = low.substr(p) + L"|" + std::to_wstring(access) + L"|" + std::to_wstring(disp);
    {
        std::lock_guard<std::mutex> lk(g_stateLogMx);
        if (g_stateLog.size() >= 60 || !g_stateLog.insert(key).second) return;
    }
    hooks::Log("state: open " + ToUtf8(w.substr(p)) + " access=" + std::to_string(access) + " disp=" + std::to_string(disp));
}
static void LogPath(const char* what, const wchar_t* p) {
    if (!p) return;
    return;  // debug
    std::wstring w(p);
    bool interesting = g_cfLog++ < 80 || w.find(L"iwd") != std::wstring::npos || w.find(L"cursor") != std::wstring::npos ||
                       w.find(L"images") != std::wstring::npos || (what[0] == 'F' && w.find(L"main") != std::wstring::npos);
    if (!interesting) return;
    hooks::Log(std::string("win ") + what + " " + ToUtf8(p));
}
HANDLE WINAPI hCFW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    if (VfsActive()) {
        LogStateOpen(name, access, disp);
        if (IsWrite(access, disp)) { VfsPrepareWrite(name); return oCFW(name, access, share, sa, disp, flags, tmpl); }
        LogPath("CFW", name);
        HANDLE vh = nullptr;
        if (VfsTryOpen(name, access, disp, flags, &vh)) return vh;
    }
    return oCFW(name, access, share, sa, disp, flags, tmpl);
}
HANDLE WINAPI hCFA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    { std::wstring w = WidenA(name); LogPath("CFA", w.c_str()); }
    if (VfsActive() && name) {
        std::wstring w = WidenA(name);
        LogStateOpen(w.c_str(), access, disp);
        if (IsWrite(access, disp)) { VfsPrepareWrite(w.c_str()); return oCFA(name, access, share, sa, disp, flags, tmpl); }
        HANDLE vh = nullptr;
        if (VfsTryOpen(w.c_str(), access, disp, flags, &vh)) return vh;
    }
    return oCFA(name, access, share, sa, disp, flags, tmpl);
}
DWORD WINAPI hGAW(LPCWSTR name) {
    LogPath("GAW", name);
    DWORD a = 0; uint64_t sz = 0;
    if (VfsActive() && VfsGetAttributes(name, &a, &sz)) return a;
    return oGAW(name);
}
DWORD WINAPI hGAA(LPCSTR name) {
    { std::wstring w = WidenA(name); LogPath("GAA", w.c_str()); }
    if (VfsActive() && name) { std::wstring w = WidenA(name); DWORD a = 0; uint64_t sz = 0; if (VfsGetAttributes(w.c_str(), &a, &sz)) return a; }
    return oGAA(name);
}
BOOL WINAPI hGAXW(LPCWSTR name, GET_FILEEX_INFO_LEVELS lvl, LPVOID info) {
    LogPath("GAXW", name);
    DWORD a = 0; uint64_t sz = 0;
    if (VfsActive() && lvl == GetFileExInfoStandard && VfsGetAttributes(name, &a, &sz)) {
        auto* d = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info);
        memset(d, 0, sizeof *d); d->dwFileAttributes = a;
        d->nFileSizeHigh = (DWORD)(sz >> 32); d->nFileSizeLow = (DWORD)sz;
        uint64_t ft = VfsFileTime();
        d->ftCreationTime.dwHighDateTime = d->ftLastAccessTime.dwHighDateTime = d->ftLastWriteTime.dwHighDateTime = (DWORD)(ft >> 32);
        d->ftCreationTime.dwLowDateTime = d->ftLastAccessTime.dwLowDateTime = d->ftLastWriteTime.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFFu);
        return TRUE;
    }
    return oGAXW(name, lvl, info);
}
BOOL WINAPI hGAXA(LPCSTR name, GET_FILEEX_INFO_LEVELS lvl, LPVOID info) {
    { std::wstring w = WidenA(name); LogPath("GAXA", w.c_str()); }
    if (VfsActive() && name) {
        std::wstring w = WidenA(name); DWORD a = 0; uint64_t sz = 0;
        if (lvl == GetFileExInfoStandard && VfsGetAttributes(w.c_str(), &a, &sz)) {
            auto* d = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info);
            memset(d, 0, sizeof *d); d->dwFileAttributes = a;
            d->nFileSizeHigh = (DWORD)(sz >> 32); d->nFileSizeLow = (DWORD)sz;
            uint64_t ft = VfsFileTime();
            d->ftCreationTime.dwHighDateTime = d->ftLastAccessTime.dwHighDateTime = d->ftLastWriteTime.dwHighDateTime = (DWORD)(ft >> 32);
            d->ftCreationTime.dwLowDateTime = d->ftLastAccessTime.dwLowDateTime = d->ftLastWriteTime.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFFu);
            return TRUE;
        }
    }
    return oGAXA(name, lvl, info);
}
HANDLE WINAPI hFFW(LPCWSTR name, LPWIN32_FIND_DATAW fd) {
    LogPath("FFW", name);
    HANDLE vh = nullptr;
    if (VfsActive() && VfsFindFirst(name, fd, &vh)) return vh;
    return oFFW(name, fd);
}
void ConvFind(const WIN32_FIND_DATAW& w, WIN32_FIND_DATAA& a) {
    memset(&a, 0, sizeof a);
    a.dwFileAttributes = w.dwFileAttributes;
    a.ftCreationTime = w.ftCreationTime; a.ftLastAccessTime = w.ftLastAccessTime; a.ftLastWriteTime = w.ftLastWriteTime;
    a.nFileSizeHigh = w.nFileSizeHigh; a.nFileSizeLow = w.nFileSizeLow;
    WideCharToMultiByte(CP_ACP, 0, w.cFileName, -1, a.cFileName, MAX_PATH, nullptr, nullptr);
    WideCharToMultiByte(CP_ACP, 0, w.cAlternateFileName, -1, a.cAlternateFileName, 14, nullptr, nullptr);
}
HANDLE WINAPI hFFEXW(LPCWSTR name, FINDEX_INFO_LEVELS lvl, LPVOID fd, FINDEX_SEARCH_OPS search, LPVOID filter, DWORD flags) {
    if (VfsActive() && fd && (lvl == FindExInfoStandard || lvl == FindExInfoBasic)) {
        WIN32_FIND_DATAW wd{};
        HANDLE vh = nullptr;
        if (VfsFindFirst(name, &wd, &vh)) {
            if (lvl == FindExInfoBasic) memcpy(fd, &wd, offsetof(WIN32_FIND_DATAW, cAlternateFileName));
            else memcpy(fd, &wd, sizeof wd);
            return vh;
        }
    }
    return oFFEXW(name, lvl, fd, search, filter, flags);
}
HANDLE WINAPI hFFA(LPCSTR name, LPWIN32_FIND_DATAA fd) {
    { std::wstring w = WidenA(name); LogPath("FFA", w.c_str()); }
    if (VfsActive() && name) {
        std::wstring w = WidenA(name);
        WIN32_FIND_DATAW wd{}; HANDLE vh = nullptr;
        if (VfsFindFirst(w.c_str(), &wd, &vh)) { ConvFind(wd, *fd); return vh; }
    }
    return oFFA(name, fd);
}
BOOL WINAPI hFNW(HANDLE h, LPWIN32_FIND_DATAW fd) {
    if (VfsIsFindHandle(h)) return VfsFindNext(h, fd) ? TRUE : FALSE;
    return oFNW(h, fd);
}
BOOL WINAPI hFNA(HANDLE h, LPWIN32_FIND_DATAA fd) {
    if (VfsIsFindHandle(h)) {
        WIN32_FIND_DATAW wd{};
        if (!VfsFindNext(h, &wd)) return FALSE;
        ConvFind(wd, *fd); return TRUE;
    }
    return oFNA(h, fd);
}
BOOL WINAPI hFC(HANDLE h) {
    if (VfsFindClose(h)) return TRUE;
    return oFC(h);
}
static bool OverlapSeek(HANDLE h, LPOVERLAPPED ov) {
    if (!ov) return false;
    uint64_t off = ((uint64_t)ov->OffsetHigh << 32) | ov->Offset;
    if (off == 0) return false;
    int64_t np = 0;
    return VfsSeek(h, (int64_t)off, FILE_BEGIN, &np);
}
BOOL WINAPI hRF(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov) {
    if (VfsIsHandle(h)) {
        if (ov) OverlapSeek(h, ov);
        DWORD g = 0;
        BOOL ok = VfsRead(h, buf, n, &g) ? TRUE : FALSE;
        if (got) *got = g;
        if (ov) { ov->Internal = ok ? 0 : (ULONG_PTR)ERROR_READ_FAULT; ov->InternalHigh = g; if (ov->hEvent) SetEvent(ov->hEvent); }
        return ok;
    }
    return oRF(h, buf, n, got, ov);
}
struct RfxApc { LPOVERLAPPED_COMPLETION_ROUTINE cr; DWORD err; DWORD bytes; LPOVERLAPPED ov; };
static VOID CALLBACK RfxApcThunk(ULONG_PTR p) {
    auto* a = reinterpret_cast<RfxApc*>(p);
    if (a->cr) a->cr(a->err, a->bytes, a->ov);
    delete a;
}
BOOL WINAPI hRFX(HANDLE h, LPVOID buf, DWORD n, LPOVERLAPPED ov, LPOVERLAPPED_COMPLETION_ROUTINE cr) {
    if (VfsIsHandle(h)) {
        if (ov) OverlapSeek(h, ov);
        DWORD g = 0;
        BOOL ok = VfsRead(h, buf, n, &g) ? TRUE : FALSE;
        if (ov) { ov->Internal = ok ? 0 : (ULONG_PTR)ERROR_READ_FAULT; ov->InternalHigh = g; if (ov->hEvent) SetEvent(ov->hEvent); }
        if (cr) {
            // Voltooien zoals ReadFileEx: de completion-routine loopt als APC wanneer de
            // aanroeper in een alertable wait gaat (SleepEx/WaitForSingleObjectEx).
            auto* a = new RfxApc{cr, ok ? 0u : (DWORD)ERROR_READ_FAULT, g, ov};
            if (!QueueUserAPC(RfxApcThunk, GetCurrentThread(), (ULONG_PTR)a)) { delete a; cr(ok ? 0u : (DWORD)ERROR_READ_FAULT, g, ov); }
        }
        return ok;
    }
    return oRFX(h, buf, n, ov, cr);
}
DWORD WINAPI hSFP(HANDLE h, LONG dist, PLONG high, DWORD method) {
    if (VfsIsHandle(h)) {
        int64_t d = dist;
        if (high) d |= ((int64_t)*high << 32);
        int64_t np = 0;
        if (!VfsSeek(h, d, method, &np)) return INVALID_SET_FILE_POINTER;
        if (high) *high = (LONG)((uint64_t)np >> 32);
        return (DWORD)((uint64_t)np & 0xFFFFFFFFu);
    }
    return oSFP(h, dist, high, method);
}
BOOL WINAPI hSFPX(HANDLE h, LARGE_INTEGER dist, PLARGE_INTEGER np, DWORD method) {
    if (VfsIsHandle(h)) {
        int64_t n = 0;
        if (!VfsSeek(h, dist.QuadPart, method, &n)) return FALSE;
        if (np) np->QuadPart = n;
        return TRUE;
    }
    return oSFPX(h, dist, np, method);
}
DWORD WINAPI hGFS(HANDLE h, LPDWORD high) {
    if (VfsIsHandle(h)) {
        uint64_t sz = 0;
        if (!VfsSize(h, &sz)) return INVALID_FILE_SIZE;
        if (high) *high = (DWORD)(sz >> 32);
        return (DWORD)(sz & 0xFFFFFFFFu);
    }
    return oGFS(h, high);
}
BOOL WINAPI hGFSX(HANDLE h, PLARGE_INTEGER sz) {
    if (VfsIsHandle(h)) {
        uint64_t s = 0;
        if (!VfsSize(h, &s)) return FALSE;
        sz->QuadPart = (LONGLONG)s;
        return TRUE;
    }
    return oGFSX(h, sz);
}
BOOL WINAPI hGFI(HANDLE h, LPBY_HANDLE_FILE_INFORMATION info) {
    if (VfsIsHandle(h)) { hooks::Log("vfs: GetFileInformationByHandle"); return VfsInfo(h, info) ? TRUE : FALSE; }
    return oGFI(h, info);
}
BOOL WINAPI hCH(HANDLE h) {
    if (VfsIsHandle(h)) { hooks::Log("vfs: CloseHandle"); if (VfsClose(h)) return TRUE; }
    return oCH(h);
}
HANDLE WINAPI hCFM(HANDLE h, LPSECURITY_ATTRIBUTES sa, DWORD prot, DWORD hi, DWORD lo, LPCWSTR name) {
    LogPath("CFM", name ? name : L"(null)");
    if (VfsIsHandle(h)) {
        HANDLE m = nullptr; if (VfsCreateMapping(h, &m)) return m; SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr;
    }
    return oCFM(h, sa, prot, hi, lo, name);
}
HANDLE WINAPI hCFMA(HANDLE h, LPSECURITY_ATTRIBUTES sa, DWORD prot, DWORD hi, DWORD lo, LPCSTR name) {
    { std::wstring w = WidenA(name); LogPath("CFMA", w.c_str()); }
    if (VfsIsHandle(h)) {
        HANDLE m = nullptr; if (VfsCreateMapping(h, &m)) return m; SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr;
    }
    return oCFMA(h, sa, prot, hi, lo, name);
}
LPVOID WINAPI hMV(HANDLE h, DWORD acc, DWORD hi, DWORD lo, SIZE_T bytes) {
    if (VfsIsMapHandle(h)) {
        uint64_t off = ((uint64_t)hi << 32) | lo; void* p = nullptr;
        if (VfsMapView(h, off, bytes, &p)) return p;
        SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr;
    }
    return oMV(h, acc, hi, lo, bytes);
}
LPVOID WINAPI hMVX(HANDLE h, DWORD acc, DWORD hi, DWORD lo, SIZE_T bytes, LPVOID base) {
    if (VfsIsMapHandle(h)) {
        uint64_t off = ((uint64_t)hi << 32) | lo; void* p = nullptr;
        if (VfsMapView(h, off, bytes, &p)) return p;
        SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr;
    }
    return oMVX(h, acc, hi, lo, bytes, base);
}
BOOL WINAPI hUV(LPCVOID p) {
    if (VfsUnmapView(const_cast<void*>(p))) return TRUE;
    return oUV(p);
}
BOOL WINAPI hCopyFW(LPCWSTR src, LPCWSTR dst, BOOL failIfExists) {
    if (VfsActive() && VfsCopyFile(src, dst, failIfExists)) return TRUE;
    return oCopyFW(src, dst, failIfExists);
}
BOOL WINAPI hMoveFEXW(LPCWSTR src, LPCWSTR dst, DWORD flags) {
    // Virtuele bron: eerst naar de (temp-)root uitpakken, dan echt verplaatsen.
    if (VfsActive()) VfsPrepareWrite(src);
    return oMoveFEXW(src, dst, flags);
}
bool ContainsNoCase(const std::wstring& h, const wchar_t* n) {
    return h.size() >= wcslen(n) && _wcsnicmp(h.c_str() + 0, n, wcslen(n)) == 0 ? true :
           std::wstring(h).find(n) != std::wstring::npos;
}
BOOL WINAPI hCreateProcW(LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta, BOOL inherit,
                         DWORD flags, LPVOID env, LPCWSTR cwd, LPSTARTUPINFOW si, LPPROCESS_INFORMATION pi) {
    // Kindprocessen van IW4x die zelf bestanden lezen (Unlinker.exe voor de zone-conversie) krijgen
    // dezelfde VFS-DLL: ze kunnen de virtuele rawfiles dan ook lezen. Alleen expliciet Unlinker.exe.
    std::wstring line = std::wstring(app ? app : L"") + L" " + (cmd ? cmd : L"");
    if (VfsActive() && !(flags & CREATE_SUSPENDED) && line.find(L"Unlinker") != std::wstring::npos && pi) {
        wchar_t db[2048];
        DWORD dn = GetEnvironmentVariableW(L"MW2MOD_VFS_DLL", db, 2048);
        if (dn > 0 && dn < 2048) {
            PROCESS_INFORMATION tmp{};
            if (!oCreateProcW(app, cmd, pa, ta, inherit, flags | CREATE_SUSPENDED, env, cwd, si, &tmp)) return FALSE;
            std::wstring dll(db, dn);
            SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
            void* remote = VirtualAllocEx(tmp.hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            bool ok = false;
            if (remote && WriteProcessMemory(tmp.hProcess, remote, dll.c_str(), bytes, nullptr)) {
                auto loadLib = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
                if (QueueUserAPC((PAPCFUNC)(void*)loadLib, tmp.hThread, (ULONG_PTR)remote)) {
                    ResumeThread(tmp.hThread);
                    ok = true;
                }
            }
            if (!ok) { TerminateProcess(tmp.hProcess, 1); CloseHandle(tmp.hThread); CloseHandle(tmp.hProcess); return FALSE; }
            // remote geheugen vrijgeven kan pas als de APC gelopen is; laat het staan (klein) of free na korte tijd.
            *pi = tmp;
            return TRUE;
        }
    }
    return oCreateProcW(app, cmd, pa, ta, inherit, flags, env, cwd, si, pi);
}
static std::string W2A(const wchar_t* w) {
    if (!w) return {};
    int n = WideCharToMultiByte(CP_ACP, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n ? n - 1 : 0, '\0');
    if (n) WideCharToMultiByte(CP_ACP, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}
static std::wstring A2W(const char* a) {
    if (!a) return {};
    int n = MultiByteToWideChar(CP_ACP, 0, a, -1, nullptr, 0);
    std::wstring s(n ? n - 1 : 0, L'\0');
    if (n) MultiByteToWideChar(CP_ACP, 0, a, -1, s.data(), n);
    return s;
}
BOOL WINAPI hCreateProcA(LPCSTR app, LPSTR cmd, LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta, BOOL inherit,
                         DWORD flags, LPVOID env, LPCSTR cwd, LPSTARTUPINFOA si, LPPROCESS_INFORMATION pi) {
    // Zelfde als hCreateProcW, maar voor de A-variant (IW4x gebruikt CreateProcessA voor Unlinker.exe).
    std::string line = std::string(app ? app : "") + " " + (cmd ? cmd : "");
    if (VfsActive() && !(flags & CREATE_SUSPENDED) && line.find("Unlinker") != std::string::npos && pi) {
        char db[2048];
        DWORD dn = GetEnvironmentVariableA("MW2MOD_VFS_DLL", db, 2048);
        if (dn > 0 && dn < 2048) {
            PROCESS_INFORMATION tmp{};
            if (!oCreateProcA(app, cmd, pa, ta, inherit, flags | CREATE_SUSPENDED, env, cwd, si, &tmp)) return FALSE;
            SIZE_T bytes = (dn + 1) * sizeof(wchar_t);
            wchar_t* wdll = new wchar_t[dn + 1];
            MultiByteToWideChar(CP_ACP, 0, db, -1, wdll, (int)dn + 1);
            void* remote = VirtualAllocEx(tmp.hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            bool ok = false;
            if (remote && WriteProcessMemory(tmp.hProcess, remote, wdll, bytes, nullptr)) {
                auto loadLib = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
                if (QueueUserAPC((PAPCFUNC)(void*)loadLib, tmp.hThread, (ULONG_PTR)remote)) {
                    ResumeThread(tmp.hThread);
                    ok = true;
                }
            }
            delete[] wdll;
            if (!ok) { TerminateProcess(tmp.hProcess, 1); CloseHandle(tmp.hThread); CloseHandle(tmp.hProcess); return FALSE; }
            *pi = tmp;
            return TRUE;
        }
    }
    return oCreateProcA(app, cmd, pa, ta, inherit, flags, env, cwd, si, pi);
}
BOOL WINAPI hCDW(LPCWSTR name, LPSECURITY_ATTRIBUTES sa) {
    if (VfsActive()) {
        DWORD a = 0; uint64_t sz = 0;
        if (VfsGetAttributes(name, &a, &sz) && (a & FILE_ATTRIBUTE_DIRECTORY)) return TRUE;
        VfsEnsureParents(name);
    }
    return oCDW(name, sa);
}
BOOL WINAPI hCDA(LPCSTR name, LPSECURITY_ATTRIBUTES sa) {
    if (VfsActive() && name) {
        std::wstring w = WidenA(name);
        DWORD a = 0; uint64_t sz = 0;
        if (VfsGetAttributes(w.c_str(), &a, &sz) && (a & FILE_ATTRIBUTE_DIRECTORY)) return TRUE;
        VfsEnsureParents(w.c_str());
    }
    return oCDA(name, sa);
}

}  // namespace

void VfsHooksInstall(HMODULE mod) {
    if (!mod) return;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (g_done.count(mod)) return;
        g_done.insert(mod);
    }
    oCFW = HookFn(mod, "CreateFileW", hCFW); oCFA = HookFn(mod, "CreateFileA", hCFA);
    oGAW = HookFn(mod, "GetFileAttributesW", hGAW); oGAA = HookFn(mod, "GetFileAttributesA", hGAA);
    oGAXW = HookFn(mod, "GetFileAttributesExW", hGAXW); oGAXA = HookFn(mod, "GetFileAttributesExA", hGAXA);
    oFFW = HookFn(mod, "FindFirstFileW", hFFW); oFFA = HookFn(mod, "FindFirstFileA", hFFA);
    oFFEXW = HookFn(mod, "FindFirstFileExW", hFFEXW);
    oFNW = HookFn(mod, "FindNextFileW", hFNW); oFNA = HookFn(mod, "FindNextFileA", hFNA);
    oFC = HookFn(mod, "FindClose", hFC);
    oRF = HookFn(mod, "ReadFile", hRF); oRFX = HookFn(mod, "ReadFileEx", hRFX);
    oSFP = HookFn(mod, "SetFilePointer", hSFP); oSFPX = HookFn(mod, "SetFilePointerEx", hSFPX);
    oGFS = HookFn(mod, "GetFileSize", hGFS); oGFSX = HookFn(mod, "GetFileSizeEx", hGFSX);
    oGFI = HookFn(mod, "GetFileInformationByHandle", hGFI); oCH = HookFn(mod, "CloseHandle", hCH);
    oCFM = HookFn(mod, "CreateFileMappingW", hCFM); oCFMA = HookFn(mod, "CreateFileMappingA", hCFMA);
    oMV = HookFn(mod, "MapViewOfFile", hMV); oMVX = HookFn(mod, "MapViewOfFileEx", hMVX); oUV = HookFn(mod, "UnmapViewOfFile", hUV);
    oCDW = HookFn(mod, "CreateDirectoryW", hCDW); oCDA = HookFn(mod, "CreateDirectoryA", hCDA);
    oCopyFW = HookFn(mod, "CopyFileW", hCopyFW); oMoveFEXW = HookFn(mod, "MoveFileExW", hMoveFEXW);
    oCreateProcW = HookFn(mod, "CreateProcessW", hCreateProcW);
    oCreateProcA = HookFn(mod, "CreateProcessA", hCreateProcA);
    wchar_t b[128];
    swprintf_s(b, L"IAT-hooks geinstalleerd op module %p", mod);
    std::wstring w(b);
    hooks::Log(ToUtf8(w));
}

void VfsHooksInstallAll() {
    VfsHooksInstall(GetModuleHandleW(nullptr));
    if (HMODULE d = GetModuleHandleW(L"iw4x.dll")) VfsHooksInstall(d);
}

}  // namespace mw2
