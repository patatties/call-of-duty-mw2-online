#include "ingame.h"

#include <winternl.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>

#include <atomic>
#include <cstring>
#include <cwctype>

#ifdef MW2_WITH_MINHOOK
#include <MinHook.h>
#endif

namespace mw2::ingame {
namespace {

Status g_status;
std::atomic<bool> g_detaching{false};

// ---------------------------------------------------------------- berichtenwachtrij
SRWLOCK g_qLock = SRWLOCK_INIT;
std::vector<std::string> g_queue;
std::atomic<int> g_queued{0};
constexpr int kMaxQueued = 500;  // daarna alleen nog tellen

void Queue(std::string s) {
    if (g_queued.fetch_add(1) >= kMaxQueued) return;
    AcquireSRWLockExclusive(&g_qLock);
    g_queue.push_back(std::move(s));
    ReleaseSRWLockExclusive(&g_qLock);
}

// Voorkomt dat onze eigen bestands-/netwerkcalls (loggen, padopvraag) opnieuw door de hooks gaan.
thread_local int t_depth = 0;
struct Reentry {
    Reentry() { ++t_depth; }
    ~Reentry() { --t_depth; }
};

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)std::towlower(c);
    return s;
}

// ---------------------------------------------------------------- vanilla-bewaking + omleiding
// Alles onder BASE_INSTALL (Steam-map) is alleen-lezen. Schrijfpogingen daarheen worden omgeleid
// naar een overlay in My Games (MW2MOD_HOME), en lezen/bestaan-checks zien de overlay als daar
// een bestand staat. Zonder MW2MOD_HOME wordt schrijven geweigerd.
//   <BASE>\userraw\logs\...  ->  <HOME>\logs\iw4x\...
//   <BASE>\players\...       ->  <HOME>\saves\players\...
//   <BASE>\<rest>            ->  <HOME>\cache\homepath\<rest>
// Beperking: mappen opsommen (FindFirstFile) toont de overlay niet samengevoegd met vanilla.
std::vector<std::wstring> g_guardPrefixes;  // lowercase, zonder afsluitende backslash
std::wstring g_home;                        // overlay-root (DOS-pad), leeg = weigeren

// Zoekt het pad (NT- of DOS-vorm) onder de bewaakte map; geeft het relatieve deel terug (originele hoofdletters).
bool MatchGuard(const std::wstring& full, std::wstring* rel) {
    std::wstring path = full;
    for (const wchar_t* p : { L"\\??\\", L"\\\\?\\", L"\\\\.\\" }) {
        size_t n = wcslen(p);
        if (path.size() >= n && path.compare(0, n, p) == 0) { path.erase(0, n); break; }
    }
    for (auto& c : path) if (c == L'/') c = L'\\';
    std::wstring low = Lower(path);
    for (const auto& g : g_guardPrefixes) {
        if (low.size() >= g.size() && low.compare(0, g.size(), g) == 0 &&
            (low.size() == g.size() || low[g.size()] == L'\\')) {
            if (rel) {
                *rel = path.substr(g.size());
                while (!rel->empty() && rel->front() == L'\\') rel->erase(0, 1);
                while (!rel->empty() && rel->back() == L'\\') rel->pop_back();
            }
            return true;
        }
    }
    return false;
}

bool StartsWithDir(const std::wstring& relLow, const wchar_t* dir, std::wstring* rest, const std::wstring& rel) {
    size_t n = wcslen(dir);
    if (relLow.size() >= n && relLow.compare(0, n, dir) == 0 && (relLow.size() == n || relLow[n] == L'\\')) {
        *rest = relLow.size() == n ? L"" : rel.substr(n + 1);
        return true;
    }
    return false;
}

std::wstring OverlayPath(const std::wstring& rel) {
    std::wstring low = Lower(rel), rest;
    std::wstring base;
    if (StartsWithDir(low, L"userraw\\logs", &rest, rel)) base = g_home + L"\\logs\\iw4x";
    else if (StartsWithDir(low, L"players", &rest, rel)) base = g_home + L"\\saves\\players";
    else { base = g_home + L"\\cache\\homepath"; rest = rel; }
    return rest.empty() ? base : base + L"\\" + rest;
}

void EnsureDirs(const std::wstring& dir) {  // draait onder Reentry: eigen calls gaan langs de hooks
    if (dir.size() < 4 || GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES) return;
    size_t cut = dir.find_last_of(L'\\');
    if (cut != std::wstring::npos) EnsureDirs(dir.substr(0, cut));
    CreateDirectoryW(dir.c_str(), nullptr);
}

std::wstring FullObjectPath(POBJECT_ATTRIBUTES oa) {
    if (!oa || !oa->ObjectName || !oa->ObjectName->Buffer) return {};
    std::wstring name(oa->ObjectName->Buffer, oa->ObjectName->Length / sizeof(wchar_t));
    if (oa->RootDirectory) {
        wchar_t buf[1024];
        DWORD n = GetFinalPathNameByHandleW(oa->RootDirectory, buf, 1024, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n > 0 && n < 1024) {
            std::wstring root(buf, n);
            if (!root.empty() && root.back() != L'\\' && !name.empty() && name.front() != L'\\') root += L'\\';
            return root + name;
        }
        return L"<rel>\\" + name;
    }
    return name;
}

