#include "buildCommit.h"
#include "direct3D9.h"
#include "fatalError.h"
#include "hookRegistry.h"
#include "methodTable.h"
#include "moduleWatch.h"
#include "pluginHost.h"
#include "sessionLog.h"

#include <windows.h>

#include <cstring>
#include <string>

typedef void* (WINAPI* BinkOpenFunction)(const char*, unsigned int);

static const char* const pluginName = "intro-hold";
static const char* const introHoldVersion = "0.1.0";
static const char* const gameProgramName = "JadeEmpire.exe";
static const char* const settingsFileName = "JadeEmpire.ini";

static bool isLoaded = false;
static volatile LONG isHolding = 0;
static unsigned long framesHeld = 0;
static CreateDeviceFunction originalCreateDevice = nullptr;
static PresentFunction originalPresent = nullptr;
static BinkOpenFunction originalBinkOpen = nullptr;

static HRESULT STDMETHODCALLTYPE presentDetour(IDirect3DDevice9* device, const RECT* source, const RECT* destination,
    HWND window, const RGNDATA* dirtyRegion) {
  if (isHolding != 0) {
    framesHeld++;
    return D3D_OK;
  }
  return originalPresent(device, source, destination, window, dirtyRegion);
}

static void* WINAPI binkOpenDetour(const char* name, unsigned int flags) {
  if (InterlockedExchange(&isHolding, 0) != 0) {
    writeLogLine("INFO", "holdEnded reason=movieOpened movie=%s framesHeld=%lu", name != nullptr ? name : "(null)", framesHeld);
  }
  return originalBinkOpen(name, flags);
}

static HRESULT STDMETHODCALLTYPE createDeviceDetour(IDirect3D9* direct3D, UINT adapter, D3DDEVTYPE deviceType,
    HWND focusWindow, DWORD behaviorFlags, D3DPRESENT_PARAMETERS* parameters, IDirect3DDevice9** device) {
  const HRESULT result = originalCreateDevice(direct3D, adapter, deviceType, focusWindow, behaviorFlags, parameters, device);
  if (SUCCEEDED(result)) {
    hookMethod("IDirect3DDevice9::Present", *device, devicePresentSlot, &presentDetour, &originalPresent);
  }
  return result;
}

static void onDirect3DCreated(IDirect3D9* direct3D) {
  hookMethod("IDirect3D9::CreateDevice", direct3D, direct3DCreateDeviceSlot, &createDeviceDetour, &originalCreateDevice);
}

static void hookBink() {
  installExportHook("binkw32.dll", "_BinkOpen@8", reinterpret_cast<void*>(&binkOpenDetour), reinterpret_cast<void**>(&originalBinkOpen));
}

extern "C" {

// The game draws a frame or two of its loading art before its intro movies start; exclusive fullscreen's mode switch
// used to blank the monitor over them, a borderless window shows them. This presents nothing until the first movie
// opens. With NoMovies or NoLogos set in JadeEmpire.ini there is no intro movie to wait for, so it holds nothing. In the
// configuration program it does nothing. Every failure is fatal.
__declspec(dllexport) DWORD Load(const PluginHost* host) {
  if (isLoaded) {
    fatalError("Load was called twice");
  }
  isLoaded = true;

  setFatalErrorTitle(pluginName);
  openSessionLog(host->pluginDirectory, pluginName, host->sessionStamp);
  writeLogLine("INFO", "sessionStart version=%s buildCommit=%s mainThreadID=%lu", introHoldVersion, buildCommit,
    GetCurrentThreadId());
  char executablePath[MAX_PATH];
  const DWORD length = GetModuleFileNameA(nullptr, executablePath, sizeof(executablePath));
  if (length == 0 || length >= sizeof(executablePath)) {
    fatalError("Could not resolve the executable path (error %lu)", GetLastError());
  }
  char* separator = strrchr(executablePath, '\\');
  if (_stricmp(separator + 1, gameProgramName) != 0) {
    writeLogLine("INFO", "notGameProgram executable=%s", separator + 1);
    writeLogLine("INFO", "loadComplete");
    return 0;
  }
  *separator = '\0';
  const std::string settingsPath = std::string(executablePath) + "\\" + settingsFileName;
  const UINT noMovies = GetPrivateProfileIntA("Render", "NoMovies", 0, settingsPath.c_str());
  const UINT noLogos = GetPrivateProfileIntA("Render", "NoLogos", 0, settingsPath.c_str());
  if (noMovies != 0 || noLogos != 0) {
    writeLogLine("INFO", "holdSkipped reason=noIntroMovie noMovies=%u noLogos=%u", noMovies, noLogos);
    writeLogLine("INFO", "loadComplete");
    return 0;
  }
  isHolding = 1;
  initializeHookRegistry();
  whenDirect3D9IsCreated(&onDirect3DCreated);
  whenModuleLoads("binkw32.dll", &hookBink);
  writeLogLine("INFO", "holding until=firstMovie");
  writeLogLine("INFO", "loadComplete");
  return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

}
