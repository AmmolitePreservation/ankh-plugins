#include "hookRegistry.h"

#include "fatalError.h"
#include "sessionLog.h"

#include <MinHook.h>

#include <windows.h>

#include <cstdio>
#include <cstring>

static const size_t targetNameCapacity = 128;

// The name is copied: installExportHook builds it in a buffer that is gone when it returns.
struct HookedTarget {
  void* address;
  char name[targetNameCapacity];
};

static const size_t hookedTargetCapacity = 128;
static HookedTarget hookedTargets[hookedTargetCapacity];
static size_t hookedTargetCount = 0;
static bool isInitialized = false;
// Hooks installed on the thread that initialized the registry wait to be enabled together (applyQueuedHooks): MinHook
// suspends the process's other threads for every enabling, and finding them takes a snapshot of every thread on the
// machine, tens of milliseconds a time on a busy PC. So a plugin's Load pays for one snapshot, not one a hook.
static DWORD queueingThreadID = 0;
static char queuedNames[hookedTargetCapacity][targetNameCapacity];
static void* queuedAddresses[hookedTargetCapacity];
static size_t queuedCount = 0;
// Hooks are installed at load, as a module loads, and from inside hooked calls on the game's threads.
static SRWLOCK registryLock = SRWLOCK_INIT;

static const HookedTarget* findTarget(void* address) {
  for (size_t index = 0; index < hookedTargetCount; index++) {
    if (hookedTargets[index].address == address) {
      return &hookedTargets[index];
    }
  }
  return nullptr;
}

static void rememberTarget(void* address, const char* name) {
  if (hookedTargetCount == hookedTargetCapacity) {
    fatalError("Hook registry is full; raise hookedTargetCapacity");
  }
  if (strlen(name) >= targetNameCapacity) {
    fatalError("The hook name %s is longer than %zu characters", name, targetNameCapacity - 1);
  }
  hookedTargets[hookedTargetCount].address = address;
  strcpy(hookedTargets[hookedTargetCount].name, name);
  hookedTargetCount++;
}

static void requireMinHookSuccess(MH_STATUS status, const char* action, const char* targetName) {
  if (status != MH_OK) {
    fatalError("MinHook failed to %s %s: %s", action, targetName, MH_StatusToString(status));
  }
}

void initializeHookRegistry() {
  if (isInitialized) {
    fatalError("initializeHookRegistry called twice");
  }
  requireMinHookSuccess(MH_Initialize(), "initialize", "itself");
  isInitialized = true;
  queueingThreadID = GetCurrentThreadId();
}

void queueHooks() {
  if (!isInitialized) {
    fatalError("queueHooks called before initializeHookRegistry");
  }
  AcquireSRWLockExclusive(&registryLock);
  if (queueingThreadID != 0) {
    ReleaseSRWLockExclusive(&registryLock);
    fatalError("queueHooks called while the hooks of thread %lu wait already", queueingThreadID);
  }
  queueingThreadID = GetCurrentThreadId();
  ReleaseSRWLockExclusive(&registryLock);
}

void applyQueuedHooks() {
  if (!isInitialized) {
    return;
  }
  AcquireSRWLockExclusive(&registryLock);
  if (queueingThreadID != GetCurrentThreadId()) {
    ReleaseSRWLockExclusive(&registryLock);
    fatalError("applyQueuedHooks called on thread %lu, not the thread that initialized the hook registry or a second time",
      GetCurrentThreadId());
  }
  if (queuedCount != 0) {
    requireMinHookSuccess(MH_ApplyQueued(), "enable", "the queued hooks");
  }
  const size_t appliedCount = queuedCount;
  queueingThreadID = 0;
  queuedCount = 0;
  ReleaseSRWLockExclusive(&registryLock);
  for (size_t index = 0; index < appliedCount; index++) {
    writeLogLine("INFO", "hookInstalled target=%s", queuedNames[index]);
  }
}

