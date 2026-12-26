#include "fullscreenRefusal.h"

#include "direct3D8.h"
#include "direct3D9.h"
#include "fatalError.h"
#include "hookRegistry.h"
#include "methodTable.h"
#include "sessionLog.h"

#include <windows.h>

namespace {

typedef HRESULT (STDMETHODCALLTYPE* ResetFunction)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
typedef HRESULT (STDMETHODCALLTYPE* ResetExFunction)(IDirect3DDevice9Ex*, D3DPRESENT_PARAMETERS*, D3DDISPLAYMODEEX*);
typedef HRESULT (STDMETHODCALLTYPE* Reset8Function)(void*, void*);
typedef LONG (WINAPI* ChangeDisplaySettingsAFunction)(DEVMODEA*, DWORD);
typedef LONG (WINAPI* ChangeDisplaySettingsWFunction)(DEVMODEW*, DWORD);
typedef LONG (WINAPI* ChangeDisplaySettingsExAFunction)(LPCSTR, DEVMODEA*, HWND, DWORD, LPVOID);
typedef LONG (WINAPI* ChangeDisplaySettingsExWFunction)(LPCWSTR, DEVMODEW*, HWND, DWORD, LPVOID);

// Direct3D 8's D3DPRESENT_PARAMETERS up to what is read of it.
struct PresentParameters8 {
  UINT width;
  UINT height;
  DWORD format;
  UINT backBufferCount;
  DWORD multiSampleType;
  DWORD swapEffect;
  HWND window;
  BOOL windowed;
};

const size_t device8ResetSlot = 14;

bool isGame = false;
CreateDeviceFunction originalCreateDevice = nullptr;
CreateDeviceExFunction originalCreateDeviceEx = nullptr;
ResetFunction originalReset = nullptr;
ResetExFunction originalResetEx = nullptr;
Direct3D8CreateDeviceFunction originalCreateDevice8 = nullptr;
Reset8Function originalReset8 = nullptr;
ChangeDisplaySettingsAFunction originalChangeDisplaySettingsA = nullptr;
ChangeDisplaySettingsWFunction originalChangeDisplaySettingsW = nullptr;
ChangeDisplaySettingsExAFunction originalChangeDisplaySettingsExA = nullptr;
ChangeDisplaySettingsExWFunction originalChangeDisplaySettingsExW = nullptr;

// The game runs whatever Windows or other programs have put over a method: this only watches.
template <typename Function>
void noteOrHook(const char* methodName, void* target, Function detour, Function* original) {
  installHookOnceOrNote(methodName, target, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

[[noreturn]] void refuse(const char* request, unsigned width, unsigned height) {
  if (!isGame) {
    fatalError("Stopped before this program asked Windows for %s (%ux%u). It is not the game, so no plugin puts it into a window, "
      "and this game's folder allows nothing else. If it can run in a window, set it to.", request, width, height);
  }
  fatalError("Stopped before the game asked Windows for %s (%ux%u). display-guard runs this game in a borderless window instead, and "
    "it did not handle this request: it is missing, switched off or did not cover it. Install the game's plugins again in Ankh, or "
    "turn display-guard on in ankh-plugins\\plugins.txt.", request, width, height);
}

void requireWindowed(const char* call, bool isWindowed, unsigned width, unsigned height) {
  if (!isWindowed) {
    refuse("exclusive fullscreen", width, height);
  }
  writeLogLine("INFO", "windowedPassedOn call=%s width=%u height=%u", call, width, height);
}

void requireWindowed(const char* call, const D3DPRESENT_PARAMETERS* parameters) {
  if (parameters != nullptr) {
    requireWindowed(call, parameters->Windowed != FALSE, parameters->BackBufferWidth, parameters->BackBufferHeight);
  }
}

void requireWindowed8(const char* call, const void* parameters) {
  if (parameters != nullptr) {
    const PresentParameters8& asked = *static_cast<const PresentParameters8*>(parameters);
    requireWindowed(call, asked.windowed != FALSE, asked.width, asked.height);
  }
}

HRESULT STDMETHODCALLTYPE resetDetour(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters) {
  requireWindowed("Reset", parameters);
  return originalReset(device, parameters);
}

HRESULT STDMETHODCALLTYPE resetExDetour(IDirect3DDevice9Ex* device, D3DPRESENT_PARAMETERS* parameters, D3DDISPLAYMODEEX* mode) {
  requireWindowed("ResetEx", parameters);
  return originalResetEx(device, parameters, mode);
}

// A device without a picture (D3DDEVTYPE_NULLREF) has no table of its own worth hooking.
void hookResets(HRESULT result, D3DDEVTYPE type, IDirect3DDevice9* device) {
  if (FAILED(result) || type == D3DDEVTYPE_NULLREF || device == nullptr) {
    return;
  }
  noteOrHook("IDirect3DDevice9::Reset", ownDeviceMethod(device, deviceResetSlot), &resetDetour, &originalReset);
  IDirect3DDevice9Ex* const extended = extendedDevice(device);
  if (extended != nullptr) {
    noteOrHook("IDirect3DDevice9Ex::ResetEx", methodOf(extended, deviceResetExSlot), &resetExDetour, &originalResetEx);
    extended->Release();
  }
}

HRESULT STDMETHODCALLTYPE createDeviceDetour(IDirect3D9* direct3D, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behaviorFlags,
    D3DPRESENT_PARAMETERS* parameters, IDirect3DDevice9** device) {
  requireWindowed("CreateDevice", parameters);
  const HRESULT result = originalCreateDevice(direct3D, adapter, type, focus, behaviorFlags, parameters, device);
  hookResets(result, type, device != nullptr ? *device : nullptr);
  return result;
}

HRESULT STDMETHODCALLTYPE createDeviceExDetour(IDirect3D9Ex* direct3D, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behaviorFlags,
    D3DPRESENT_PARAMETERS* parameters, D3DDISPLAYMODEEX* mode, IDirect3DDevice9Ex** device) {
  requireWindowed("CreateDeviceEx", parameters);
  const HRESULT result = originalCreateDeviceEx(direct3D, adapter, type, focus, behaviorFlags, parameters, mode, device);
  hookResets(result, type, device != nullptr ? *device : nullptr);
  return result;
}

void onDirect3D9Created(IDirect3D9* direct3D, IDirect3D9Ex* extended) {
  noteOrHook("IDirect3D9::CreateDevice", methodOf(direct3D, direct3DCreateDeviceSlot), &createDeviceDetour, &originalCreateDevice);
  if (extended != nullptr) {
    noteOrHook("IDirect3D9Ex::CreateDeviceEx", methodOf(extended, direct3DCreateDeviceExSlot), &createDeviceExDetour, &originalCreateDeviceEx);
  }
}

HRESULT STDMETHODCALLTYPE reset8Detour(void* device, void* parameters) {
  requireWindowed8("Reset8", parameters);
  return originalReset8(device, parameters);
}

HRESULT STDMETHODCALLTYPE createDevice8Detour(void* direct3D, UINT adapter, DWORD type, HWND focus, DWORD behaviorFlags, void* parameters,
    void** device) {
  requireWindowed8("CreateDevice8", parameters);
  const HRESULT result = originalCreateDevice8(direct3D, adapter, type, focus, behaviorFlags, parameters, device);
  if (SUCCEEDED(result) && device != nullptr && *device != nullptr) {
    noteOrHook("IDirect3DDevice8::Reset", methodOf(*device, device8ResetSlot), &reset8Detour, &originalReset8);
  }
  return result;
}

void onDirect3D8Created(void* direct3D) {
  noteOrHook("IDirect3D8::CreateDevice", methodOf(direct3D, direct3D8CreateDeviceSlot), &createDevice8Detour, &originalCreateDevice8);
}

// Asking whether a mode would work changes nothing, and without a mode Windows goes back to the desktop's own.
template <typename Mode>
void requireNoModeChange(const Mode* mode, DWORD flags) {
  if (mode != nullptr && (flags & CDS_TEST) == 0) {
    refuse("another display mode", mode->dmPelsWidth, mode->dmPelsHeight);
  }
}

LONG WINAPI changeDisplaySettingsADetour(DEVMODEA* mode, DWORD flags) {
  requireNoModeChange(mode, flags);
  return originalChangeDisplaySettingsA(mode, flags);
}

LONG WINAPI changeDisplaySettingsWDetour(DEVMODEW* mode, DWORD flags) {
  requireNoModeChange(mode, flags);
  return originalChangeDisplaySettingsW(mode, flags);
}

LONG WINAPI changeDisplaySettingsExADetour(LPCSTR device, DEVMODEA* mode, HWND window, DWORD flags, LPVOID parameter) {
  requireNoModeChange(mode, flags);
  return originalChangeDisplaySettingsExA(device, mode, window, flags, parameter);
}

LONG WINAPI changeDisplaySettingsExWDetour(LPCWSTR device, DEVMODEW* mode, HWND window, DWORD flags, LPVOID parameter) {
  requireNoModeChange(mode, flags);
  return originalChangeDisplaySettingsExW(device, mode, window, flags, parameter);
}

// A program that loads no user32 has no window and no mode to change; user32 is there for every other.
void hookModeChanges() {
  installExportHook("user32.dll", "ChangeDisplaySettingsA", reinterpret_cast<void*>(&changeDisplaySettingsADetour),
    reinterpret_cast<void**>(&originalChangeDisplaySettingsA));
  installExportHook("user32.dll", "ChangeDisplaySettingsW", reinterpret_cast<void*>(&changeDisplaySettingsWDetour),
    reinterpret_cast<void**>(&originalChangeDisplaySettingsW));
  installExportHook("user32.dll", "ChangeDisplaySettingsExA", reinterpret_cast<void*>(&changeDisplaySettingsExADetour),
    reinterpret_cast<void**>(&originalChangeDisplaySettingsExA));
  installExportHook("user32.dll", "ChangeDisplaySettingsExW", reinterpret_cast<void*>(&changeDisplaySettingsExWDetour),
    reinterpret_cast<void**>(&originalChangeDisplaySettingsExW));
}

}

void refuseExclusiveFullscreen(bool getsPlugins) {
  isGame = getsPlugins;
  writeLogLine("INFO", "exclusiveFullscreenRefused getsPlugins=%s", getsPlugins ? "true" : "false");
  hookModeChanges();
  whenDirect3D9IsCreated(&onDirect3D9Created);
  whenDirect3D8IsCreated(&onDirect3D8Created);
}
