#pragma once

#include <windows.h>

// Owns MinHook initialization and remembers every hooked address. Hooks installed afterwards on the same thread wait
// for applyQueuedHooks, which enables them together; every other hook is enabled as it is installed.
void initializeHookRegistry();

// Has the hooks installed on this thread from now on wait for applyQueuedHooks again: for several that go in together while
// the game runs, when enabling them one at a time would stop its threads as often, tens of milliseconds a time.
void queueHooks();

// Enables the hooks waiting since initializeHookRegistry or queueHooks, on the thread that called it, once each. A plugin's
// CompleteLoad calls it when its Load returns; nothing when the registry was never initialized.
void applyQueuedHooks();

// Looks up an export in a module that is already loaded. Fatal when missing.
void* resolveLoadedExport(const char* moduleName, const char* exportName);

// Installs and enables an inline hook (or queues it, see initializeHookRegistry). Two names can resolve to one address
// when the compiler folds identical functions; the first hook already covers
// that code, so the second name is logged as shared and false is returned.
bool installHook(const char* targetName, void* target, void* detour, void** original);

// Takes back the hook installHook put at target, restoring the code there: for a module the game frees, before Windows
// unmaps it (watchModuleLoads), so the same address can be hooked again when the module is loaded again. Fatal when
// no hook is there.
void removeHook(void* target);

// installHook on an export of a loaded module, named <module>!<export> with the module's name lacking ".dll".
bool installExportHook(const char* moduleName, const char* exportName, void* detour, void** original);

// installHook for a target that later calls name again, as each new object of a class names its methods: the first
// call installs the hook and a later one with the same target does nothing. A later one with another target is
// fatal, since that code would run unhooked.
void installHookOnce(const char* targetName, void* target, void* detour, void** original);

// installHookOnce for a method some objects have a wrapper over, which ends in the function hooked first: a later call with
// another target is noted in the log and changes nothing. For a hook the game can do without.
void installHookOnceOrNote(const char* targetName, void* target, void* detour, void** original);

// Points importingModule's import of functionName from importedModuleName at detour and gives what it pointed at as original.
// Only calls importingModule makes reach the detour: not the plugin's own, another plugin's or a system library's, so the
// hooks of several plugins chain in any order. A delay-loaded import counts, as do one by ordinal and one in a table without
// names, and the module is given the detour too when it asks GetProcAddress for the function, as a packed program does for
// all its imports; original is set by then. False when the module does not import the function: then only such a request can
// bring the detour into use.
bool installImportHook(HMODULE importingModule, const char* importedModuleName, const char* functionName, void* detour,
  void** original);

// Overwrites size bytes of the game's code at address with replacement once the bytes there equal
// expected; anything else there is fatal. Logged and registered like a hook.
void patchCode(const char* patchName, void* address, const unsigned char* expected, const unsigned char* replacement, size_t size);

// Points the 5-byte relative call at callSite to newTarget once it calls expectedTarget; fatal otherwise.
void redirectCall(const char* patchName, void* callSite, void* expectedTarget, void* newTarget);

// Makes the 5-byte push of a 32-bit value at pushSite push newValue once it pushes expectedValue; fatal otherwise.
void replacePushedValue(const char* patchName, void* pushSite, unsigned long expectedValue, unsigned long newValue);
