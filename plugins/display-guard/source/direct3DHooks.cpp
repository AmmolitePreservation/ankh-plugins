#include "direct3DHooks.h"

#include "direct3D9.h"
#include "fatalError.h"
#include "flipPresentation.h"
#include "gameWindow.h"
#include "hookRegistry.h"
#include "managedResources.h"
#include "methodTable.h"
#include "presentationPolicy.h"
#include "sessionLog.h"
#include "windowPlacement.h"

#include <string>

typedef HRESULT (STDMETHODCALLTYPE* CreateSwapChainFunction)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*, IDirect3DSwapChain9**);
typedef HRESULT (STDMETHODCALLTYPE* ResetFunction)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
typedef HRESULT (STDMETHODCALLTYPE* ResetExFunction)(IDirect3DDevice9Ex*, D3DPRESENT_PARAMETERS*, D3DDISPLAYMODEEX*);

static CreateDeviceFunction originalCreateDevice = nullptr;
static CreateDeviceExFunction originalCreateDeviceEx = nullptr;
static CreateSwapChainFunction originalCreateAdditionalSwapChain = nullptr;
static ResetFunction originalReset = nullptr;
static ResetExFunction originalResetEx = nullptr;
static PresentFunction originalPresent = nullptr;
static PresentExFunction originalPresentEx = nullptr;
static SwapChainPresentFunction originalSwapChainPresent = nullptr;

static std::string monitor;
static RenderResolution renderResolution = RenderResolution::native;
static Presentation presentation = Presentation::copy;
// The device that draws into the game's main window. Others are left alone.
static IDirect3DDevice9* gameDevice = nullptr;
static HWND focusWindow = nullptr;
static RECT presentedPicture = {};
static UINT presentedWidth = 0;
static UINT presentedHeight = 0;
static thread_local unsigned presentDepth = 0;
// One way to make or reset a device may use the other. A device without a picture (D3DDEVTYPE_NULLREF) passes unchanged.
static thread_local unsigned creationDepth = 0;
static thread_local unsigned resetDepth = 0;
static SIZE requestedSize = {};

// The game's request, made windowed: the back buffer keeps its size and takes the desktop's format, as a windowed device
// must, and fullscreen-only settings are cleared.
static D3DPRESENT_PARAMETERS withoutFullscreen(const D3DPRESENT_PARAMETERS& requested) {
  D3DPRESENT_PARAMETERS applied = requested;
  if (requested.Windowed) {
    return applied;
  }
  applied.Windowed = TRUE;
  applied.BackBufferFormat = D3DFMT_UNKNOWN;
  applied.FullScreen_RefreshRateInHz = 0;
  const UINT fullscreenIntervals = D3DPRESENT_INTERVAL_TWO | D3DPRESENT_INTERVAL_THREE | D3DPRESENT_INTERVAL_FOUR;
  if (requested.PresentationInterval != D3DPRESENT_INTERVAL_IMMEDIATE && (requested.PresentationInterval & fullscreenIntervals) != 0) {
    applied.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
  }
  return applied;
}

// The copy swap effect is the one Present accepts a destination rectangle with, which the letterbox needs.
static D3DPRESENT_PARAMETERS windowedParameters(const D3DPRESENT_PARAMETERS& requested) {
  D3DPRESENT_PARAMETERS applied = withoutFullscreen(requested);
  applied.BackBufferFormat = D3DFMT_UNKNOWN;
  applied.BackBufferCount = 1;
  applied.SwapEffect = D3DSWAPEFFECT_COPY;
  applied.MultiSampleType = D3DMULTISAMPLE_NONE;
  applied.MultiSampleQuality = 0;
  const RECT target = monitorRectangle(monitor);
  const SIZE native = nativeBackBufferSize(target.right - target.left, target.bottom - target.top);
  if (native.cx <= 0 || native.cy <= 0) {
    fatalError("The display handler gives an empty back buffer (%ldx%ld)", native.cx, native.cy);
  }
  if (renderResolution == RenderResolution::native || applied.BackBufferWidth == 0) {
    applied.BackBufferWidth = static_cast<UINT>(native.cx);
  }
  if (renderResolution == RenderResolution::native || applied.BackBufferHeight == 0) {
    applied.BackBufferHeight = static_cast<UINT>(native.cy);
  }
  return applied;
}

