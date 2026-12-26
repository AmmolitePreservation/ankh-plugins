#include "direct3D8Hooks.h"

#include "direct3D8.h"
#include "fatalError.h"
#include "gameWindow.h"
#include "hookRegistry.h"
#include "methodTable.h"
#include "presentationPolicy.h"
#include "sessionLog.h"

#include <windows.h>

// Direct3D 8's D3DPRESENT_PARAMETERS and D3DDISPLAYMODE. The Windows SDK no longer ships d3d8.h.
struct Direct3D8PresentParameters {
  UINT backBufferWidth;
  UINT backBufferHeight;
  DWORD backBufferFormat;
  UINT backBufferCount;
  DWORD multiSampleType;
  DWORD swapEffect;
  HWND deviceWindow;
  BOOL windowed;
  BOOL enableAutoDepthStencil;
  DWORD autoDepthStencilFormat;
  DWORD flags;
  UINT fullScreenRefreshRate;
  UINT fullScreenPresentationInterval;
};

struct Direct3D8DisplayMode {
  UINT width;
  UINT height;
  UINT refreshRate;
  DWORD format;
};

typedef HRESULT (STDMETHODCALLTYPE* GetAdapterDisplayModeFunction)(void*, UINT, Direct3D8DisplayMode*);
typedef UINT (STDMETHODCALLTYPE* GetAvailableTextureMemoryFunction)(void*);
typedef HRESULT (STDMETHODCALLTYPE* ResetFunction)(void*, Direct3D8PresentParameters*);

static const DWORD swapEffectDiscard = 1;
static const DWORD swapEffectFlip = 2;
static const size_t getAdapterDisplayModeSlot = 8;
static const size_t getAvailableTextureMemorySlot = 4;
static const size_t resetSlot = 14;
// Graphics cards today report about 4 GB, which games of Direct3D 8's days read as a negative signed number: they are told
// of a card of their own time.
static const UINT reportedTextureMemory = 256 * 1024 * 1024;

static Direct3D8CreateDeviceFunction originalCreateDevice = nullptr;
static GetAvailableTextureMemoryFunction originalGetAvailableTextureMemory = nullptr;
static ResetFunction originalReset = nullptr;
static Device8PresentFunction originalPresent = nullptr;
static RenderResolution renderResolution = RenderResolution::native;
static DWORD desktopFormat = 0;
// The device that draws into the game's main window. Others are left alone, apart from staying windowed.
static void* gameDevice = nullptr;
static HWND presentWindow = nullptr;
static RECT presentedPicture = {};

// The game's request, made windowed: the back buffer keeps its size and takes the desktop's format, as a windowed device
// must, and fullscreen-only settings are cleared.
static Direct3D8PresentParameters windowedParameters(const Direct3D8PresentParameters& requested) {
  Direct3D8PresentParameters applied = requested;
  applied.windowed = TRUE;
  applied.backBufferFormat = desktopFormat;
  applied.fullScreenRefreshRate = 0;
  applied.fullScreenPresentationInterval = 0;
  if (applied.swapEffect == swapEffectFlip) {
    applied.swapEffect = swapEffectDiscard;
  }
  return applied;
}

static void logParameters(const char* event, const Direct3D8PresentParameters& requested, const Direct3D8PresentParameters& applied,
    HRESULT result) {
  writeLogLine(SUCCEEDED(result) ? "INFO" : "ERROR",
    "%s result=0x%08lX api=direct3D8 width=%u height=%u requestedWindowed=%d requestedFormat=%lu appliedFormat=%lu requestedSwapEffect=%lu "
    "appliedSwapEffect=%lu backBufferCount=%u multiSample=%lu refreshRate=%u presentationInterval=0x%08X",
    event, static_cast<unsigned long>(result), requested.backBufferWidth, requested.backBufferHeight, requested.windowed,
    requested.backBufferFormat, applied.backBufferFormat, requested.swapEffect, applied.swapEffect, requested.backBufferCount,
    requested.multiSampleType, requested.fullScreenRefreshRate, requested.fullScreenPresentationInterval);
}

static UINT STDMETHODCALLTYPE getAvailableTextureMemoryDetour(void* device) {
  static bool isLogged = false;
  const UINT available = originalGetAvailableTextureMemory(device);
  const UINT reported = available < reportedTextureMemory ? available : reportedTextureMemory;
  if (!isLogged) {
    isLogged = true;
    writeLogLine("INFO", "availableTextureMemory bytes=%u reported=%u", available, reported);
  }
  return reported;
}