SRWLOCK g_seenLock = SRWLOCK_INIT;
std::vector<std::wstring> g_seen;  // eenmalig loggen per pad
bool FirstTime(const std::wstring& p) {
    AcquireSRWLockExclusive(&g_seenLock);
    bool first = true;
    for (auto& s : g_seen) if (s == p) { first = false; break; }
    if (first && g_seen.size() < 2000) g_seen.push_back(p);
    ReleaseSRWLockExclusive(&g_seenLock);
    return first;
}

// Een omgeleide OBJECT_ATTRIBUTES met eigen naambuffer.
struct Redirect {
    std::wstring nt;
    UNICODE_STRING us{};
    OBJECT_ATTRIBUTES oa{};
    POBJECT_ATTRIBUTES Make(POBJECT_ATTRIBUTES orig, const std::wstring& dosPath) {
        nt = L"\\??\\" + dosPath;
        us.Buffer = nt.data();
        us.Length = us.MaximumLength = (USHORT)(nt.size() * sizeof(wchar_t));
        oa = *orig;
        oa.RootDirectory = nullptr;
        oa.ObjectName = &us;
        return &oa;
    }
};

constexpr ACCESS_MASK kWriteMask = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES |
                                   FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE |
                                   GENERIC_ALL | MAXIMUM_ALLOWED;
constexpr ULONG kFileOpen = 1, kFileOpenIf = 3, kDirectoryFile = 0x1, kDeleteOnClose = 0x00001000;
constexpr NTSTATUS kAccessDenied = (NTSTATUS)0xC0000022L;

using NtCreateFile_t = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER,
                                         ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
using NtOpenFile_t = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG);
using NtQueryAttributesFile_t = NTSTATUS(NTAPI*)(POBJECT_ATTRIBUTES, PVOID);
NtCreateFile_t o_NtCreateFile = nullptr;
NtOpenFile_t o_NtOpenFile = nullptr;
NtQueryAttributesFile_t o_NtQueryAttributesFile = nullptr;
NtQueryAttributesFile_t o_NtQueryFullAttributesFile = nullptr;
std::atomic<int> g_denied{0};
std::atomic<int> g_redirected{0};

NTSTATUS Deny(PIO_STATUS_BLOCK iosb, const char* what, ACCESS_MASK access, ULONG disp, const std::wstring& p) {
    g_denied++;
    if (FirstTime(L"deny|" + p)) {
        char b[128];
        std::snprintf(b, sizeof b, "[bewaking] GEWEIGERD %s (access=0x%08lX disp=%lu): ", what, (unsigned long)access,
                      (unsigned long)disp);
        Queue(b + ToUtf8(p));
    }
    if (iosb) { iosb->Status = kAccessDenied; iosb->Information = 0; }
    return kAccessDenied;
}

void LogRedirect(const std::wstring& from, const std::wstring& to) {
    g_redirected++;
    if (FirstTime(L"redir|" + from)) Queue("[bewaking] omgeleid: " + ToUtf8(from) + " -> " + ToUtf8(to));
}

NTSTATUS NTAPI Hk_NtCreateFile(PHANDLE h, ACCESS_MASK access, POBJECT_ATTRIBUTES oa, PIO_STATUS_BLOCK iosb,
                               PLARGE_INTEGER alloc, ULONG attrs, ULONG share, ULONG disp, ULONG opts, PVOID ea,
                               ULONG eaLen) {
    if (g_detaching) return o_NtCreateFile(h, access, oa, iosb, alloc, attrs, share, disp, opts, ea, eaLen);
    if (t_depth == 0) {
        Reentry r;
        std::wstring p = FullObjectPath(oa), rel;
        if (MatchGuard(p, &rel)) {
            const bool writes = (access & kWriteMask) || (disp != kFileOpen && disp != kFileOpenIf) || (opts & kDeleteOnClose);
            const bool isDir = (opts & kDirectoryFile) != 0;
            std::wstring ov = g_home.empty() ? L"" : OverlayPath(rel);
            const bool ovExists = !ov.empty() && GetFileAttributesW(ov.c_str()) != INVALID_FILE_ATTRIBUTES;
            Redirect rd;
            if (!writes && disp == kFileOpen) {
                if (ovExists) { LogRedirect(p, ov); return o_NtCreateFile(h, access, rd.Make(oa, ov), iosb, alloc, attrs, share, disp, opts, ea, eaLen); }
            } else if (ov.empty()) {
                if (writes) return Deny(iosb, "schrijven", access, disp, p);
                disp = kFileOpen;  // OPEN_IF zonder schrijfrecht: niets aanmaken in vanilla
            } else {
                // Schrijven of OPEN_IF: naar de overlay. Een bestaand vanilla-BESTAND bewerken zonder
                // overlay-kopie (open/append) weigeren we: geen stille copy-on-write van spelbestanden.
                const std::wstring vp = rel.empty() ? g_status.guardedDir : g_status.guardedDir + L"\\" + rel;
                const DWORD va = GetFileAttributesW(vp.c_str());
                const bool vanillaExists = va != INVALID_FILE_ATTRIBUTES;
                const bool vanillaFile = vanillaExists && !(va & FILE_ATTRIBUTE_DIRECTORY);
                const bool truncates = disp == 0 /*SUPERSEDE*/ || disp == 2 /*CREATE*/ || disp == 4 || disp == 5;
                if (!writes && !ovExists && vanillaExists)  // OPEN_IF alleen-lezen op iets dat in vanilla bestaat
                    return o_NtCreateFile(h, access, oa, iosb, alloc, attrs, share, kFileOpen, opts, ea, eaLen);
                if (writes && vanillaFile && !ovExists && !truncates && !isDir)
                    return Deny(iosb, "wijzigen bestaand vanilla-bestand", access, disp, p);
                size_t cut = ov.find_last_of(L'\\');
                if (cut != std::wstring::npos) EnsureDirs(ov.substr(0, cut));
                LogRedirect(p, ov);
                return o_NtCreateFile(h, access, rd.Make(oa, ov), iosb, alloc, attrs, share, disp, opts, ea, eaLen);
            }
        }
    }
    return o_NtCreateFile(h, access, oa, iosb, alloc, attrs, share, disp, opts, ea, eaLen);
}