static SIZE windowSize() {
  const RECT target = windowRectangle(monitor);
  return { target.right - target.left, target.bottom - target.top };
}

// What the game is told it got.
struct AppliedParameters {
  D3DPRESENT_PARAMETERS toGame;
  D3DPRESENT_PARAMETERS toDevice;
};

// With flip the game keeps what it asked for apart from the size and the window; its canvas has it all.
static AppliedParameters appliedParameters(const D3DPRESENT_PARAMETERS& requested) {
  AppliedParameters applied = {};
  applied.toGame = windowedParameters(requested);
  if (presentation == Presentation::copy) {
    applied.toDevice = applied.toGame;
    return applied;
  }
  applied.toGame.BackBufferFormat = requested.BackBufferFormat == D3DFMT_UNKNOWN ? D3DFMT_X8R8G8B8 : requested.BackBufferFormat;
  applied.toGame.BackBufferCount = requested.BackBufferCount == 0 ? 1 : requested.BackBufferCount;
  applied.toGame.SwapEffect = requested.SwapEffect;
  applied.toGame.MultiSampleType = requested.MultiSampleType;
  applied.toGame.MultiSampleQuality = requested.MultiSampleQuality;
  applied.toDevice = flipChainParameters(applied.toGame, windowSize());
  return applied;
}

static void logParameters(const char* event, const D3DPRESENT_PARAMETERS& requested, const D3DPRESENT_PARAMETERS& applied,
    HRESULT result) {
  writeLogLine(SUCCEEDED(result) ? "INFO" : "ERROR",
    "%s result=0x%08lX width=%u height=%u requestedWindowed=%d requestedFormat=%d requestedSwapEffect=%d appliedSwapEffect=%d "
    "requestedBackBufferCount=%u requestedMultiSample=%d appliedWidth=%u appliedHeight=%u refreshRate=%u "
    "presentationInterval=0x%08X",
    event, static_cast<unsigned long>(result), requested.BackBufferWidth, requested.BackBufferHeight, requested.Windowed,
    requested.BackBufferFormat, requested.SwapEffect, applied.SwapEffect, requested.BackBufferCount, requested.MultiSampleType,
    applied.BackBufferWidth, applied.BackBufferHeight, requested.FullScreen_RefreshRateInHz, requested.PresentationInterval);
}

static HWND windowOf(const D3DPRESENT_PARAMETERS& parameters, HWND focus) {
  return parameters.hDeviceWindow != nullptr ? parameters.hDeviceWindow : focus;
}

// A size change is asked for once, with the message a resized window sends; the game resizes its device when it handles
// it, and the reset takes the new size.
static void followNativeBackBufferSize(HWND window, UINT width, UINT height) {
  const RECT target = monitorRectangle(monitor);
  const SIZE wanted = nativeBackBufferSize(target.right - target.left, target.bottom - target.top);
  if (wanted.cx == static_cast<LONG>(width) && wanted.cy == static_cast<LONG>(height)) {
    requestedSize = {};
    return;
  }
  if (wanted.cx == requestedSize.cx && wanted.cy == requestedSize.cy) {
    return;
  }
  if (!PostMessageA(window, WM_SIZE, SIZE_RESTORED, MAKELPARAM(wanted.cx, wanted.cy))) {
    writeLogLine("ERROR", "backBufferResizeNotPosted error=%lu", GetLastError());
    return;
  }
  requestedSize = wanted;
  writeLogLine("INFO", "backBufferResizeRequested fromWidth=%u fromHeight=%u width=%ld height=%ld", width, height, wanted.cx,
    wanted.cy);
}