static HRESULT STDMETHODCALLTYPE resetDetour(void* device, Direct3D8PresentParameters* parameters) {
  const Direct3D8PresentParameters requested = *parameters;
  Direct3D8PresentParameters applied = windowedParameters(requested);
  const HRESULT result = originalReset(device, &applied);
  logParameters("deviceReset", requested, applied, result);
  if (SUCCEEDED(result) && device == gameDevice) {
    setGameBackBuffer(presentWindow, applied.backBufferWidth, applied.backBufferHeight);
  }
  return result;
}

// The game's own destination is its idea of its window; every frame goes into the picture instead.
static HRESULT STDMETHODCALLTYPE presentDetour(void* device, const RECT* source, const RECT* destination, HWND overrideWindow,
    const void* dirtyRegion) {
  HWND window = nullptr;
  UINT width = 0;
  UINT height = 0;
  RECT client = {};
  if (device != gameDevice || !gameBackBuffer(&window, &width, &height) || (overrideWindow != nullptr && overrideWindow != window) || IsIconic(window)
      || !GetClientRect(window, &client) || IsRectEmpty(&client)) {
    return originalPresent(device, source, destination, overrideWindow, dirtyRegion);
  }
  const RECT picture = presentationRectangle(width, height, client);
  if (!EqualRect(&picture, &presentedPicture)) {
    presentedPicture = picture;
    writeLogLine("INFO", "presentationChanged sourceWidth=%u sourceHeight=%u left=%ld top=%ld width=%ld height=%ld", width, height,
      picture.left, picture.top, picture.right - picture.left, picture.bottom - picture.top);
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE);
  }
  noteFrameShown();
  return originalPresent(device, source, &picture, overrideWindow, dirtyRegion);
}

static HRESULT STDMETHODCALLTYPE createDeviceDetour(void* direct3D, UINT adapter, DWORD deviceType, HWND focusWindow, DWORD behaviorFlags,
    void* presentParameters, void** device) {
  if (renderResolution != RenderResolution::game) {
    fatalError("A Direct3D 8 game renders at sizes of its own, so display-guard.cfg's renderResolution must be game");
  }
  auto* const parameters = static_cast<Direct3D8PresentParameters*>(presentParameters);
  Direct3D8DisplayMode desktopMode = {};
  const HRESULT modeResult = reinterpret_cast<GetAdapterDisplayModeFunction>(methodOf(direct3D, getAdapterDisplayModeSlot))(direct3D,
    adapter, &desktopMode);
  if (FAILED(modeResult)) {
    fatalError("IDirect3D8::GetAdapterDisplayMode failed (0x%08lX)", static_cast<unsigned long>(modeResult));
  }
  desktopFormat = desktopMode.format;
  const Direct3D8PresentParameters requested = *parameters;
  Direct3D8PresentParameters applied = windowedParameters(requested);
  const HRESULT result = originalCreateDevice(direct3D, adapter, deviceType, focusWindow, behaviorFlags, &applied, device);
  logParameters("deviceCreated", requested, applied, result);
  if (FAILED(result)) {
    return result;
  }
  const HWND window = applied.deviceWindow != nullptr ? applied.deviceWindow : focusWindow;
  if (isMainWindow(window)) {
    gameDevice = *device;
    presentWindow = window;
    adoptGameWindow(window, applied.backBufferWidth, applied.backBufferHeight, requested.windowed == FALSE);
  }
  queueHooks();
  hookMethod("IDirect3DDevice8::GetAvailableTextureMem", *device, getAvailableTextureMemorySlot, &getAvailableTextureMemoryDetour,
    &originalGetAvailableTextureMemory);
  hookMethod("IDirect3DDevice8::Reset", *device, resetSlot, &resetDetour, &originalReset);
  hookMethod("IDirect3DDevice8::Present", *device, device8PresentSlot, &presentDetour, &originalPresent);
  applyQueuedHooks();
  return result;
}

static void onDirect3D8Created(void* direct3D) {
  hookMethod("IDirect3D8::CreateDevice", direct3D, direct3D8CreateDeviceSlot, &createDeviceDetour, &originalCreateDevice);
}

void installDirect3D8Hooks(const Configuration& configuration) {
  renderResolution = configuration.renderResolution;
  whenDirect3D8IsCreated(&onDirect3D8Created);
}