NTSTATUS NTAPI Hk_NtOpenFile(PHANDLE h, ACCESS_MASK access, POBJECT_ATTRIBUTES oa, PIO_STATUS_BLOCK iosb, ULONG share,
                             ULONG opts) {
    if (g_detaching) return o_NtOpenFile(h, access, oa, iosb, share, opts);
    if (t_depth == 0) {
        Reentry r;
        std::wstring p = FullObjectPath(oa), rel;
        if (MatchGuard(p, &rel)) {
            std::wstring ov = g_home.empty() ? L"" : OverlayPath(rel);
            if (!ov.empty() && GetFileAttributesW(ov.c_str()) != INVALID_FILE_ATTRIBUTES) {
                Redirect rd;
                LogRedirect(p, ov);
                return o_NtOpenFile(h, access, rd.Make(oa, ov), iosb, share, opts);
            }
            if ((access & kWriteMask) || (opts & kDeleteOnClose)) return Deny(iosb, "openen voor schrijven", access, 1, p);
        }
    }
    return o_NtOpenFile(h, access, oa, iosb, share, opts);
}

template <NtQueryAttributesFile_t* Orig>
NTSTATUS NTAPI Hk_QueryAttr(POBJECT_ATTRIBUTES oa, PVOID info) {
    if (g_detaching) return (*Orig)(oa, info);
    if (t_depth == 0 && !g_home.empty()) {
        Reentry r;
        std::wstring p = FullObjectPath(oa), rel;
        if (MatchGuard(p, &rel)) {
            std::wstring ov = OverlayPath(rel);
            if (GetFileAttributesW(ov.c_str()) != INVALID_FILE_ATTRIBUTES) {
                Redirect rd;
                return (*Orig)(rd.Make(oa, ov), info);
            }
        }
    }
    return (*Orig)(oa, info);
}

