cmake_minimum_required(VERSION 3.20)
project(call-of-duty-mw2 VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # statisch: geen vcruntime-afhankelijkheid
add_compile_definitions(UNICODE _UNICODE NOMINMAX _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  add_compile_options(/W4 /utf-8 /permissive-)
endif()

# --- Versie: semver + "-dev+<korte git-hash>" (release: MW2_RELEASE=ON, alleen semver) ---
option(MW2_RELEASE "Releasebuild: versie zonder -dev+hash" OFF)
find_package(Git QUIET)
set(MW2_GIT_HASH "nogit")
if(GIT_FOUND)
  execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
                  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                  OUTPUT_VARIABLE _hash OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _rc)
  if(_rc EQUAL 0 AND _hash)
    set(MW2_GIT_HASH "${_hash}")
  endif()
endif()
if(MW2_RELEASE)
  set(MW2_VERSION_FULL "${PROJECT_VERSION}")
else()
  set(MW2_VERSION_FULL "${PROJECT_VERSION}-dev+${MW2_GIT_HASH}")
endif()
configure_file(src/version.h.in ${CMAKE_BINARY_DIR}/generated/version.h @ONLY)

# --- Hooklaag: MinHook (BSD-2) komt later in third_party/minhook/ (zie README) ---
option(MW2_WITH_MINHOOK "Gebruik MinHook uit third_party/minhook/ (anders stub)" OFF)

add_subdirectory(src/launcher)
add_subdirectory(src/moddll)
add_subdirectory(tests)
