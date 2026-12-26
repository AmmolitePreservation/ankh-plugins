#include "direct3D9.h"

#include "fatalError.h"
#include "hookRegistry.h"
#include "methodTable.h"
#include "moduleWatch.h"

#include <cstring>

typedef IDirect3D9* (WINAPI* Direct3DCreate9Function)(UINT sdkVersion);
typedef HRESULT (WINAPI* Direct3DCreate9ExFunction)(UINT sdkVersion, IDirect3D9Ex** direct3D);

static Direct3DCreate9Function originalDirect3DCreate9 = nullptr;
static Direct3DCreate9ExFunction originalDirect3DCreate9Ex = nullptr;
static void (*objectCallback)(IDirect3D9* direct3D, IDirect3D9Ex* extended) = nullptr;
static SRWLOCK callbackLock = SRWLOCK_INIT;
static bool hasCalledBackPlain = false;
static bool hasCalledBackExtended = false;
static bool isExtendedWanted = false;

static void (*deviceCallback)(const CreatedDevice9& created) = nullptr;
static CreateDeviceFunction originalCreateDevice = nullptr;
static CreateDeviceExFunction originalCreateDeviceEx = nullptr;
static thread_local unsigned creationDepth = 0;

static FrameFollower9 frameFollower = {};
static PresentFunction originalPresent = nullptr;
static PresentExFunction originalPresentEx = nullptr;
static SwapChainPresentFunction originalSwapChainPresent = nullptr;
static thread_local unsigned presentDepth = 0;

static void requireResult(HRESULT result, const char* what) {
  if (FAILED(result)) {
    fatalError("%s failed (0x%08lX)", what, static_cast<unsigned long>(result));
  }
}

// The lock is held through the callback: a second thread creating its own object waits until the hooks are in.
static void callBackOnce(IDirect3D9* direct3D, IDirect3D9Ex* extended) {
  bool& hasCalledBack = extended != nullptr ? hasCalledBackExtended : hasCalledBackPlain;
  AcquireSRWLockExclusive(&callbackLock);
  if (!hasCalledBack) {
    hasCalledBack = true;
    objectCallback(direct3D, extended);
  }
  ReleaseSRWLockExclusive(&callbackLock);
}

static HRESULT WINAPI direct3DCreate9ExDetour(UINT sdkVersion, IDirect3D9Ex** direct3D) {
  const HRESULT result = originalDirect3DCreate9Ex(sdkVersion, direct3D);
  if (SUCCEEDED(result) && direct3D != nullptr) {
    callBackOnce(*direct3D, *direct3D);
  }
  return result;
}

// Asked for by its exported name, so that other plugins' hooks on it see the object too.
static IDirect3D9* extendedInPlaceOf(IDirect3D9* direct3D, UINT sdkVersion) {
  const auto create = reinterpret_cast<Direct3DCreate9ExFunction>(resolveLoadedExport("d3d9.dll", "Direct3DCreate9Ex"));
  IDirect3D9Ex* extended = nullptr;
  requireResult(create(sdkVersion, &extended), "Direct3DCreate9Ex");
  direct3D->Release();
  return extended;
}

static IDirect3D9* WINAPI direct3DCreate9Detour(UINT sdkVersion) {
  IDirect3D9* const direct3D = originalDirect3DCreate9(sdkVersion);
  if (direct3D == nullptr) {
    return nullptr;
  }
  if (isExtendedWanted) {
    return extendedInPlaceOf(direct3D, sdkVersion);
  }
  callBackOnce(direct3D, nullptr);
  return direct3D;
}

static void hookDirect3DCreate9() {
  installExportHook("d3d9.dll", "Direct3DCreate9", reinterpret_cast<void*>(&direct3DCreate9Detour),
    reinterpret_cast<void**>(&originalDirect3DCreate9));
  installExportHook("d3d9.dll", "Direct3DCreate9Ex", reinterpret_cast<void*>(&direct3DCreate9ExDetour),
    reinterpret_cast<void**>(&originalDirect3DCreate9Ex));
}

void whenDirect3D9IsCreated(void (*callback)(IDirect3D9* direct3D, IDirect3D9Ex* extended), bool isExtended) {
  if (objectCallback != nullptr) {
    fatalError("The creation of Direct3D 9 is followed twice");
  }
  objectCallback = callback;
  isExtendedWanted = isExtended;
  whenModuleLoads("d3d9.dll", &hookDirect3DCreate9);
}

// One way to create a device may use the other. A device without a picture (D3DDEVTYPE_NULLREF), which Direct3D's own helper
// library makes to hold resources, has no swap chain and shows no frame.
template <typename Device>
static void tellOfDevice(HRESULT result, D3DDEVTYPE type, DWORD behaviorFlags, const D3DPRESENT_PARAMETERS* parameters, Device** device) {
  if (creationDepth == 0 && SUCCEEDED(result) && type != D3DDEVTYPE_NULLREF && device != nullptr && *device != nullptr) {
    deviceCallback({ *device, behaviorFlags, parameters });
  }
}

static HRESULT STDMETHODCALLTYPE createDeviceDetour(IDirect3D9* direct3D, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behaviorFlags,
    D3DPRESENT_PARAMETERS* parameters, IDirect3DDevice9** device) {
  creationDepth++;
  const HRESULT result = originalCreateDevice(direct3D, adapter, type, focus, behaviorFlags, parameters, device);
  creationDepth--;
  tellOfDevice(result, type, behaviorFlags, parameters, device);
  return result;
}