// ---------------------------------------------------------------- hoofdmenu-versielabel (IW4x-route)
// IW4x r5550 zet de UI-versie-string van iw4x.exe (offset 0x26F26E, oorspronkelijk "%s.%i") via een
// LEA naar zijn eigen "IW4x r5550" en toont die rechtsonder in het hoofdmenu. Wij wijzen die LEA naar
// onze eigen string, zodat daar ook het mod-versienummer staat (AGENTS 5.3). Alleen de IW4x-route;
// de officiele iw4mp.exe wordt nooit aangeraakt.
bool SetMenuVersionLabelImpl(const std::string& label, std::string* detail) {
    HMODULE mainExe = GetModuleHandleW(nullptr);
    if (!mainExe || !GetModuleHandleW(L"iw4x.dll")) { if (detail) *detail = "geen iw4x.exe/iw4x.dll"; return false; }
    const uintptr_t kLeaOff = 0x26F26E;
    uint8_t* ins = reinterpret_cast<uint8_t*>(mainExe) + kLeaOff;
    bool readable = false;
    {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(ins, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
            (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            readable = true;
    }
    if (!readable || ins[0] != 0x48 || ins[1] != 0x8D || ins[2] != 0x0D) {
        if (detail) *detail = "onbekende code op 0x26F26E (andere IW4x-build?); niet gepatcht";
        return false;
    }
    int32_t disp = 0;
    std::memcpy(&disp, ins + 3, 4);
    const uintptr_t curTarget = (uintptr_t)(ins + 7) + (intptr_t)disp;
    char cur[48] = {};
    {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery((void*)curTarget, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
            (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) {
            std::memcpy(cur, (const void*)curTarget, sizeof cur - 1);
            cur[sizeof cur - 1] = 0;
        }
    }
    if (std::strcmp(cur, "%s.%i") == 0) {  // IW4x' Branding heeft de string nog niet gezet; later opnieuw
        if (detail) *detail = "IW4x heeft de UI-versiestring nog niet gezet";
        return false;
    }
    if (std::strncmp(cur, "IW4x ", 5) != 0) {
        if (detail) *detail = std::string("onbekende UI-versiestring '") + cur + "'; niet gepatcht";
        return false;
    }
    // Eigen buffer binnen 32-bit bereik van de instructie (anders past de RIP-relatieve disp niet).
    void* mem = nullptr;
    const uintptr_t up = (curTarget + 0x10000) & ~(uintptr_t)0xFFFF;
    const uintptr_t down = (curTarget - 0x10000) & ~(uintptr_t)0xFFFF;
    for (int i = 0; i < 30000 && !mem; ++i) {
        const uintptr_t cand[2] = { up + (uintptr_t)i * 0x10000, down - (uintptr_t)i * 0x10000 };
        for (uintptr_t c : cand) {
            if (c < 0x10000 || c > 0x7FFFFFFFFFFFULL) continue;
            const int64_t d = (int64_t)c - (int64_t)(uintptr_t)(ins + 7);
            if (d <= -0x7FFF0000LL || d >= 0x7FFF0000LL) continue;
            void* p = VirtualAlloc((void*)c, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (p) { mem = p; break; }
        }
    }
    if (!mem) { if (detail) *detail = "geen vrije ruimte binnen 2 GB gevonden"; return false; }
    if (label.size() > 200) { if (detail) *detail = "label te lang"; VirtualFree(mem, 0, MEM_RELEASE); return false; }
    std::memcpy(mem, label.c_str(), label.size() + 1);
    const int32_t newDisp = (int32_t)((intptr_t)mem - (intptr_t)(ins + 7));
    DWORD oldProt = 0;
    if (!VirtualProtect(ins + 3, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        if (detail) *detail = "VirtualProtect mislukt"; VirtualFree(mem, 0, MEM_RELEASE); return false;
    }
    std::memcpy(ins + 3, &newDisp, 4);
    VirtualProtect(ins + 3, 4, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), ins, 7);
    if (detail) *detail = std::string("hoofdmenu toont '") + label + "' (was '" + cur + "')";
    return true;
}

// ---------------------------------------------------------------- netwerk (testmodus)
bool IsLoopback(const sockaddr* a, int len) {
    if (!a) return true;  // verbonden socket zonder adres: laat de eerdere connect-beslissing gelden
    if (a->sa_family == AF_INET && len >= (int)sizeof(sockaddr_in))
        return (ntohl(((const sockaddr_in*)a)->sin_addr.s_addr) >> 24) == 127;
    if (a->sa_family == AF_INET6 && len >= (int)sizeof(sockaddr_in6))
        return IN6_IS_ADDR_LOOPBACK(&((const sockaddr_in6*)a)->sin6_addr) != 0;
    return false;
}

std::string AddrStr(const sockaddr* a) {
    char b[64] = "?";
    if (!a) return b;
    if (a->sa_family == AF_INET) {
        auto* s = (const sockaddr_in*)a;
        inet_ntop(AF_INET, &s->sin_addr, b, sizeof b);
        return std::string(b) + ":" + std::to_string(ntohs(s->sin_port));
    }
    if (a->sa_family == AF_INET6) {
        auto* s = (const sockaddr_in6*)a;
        inet_ntop(AF_INET6, &s->sin6_addr, b, sizeof b);
        return "[" + std::string(b) + "]:" + std::to_string(ntohs(s->sin6_port));
    }
    return "family " + std::to_string(a->sa_family);
}

std::atomic<int> g_netBlocked{0};
void NetDenied(const char* fn, const std::string& what) {
    int n = g_netBlocked.fetch_add(1);
    if (n < 40) Queue(std::string("[netwerk] GEBLOKKEERD ") + fn + " " + what);
    else if (n == 40) Queue("[netwerk] verdere blokkades worden alleen geteld");
}

using connect_t = int(WSAAPI*)(SOCKET, const sockaddr*, int);
using WSAConnect_t = int(WSAAPI*)(SOCKET, const sockaddr*, int, LPWSABUF, LPWSABUF, LPQOS, LPQOS);
using sendto_t = int(WSAAPI*)(SOCKET, const char*, int, int, const sockaddr*, int);
using WSASendTo_t = int(WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const sockaddr*, int, LPWSAOVERLAPPED,
                                 LPWSAOVERLAPPED_COMPLETION_ROUTINE);
using getaddrinfo_t = INT(WSAAPI*)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*);
using GetAddrInfoW_t = INT(WSAAPI*)(PCWSTR, PCWSTR, const ADDRINFOW*, PADDRINFOW*);
using GetAddrInfoExW_t = INT(WSAAPI*)(PCWSTR, PCWSTR, DWORD, LPGUID, const ADDRINFOEXW*, PADDRINFOEXW*, timeval*,
                                      LPOVERLAPPED, LPLOOKUPSERVICE_COMPLETION_ROUTINE, LPHANDLE);
using gethostbyname_t = hostent*(WSAAPI*)(const char*);
using WSAIoctl_t = int(WSAAPI*)(SOCKET, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPWSAOVERLAPPED,
                                LPWSAOVERLAPPED_COMPLETION_ROUTINE);
connect_t o_connect; WSAConnect_t o_WSAConnect; sendto_t o_sendto; WSASendTo_t o_WSASendTo;
getaddrinfo_t o_getaddrinfo; GetAddrInfoW_t o_GetAddrInfoW; GetAddrInfoExW_t o_GetAddrInfoExW;
gethostbyname_t o_gethostbyname; WSAIoctl_t o_WSAIoctl;

int WSAAPI Hk_connect(SOCKET s, const sockaddr* a, int l) {
    if (g_detaching) return o_connect(s, a, l);
    if (!IsLoopback(a, l)) { NetDenied("connect", AddrStr(a)); WSASetLastError(WSAENETUNREACH); return SOCKET_ERROR; }
    return o_connect(s, a, l);
}
int WSAAPI Hk_WSAConnect(SOCKET s, const sockaddr* a, int l, LPWSABUF c, LPWSABUF e, LPQOS q, LPQOS g) {
    if (g_detaching) return o_WSAConnect(s, a, l, c, e, q, g);
    if (!IsLoopback(a, l)) { NetDenied("WSAConnect", AddrStr(a)); WSASetLastError(WSAENETUNREACH); return SOCKET_ERROR; }
    return o_WSAConnect(s, a, l, c, e, q, g);
}
int WSAAPI Hk_sendto(SOCKET s, const char* b, int n, int f, const sockaddr* a, int l) {
    if (g_detaching) return o_sendto(s, b, n, f, a, l);
    if (a && !IsLoopback(a, l)) { NetDenied("sendto", AddrStr(a)); WSASetLastError(WSAENETUNREACH); return SOCKET_ERROR; }
    return o_sendto(s, b, n, f, a, l);
}
int WSAAPI Hk_WSASendTo(SOCKET s, LPWSABUF b, DWORD n, LPDWORD sent, DWORD f, const sockaddr* a, int l,
                        LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
    if (g_detaching) return o_WSASendTo(s, b, n, sent, f, a, l, ov, cr);
    if (a && !IsLoopback(a, l)) { NetDenied("WSASendTo", AddrStr(a)); WSASetLastError(WSAENETUNREACH); return SOCKET_ERROR; }
    return o_WSASendTo(s, b, n, sent, f, a, l, ov, cr);
}
bool LocalName(const std::string& n) { return n == "localhost" || n == "127.0.0.1" || n == "::1"; }
INT WSAAPI Hk_getaddrinfo(PCSTR node, PCSTR svc, const ADDRINFOA* h, PADDRINFOA* r) {
    if (g_detaching) return o_getaddrinfo(node, svc, h, r);
    if (node && !LocalName(node)) { NetDenied("getaddrinfo", node); return WSAHOST_NOT_FOUND; }
    return o_getaddrinfo(node, svc, h, r);
}
INT WSAAPI Hk_GetAddrInfoW(PCWSTR node, PCWSTR svc, const ADDRINFOW* h, PADDRINFOW* r) {
    if (g_detaching) return o_GetAddrInfoW(node, svc, h, r);
    if (node && !LocalName(ToUtf8(node))) { NetDenied("GetAddrInfoW", ToUtf8(node)); return WSAHOST_NOT_FOUND; }
    return o_GetAddrInfoW(node, svc, h, r);
}
INT WSAAPI Hk_GetAddrInfoExW(PCWSTR node, PCWSTR svc, DWORD ns, LPGUID id, const ADDRINFOEXW* h, PADDRINFOEXW* r,
                             timeval* t, LPOVERLAPPED ov, LPLOOKUPSERVICE_COMPLETION_ROUTINE cr, LPHANDLE ch) {
    if (g_detaching) return o_GetAddrInfoExW(node, svc, ns, id, h, r, t, ov, cr, ch);
    if (node && !LocalName(ToUtf8(node))) { NetDenied("GetAddrInfoExW", ToUtf8(node)); return WSAHOST_NOT_FOUND; }
    return o_GetAddrInfoExW(node, svc, ns, id, h, r, t, ov, cr, ch);
}
hostent* WSAAPI Hk_gethostbyname(const char* n) {
    if (g_detaching) return o_gethostbyname(n);
    if (n && !LocalName(n)) { NetDenied("gethostbyname", n); WSASetLastError(WSAHOST_NOT_FOUND); return nullptr; }
    return o_gethostbyname(n);
}
int WSAAPI Hk_WSAIoctl(SOCKET s, DWORD code, LPVOID in, DWORD inLen, LPVOID out, DWORD outLen, LPDWORD ret,
                       LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
    if (g_detaching) return o_WSAIoctl(s, code, in, inLen, out, outLen, ret, ov, cr);
    static const GUID kConnectEx = WSAID_CONNECTEX;
    if (code == SIO_GET_EXTENSION_FUNCTION_POINTER && in && inLen >= sizeof(GUID) &&
        memcmp(in, &kConnectEx, sizeof(GUID)) == 0) {
        NetDenied("WSAIoctl", "ConnectEx opvragen");
        WSASetLastError(WSAEOPNOTSUPP);
        return SOCKET_ERROR;
    }
    return o_WSAIoctl(s, code, in, inLen, out, outLen, ret, ov, cr);
}

// ---------------------------------------------------------------- invoer/focus (testmodus)
using ClipCursor_t = BOOL(WINAPI*)(const RECT*);
using RegisterRawInputDevices_t = BOOL(WINAPI*)(PCRAWINPUTDEVICE, UINT, UINT);
using SetForegroundWindow_t = BOOL(WINAPI*)(HWND);
using SetCursorPos_t = BOOL(WINAPI*)(int, int);
using ShowWindow_t = BOOL(WINAPI*)(HWND, int);
using SetWindowPos_t = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
ClipCursor_t o_ClipCursor; RegisterRawInputDevices_t o_RegisterRawInputDevices;
SetForegroundWindow_t o_SetForegroundWindow; SetCursorPos_t o_SetCursorPos;
ShowWindow_t o_ShowWindow; SetWindowPos_t o_SetWindowPos;
std::atomic<int> g_inputBlocked{0};
void InputDenied(const char* what) {
    if (g_inputBlocked.fetch_add(1) < 20) Queue(std::string("[invoer] genegeerd: ") + what);
}

BOOL WINAPI Hk_ClipCursor(const RECT* r) {
    if (g_detaching) return o_ClipCursor(r);
    if (r) { InputDenied("ClipCursor"); return TRUE; }
    return o_ClipCursor(nullptr);
}
BOOL WINAPI Hk_RegisterRawInputDevices(PCRAWINPUTDEVICE d, UINT n, UINT sz) {
    if (g_detaching) return o_RegisterRawInputDevices(d, n, sz);
    InputDenied("RegisterRawInputDevices");
    (void)d; (void)n; (void)sz;
    return TRUE;
}
BOOL WINAPI Hk_SetForegroundWindow(HWND h) { if (g_detaching) return o_SetForegroundWindow(h); InputDenied("SetForegroundWindow"); return FALSE; }
BOOL WINAPI Hk_SetCursorPos(int x, int y) { if (g_detaching) return o_SetCursorPos(x, y); InputDenied("SetCursorPos"); return TRUE; }
BOOL WINAPI Hk_ShowWindow(HWND h, int cmd) {
    if (g_detaching) return o_ShowWindow(h, cmd);
    switch (cmd) {
        case SW_SHOW: case SW_SHOWNORMAL: case SW_SHOWDEFAULT: case SW_RESTORE: case SW_SHOWMAXIMIZED:
            // VFS/repack (IW4x): zichtbaar onderaan zonder activeren (zoals v0.2, met screenshot);
            // officiele route: geminimaliseerd in de taakbalk.
            wchar_t vb[8]; cmd = GetEnvironmentVariableW(L"MW2MOD_VFS_EXE", vb, 8) > 0 ? SW_SHOWNOACTIVATE : SW_SHOWMINNOACTIVE;
            break;
        default: break;
    }
    return o_ShowWindow(h, cmd);
}
BOOL WINAPI Hk_SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy, UINT f) {
    if (g_detaching) return o_SetWindowPos(h, after, x, y, cx, cy, f);
    return o_SetWindowPos(h, after == HWND_TOPMOST ? HWND_NOTOPMOST : after, x, y, cx, cy, f | SWP_NOACTIVATE);
}

// ---------------------------------------------------------------- vanilla-fallback voor relatieve paden (mod-route)
// IW4x zoekt sommige bestanden met een pad relatief aan zijn eigen map (fs_basepath = de IW4x-map, de
// cwd), terwijl ze in de vanilla-map (BASE_INSTALL, de Steam-map) staan: FastFiles::Exists() doet
// GetFileAttributesA("zone\\english\\mp_<map>.ff") en IW4x gebruikt dat o.a. bij het joinen van een
// server. In de mod-route (TwoFly: vanilla + mod, geen VFS) bestaat dat relatieve pad niet; zoek het
// dan in de vanilla-map. De VFS-route (repack) regelt dit zelf in de VFS (andere deel).
std::wstring g_vanillaDir;
std::wstring WidenA(const char* s) {
    if (!s) return L"";
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), n);
    w.pop_back();
    return w;
}
using GetFileAttributesA_t = DWORD(WINAPI*)(LPCSTR);
using GetFileAttributesW_t = DWORD(WINAPI*)(LPCWSTR);
GetFileAttributesA_t o_GetFileAttributesA;
GetFileAttributesW_t o_GetFileAttributesW;

