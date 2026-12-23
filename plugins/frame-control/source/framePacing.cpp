#include "framePacing.h"

#include "direct3D8.h"
#include "direct3D9.h"
#include "framePacer.h"
#include "frameTimes.h"
#include "gameFrameSleep.h"
#include "gameLoading.h"
#include "hookRegistry.h"
#include "methodTable.h"
#include "sessionLog.h"

static Direct3D8CreateDeviceFunction originalCreateDevice8 = nullptr;
static Device8PresentFunction originalPresent8 = nullptr;

typedef BOOL (WINAPI* SwapBuffersFunction)(HDC);
static SwapBuffersFunction originalSwapBuffers = nullptr;

static bool isPacing = false;

static void paceGameFrame() {
  if (isPacing && !isGameLoading()) {
    paceFrame();
  }
  noteFrame();
}

// An OpenGL game presents with SwapBuffers.
static BOOL WINAPI swapBuffersDetour(HDC deviceContext) {
  paceGameFrame();
  return originalSwapBuffers(deviceContext);
}

static void onDeviceCreated(const CreatedDevice9& created) {
  queueHooks();
  followFrames(created.device, { [](IDirect3DDevice9*) { paceGameFrame(); }, nullptr });
  applyQueuedHooks();
}

static HRESULT STDMETHODCALLTYPE present8Detour(void* device, const RECT* source, const RECT* destination, HWND overrideWindow,
    const void* dirtyRegion) {
  paceGameFrame();
  return originalPresent8(device, source, destination, overrideWindow, dirtyRegion);
}

static HRESULT STDMETHODCALLTYPE createDevice8Detour(void* direct3D, UINT adapter, DWORD deviceType, HWND focus,
    DWORD behaviorFlags, void* parameters, void** device) {
  const HRESULT result = originalCreateDevice8(direct3D, adapter, deviceType, focus, behaviorFlags, parameters, device);
  if (SUCCEEDED(result) && device != nullptr && *device != nullptr) {
    hookMethod("IDirect3DDevice8::Present", *device, device8PresentSlot, &present8Detour, &originalPresent8);
  }
  return result;
}

static void onDirect3D8Created(void* direct3D) {
  hookMethod("IDirect3D8::CreateDevice", direct3D, direct3D8CreateDeviceSlot, &createDevice8Detour, &originalCreateDevice8);
}

bool isFramePacingOn() {
  return isPacing;
}

void installFramePacing(const Configuration& configuration) {
  isPacing = configuration.foregroundFramesPerSecond != 0 || configuration.backgroundFramesPerSecond != 0;
  if (isPacing) {
    replaceGameFrameSleep();
    startFramePacer(configuration.foregroundFramesPerSecond, configuration.backgroundFramesPerSecond);
    writeLogLine("INFO", "framePacingEnabled foregroundFPS=%lu backgroundFPS=%lu", configuration.foregroundFramesPerSecond,
      configuration.backgroundFramesPerSecond);
  } else {
    writeLogLine("INFO", "framePacingOff");
  }
  whenDevice9IsCreated(&onDeviceCreated);
  whenDirect3D8IsCreated(&onDirect3D8Created);
  installImportHook(GetModuleHandleA(nullptr), "gdi32.dll", "SwapBuffers", reinterpret_cast<void*>(&swapBuffersDetour),
    reinterpret_cast<void**>(&originalSwapBuffers));
}
