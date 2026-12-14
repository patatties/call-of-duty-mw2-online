// Hooklaag. Zonder MW2_WITH_MINHOOK is dit een stub die alleen logt.
// Met MinHook (third_party/minhook/, later toe te voegen) wordt dit de echte laag.
#pragma once
#include <string>

namespace mw2::hooks {

bool Init();       // initialiseert de hooklaag
void Shutdown();
// Installeert een detour. In de stub: logt alleen en geeft false terug.
bool Install(const char* name, void* target, void* detour, void** original);
const char* Backend();  // "stub" of "minhook"

// Door moddll.cpp geleverd.
void Log(const std::string& line);

}  // namespace mw2::hooks