bool IsRelativePath(const wchar_t* p) {
    if (!p || !*p) return false;
    if (p[0] == L'\\' || p[0] == L'/' || p[0] == L'?') return false;
    if (p[1] == L':') return false;
    return true;
}
DWORD WINAPI Hk_GetFileAttributesA(LPCSTR name) {
    DWORD r = o_GetFileAttributesA(name);
    if (g_detaching || r != INVALID_FILE_ATTRIBUTES || !name) return r;
    std::wstring w = WidenA(name);
    if (!IsRelativePath(w.c_str()) || g_vanillaDir.empty()) return r;
    return o_GetFileAttributesW((g_vanillaDir + L"\\" + w).c_str());
}
DWORD WINAPI Hk_GetFileAttributesW(LPCWSTR name) {
    DWORD r = o_GetFileAttributesW(name);
    if (g_detaching || r != INVALID_FILE_ATTRIBUTES || !name) return r;
    if (!IsRelativePath(name) || g_vanillaDir.empty()) return r;
    return o_GetFileAttributesW((g_vanillaDir + L"\\" + name).c_str());
}

// ---------------------------------------------------------------- hook-hulp
#ifdef MW2_WITH_MINHOOK
bool g_mhInit = false;
template <class T>
bool Hook(const wchar_t* mod, const char* fn, T detour, T* orig) {
    HMODULE m = GetModuleHandleW(mod);
    void* target = m ? (void*)GetProcAddress(m, fn) : nullptr;
    if (!target) { Queue(std::string("[hooks] niet gevonden: ") + ToUtf8(mod) + "!" + fn); return false; }
    if (MH_CreateHook(target, (void*)detour, (void**)orig) != MH_OK) {
        Queue(std::string("[hooks] CreateHook mislukt: ") + fn); return false;
    }
    return true;
}
#endif