static HRESULT STDMETHODCALLTYPE createDeviceExDetour(IDirect3D9Ex* direct3D, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behaviorFlags,
    D3DPRESENT_PARAMETERS* parameters, D3DDISPLAYMODEEX* fullscreenMode, IDirect3DDevice9Ex** device) {
  creationDepth++;
  const HRESULT result = originalCreateDeviceEx(direct3D, adapter, type, focus, behaviorFlags, parameters, fullscreenMode, device);
  creationDepth--;
  tellOfDevice(result, type, behaviorFlags, parameters, device);
  return result;
}

static void hookDeviceCreation(IDirect3D9* direct3D, IDirect3D9Ex* extended) {
  hookMethod("IDirect3D9::CreateDevice", direct3D, direct3DCreateDeviceSlot, &createDeviceDetour, &originalCreateDevice);
  if (extended != nullptr) {
    hookMethod("IDirect3D9Ex::CreateDeviceEx", extended, direct3DCreateDeviceExSlot, &createDeviceExDetour, &originalCreateDeviceEx);
  }
}

void whenDevice9IsCreated(void (*callback)(const CreatedDevice9& created)) {
  deviceCallback = callback;
  whenDirect3D9IsCreated(&hookDeviceCreation);
}

void* ownDeviceMethod(IDirect3DDevice9* device, size_t slot) {
  const size_t plainMethodCount = 119;
  const size_t extendedMethodCount = 134;
  const size_t methodCount = slot < plainMethodCount ? plainMethodCount : extendedMethodCount;
  void** const table = *reinterpret_cast<void***>(device);
  void* wrapped[extendedMethodCount];
  memcpy(wrapped, table, methodCount * sizeof(void*));
  IDirect3DStateBlock9* recorded = nullptr;
  HRESULT result = device->BeginStateBlock();
  if (SUCCEEDED(result)) {
    result = device->EndStateBlock(&recorded);
  }
  requireResult(result, "Recording a state block");
  recorded->Release();
  void* const own = table[slot];
  for (size_t index = 0; index < methodCount; index++) {
    if (table[index] != wrapped[index]) {
      table[index] = wrapped[index];
    }
  }
  return own;
}

IDirect3DDevice9Ex* extendedDevice(IDirect3DDevice9* device) {
  IDirect3DDevice9Ex* extended = nullptr;
  return SUCCEEDED(device->QueryInterface(__uuidof(IDirect3DDevice9Ex), reinterpret_cast<void**>(&extended))) ? extended : nullptr;
}

void hookPresents(IDirect3DDevice9* device, const PresentDetours9& detours) {
  hookMethod("IDirect3DDevice9::Present", device, devicePresentSlot, detours.present, detours.originalPresent);
  IDirect3DDevice9Ex* const extended = extendedDevice(device);
  if (extended != nullptr) {
    installHookOnceOrNote("IDirect3DDevice9Ex::PresentEx", methodOf(extended, devicePresentExSlot), reinterpret_cast<void*>(detours.presentEx),
      reinterpret_cast<void**>(detours.originalPresentEx));
    extended->Release();
  }
  IDirect3DSwapChain9* swapChain = nullptr;
  requireResult(device->GetSwapChain(0, &swapChain), "IDirect3DDevice9::GetSwapChain");
  hookMethod("IDirect3DSwapChain9::Present", swapChain, swapChainPresentSlot, detours.swapChainPresent, detours.originalSwapChainPresent);
  swapChain->Release();
}

// One of the ways to present may use another; a frame counts once.
template <typename Present>
static HRESULT followFrame(IDirect3DDevice9* device, const Present& present) {
  const bool isOutermost = presentDepth == 0;
  if (isOutermost && frameFollower.before != nullptr) {
    frameFollower.before(device);
  }
  presentDepth++;
  const HRESULT result = present();
  presentDepth--;
  if (isOutermost && frameFollower.after != nullptr) {
    frameFollower.after(device, result);
  }
  return result;
}

static HRESULT STDMETHODCALLTYPE followedPresent(IDirect3DDevice9* device, const RECT* source, const RECT* destination, HWND window,
    const RGNDATA* dirtyRegion) {
  return followFrame(device, [&] { return originalPresent(device, source, destination, window, dirtyRegion); });
}

static HRESULT STDMETHODCALLTYPE followedPresentEx(IDirect3DDevice9Ex* device, const RECT* source, const RECT* destination, HWND window,
    const RGNDATA* dirtyRegion, DWORD flags) {
  return followFrame(device, [&] { return originalPresentEx(device, source, destination, window, dirtyRegion, flags); });
}

static HRESULT STDMETHODCALLTYPE followedSwapChainPresent(IDirect3DSwapChain9* swapChain, const RECT* source, const RECT* destination,
    HWND window, const RGNDATA* dirtyRegion, DWORD flags) {
  IDirect3DDevice9* device = nullptr;
  requireResult(swapChain->GetDevice(&device), "IDirect3DSwapChain9::GetDevice");
  const HRESULT result = followFrame(device, [&] {
    return originalSwapChainPresent(swapChain, source, destination, window, dirtyRegion, flags); });
  device->Release();
  return result;
}

void followFrames(IDirect3DDevice9* device, const FrameFollower9& follower) {
  frameFollower = follower;
  hookPresents(device, { &followedPresent, &originalPresent, &followedPresentEx, &originalPresentEx, &followedSwapChainPresent,
    &originalSwapChainPresent });
}
