#include "direct3D9Report.h"

#include "direct3D9.h"
#include "methodTable.h"
#include "reportCounters.h"
#include "sessionLog.h"

#include <windows.h>
#include <d3d9.h>

namespace {

const size_t createTextureSlot = 23;
const size_t createCubeTextureSlot = 25;
const size_t createVertexBufferSlot = 26;
const size_t createIndexBufferSlot = 27;
const size_t createRenderTargetSlot = 28;
const size_t createDepthStencilSurfaceSlot = 29;
const size_t drawPrimitiveSlot = 81;
const size_t drawIndexedPrimitiveSlot = 82;
const size_t drawPrimitiveUPSlot = 83;
const size_t drawIndexedPrimitiveUPSlot = 84;

typedef HRESULT (STDMETHODCALLTYPE* CreateTextureFunction)(IDirect3DDevice9*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateCubeTextureFunction)(IDirect3DDevice9*, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DCubeTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateVertexBufferFunction)(IDirect3DDevice9*, UINT, DWORD, DWORD, D3DPOOL,
  IDirect3DVertexBuffer9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateIndexBufferFunction)(IDirect3DDevice9*, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DIndexBuffer9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateSurfaceFunction)(IDirect3DDevice9*, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE,
  DWORD, BOOL, IDirect3DSurface9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* DrawPrimitiveFunction)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE* DrawIndexedPrimitiveFunction)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT,
  UINT);
typedef HRESULT (STDMETHODCALLTYPE* DrawPrimitiveUPFunction)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
typedef HRESULT (STDMETHODCALLTYPE* DrawIndexedPrimitiveUPFunction)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT, UINT,
  const void*, D3DFORMAT, const void*, UINT);

CreateDeviceFunction originalCreateDevice = nullptr;
PresentFunction originalPresent = nullptr;
SwapChainPresentFunction originalSwapChainPresent = nullptr;
CreateTextureFunction originalCreateTexture = nullptr;
CreateCubeTextureFunction originalCreateCubeTexture = nullptr;
CreateVertexBufferFunction originalCreateVertexBuffer = nullptr;
CreateIndexBufferFunction originalCreateIndexBuffer = nullptr;
CreateSurfaceFunction originalCreateRenderTarget = nullptr;
CreateSurfaceFunction originalCreateDepthStencilSurface = nullptr;
DrawPrimitiveFunction originalDrawPrimitive = nullptr;
DrawIndexedPrimitiveFunction originalDrawIndexedPrimitive = nullptr;
DrawPrimitiveUPFunction originalDrawPrimitiveUP = nullptr;
DrawIndexedPrimitiveUPFunction originalDrawIndexedPrimitiveUP = nullptr;
thread_local unsigned presentDepth = 0;

size_t chainBytes(D3DFORMAT format, UINT width, UINT height, UINT levels) {
  if (direct3D9SurfaceBytes(format, 4, 4) == 0) {
    countUnsizedResource();
    return 0;
  }
  size_t total = 0;
  for (UINT level = 0; (levels == 0 || level < levels) && width > 0 && height > 0; level++) {
    total += direct3D9SurfaceBytes(format, width, height);
    if (width == 1 && height == 1) {
      break;
    }
    width = width > 1 ? width / 2 : 1;
    height = height > 1 ? height / 2 : 1;
  }
  return total;
}

void countSurface(D3DFORMAT format, UINT width, UINT height) {
  const size_t bytes = direct3D9SurfaceBytes(format, width, height);
  if (bytes == 0) {
    countUnsizedResource();
  }
  countRenderTargetAllocation(bytes);
}