void* resolveLoadedExport(const char* moduleName, const char* exportName) {
  HMODULE module = GetModuleHandleA(moduleName);
  if (module == nullptr) {
    fatalError("%s is not loaded (error %lu)", moduleName, GetLastError());
  }
  void* address = reinterpret_cast<void*>(GetProcAddress(module, exportName));
  if (address == nullptr) {
    fatalError("%s does not export %s (error %lu)", moduleName, exportName, GetLastError());
  }
  return address;
}

bool installHook(const char* targetName, void* target, void* detour, void** original) {
  if (!isInitialized) {
    fatalError("installHook(%s) called before initializeHookRegistry", targetName);
  }
  AcquireSRWLockExclusive(&registryLock);
  const HookedTarget* const sharedWith = findTarget(target);
  const bool isQueued = sharedWith == nullptr && queueingThreadID == GetCurrentThreadId();
  if (sharedWith == nullptr) {
    requireMinHookSuccess(MH_CreateHook(target, detour, original), "create the hook for", targetName);
    if (isQueued) {
      requireMinHookSuccess(MH_QueueEnableHook(target), "queue the hook for", targetName);
      strcpy(queuedNames[queuedCount], targetName);
      queuedAddresses[queuedCount] = target;
      queuedCount++;
    } else {
      requireMinHookSuccess(MH_EnableHook(target), "enable the hook for", targetName);
    }
    rememberTarget(target, targetName);
  }
  ReleaseSRWLockExclusive(&registryLock);
  if (sharedWith != nullptr) {
    writeLogLine("INFO", "hookShared target=%s sharedWith=%s", targetName, sharedWith->name);
    return false;
  }
  if (!isQueued) {
    writeLogLine("INFO", "hookInstalled target=%s", targetName);
  }
  return true;
}

void removeHook(void* target) {
  char targetName[targetNameCapacity];
  AcquireSRWLockExclusive(&registryLock);
  size_t index = 0;
  while (index < hookedTargetCount && hookedTargets[index].address != target) {
    index++;
  }
  if (index == hookedTargetCount) {
    fatalError("removeHook: no hook was installed at %p", target);
  }
  strcpy(targetName, hookedTargets[index].name);
  requireMinHookSuccess(MH_RemoveHook(target), "remove the hook for", targetName);
  for (size_t queued = 0; queued < queuedCount; queued++) {
    if (queuedAddresses[queued] == target) {
      queuedCount--;
      queuedAddresses[queued] = queuedAddresses[queuedCount];
      strcpy(queuedNames[queued], queuedNames[queuedCount]);
      break;
    }
  }
  hookedTargets[index] = hookedTargets[hookedTargetCount - 1];
  hookedTargetCount--;
  ReleaseSRWLockExclusive(&registryLock);
  writeLogLine("INFO", "hookRemoved target=%s", targetName);
}

// Writes <prefix><module>!<export>, the module's name lacking ".dll".
static void nameExport(char* targetName, const char* prefix, const char* moduleName, const char* exportName) {
  const char* const dllSuffix = ".dll";
  const size_t moduleNameLength = strlen(moduleName);
  const size_t suffixLength = strlen(dllSuffix);
  const size_t baseLength = moduleNameLength > suffixLength && _stricmp(moduleName + moduleNameLength - suffixLength, dllSuffix) == 0
    ? moduleNameLength - suffixLength : moduleNameLength;
  const int written = snprintf(targetName, targetNameCapacity, "%s%.*s!%s", prefix, static_cast<int>(baseLength), moduleName,
    exportName);
  if (written < 0 || static_cast<size_t>(written) >= targetNameCapacity) {
    fatalError("The hook name for %s of %s is longer than %zu characters", exportName, moduleName, targetNameCapacity - 1);
  }
}

