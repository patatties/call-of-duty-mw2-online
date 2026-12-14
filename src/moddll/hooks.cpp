#include "hooks.h"

#ifdef MW2_WITH_MINHOOK
#include <MinHook.h>
#endif

namespace mw2::hooks {

#ifdef MW2_WITH_MINHOOK

bool Init() {
    MH_STATUS s = MH_Initialize();
    return s == MH_OK || s == MH_ERROR_ALREADY_INITIALIZED;  // ingame::Install kan al eerder hebben geinitialiseerd
}
void Shutdown() { MH_Uninitialize(); }
bool Install(const char* name, void* target, void* detour, void** original) {
    if (MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK) {
        Log(std::string("hook mislukt: ") + name);
        return false;
    }
    Log(std::string("hook actief: ") + name);
    return true;
}
const char* Backend() { return "minhook"; }

#else

bool Init() { return true; }
void Shutdown() {}
bool Install(const char* name, void*, void*, void**) {
    Log(std::string("hook-stub: zou installeren: ") + name);
    return false;
}
const char* Backend() { return "stub"; }

#endif

}  // namespace mw2::hooks