std::wstring EnvW(const wchar_t* name) {
    wchar_t buf[4096];
    DWORD n = GetEnvironmentVariableW(name, buf, 4096);
    return (n > 0 && n < 4096) ? std::wstring(buf, n) : std::wstring();
}

void AddGuardPrefix(std::wstring p) {
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    if (p.empty()) return;
    p = Lower(p);
    for (auto& g : g_guardPrefixes) if (g == p) return;
    g_guardPrefixes.push_back(p);
}

}  // namespace

bool SetMenuVersionLabel(const std::string& label, std::string* detail) { return SetMenuVersionLabelImpl(label, detail); }

const Status& Install() {
    g_status.inGame = GetModuleHandleW(L"iw4x.dll") != nullptr;
    g_status.flags = TestFlags::Parse(ToUtf8(EnvW(kEnvFlags)));
    g_status.noNetwork = g_status.flags.test && EnvW(L"MW2MOD_ALLOW_NETWORK").empty();

    std::wstring base = EnvW(L"BASE_INSTALL");
    const bool vfsOn = !EnvW(L"MW2MOD_VFS_EXE").empty();
    if (!base.empty() && !vfsOn) {   // bij VFS: de VFS-hooks regelen writes; geen NtCreateFile-omleiding
        wchar_t full[2048];
        DWORD n = GetFullPathNameW(base.c_str(), 2048, full, nullptr);
        std::wstring f = (n > 0 && n < 2048) ? std::wstring(full, n) : base;
        g_status.guardedDir = f;
        AddGuardPrefix(f);
        n = GetShortPathNameW(f.c_str(), full, 2048);  // 8.3-variant
        if (n > 0 && n < 2048) AddGuardPrefix(std::wstring(full, n));
        if (f.size() >= 2 && f[1] == L':') {  // \Device\HarddiskVolumeN\...-variant
            wchar_t dev[512];
            std::wstring drive = f.substr(0, 2);
            if (QueryDosDeviceW(drive.c_str(), dev, 512)) AddGuardPrefix(std::wstring(dev) + f.substr(2));
        }
    }

#ifdef MW2_WITH_MINHOOK
    if (!g_status.inGame) return g_status;  // testhost: geen proceswijde hooks
    MH_STATUS st = MH_Initialize();
    g_mhInit = (st == MH_OK || st == MH_ERROR_ALREADY_INITIALIZED);
    if (!g_mhInit) { Queue("[hooks] MH_Initialize mislukt"); return g_status; }

    if (!g_guardPrefixes.empty() && !vfsOn) {
        g_vanillaDir = g_status.guardedDir;
        // Relatieve paden die IW4x in zijn eigen map zoekt maar in de vanilla-map staan (joinen: zie boven).
        Hook(L"kernel32.dll", "GetFileAttributesA", &Hk_GetFileAttributesA, &o_GetFileAttributesA);
        Hook(L"kernel32.dll", "GetFileAttributesW", &Hk_GetFileAttributesW, &o_GetFileAttributesW);
        g_status.guardActive = Hook(L"ntdll.dll", "NtCreateFile", &Hk_NtCreateFile, &o_NtCreateFile) &&
                               Hook(L"ntdll.dll", "NtOpenFile", &Hk_NtOpenFile, &o_NtOpenFile) &&
                               Hook(L"ntdll.dll", "NtQueryAttributesFile", &Hk_QueryAttr<&o_NtQueryAttributesFile>,
                                    &o_NtQueryAttributesFile) &&
                               Hook(L"ntdll.dll", "NtQueryFullAttributesFile", &Hk_QueryAttr<&o_NtQueryFullAttributesFile>,
                                    &o_NtQueryFullAttributesFile);
    }
    if (g_status.flags.test && g_status.flags.noInputCapture) {
        g_status.inputHooks =
            Hook(L"user32.dll", "ClipCursor", &Hk_ClipCursor, &o_ClipCursor) &&
            Hook(L"user32.dll", "RegisterRawInputDevices", &Hk_RegisterRawInputDevices, &o_RegisterRawInputDevices) &&
            Hook(L"user32.dll", "SetForegroundWindow", &Hk_SetForegroundWindow, &o_SetForegroundWindow) &&
            Hook(L"user32.dll", "SetCursorPos", &Hk_SetCursorPos, &o_SetCursorPos) &&
            Hook(L"user32.dll", "ShowWindow", &Hk_ShowWindow, &o_ShowWindow) &&
            Hook(L"user32.dll", "SetWindowPos", &Hk_SetWindowPos, &o_SetWindowPos);
    }
    if (g_status.noNetwork) {
        if (!GetModuleHandleW(L"ws2_32.dll")) LoadLibraryW(L"ws2_32.dll");  // normaal al statisch geladen
        g_status.netHooks =
            Hook(L"ws2_32.dll", "connect", &Hk_connect, &o_connect) &&
            Hook(L"ws2_32.dll", "WSAConnect", &Hk_WSAConnect, &o_WSAConnect) &&
            Hook(L"ws2_32.dll", "sendto", &Hk_sendto, &o_sendto) &&
            Hook(L"ws2_32.dll", "WSASendTo", &Hk_WSASendTo, &o_WSASendTo) &&
            Hook(L"ws2_32.dll", "getaddrinfo", &Hk_getaddrinfo, &o_getaddrinfo) &&
            Hook(L"ws2_32.dll", "GetAddrInfoW", &Hk_GetAddrInfoW, &o_GetAddrInfoW) &&
            Hook(L"ws2_32.dll", "GetAddrInfoExW", &Hk_GetAddrInfoExW, &o_GetAddrInfoExW) &&
            Hook(L"ws2_32.dll", "gethostbyname", &Hk_gethostbyname, &o_gethostbyname) &&
            Hook(L"ws2_32.dll", "WSAIoctl", &Hk_WSAIoctl, &o_WSAIoctl);
    }
    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        Queue("[hooks] MH_EnableHook mislukt");
        g_status.guardActive = g_status.inputHooks = g_status.netHooks = false;
    }
