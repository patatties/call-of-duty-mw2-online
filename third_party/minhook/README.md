# MinHook (meegeleverd)

MinHook, BSD-2-Clause, https://github.com/TsudaKageyu/minhook (zie `LICENSE.txt`, `AUTHORS.txt`).

| | |
|---|---|
| Tag | `v1.3.4` (commit `c3fcafdc10146beb5919319d0683e44e3c30d537`, release 2025-03-28) |
| Bron | `https://github.com/TsudaKageyu/minhook/archive/refs/tags/v1.3.4.zip` |
| SHA-256 archief | `172708123daa0c98d20d3a980b16a50be14af243dc95dee6f79c24193ad010e4` |
| Opgehaald | 2026-12-14 |

Overgenomen uit het archief, ongewijzigd: `include/`, `src/` (incl. `src/hde/`), `LICENSE.txt`, `AUTHORS.txt`.
Niet overgenomen: `build/`, `cmake/`, `dll_resources/`, `CMakeLists.txt`, `README.md` van upstream.

Activeren: `build.ps1 -WithMinHook` (of `-DMW2_WITH_MINHOOK=ON`). De build gebruikt `src/*.c` en `src/hde/hde64.c` (alleen x64).
Zonder MinHook gebruikt `mw2mod.dll` een stub-hooklaag die alleen logt.
