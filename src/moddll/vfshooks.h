#pragma once
#include <windows.h>

namespace mw2 {

// IAT-hooks op de hoofdmodule en (expliciete) iw4x.dll: bestands-I/O via de VFS.
void VfsHooksInstall(HMODULE mod);
void VfsHooksInstallAll();

}  // namespace mw2