bool installExportHook(const char* moduleName, const char* exportName, void* detour, void** original) {
  char targetName[targetNameCapacity];
  nameExport(targetName, "", moduleName, exportName);
  return installHook(targetName, resolveLoadedExport(moduleName, exportName), detour, original);
}

// Null when nothing of this name is hooked.
static void* hookedAt(const char* targetName) {
  AcquireSRWLockShared(&registryLock);
  void* installedAt = nullptr;
  for (size_t index = 0; index < hookedTargetCount; index++) {
    if (strcmp(hookedTargets[index].name, targetName) == 0) {
      installedAt = hookedTargets[index].address;
    }
  }
  ReleaseSRWLockShared(&registryLock);
  return installedAt;
}

void installHookOnceOrNote(const char* targetName, void* target, void* detour, void** original) {
  void* const installedAt = hookedAt(targetName);
  if (installedAt == nullptr) {
    installHook(targetName, target, detour, original);
  } else if (installedAt != target) {
    writeLogLine("INFO", "hookWrapped target=%s hookedAt=%p wrapper=%p", targetName, installedAt, target);
  }
}

void installHookOnce(const char* targetName, void* target, void* detour, void** original) {
  void* const installedAt = hookedAt(targetName);
  if (installedAt == nullptr) {
    installHook(targetName, target, detour, original);
  } else if (installedAt != target) {
    fatalError("%s is hooked at %p, but the game now also uses the one at %p", targetName, installedAt, target);
  }
}

static void registerTarget(void* address, const char* name) {
  AcquireSRWLockExclusive(&registryLock);
  const HookedTarget* const changedBy = findTarget(address);
  if (changedBy != nullptr) {
    fatalError("%s patches code that %s already changed", name, changedBy->name);
  }
  rememberTarget(address, name);
  ReleaseSRWLockExclusive(&registryLock);
}

template <typename Type>
static Type* atOffset(HMODULE module, size_t offset) {
  return reinterpret_cast<Type*>(reinterpret_cast<unsigned char*>(module) + offset);
}

static const IMAGE_DATA_DIRECTORY& dataDirectory(HMODULE module, size_t entry) {
  const IMAGE_NT_HEADERS* const headers = atOffset<const IMAGE_NT_HEADERS>(module,
    atOffset<const IMAGE_DOS_HEADER>(module, 0)->e_lfanew);
  return headers->OptionalHeader.DataDirectory[entry];
}

static bool isInside(HMODULE module, const void* address) {
  const IMAGE_NT_HEADERS* const headers = atOffset<const IMAGE_NT_HEADERS>(module, atOffset<const IMAGE_DOS_HEADER>(module, 0)->e_lfanew);
  const uintptr_t offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module);
  return offset < headers->OptionalHeader.SizeOfImage;
}

// 0 when the module has no export of this name.
static DWORD exportOrdinal(HMODULE module, const char* exportName) {
  const IMAGE_DATA_DIRECTORY& directory = dataDirectory(module, IMAGE_DIRECTORY_ENTRY_EXPORT);
  if (directory.VirtualAddress == 0) {
    return 0;
  }
  const IMAGE_EXPORT_DIRECTORY* const exports = atOffset<const IMAGE_EXPORT_DIRECTORY>(module, directory.VirtualAddress);
  const DWORD* const names = atOffset<const DWORD>(module, exports->AddressOfNames);
  const WORD* const indexes = atOffset<const WORD>(module, exports->AddressOfNameOrdinals);
  for (DWORD index = 0; index < exports->NumberOfNames; index++) {
    if (strcmp(atOffset<const char>(module, names[index]), exportName) == 0) {
      return exports->Base + indexes[index];
    }
  }
  return 0;
}

static HMODULE loadedModule(const char* moduleName) {
  const HMODULE module = LoadLibraryA(moduleName);
  if (module == nullptr) {
    fatalError("%s, which the game imports from, could not be loaded (error %lu)", moduleName, GetLastError());
  }
  return module;
}