void countTextureCreation(size_t bytes, DWORD usage) {
  if ((usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0) {
    countRenderTargetAllocation(bytes);
  } else {
    countTextureUpload(bytes);
  }
}

HRESULT STDMETHODCALLTYPE presentDetour(IDirect3DDevice9* device, const RECT* source, const RECT* destination, HWND window,
    const RGNDATA* dirtyRegion) {
  if (presentDepth == 0) {
    countFrame();
  }
  presentDepth++;
  const HRESULT result = originalPresent(device, source, destination, window, dirtyRegion);
  presentDepth--;
  return result;
}

HRESULT STDMETHODCALLTYPE swapChainPresentDetour(IDirect3DSwapChain9* swapChain, const RECT* source, const RECT* destination,
    HWND window, const RGNDATA* dirtyRegion, DWORD flags) {
  if (presentDepth == 0) {
    countFrame();
  }
  presentDepth++;
  const HRESULT result = originalSwapChainPresent(swapChain, source, destination, window, dirtyRegion, flags);
  presentDepth--;
  return result;
}

HRESULT STDMETHODCALLTYPE createTextureDetour(IDirect3DDevice9* device, UINT width, UINT height, UINT levels, DWORD usage,
    D3DFORMAT format, D3DPOOL pool, IDirect3DTexture9** texture, HANDLE* shared) {
  const HRESULT result = originalCreateTexture(device, width, height, levels, usage, format, pool, texture, shared);
  if (SUCCEEDED(result)) {
    countTextureCreation(chainBytes(format, width, height, levels), usage);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createCubeTextureDetour(IDirect3DDevice9* device, UINT edge, UINT levels, DWORD usage,
    D3DFORMAT format, D3DPOOL pool, IDirect3DCubeTexture9** texture, HANDLE* shared) {
  const HRESULT result = originalCreateCubeTexture(device, edge, levels, usage, format, pool, texture, shared);
  if (SUCCEEDED(result)) {
    countTextureCreation(6 * chainBytes(format, edge, edge, levels), usage);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createVertexBufferDetour(IDirect3DDevice9* device, UINT length, DWORD usage, DWORD vertexFormat,
    D3DPOOL pool, IDirect3DVertexBuffer9** buffer, HANDLE* shared) {
  const HRESULT result = originalCreateVertexBuffer(device, length, usage, vertexFormat, pool, buffer, shared);
  if (SUCCEEDED(result)) {
    countBufferUpload(length);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createIndexBufferDetour(IDirect3DDevice9* device, UINT length, DWORD usage, D3DFORMAT format,
    D3DPOOL pool, IDirect3DIndexBuffer9** buffer, HANDLE* shared) {
  const HRESULT result = originalCreateIndexBuffer(device, length, usage, format, pool, buffer, shared);
  if (SUCCEEDED(result)) {
    countBufferUpload(length);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createRenderTargetDetour(IDirect3DDevice9* device, UINT width, UINT height, D3DFORMAT format,
    D3DMULTISAMPLE_TYPE multisample, DWORD quality, BOOL lockable, IDirect3DSurface9** surface, HANDLE* shared) {
  const HRESULT result = originalCreateRenderTarget(device, width, height, format, multisample, quality, lockable, surface, shared);
  if (SUCCEEDED(result)) {
    countSurface(format, width, height);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createDepthStencilSurfaceDetour(IDirect3DDevice9* device, UINT width, UINT height, D3DFORMAT format,
    D3DMULTISAMPLE_TYPE multisample, DWORD quality, BOOL discard, IDirect3DSurface9** surface, HANDLE* shared) {
  const HRESULT result = originalCreateDepthStencilSurface(device, width, height, format, multisample, quality, discard, surface,
    shared);
  if (SUCCEEDED(result)) {
    countSurface(format, width, height);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE drawPrimitiveDetour(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, UINT start, UINT count) {
  countDrawCall();
  return originalDrawPrimitive(device, type, start, count);
}

HRESULT STDMETHODCALLTYPE drawIndexedPrimitiveDetour(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, INT baseVertex,
    UINT minimumIndex, UINT vertexCount, UINT startIndex, UINT count) {
  countDrawCall();
  return originalDrawIndexedPrimitive(device, type, baseVertex, minimumIndex, vertexCount, startIndex, count);
}

HRESULT STDMETHODCALLTYPE drawPrimitiveUPDetour(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, UINT count,
    const void* vertices, UINT stride) {
  countDrawCall();
  return originalDrawPrimitiveUP(device, type, count, vertices, stride);
}

HRESULT STDMETHODCALLTYPE drawIndexedPrimitiveUPDetour(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, UINT minimumIndex,
    UINT vertexCount, UINT count, const void* indices, D3DFORMAT indexFormat, const void* vertices, UINT stride) {
  countDrawCall();
  return originalDrawIndexedPrimitiveUP(device, type, minimumIndex, vertexCount, count, indices, indexFormat, vertices, stride);
}

HRESULT STDMETHODCALLTYPE createDeviceDetour(IDirect3D9* direct3D, UINT adapter, D3DDEVTYPE type, HWND window, DWORD behavior,
    D3DPRESENT_PARAMETERS* parameters, IDirect3DDevice9** device) {
  const HRESULT result = originalCreateDevice(direct3D, adapter, type, window, behavior, parameters, device);
  if (SUCCEEDED(result) && device != nullptr && *device != nullptr) {
    IDirect3DDevice9* created = *device;
    hookPresents(created, &presentDetour, &originalPresent, &swapChainPresentDetour, &originalSwapChainPresent);
    hookMethod("IDirect3DDevice9::CreateTexture", created, createTextureSlot, &createTextureDetour, &originalCreateTexture);
    hookMethod("IDirect3DDevice9::CreateCubeTexture", created, createCubeTextureSlot, &createCubeTextureDetour,
      &originalCreateCubeTexture);
    hookMethod("IDirect3DDevice9::CreateVertexBuffer", created, createVertexBufferSlot, &createVertexBufferDetour,
      &originalCreateVertexBuffer);
    hookMethod("IDirect3DDevice9::CreateIndexBuffer", created, createIndexBufferSlot, &createIndexBufferDetour,
      &originalCreateIndexBuffer);
    hookMethod("IDirect3DDevice9::CreateRenderTarget", created, createRenderTargetSlot, &createRenderTargetDetour,
      &originalCreateRenderTarget);
    hookMethod("IDirect3DDevice9::CreateDepthStencilSurface", created, createDepthStencilSurfaceSlot,
      &createDepthStencilSurfaceDetour, &originalCreateDepthStencilSurface);
    hookMethod("IDirect3DDevice9::DrawPrimitive", created, drawPrimitiveSlot, &drawPrimitiveDetour, &originalDrawPrimitive);
    hookMethod("IDirect3DDevice9::DrawIndexedPrimitive", created, drawIndexedPrimitiveSlot, &drawIndexedPrimitiveDetour,
      &originalDrawIndexedPrimitive);
    hookMethod("IDirect3DDevice9::DrawPrimitiveUP", created, drawPrimitiveUPSlot, &drawPrimitiveUPDetour,
      &originalDrawPrimitiveUP);
    hookMethod("IDirect3DDevice9::DrawIndexedPrimitiveUP", created, drawIndexedPrimitiveUPSlot, &drawIndexedPrimitiveUPDetour,
      &originalDrawIndexedPrimitiveUP);
    writeLogLine("INFO", "direct3D9Hooked creationsCountAsUploads=1 liveCounts=none");
  }
  return result;
}

void onDirect3DCreated(IDirect3D9* direct3D) {
  hookMethod("IDirect3D9::CreateDevice", direct3D, direct3DCreateDeviceSlot, &createDeviceDetour, &originalCreateDevice);
}

}

size_t direct3D9SurfaceBytes(unsigned long format, unsigned width, unsigned height) {
  const size_t pixels = static_cast<size_t>(width) * height;
  const size_t blocks = static_cast<size_t>((width + 3) / 4) * ((height + 3) / 4);
  switch (format) {
    case D3DFMT_DXT1:
      return blocks * 8;
    case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5:
      return blocks * 16;
    case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_P8:
      return pixels;
    case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_A8L8: case D3DFMT_D16:
    case D3DFMT_L16: case D3DFMT_INDEX16:
      return pixels * 2;
    case D3DFMT_A16B16G16R16F: case D3DFMT_A16B16G16R16:
      return pixels * 8;
    case D3DFMT_A32B32G32R32F:
      return pixels * 16;
    case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: case D3DFMT_A8B8G8R8: case D3DFMT_X8B8G8R8: case D3DFMT_A2R10G10B10:
    case D3DFMT_A2B10G10R10: case D3DFMT_D24S8: case D3DFMT_D24X8: case D3DFMT_D32: case D3DFMT_R32F: case D3DFMT_G16R16:
    case D3DFMT_INDEX32: case D3DFMT_R8G8B8:
      return pixels * 4;
    default:
      return 0;
  }
}

void installDirect3D9Report() {
  whenDirect3D9IsCreated(&onDirect3DCreated);
}