#endif
    return g_status;
}

std::vector<std::string> Drain() {
    std::vector<std::string> out;
    AcquireSRWLockExclusive(&g_qLock);
    out.swap(g_queue);
    ReleaseSRWLockExclusive(&g_qLock);
    return out;
}

int MuteOwnSessions() {
    Reentry r;
    int muted = 0;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return -1;
    IMMDeviceCollection* coll = nullptr;
    UINT count = 0;
    if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &coll))) coll->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(coll->Item(i, &dev))) continue;
        IAudioSessionManager2* mgr = nullptr;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**)&mgr))) {
            // Standaardsessie van dit proces: vooraf dempen, ook als het spel nog geen stream heeft.
            ISimpleAudioVolume* vol = nullptr;
            if (SUCCEEDED(mgr->GetSimpleAudioVolume(nullptr, FALSE, &vol))) {
                BOOL m = FALSE;
                vol->GetMute(&m);
                if (!m && SUCCEEDED(vol->SetMute(TRUE, nullptr))) ++muted;
                vol->Release();
            }
            IAudioSessionEnumerator* se = nullptr;
            int n = 0;
            if (SUCCEEDED(mgr->GetSessionEnumerator(&se)) && SUCCEEDED(se->GetCount(&n))) {
                for (int k = 0; k < n; ++k) {
                    IAudioSessionControl* c = nullptr;
                    if (FAILED(se->GetSession(k, &c))) continue;
                    IAudioSessionControl2* c2 = nullptr;
                    DWORD pid = 0;
                    if (SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&c2)))) {
                        c2->GetProcessId(&pid);
                        c2->Release();
                    }
                    if (pid == GetCurrentProcessId()) {
                        ISimpleAudioVolume* v = nullptr;
                        if (SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&v)))) {
                            BOOL m = FALSE;
                            v->GetMute(&m);
                            if (!m && SUCCEEDED(v->SetMute(TRUE, nullptr))) ++muted;
                            v->Release();
                        }
                    }
                    c->Release();
                }
            }
            if (se) se->Release();
            mgr->Release();
        }
        dev->Release();
    }
    if (coll) coll->Release();
    en->Release();
    return muted;
}

std::wstring FindOwnTopWindow() {
    struct Ctx { DWORD pid; std::wstring found; } ctx{ GetCurrentProcessId(), {} };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = (Ctx*)lp;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != c->pid || GetWindow(h, GW_OWNER)) return TRUE;
        wchar_t cls[128] = {}, title[256] = {};
        GetClassNameW(h, cls, 128);
        if (!wcscmp(cls, L"IME") || !wcscmp(cls, L"MSCTFIME UI") || !wcsncmp(cls, L"tooltips", 8)) return TRUE;
        GetWindowTextW(h, title, 256);
        c->found = std::wstring(cls) + L" \"" + title + L"\"";
        return FALSE;
    }, (LPARAM)&ctx);
    return ctx.found;
}

void BeginDetach() { g_detaching.store(true, std::memory_order_release); }
bool IsDetaching() { return g_detaching.load(std::memory_order_acquire); }

void Uninstall() {
#ifdef MW2_WITH_MINHOOK
    if (g_mhInit) MH_DisableHook(MH_ALL_HOOKS);
#endif
}

}  // namespace mw2::ingame