// One table of a module's imports from another. Linkers older than Visual C++ 7 wrote addresses instead of offsets into those
// of delay-loaded imports.
struct ImportTable {
  const IMAGE_THUNK_DATA* names;
  IMAGE_THUNK_DATA* addresses;
  uintptr_t nameBase;
  bool isDelayed;
};

// Which function a slot is for: by its name or number, or in a table without names by the address in it, as long as nobody
// has replaced it.
static bool isImportOf(const ImportTable& table, size_t index, const char* importedModuleName, const char* functionName) {
  if (table.names == nullptr) {
    return table.addresses[index].u1.Function == reinterpret_cast<uintptr_t>(resolveLoadedExport(importedModuleName, functionName));
  }
  const IMAGE_THUNK_DATA& name = table.names[index];
  if (IMAGE_SNAP_BY_ORDINAL(name.u1.Ordinal)) {
    return IMAGE_ORDINAL(name.u1.Ordinal) == exportOrdinal(loadedModule(importedModuleName), functionName);
  }
  return strcmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(table.nameBase + static_cast<uintptr_t>(name.u1.AddressOfData))->Name,
    functionName) == 0;
}

template <typename Visitor>
static void visitImportSlots(const ImportTable& table, const char* importedModuleName, const char* functionName, const Visitor& visit) {
  const IMAGE_THUNK_DATA* const end = table.names != nullptr ? table.names : table.addresses;
  for (size_t index = 0; end[index].u1.AddressOfData != 0; index++) {
    if (isImportOf(table, index, importedModuleName, functionName)) {
      visit(reinterpret_cast<void**>(&table.addresses[index].u1.Function), table.isDelayed);
    }
  }
}

template <typename Visitor>
static void forEachImportSlot(HMODULE importingModule, const char* importedModuleName, const char* functionName, const Visitor& visit) {
  const uintptr_t moduleBase = reinterpret_cast<uintptr_t>(importingModule);
  const IMAGE_DATA_DIRECTORY& imports = dataDirectory(importingModule, IMAGE_DIRECTORY_ENTRY_IMPORT);
  if (imports.VirtualAddress != 0) {
    for (const IMAGE_IMPORT_DESCRIPTOR* descriptor = atOffset<const IMAGE_IMPORT_DESCRIPTOR>(importingModule, imports.VirtualAddress);
        descriptor->Name != 0; descriptor++) {
      if (_stricmp(atOffset<const char>(importingModule, descriptor->Name), importedModuleName) == 0) {
        const ImportTable table = { descriptor->OriginalFirstThunk == 0 ? nullptr
          : atOffset<const IMAGE_THUNK_DATA>(importingModule, descriptor->OriginalFirstThunk),
          atOffset<IMAGE_THUNK_DATA>(importingModule, descriptor->FirstThunk), moduleBase, false };
        visitImportSlots(table, importedModuleName, functionName, visit);
      }
    }
  }
  const IMAGE_DATA_DIRECTORY& delayed = dataDirectory(importingModule, IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT);
  if (delayed.VirtualAddress != 0) {
    for (const IMAGE_DELAYLOAD_DESCRIPTOR* descriptor = atOffset<const IMAGE_DELAYLOAD_DESCRIPTOR>(importingModule, delayed.VirtualAddress);
        descriptor->DllNameRVA != 0; descriptor++) {
      const uintptr_t base = descriptor->Attributes.RvaBased ? moduleBase : 0;
      if (_stricmp(reinterpret_cast<const char*>(base + descriptor->DllNameRVA), importedModuleName) == 0) {
        const ImportTable table = { reinterpret_cast<const IMAGE_THUNK_DATA*>(base + descriptor->ImportNameTableRVA),
          reinterpret_cast<IMAGE_THUNK_DATA*>(base + descriptor->ImportAddressTableRVA), base, true };
        visitImportSlots(table, importedModuleName, functionName, visit);
      }
    }
  }
}