// Once a minute: what the managed resources cost.
static void logManagedTotals() {
  static ULONGLONG loggedAt = 0;
  const ULONGLONG millisecondsBetween = 60000;
  const ULONGLONG now = GetTickCount64();
  if (now - loggedAt < millisecondsBetween) {
    return;
  }
  loggedAt = now;
  const ManagedTotals totals = managedTotals();
  writeLogLine("INFO", "managedResources textures=%ld buffers=%ld copyBytes=%lld uploads=%lld uploadedBytes=%lld", totals.textures,
    totals.buffers, totals.copyBytes, totals.uploads, totals.uploadedBytes);
}

// The monitor has another mode than when the chain was made: the chain is made anew behind the game's back.
static void resizeChain(IDirect3DDevice9* device, SIZE window) {
  IDirect3DSwapChain9* chain = nullptr;
  D3DPRESENT_PARAMETERS canvas = {};
  if (FAILED(device->GetSwapChain(0, &chain)) || FAILED(chain->GetPresentParameters(&canvas))) {
    fatalError("Flip presentation: the device tells nothing of its chain");
  }
  chain->Release();
  D3DPRESENT_PARAMETERS resized = flipChainParameters(canvas, window);
  const DrawingTargets drawing = takeDrawingTargets(device);
  const HRESULT result = originalReset(device, &resized);
  if (FAILED(result)) {
    fatalError("Flip presentation: the chain cannot be made %ldx%ld (0x%08lX)", window.cx, window.cy, static_cast<unsigned long>(result));
  }
  putBackDrawingTargets(device, drawing);
  writeLogLine("INFO", "chainResized width=%ld height=%ld", window.cx, window.cy);
}

// Of a minimized window's frames nothing is seen, and Direct3D says so with a success of its own the game does not know.
static HRESULT flip(IDirect3DDevice9* device, const RECT* source, const RECT* picture, HWND overrideWindow) {
  HWND window = nullptr;
  UINT width = 0;
  UINT height = 0;
  if (!gameBackBuffer(&window, &width, &height) || (overrideWindow != nullptr && overrideWindow != window)) {
    fatalError("The game presents into another window than its own, which presentation=flip does not do. Set presentation=copy in "
      "display-guard.cfg.");
  }
  logManagedTotals();
  RECT client = {};
  if (!IsIconic(window) && GetClientRect(window, &client) && !IsRectEmpty(&client)) {
    const SIZE size = { client.right, client.bottom };
    if (!copyCanvas(device, source, picture, size)) {
      resizeChain(device, size);
      copyCanvas(device, source, picture, size);
    }
  }
  const HRESULT result = originalPresent(device, nullptr, nullptr, nullptr, nullptr);
  return SUCCEEDED(result) ? D3D_OK : result;
}

// The game's own destination is its idea of its window; the window is the monitor now, so every frame
// is letterboxed into it instead. Null when the frame should go where the game asked.
static const RECT* letterboxedDestination(HWND overrideWindow, RECT* picture) {
  HWND window = nullptr;
  UINT width = 0;
  UINT height = 0;
  if (!gameBackBuffer(&window, &width, &height) || (overrideWindow != nullptr && overrideWindow != window) || IsIconic(window)) {
    return nullptr;
  }
  // Window placement is posted by the window procedure. Resizing here can
  // reenter the game and reset D3D while its Present is still on the stack.
  RECT client = {};
  if (!GetClientRect(window, &client) || IsRectEmpty(&client)) {
    return nullptr;
  }
  if (renderResolution == RenderResolution::native) {
    followNativeBackBufferSize(window, width, height);
  }
  *picture = presentationRectangle(width, height, client);
  // Bar erasure belongs to normal window repaint handling, not a GDI GetDC
  // inside the render thread's Present. Only invalidate when geometry changes.
  if (!EqualRect(picture, &presentedPicture) || width != presentedWidth || height != presentedHeight) {
    presentedPicture = *picture;
    presentedWidth = width;
    presentedHeight = height;
    writeLogLine("INFO", "presentationChanged sourceWidth=%u sourceHeight=%u left=%ld top=%ld width=%ld height=%ld", width, height,
      picture->left, picture->top, picture->right - picture->left, picture->bottom - picture->top);
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE);
  }
  return picture;
}

