#include "user32Hook.h"

#include "fatalError.h"
#include "hookRegistry.h"
#include "moduleWatch.h"

#include <list>

struct WindowHook {
  const char* functionName;
  void* detour;
  void** original;
};

struct WindowLibrary {
  std::string name;
  volatile LONG isHooked;
};

static std::vector<WindowHook> windowHooks;
static std::list<WindowLibrary> windowLibraries;
static bool areModulesHooked = false;

void hookUser32(const char* functionName, void* detour, void** original) {
  if (areModulesHooked) {
    fatalError("The hook on %s was asked for after hookWindowModules", functionName);
  }
  windowHooks.push_back({ functionName, detour, original });
}

static void hookModule(HMODULE module) {
  for (const WindowHook& hook : windowHooks) {
    installImportHook(module, "user32.dll", hook.functionName, hook.detour, hook.original);
  }
}

static void hookLoadedLibraries() {
  for (WindowLibrary& library : windowLibraries) {
    const HMODULE module = GetModuleHandleA(library.name.c_str());
    if (module != nullptr && InterlockedExchange(&library.isHooked, 1) == 0) {
      hookModule(module);
    }
  }
}

void hookWindowModules(const std::vector<std::string>& libraryNames) {
  if (areModulesHooked) {
    fatalError("hookWindowModules called twice");
  }
  areModulesHooked = true;
  hookModule(GetModuleHandleA(nullptr));
  for (const std::string& name : libraryNames) {
    windowLibraries.push_back({ name, 0 });
  }
  for (const WindowLibrary& library : windowLibraries) {
    whenModuleLoads(library.name.c_str(), &hookLoadedLibraries);
  }
}

void requireWindowModules() {
  for (const WindowLibrary& library : windowLibraries) {
    if (library.isHooked == 0) {
      fatalError("display-guard.cfg's windowModules names %s, which the game has not loaded by the time it draws", library.name.c_str());
    }
  }
}