static void replaceImport(const char* targetName, void** slot, void* replacement) {
  DWORD previousProtection = 0;
  if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &previousProtection)) {
    fatalError("%s: could not unprotect the import table (error %lu)", targetName, GetLastError());
  }
  *slot = replacement;
  DWORD ignoredProtection = 0;
  if (!VirtualProtect(slot, sizeof(*slot), previousProtection, &ignoredProtection)) {
    fatalError("%s: could not reprotect the import table (error %lu)", targetName, GetLastError());
  }
}

// What the game gets when it asks GetProcAddress for a function whose import is hooked.
struct HookedLookup {
  char importedModuleName[targetNameCapacity];
  char functionName[targetNameCapacity];
  void* detour;
  void** original;
  bool isLogged;
};

static const size_t hookedLookupCapacity = 64;
static HookedLookup hookedLookups[hookedLookupCapacity];
static size_t hookedLookupCount = 0;
static decltype(&GetProcAddress) originalGetProcAddress = nullptr;

static bool isLookupOf(HMODULE module, const char* name, const char* importedModuleName, const char* functionName) {
  const bool isByNumber = IS_INTRESOURCE(name);
  if (!isByNumber && strcmp(name, functionName) != 0) {
    return false;
  }
  return GetModuleHandleA(importedModuleName) == module
    && (!isByNumber || exportOrdinal(module, functionName) == static_cast<DWORD>(reinterpret_cast<uintptr_t>(name)));
}

static FARPROC WINAPI getProcAddressDetour(HMODULE module, LPCSTR name) {
  const FARPROC found = originalGetProcAddress(module, name);
  if (found == nullptr || module == nullptr) {
    return found;
  }
  // A packed program hands this on to the program it unpacks.
  if (isLookupOf(module, name, "kernel32.dll", "GetProcAddress")) {
    return reinterpret_cast<FARPROC>(&getProcAddressDetour);
  }
  AcquireSRWLockShared(&registryLock);
  HookedLookup* lookup = nullptr;
  for (size_t index = 0; index < hookedLookupCount && lookup == nullptr; index++) {
    if (isLookupOf(module, name, hookedLookups[index].importedModuleName, hookedLookups[index].functionName)) {
      lookup = &hookedLookups[index];
    }
  }
  ReleaseSRWLockShared(&registryLock);
  if (lookup == nullptr) {
    return found;
  }
  InterlockedCompareExchangePointer(lookup->original, reinterpret_cast<void*>(found), nullptr);
  if (!lookup->isLogged) {
    lookup->isLogged = true;
    writeLogLine("INFO", "importLookedUp target=%s!%s", lookup->importedModuleName, lookup->functionName);
  }
  return reinterpret_cast<FARPROC>(lookup->detour);
}

static void hookLookups(HMODULE importingModule) {
  const char* const targetName = "import of kernel32!GetProcAddress";
  forEachImportSlot(importingModule, "kernel32.dll", "GetProcAddress", [targetName](void** slot, bool) {
    AcquireSRWLockShared(&registryLock);
    const bool isHooked = findTarget(slot) != nullptr;
    ReleaseSRWLockShared(&registryLock);
    if (isHooked) {
      return;
    }
    registerTarget(slot, targetName);
    originalGetProcAddress = reinterpret_cast<decltype(&GetProcAddress)>(*slot);
    replaceImport(targetName, slot, reinterpret_cast<void*>(&getProcAddressDetour));
  });
}