// Shows the frame its way, with present for a frame copied to a destination. A frame of another window's goes as it is.
template <typename Present>
static HRESULT presentFrame(IDirect3DDevice9* device, bool isMain, const RECT* source, const RECT* destination, HWND overrideWindow,
    const Present& present) {
  if (presentDepth != 0 || !isMain) {
    return present(destination);
  }
  RECT picture = {};
  const RECT* const letterboxed = letterboxedDestination(overrideWindow, &picture);
  presentDepth++;
  const HRESULT result = presentation == Presentation::flip ? flip(device, source, letterboxed, overrideWindow)
    : present(letterboxed != nullptr ? letterboxed : destination);
  presentDepth--;
  noteFrameShown();
  return result;
}

static HRESULT STDMETHODCALLTYPE presentDetour(IDirect3DDevice9* device, const RECT* source, const RECT* destination,
    HWND overrideWindow, const RGNDATA* dirtyRegion) {
  return presentFrame(device, device == gameDevice, source, destination, overrideWindow, [&](const RECT* to) {
    return originalPresent(device, source, to, overrideWindow, dirtyRegion); });
}

static HRESULT STDMETHODCALLTYPE presentExDetour(IDirect3DDevice9Ex* device, const RECT* source, const RECT* destination,
    HWND overrideWindow, const RGNDATA* dirtyRegion, DWORD flags) {
  // Only a flip chain of the game's own could do these.
  const DWORD flipFlags = D3DPRESENT_FORCEIMMEDIATE | D3DPRESENT_DONOTFLIP | D3DPRESENT_FLIPRESTART;
  const bool isMain = device == gameDevice;
  return presentFrame(device, isMain, source, destination, overrideWindow, [&](const RECT* to) {
    return originalPresentEx(device, source, to, overrideWindow, dirtyRegion, isMain ? flags & ~flipFlags : flags); });
}

// A game can present through the device's swap chain rather than the device, and through swap chains it makes for other windows.
static HRESULT STDMETHODCALLTYPE swapChainPresentDetour(IDirect3DSwapChain9* swapChain, const RECT* source,
    const RECT* destination, HWND overrideWindow, const RGNDATA* dirtyRegion, DWORD flags) {
  IDirect3DDevice9* device = nullptr;
  D3DPRESENT_PARAMETERS parameters = {};
  if (presentDepth == 0 && (FAILED(swapChain->GetDevice(&device)) || FAILED(swapChain->GetPresentParameters(&parameters)))) {
    fatalError("A swap chain of the game's tells nothing of its device or window");
  }
  HWND window = nullptr;
  UINT width = 0;
  UINT height = 0;
  const bool isMain = device != nullptr && device == gameDevice && gameBackBuffer(&window, &width, &height)
    && windowOf(parameters, focusWindow) == window;
  const HRESULT result = presentFrame(device, isMain, source, destination, overrideWindow, [&](const RECT* to) {
    return originalSwapChainPresent(swapChain, source, to, overrideWindow, dirtyRegion, flags); });
  if (device != nullptr) {
    device->Release();
  }
  return result;
}

// What the device was made with goes back to the game; with copy Direct3D has filled in what the game left open.
static void acceptParameters(IDirect3DDevice9* device, const AppliedParameters& applied, D3DPRESENT_PARAMETERS* parameters) {
  *parameters = presentation == Presentation::flip ? applied.toGame : applied.toDevice;
  if (presentation == Presentation::flip) {
    attachCanvas(device, *parameters);
  }
}

