#include "flipPresentation.h"

#include "direct3D9.h"
#include "fatalError.h"
#include "managedResources.h"
#include "methodTable.h"
#include "sessionLog.h"

namespace {

const size_t deviceReleaseSlot = 2;
const size_t deviceGetBackBufferSlot = 18;
const size_t swapChainGetBackBufferSlot = 5;
const size_t swapChainGetPresentParametersSlot = 9;

typedef ULONG (STDMETHODCALLTYPE* ReleaseDeviceFunction)(IDirect3DDevice9*);
typedef HRESULT (STDMETHODCALLTYPE* GetBackBufferFunction)(IDirect3DDevice9*, UINT, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9**);
typedef HRESULT (STDMETHODCALLTYPE* GetChainBufferFunction)(IDirect3DSwapChain9*, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9**);
typedef HRESULT (STDMETHODCALLTYPE* GetPresentParametersFunction)(IDirect3DSwapChain9*, D3DPRESENT_PARAMETERS*);

ReleaseDeviceFunction originalRelease = nullptr;
GetBackBufferFunction originalGetBackBuffer = nullptr;
GetChainBufferFunction originalGetChainBuffer = nullptr;
GetPresentParametersFunction originalGetPresentParameters = nullptr;

struct Canvas {
  IDirect3DDevice9* device = nullptr;
  // The device's own, which it holds; the canvas stands in for that one's back buffer, not for those of chains the game makes.
  IDirect3DSwapChain9* chain = nullptr;
  D3DPRESENT_PARAMETERS parameters = {};
  IDirect3DSurface9* surface = nullptr;
  IDirect3DSurface9* depth = nullptr;
  IDirect3DStateBlock9* newDeviceState = nullptr;
  // The references on the device the three hold, which the game's own count leaves out.
  ULONG surfaceReferences = 0;
  ULONG stateReferences = 0;
};

// A process has one game window and one device drawing into it; a device created after that one ends replaces it.
Canvas canvas;
thread_local bool isOwnCall = false;
// What is let go of as a device ends releases it in turn.
thread_local bool isEndingDevice = false;

void requireResult(HRESULT result, const char* what) {
  if (FAILED(result)) {
    fatalError("Flip presentation: %s failed (0x%08lX)", what, static_cast<unsigned long>(result));
  }
}

ULONG referencesOf(IDirect3DDevice9* device) {
  device->AddRef();
  return originalRelease(device);
}

template <typename Object>
void letGo(Object*& object) {
  if (object != nullptr) {
    object->Release();
    object = nullptr;
  }
}

// Of Direct3D's usual three frames waiting for the monitor, the third only adds delay (16 ms at 60 Hz); with one, the frame
// rate drops by a third.
void limitFrameQueue(IDirect3DDevice9* device) {
  const UINT frames = 2;
  IDirect3DDevice9Ex* extended = nullptr;
  requireResult(device->QueryInterface(__uuidof(IDirect3DDevice9Ex), reinterpret_cast<void**>(&extended)), "QueryInterface");
  requireResult(extended->SetMaximumFrameLatency(frames), "SetMaximumFrameLatency");
  extended->Release();
}

// The device ends with the game's last reference, as if the canvas were not there.
ULONG STDMETHODCALLTYPE releaseDetour(IDirect3DDevice9* device) {
  const ULONG left = originalRelease(device);
  const bool isCanvasDevice = device == canvas.device && canvas.stateReferences != 0;
  const ULONG own = left == 0 || isEndingDevice ? 0 : managedPassageReferences(device) + (isCanvasDevice ? canvas.surfaceReferences + canvas.stateReferences : 0);
  if (own == 0) {
    return left;
  }
  if (left < own) {
    return left;
  }
  if (left > own) {
    return left - own;
  }
  isEndingDevice = true;
  Canvas ending;
  if (isCanvasDevice) {
    ending = canvas;
    canvas = Canvas();
  }
  releaseManagedPassages(device);
  letGo(ending.surface);
  letGo(ending.depth);
  letGo(ending.newDeviceState);
  isEndingDevice = false;
  writeLogLine("INFO", "flipDeviceEnded isMain=%s", isCanvasDevice ? "true" : "false");
  return 0;
}

HRESULT giveCanvas(UINT index, IDirect3DSurface9** surface) {
  if (index != 0 || surface == nullptr) {
    return D3DERR_INVALIDCALL;
  }
  canvas.surface->AddRef();
  *surface = canvas.surface;
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE getBackBufferDetour(IDirect3DDevice9* device, UINT chain, UINT index, D3DBACKBUFFER_TYPE type,
    IDirect3DSurface9** surface) {
  if (isOwnCall || device != canvas.device || canvas.surface == nullptr || chain != 0) {
    return originalGetBackBuffer(device, chain, index, type, surface);
  }
  return giveCanvas(index, surface);
}

HRESULT STDMETHODCALLTYPE getChainBufferDetour(IDirect3DSwapChain9* chain, UINT index, D3DBACKBUFFER_TYPE type,
    IDirect3DSurface9** surface) {
  if (isOwnCall || canvas.surface == nullptr || chain != canvas.chain) {
    return originalGetChainBuffer(chain, index, type, surface);
  }
  return giveCanvas(index, surface);
}

HRESULT STDMETHODCALLTYPE getPresentParametersDetour(IDirect3DSwapChain9* chain, D3DPRESENT_PARAMETERS* parameters) {
  const HRESULT result = originalGetPresentParameters(chain, parameters);
  if (SUCCEEDED(result) && canvas.surface != nullptr && chain == canvas.chain) {
    *parameters = canvas.parameters;
  }
  return result;
}

SIZE sizeOf(const RECT& rectangle) {
  return { rectangle.right - rectangle.left, rectangle.bottom - rectangle.top };
}

}

void installFlipPresentation(IDirect3DDevice9* device) {
  IDirect3DSwapChain9* chain = nullptr;
  requireResult(device->GetSwapChain(0, &chain), "GetSwapChain");
  hookOwnDeviceMethod("IDirect3DDevice9::Release", device, deviceReleaseSlot, &releaseDetour, &originalRelease);
  hookMethod("IDirect3DDevice9::GetBackBuffer", device, deviceGetBackBufferSlot, &getBackBufferDetour, &originalGetBackBuffer);
  hookMethod("IDirect3DSwapChain9::GetBackBuffer", chain, swapChainGetBackBufferSlot, &getChainBufferDetour, &originalGetChainBuffer);
  hookMethod("IDirect3DSwapChain9::GetPresentParameters", chain, swapChainGetPresentParametersSlot, &getPresentParametersDetour,
    &originalGetPresentParameters);
  chain->Release();
}

D3DPRESENT_PARAMETERS flipChainParameters(const D3DPRESENT_PARAMETERS& canvasParameters, SIZE window) {
  D3DPRESENT_PARAMETERS chain = {};
  chain.BackBufferWidth = static_cast<UINT>(window.cx);
  chain.BackBufferHeight = static_cast<UINT>(window.cy);
  chain.BackBufferFormat = canvasParameters.BackBufferFormat == D3DFMT_A2R10G10B10 ? D3DFMT_A2R10G10B10 : D3DFMT_X8R8G8B8;
  chain.BackBufferCount = 2;
  chain.SwapEffect = D3DSWAPEFFECT_FLIPEX;
  chain.hDeviceWindow = canvasParameters.hDeviceWindow;
  chain.Windowed = TRUE;
  chain.PresentationInterval = canvasParameters.PresentationInterval;
  return chain;
}

void attachCanvas(IDirect3DDevice9* device, const D3DPRESENT_PARAMETERS& parameters) {
  if (canvas.device != device) {
    canvas = Canvas();
    const ULONG before = referencesOf(device);
    requireResult(device->CreateStateBlock(D3DSBT_ALL, &canvas.newDeviceState), "CreateStateBlock");
    canvas.stateReferences = referencesOf(device) - before;
    limitFrameQueue(device);
  } else {
    requireResult(canvas.newDeviceState->Apply(), "Applying a new device's state");
  }
  canvas.device = device;
  canvas.parameters = parameters;
  requireResult(device->GetSwapChain(0, &canvas.chain), "GetSwapChain");
  canvas.chain->Release();
  const ULONG before = referencesOf(device);
  const BOOL isLockable = (parameters.Flags & D3DPRESENTFLAG_LOCKABLE_BACKBUFFER) != 0;
  requireResult(device->CreateRenderTarget(parameters.BackBufferWidth, parameters.BackBufferHeight, parameters.BackBufferFormat,
    parameters.MultiSampleType, parameters.MultiSampleQuality, isLockable, &canvas.surface, nullptr), "CreateRenderTarget");
  if (parameters.EnableAutoDepthStencil) {
    const BOOL isDiscarded = (parameters.Flags & D3DPRESENTFLAG_DISCARD_DEPTHSTENCIL) != 0;
    requireResult(device->CreateDepthStencilSurface(parameters.BackBufferWidth, parameters.BackBufferHeight, parameters.AutoDepthStencilFormat,
      parameters.MultiSampleType, parameters.MultiSampleQuality, isDiscarded, &canvas.depth, nullptr), "CreateDepthStencilSurface");
  }
  canvas.surfaceReferences = referencesOf(device) - before;
  // This sets the viewport and the scissor rectangle to the whole canvas too.
  requireResult(device->SetRenderTarget(0, canvas.surface), "SetRenderTarget");
  requireResult(device->SetDepthStencilSurface(canvas.depth), "SetDepthStencilSurface");
  writeLogLine("INFO", "canvasAttached width=%u height=%u format=%d multiSample=%d quality=%lu depthFormat=%d lockable=%d",
    parameters.BackBufferWidth, parameters.BackBufferHeight, parameters.BackBufferFormat, parameters.MultiSampleType,
    parameters.MultiSampleQuality, parameters.EnableAutoDepthStencil ? parameters.AutoDepthStencilFormat : 0, isLockable);
}

void retireDevice(HRESULT (STDMETHODCALLTYPE* resetDevice)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*)) {
  if (canvas.device == nullptr) {
    return;
  }
  Canvas ending = canvas;
  canvas = Canvas();
  releaseManagedPassages(ending.device);
  writeLogLine("INFO", "flipDeviceRetired references=%lu", referencesOf(ending.device) - ending.surfaceReferences - ending.stateReferences);
  const HWND window = CreateWindowExA(WS_EX_NOACTIVATE, "STATIC", "", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, nullptr, nullptr);
  if (window == nullptr) {
    fatalError("Flip presentation: no window for the device the game left (error %lu)", GetLastError());
  }
  D3DPRESENT_PARAMETERS parameters = {};
  parameters.Windowed = TRUE;
  parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
  parameters.hDeviceWindow = window;
  requireResult(resetDevice(ending.device, &parameters), "Reset of the device the game left");
  letGo(ending.surface);
  letGo(ending.depth);
  letGo(ending.newDeviceState);
}

