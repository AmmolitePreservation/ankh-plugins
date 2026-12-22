#include "direct3D9.h"

#include "fatalError.h"
#include "hookRegistry.h"
#include "methodTable.h"
#include "moduleWatch.h"

#include <cstring>

typedef IDirect3D9* (WINAPI* Direct3DCreate9Function)(UINT sdkVersion);
typedef HRESULT (WINAPI* Direct3DCreate9ExFunction)(UINT sdkVersion, IDirect3D9Ex** direct3D);

static Direct3DCreate9Function originalDirect3DCreate9 = nullptr;
static void (*createdCallback)(IDirect3D9* direct3D) = nullptr;
static SRWLOCK callbackLock = SRWLOCK_INIT;
static bool hasCalledBack = false;
static bool isExtendedWanted = false;

static IDirect3D9* extendedInPlaceOf(IDirect3D9* direct3D, UINT sdkVersion) {
  const auto create = reinterpret_cast<Direct3DCreate9ExFunction>(resolveLoadedExport("d3d9.dll", "Direct3DCreate9Ex"));
  IDirect3D9Ex* extended = nullptr;
  const HRESULT result = create(sdkVersion, &extended);
  if (FAILED(result)) {
    fatalError("Direct3DCreate9Ex failed (0x%08lX)", static_cast<unsigned long>(result));
  }
  direct3D->Release();
  return extended;
}

static IDirect3D9* WINAPI direct3DCreate9Detour(UINT sdkVersion) {
  IDirect3D9* direct3D = originalDirect3DCreate9(sdkVersion);
  if (direct3D != nullptr) {
    direct3D = isExtendedWanted ? extendedInPlaceOf(direct3D, sdkVersion) : direct3D;
    // Held through the callback: a second thread creating its own object waits until the hooks are in.
    AcquireSRWLockExclusive(&callbackLock);
    if (!hasCalledBack) {
      hasCalledBack = true;
      createdCallback(direct3D);
    }
    ReleaseSRWLockExclusive(&callbackLock);
  }
  return direct3D;
}

static void hookDirect3DCreate9() {
  installExportHook("d3d9.dll", "Direct3DCreate9", reinterpret_cast<void*>(&direct3DCreate9Detour),
    reinterpret_cast<void**>(&originalDirect3DCreate9));
}

void whenDirect3D9IsCreated(void (*callback)(IDirect3D9* direct3D), bool isExtended) {
  if (createdCallback != nullptr) {
    fatalError("whenDirect3D9IsCreated called twice");
  }
  createdCallback = callback;
  isExtendedWanted = isExtended;
  whenModuleLoads("d3d9.dll", &hookDirect3DCreate9);
}

void* ownDeviceMethod(IDirect3DDevice9* device, size_t slot) {
  const size_t methodCount = 119;
  void** const table = *reinterpret_cast<void***>(device);
  void* wrapped[methodCount];
  memcpy(wrapped, table, sizeof(wrapped));
  IDirect3DStateBlock9* recorded = nullptr;
  HRESULT result = device->BeginStateBlock();
  if (SUCCEEDED(result)) {
    result = device->EndStateBlock(&recorded);
  }
  if (FAILED(result)) {
    fatalError("Recording a state block failed (0x%08lX)", static_cast<unsigned long>(result));
  }
  recorded->Release();
  void* const own = table[slot];
  for (size_t index = 0; index < methodCount; index++) {
    if (table[index] != wrapped[index]) {
      table[index] = wrapped[index];
    }
  }
  return own;
}

void hookPresents(IDirect3DDevice9* device, PresentFunction presentDetour, PresentFunction* originalPresent,
    SwapChainPresentFunction swapChainPresentDetour, SwapChainPresentFunction* originalSwapChainPresent) {
  hookMethod("IDirect3DDevice9::Present", device, devicePresentSlot, presentDetour, originalPresent);
  IDirect3DSwapChain9* swapChain = nullptr;
  const HRESULT result = device->GetSwapChain(0, &swapChain);
  if (FAILED(result)) {
    fatalError("IDirect3DDevice9::GetSwapChain failed (0x%08lX)", static_cast<unsigned long>(result));
  }
  hookMethod("IDirect3DSwapChain9::Present", swapChain, swapChainPresentSlot, swapChainPresentDetour, originalSwapChainPresent);
  swapChain->Release();
}