template <typename Reset>
static HRESULT resetDevice(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters, const Reset& reset) {
  const D3DPRESENT_PARAMETERS requested = *parameters;
  if (device != gameDevice) {
    D3DPRESENT_PARAMETERS applied = withoutFullscreen(requested);
    const HRESULT result = reset(&applied);
    logParameters("otherDeviceReset", requested, applied, result);
    if (SUCCEEDED(result)) {
      *parameters = applied;
    }
    return result;
  }
  AppliedParameters applied = appliedParameters(requested);
  if (presentation == Presentation::flip) {
    detachCanvas(device);
  }
  const HRESULT result = reset(&applied.toDevice);
  logParameters("deviceReset", requested, applied.toDevice, result);
  if (SUCCEEDED(result)) {
    acceptParameters(device, applied, parameters);
    adoptGameWindow(windowOf(*parameters, focusWindow), parameters->BackBufferWidth, parameters->BackBufferHeight, false);
  }
  return result;
}

static HRESULT STDMETHODCALLTYPE resetDetour(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters) {
  if (parameters == nullptr || resetDepth != 0) {
    return originalReset(device, parameters);
  }
  resetDepth++;
  const HRESULT result = resetDevice(device, parameters, [&](D3DPRESENT_PARAMETERS* applied) { return originalReset(device, applied); });
  resetDepth--;
  return result;
}

static HRESULT STDMETHODCALLTYPE resetExDetour(IDirect3DDevice9Ex* device, D3DPRESENT_PARAMETERS* parameters, D3DDISPLAYMODEEX* mode) {
  if (parameters == nullptr || resetDepth != 0) {
    return originalResetEx(device, parameters, mode);
  }
  resetDepth++;
  const HRESULT result = resetDevice(device, parameters, [&](D3DPRESENT_PARAMETERS* applied) {
    return originalResetEx(device, applied, nullptr); });
  resetDepth--;
  return result;
}

static HRESULT STDMETHODCALLTYPE createAdditionalSwapChainDetour(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters,
    IDirect3DSwapChain9** swapChain) {
  if (parameters == nullptr || swapChain == nullptr) {
    return originalCreateAdditionalSwapChain(device, parameters, swapChain);
  }
  HWND window = nullptr;
  UINT width = 0;
  UINT height = 0;
  if (device != gameDevice || (gameBackBuffer(&window, &width, &height) && windowOf(*parameters, focusWindow) != window)) {
    const HRESULT result = originalCreateAdditionalSwapChain(device, parameters, swapChain);
    logParameters("otherSwapChainCreated", *parameters, *parameters, result);
    return result;
  }
  if (presentation == Presentation::flip) {
    fatalError("The game shows its frames through a swap chain of its own, which presentation=flip does not do. Set presentation=copy in "
      "display-guard.cfg.");
  }
  const D3DPRESENT_PARAMETERS requested = *parameters;
  D3DPRESENT_PARAMETERS applied = windowedParameters(requested);
  const HRESULT result = originalCreateAdditionalSwapChain(device, &applied, swapChain);
  logParameters("additionalSwapChainCreated", requested, applied, result);
  if (SUCCEEDED(result)) {
    *parameters = applied;
    setGameBackBuffer(windowOf(applied, focusWindow), applied.BackBufferWidth, applied.BackBufferHeight);
  }
  return result;
}

static void hookDevice(IDirect3DDevice9* device) {
  hookOwnDeviceMethod("IDirect3DDevice9::CreateAdditionalSwapChain", device, deviceCreateAdditionalSwapChainSlot,
    &createAdditionalSwapChainDetour, &originalCreateAdditionalSwapChain);
  hookOwnDeviceMethod("IDirect3DDevice9::Reset", device, deviceResetSlot, &resetDetour, &originalReset);
  IDirect3DDevice9Ex* const extended = extendedDevice(device);
  if (extended != nullptr) {
    installHookOnceOrNote("IDirect3DDevice9Ex::ResetEx", ownDeviceMethod(extended, deviceResetExSlot), reinterpret_cast<void*>(&resetExDetour),
      reinterpret_cast<void**>(&originalResetEx));
    extended->Release();
  }
  hookPresents(device, { &presentDetour, &originalPresent, &presentExDetour, &originalPresentEx, &swapChainPresentDetour,
    &originalSwapChainPresent });
}