void detachCanvas(IDirect3DDevice9* device) {
  if (canvas.device != device) {
    fatalError("Flip presentation: the game resets a device it did not create through display-guard");
  }
  canvas.surfaceReferences = 0;
  letGo(canvas.surface);
  letGo(canvas.depth);
}

bool copyCanvas(IDirect3DDevice9* device, const RECT* source, const RECT* picture, SIZE window) {
  if (canvas.device != device) {
    fatalError("Flip presentation: the game presents a device it did not create through display-guard");
  }
  IDirect3DSurface9* backBuffer = nullptr;
  isOwnCall = true;
  const HRESULT result = originalGetBackBuffer(device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuffer);
  isOwnCall = false;
  requireResult(result, "GetBackBuffer");
  D3DSURFACE_DESC chain = {};
  requireResult(backBuffer->GetDesc(&chain), "GetDesc");
  const bool isWindowSize = static_cast<LONG>(chain.Width) == window.cx && static_cast<LONG>(chain.Height) == window.cy;
  if (isWindowSize) {
    const RECT all = { 0, 0, window.cx, window.cy };
    const RECT drawn = { 0, 0, static_cast<LONG>(canvas.parameters.BackBufferWidth), static_cast<LONG>(canvas.parameters.BackBufferHeight) };
    const SIZE from = sizeOf(source != nullptr ? *source : drawn);
    const RECT to = picture != nullptr ? *picture : all;
    if (!EqualRect(&to, &all)) {
      requireResult(device->ColorFill(backBuffer, nullptr, D3DCOLOR_XRGB(0, 0, 0)), "ColorFill");
    }
    const bool isScaled = from.cx != sizeOf(to).cx || from.cy != sizeOf(to).cy;
    requireResult(device->StretchRect(canvas.surface, source, backBuffer, &to, isScaled ? D3DTEXF_LINEAR : D3DTEXF_NONE), "StretchRect");
  }
  backBuffer->Release();
  return isWindowSize;
}