static void rememberLookup(const char* importedModuleName, const char* functionName, void* detour, void** original) {
  AcquireSRWLockExclusive(&registryLock);
  bool isKnown = false;
  for (size_t index = 0; index < hookedLookupCount; index++) {
    isKnown = isKnown || (hookedLookups[index].detour == detour && strcmp(hookedLookups[index].functionName, functionName) == 0);
  }
  if (!isKnown) {
    if (hookedLookupCount == hookedLookupCapacity) {
      fatalError("Too many hooked imports; raise hookedLookupCapacity");
    }
    HookedLookup& lookup = hookedLookups[hookedLookupCount];
    if (strcpy_s(lookup.importedModuleName, importedModuleName) != 0 || strcpy_s(lookup.functionName, functionName) != 0) {
      fatalError("The name of %s!%s is too long", importedModuleName, functionName);
    }
    lookup.detour = detour;
    lookup.original = original;
    hookedLookupCount++;
  }
  ReleaseSRWLockExclusive(&registryLock);
}

bool installImportHook(HMODULE importingModule, const char* importedModuleName, const char* functionName, void* detour,
    void** original) {
  char targetName[targetNameCapacity];
  nameExport(targetName, "import of ", importedModuleName, functionName);
  size_t slotCount = 0;
  forEachImportSlot(importingModule, importedModuleName, functionName, [&](void** slot, bool isDelayed) {
    registerTarget(slot, targetName);
    // The slot of a delay-loaded import leads into the module itself until the first call.
    *original = isDelayed && isInside(importingModule, *slot)
      ? reinterpret_cast<void*>(GetProcAddress(loadedModule(importedModuleName), functionName)) : *slot;
    if (*original == nullptr) {
      fatalError("%s: %s does not export it (error %lu)", targetName, importedModuleName, GetLastError());
    }
    replaceImport(targetName, slot, detour);
    slotCount++;
  });
  rememberLookup(importedModuleName, functionName, detour, original);
  hookLookups(importingModule);
  writeLogLine("INFO", "%s target=%s", slotCount == 0 ? "importAbsent" : "importHooked", targetName);
  return slotCount != 0;
}

void patchCode(const char* patchName, void* address, const unsigned char* expected, const unsigned char* replacement, size_t size) {
  if (memcmp(address, expected, size) != 0) {
    fatalError("%s: the game's code at %p is not what the patch expects", patchName, address);
  }
  registerTarget(address, patchName);
  DWORD previousProtection = 0;
  if (!VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &previousProtection)) {
    fatalError("%s: could not unprotect the game's code (error %lu)", patchName, GetLastError());
  }
  memcpy(address, replacement, size);
  DWORD ignoredProtection = 0;
  if (!VirtualProtect(address, size, previousProtection, &ignoredProtection)) {
    fatalError("%s: could not reprotect the game's code (error %lu)", patchName, GetLastError());
  }
  if (!FlushInstructionCache(GetCurrentProcess(), address, size)) {
    fatalError("%s: could not flush the instruction cache (error %lu)", patchName, GetLastError());
  }
  writeLogLine("INFO", "codePatched patch=%s address=%p", patchName, address);
}

void redirectCall(const char* patchName, void* callSite, void* expectedTarget, void* newTarget) {
  const unsigned char* const site = static_cast<const unsigned char*>(callSite);
  const auto relativeTo = [site](void* target) {
    return static_cast<long>(reinterpret_cast<const unsigned char*>(target) - (site + 5));
  };
  unsigned char expected[5] = { 0xE8 };
  unsigned char replacement[5] = { 0xE8 };
  const long expectedOffset = relativeTo(expectedTarget);
  const long newOffset = relativeTo(newTarget);
  memcpy(expected + 1, &expectedOffset, 4);
  memcpy(replacement + 1, &newOffset, 4);
  patchCode(patchName, callSite, expected, replacement, sizeof(expected));
}

void replacePushedValue(const char* patchName, void* pushSite, unsigned long expectedValue, unsigned long newValue) {
  unsigned char expected[5] = { 0x68 };
  unsigned char replacement[5] = { 0x68 };
  memcpy(expected + 1, &expectedValue, 4);
  memcpy(replacement + 1, &newValue, 4);
  patchCode(patchName, pushSite, expected, replacement, sizeof(expected));
}