static IDirect3DDevice9Ex* createSampleDevice(IDirect3D9Ex* direct3D, HWND window, DWORD behavior) {
  D3DPRESENT_PARAMETERS parameters = {};
  parameters.Windowed = TRUE;
  parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
  parameters.hDeviceWindow = window;
  IDirect3DDevice9Ex* device = nullptr;
  // Without FPU_PRESERVE Direct3D would leave the game's thread computing in single precision.
  const DWORD always = D3DCREATE_NOWINDOWCHANGES | D3DCREATE_FPU_PRESERVE;
  const HRESULT result = direct3D->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, always | behavior, &parameters, nullptr, &device);
  if (FAILED(result)) {
    fatalError("Flip presentation: no Direct3D 9Ex device (0x%08lX)", static_cast<unsigned long>(result));
  }
  return device;
}

// With flip, the hooks go in with a device of our own before the game's exists, so they lie beneath those other plugins put
// in when it does: what these draw at Present is on the canvas before it is copied. Ours behaves as the game's will, since
// Direct3D has other code for other behavior (managedResources.h).
static void prepareFlip(IDirect3D9* direct3D, DWORD behaviorFlags) {
  static DWORD preparedBehavior[4] = {};
  static size_t preparedCount = 0;
  const DWORD behavior = behaviorFlags & (D3DCREATE_MULTITHREADED | D3DCREATE_PUREDEVICE | D3DCREATE_SOFTWARE_VERTEXPROCESSING |
    D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MIXED_VERTEXPROCESSING);
  for (size_t index = 0; index < preparedCount; index++) {
    if (preparedBehavior[index] == behavior) {
      return;
    }
  }
  if (preparedCount == ARRAYSIZE(preparedBehavior)) {
    fatalError("Flip presentation: the game makes devices of more than %zu behaviors", ARRAYSIZE(preparedBehavior));
  }
  preparedBehavior[preparedCount] = behavior;
  preparedCount++;
  IDirect3D9Ex* extended = nullptr;
  const HWND window = CreateWindowExA(WS_EX_NOACTIVATE, "STATIC", "", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, nullptr, nullptr);
  if (window == nullptr) {
    fatalError("Flip presentation: no window for a sample device (error %lu)", GetLastError());
  }
  const HRESULT result = direct3D->QueryInterface(__uuidof(IDirect3D9Ex), reinterpret_cast<void**>(&extended));
  if (FAILED(result)) {
    fatalError("Flip presentation: Direct3D is not the extended one (0x%08lX)", static_cast<unsigned long>(result));
  }
  IDirect3DDevice9Ex* const device = createSampleDevice(extended, window, behavior);
  queueHooks();
  installManagedResources(device, behavior);
  installFlipPresentation(device);
  hookDevice(device);
  applyQueuedHooks();
  device->Release();
  extended->Release();
  DestroyWindow(window);
}

// A device for another window than the main one, asked to be fullscreen, stays in its window; nothing else of it changes.
template <typename Create>
static HRESULT createOtherDevice(D3DPRESENT_PARAMETERS* parameters, const Create& create) {
  const D3DPRESENT_PARAMETERS requested = *parameters;
  D3DPRESENT_PARAMETERS applied = withoutFullscreen(requested);
  const HRESULT result = create(&applied);
  logParameters("otherDeviceCreated", requested, applied, result);
  if (SUCCEEDED(result)) {
    *parameters = applied;
  }
  return result;
}