DrawingTargets takeDrawingTargets(IDirect3DDevice9* device) {
  DrawingTargets drawing = {};
  D3DCAPS9 capabilities = {};
  requireResult(device->GetDeviceCaps(&capabilities), "GetDeviceCaps");
  for (DWORD index = 0; index < capabilities.NumSimultaneousRTs && index < ARRAYSIZE(drawing.targets); index++) {
    const HRESULT result = device->GetRenderTarget(index, &drawing.targets[index]);
    if (result != D3DERR_NOTFOUND) {
      requireResult(result, "GetRenderTarget");
    }
  }
  const HRESULT result = device->GetDepthStencilSurface(&drawing.depth);
  if (result != D3DERR_NOTFOUND) {
    requireResult(result, "GetDepthStencilSurface");
  }
  requireResult(device->GetViewport(&drawing.viewport), "GetViewport");
  requireResult(device->GetScissorRect(&drawing.scissor), "GetScissorRect");
  return drawing;
}

void putBackDrawingTargets(IDirect3DDevice9* device, const DrawingTargets& drawing) {
  for (DWORD index = 0; index < ARRAYSIZE(drawing.targets); index++) {
    if (drawing.targets[index] != nullptr) {
      requireResult(device->SetRenderTarget(index, drawing.targets[index]), "SetRenderTarget");
      drawing.targets[index]->Release();
    }
  }
  requireResult(device->SetDepthStencilSurface(drawing.depth), "SetDepthStencilSurface");
  if (drawing.depth != nullptr) {
    drawing.depth->Release();
  }
  requireResult(device->SetViewport(&drawing.viewport), "SetViewport");
  requireResult(device->SetScissorRect(&drawing.scissor), "SetScissorRect");
}
