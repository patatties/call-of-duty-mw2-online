// Virtual filesystem voor de repack: bedient de gamebestanden rechtstreeks uit de repack-.exe/.bins
// (ruwe opslag, elk bestand volledig in een deel) zonder ze uit te pakken.
// De stub pakt alleen de loader-subset uit naar %TEMP%; de rest (vanilla 6,5 GB + IW4x-rawfiles)
// wordt via IAT-hooks in het spelproces uit het archief gelezen.
#pragma once
#include <windows.h>
#include <string>

namespace mw2 {

bool VfsInit(const std::wstring& vfsExe, const std::wstring& vanillaRoot, const std::wstring& iw4xRoot);
bool VfsActive();
// Bij DLL_PROCESS_DETACH: stop met bedienen (de statische C++-state van deze DLL wordt daarna opgeruimd;
// andere DLL's roepen tijdens het afsluiten nog onze hooks aan). Alle Vfs*-functies geven dan meteen false terug.
void VfsShutdown();

// Hooks-zijde (IAT-hooks in vfshooks.cpp).
bool VfsTryOpen(const wchar_t* path, DWORD access, DWORD disposition, DWORD flags, HANDLE* out);
bool VfsPrepareWrite(const wchar_t* path);
bool VfsEnsureParents(const wchar_t* path);
bool VfsCopyFile(const wchar_t* src, const wchar_t* dst, BOOL failIfExists);
bool VfsGetAttributes(const wchar_t* path, DWORD* attrs, uint64_t* size);
// Vaste tijd (FILETIME, 2022-01-01 UTC) voor alle bestanden uit de packs. De stub zet uitgepakte
// loader-bestanden op dezelfde tijd, zodat IW4x' zone-conversie (mtime-vergelijking bron/doel)
// ziet dat de vooraf geconverteerde fastfiles al actueel zijn.
uint64_t VfsFileTime();
bool VfsIsHandle(HANDLE h);
bool VfsRead(HANDLE h, void* buf, DWORD n, DWORD* got);
bool VfsSeek(HANDLE h, int64_t dist, DWORD method, int64_t* newPos);
bool VfsSize(HANDLE h, uint64_t* size);
bool VfsInfo(HANDLE h, BY_HANDLE_FILE_INFORMATION* info);
bool VfsClose(HANDLE h);
bool VfsCreateMapping(HANDLE hFile, HANDLE* outMap);
bool VfsMapView(HANDLE hMap, uint64_t off, uint64_t bytes, void** outPtr);
bool VfsUnmapView(void* ptr);
bool VfsFindFirst(const wchar_t* pattern, WIN32_FIND_DATAW* out, HANDLE* outHandle);
bool VfsFindNext(HANDLE h, WIN32_FIND_DATAW* out);
bool VfsFindClose(HANDLE h);
bool VfsIsFindHandle(HANDLE h);
bool VfsIsMapHandle(HANDLE h);
void VfsLogStats();

}  // namespace mw2