template <typename Device, typename Create>
static HRESULT createDevice(IDirect3D9* direct3D, HWND focus, DWORD behaviorFlags, D3DPRESENT_PARAMETERS* parameters, Device** device,
    const Create& create) {
  if (presentation == Presentation::flip) {
    prepareFlip(direct3D, behaviorFlags);
  }
  if (!isMainWindow(windowOf(*parameters, focus))) {
    return createOtherDevice(parameters, create);
  }
  const D3DPRESENT_PARAMETERS requested = *parameters;
  AppliedParameters applied = appliedParameters(requested);
  if (presentation == Presentation::flip) {
    retireDevice(originalReset);
  }
  const HRESULT result = create(&applied.toDevice);
  logParameters("deviceCreated", requested, applied.toDevice, result);
  if (FAILED(result)) {
    return result;
  }
  gameDevice = *device;
  acceptParameters(*device, applied, parameters);
  focusWindow = focus;
  adoptGameWindow(windowOf(*parameters, focus), parameters->BackBufferWidth, parameters->BackBufferHeight, requested.Windowed == FALSE);
  if (presentation == Presentation::copy) {
    queueHooks();
    hookDevice(*device);
    applyQueuedHooks();
  }
  return result;
}

static HRESULT STDMETHODCALLTYPE createDeviceDetour(IDirect3D9* direct3D, UINT adapter, D3DDEVTYPE deviceType, HWND focus,
    DWORD behaviorFlags, D3DPRESENT_PARAMETERS* parameters, IDirect3DDevice9** device) {
  if (parameters == nullptr || device == nullptr || deviceType == D3DDEVTYPE_NULLREF || creationDepth != 0) {
    return originalCreateDevice(direct3D, adapter, deviceType, focus, behaviorFlags, parameters, device);
  }
  writeLogLine("INFO", "deviceAsked adapter=%u deviceType=%d behaviorFlags=0x%08lX", adapter, deviceType, behaviorFlags);
  creationDepth++;
  const HRESULT result = createDevice(direct3D, focus, behaviorFlags, parameters, device, [&](D3DPRESENT_PARAMETERS* applied) {
    return originalCreateDevice(direct3D, adapter, deviceType, focus, behaviorFlags, applied, device); });
  creationDepth--;
  return result;
}

static HRESULT STDMETHODCALLTYPE createDeviceExDetour(IDirect3D9Ex* direct3D, UINT adapter, D3DDEVTYPE deviceType, HWND focus,
    DWORD behaviorFlags, D3DPRESENT_PARAMETERS* parameters, D3DDISPLAYMODEEX* mode, IDirect3DDevice9Ex** device) {
  if (parameters == nullptr || device == nullptr || deviceType == D3DDEVTYPE_NULLREF || creationDepth != 0) {
    return originalCreateDeviceEx(direct3D, adapter, deviceType, focus, behaviorFlags, parameters, mode, device);
  }
  writeLogLine("INFO", "deviceAsked adapter=%u deviceType=%d behaviorFlags=0x%08lX extended=true", adapter, deviceType, behaviorFlags);
  creationDepth++;
  const HRESULT result = createDevice(direct3D, focus, behaviorFlags, parameters, device, [&](D3DPRESENT_PARAMETERS* applied) {
    return originalCreateDeviceEx(direct3D, adapter, deviceType, focus, behaviorFlags, applied, nullptr, device); });
  creationDepth--;
  return result;
}

static void onDirect3DCreated(IDirect3D9* direct3D, IDirect3D9Ex* extended) {
  hookMethod("IDirect3D9::CreateDevice", direct3D, direct3DCreateDeviceSlot, &createDeviceDetour, &originalCreateDevice);
  if (extended != nullptr) {
    hookMethod("IDirect3D9Ex::CreateDeviceEx", extended, direct3DCreateDeviceExSlot, &createDeviceExDetour, &originalCreateDeviceEx);
  }
}

void installDirect3DHooks(const Configuration& configuration) {
  monitor = configuration.monitor;
  renderResolution = configuration.renderResolution;
  presentation = configuration.presentation;
  whenDirect3D9IsCreated(&onDirect3DCreated, presentation == Presentation::flip);
}
