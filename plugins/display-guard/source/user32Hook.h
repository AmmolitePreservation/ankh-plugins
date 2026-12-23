#pragma once

#include <windows.h>

#include <string>
#include <vector>

// Hooks a user32 function for the modules hookWindowModules names, with a detour of the function's own type, so the detour
// sees the game's calls and nobody else's. The original stays null until one of them imports or looks up the function.
void hookUser32(const char* functionName, void* detour, void** original);

template <typename Function>
void hookUser32(const char* functionName, Function detour, Function* original) {
  hookUser32(functionName, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

// Puts the hooks asked for so far into the game's executable and its own libraries that display-guard.cfg's windowModules
// names, which make the window calls for a game built on one (SDL2, for one): into one the game loads later as it loads. Once,
// after every hookUser32.
void hookWindowModules(const std::vector<std::string>& libraryNames);

// Fatal when one of the libraries is still not loaded: for when the game has its window, which they were to make.
void requireWindowModules();
