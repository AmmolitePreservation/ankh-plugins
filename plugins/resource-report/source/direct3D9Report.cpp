#include "direct3D9Report.h"

#include "direct3D9.h"
#include "fatalError.h"
#include "methodTable.h"
#include "reportCounters.h"
#include "sessionLog.h"

#include <windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <tuple>
#include <vector>

namespace {

const size_t createTextureSlot = 23;
const size_t createVolumeTextureSlot = 24;
const size_t createCubeTextureSlot = 25;
const size_t createVertexBufferSlot = 26;
const size_t createIndexBufferSlot = 27;
const size_t createRenderTargetSlot = 28;
const size_t createDepthStencilSurfaceSlot = 29;
const size_t createOffscreenPlainSurfaceSlot = 36;
const size_t drawPrimitiveSlot = 81;
const size_t drawIndexedPrimitiveSlot = 82;
const size_t drawPrimitiveUPSlot = 83;
const size_t drawIndexedPrimitiveUPSlot = 84;

typedef HRESULT (STDMETHODCALLTYPE* CreateTextureFunction)(IDirect3DDevice9*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateVolumeTextureFunction)(IDirect3DDevice9*, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DVolumeTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateCubeTextureFunction)(IDirect3DDevice9*, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DCubeTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateVertexBufferFunction)(IDirect3DDevice9*, UINT, DWORD, DWORD, D3DPOOL,
  IDirect3DVertexBuffer9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateIndexBufferFunction)(IDirect3DDevice9*, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DIndexBuffer9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateSurfaceFunction)(IDirect3DDevice9*, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE,
  DWORD, BOOL, IDirect3DSurface9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateOffscreenFunction)(IDirect3DDevice9*, UINT, UINT, D3DFORMAT, D3DPOOL, IDirect3DSurface9**,
  HANDLE*);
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
CreateVolumeTextureFunction originalCreateVolumeTexture = nullptr;
CreateCubeTextureFunction originalCreateCubeTexture = nullptr;
CreateVertexBufferFunction originalCreateVertexBuffer = nullptr;
CreateIndexBufferFunction originalCreateIndexBuffer = nullptr;
CreateSurfaceFunction originalCreateRenderTarget = nullptr;
CreateSurfaceFunction originalCreateDepthStencilSurface = nullptr;
CreateOffscreenFunction originalCreateOffscreenPlainSurface = nullptr;
DrawPrimitiveFunction originalDrawPrimitive = nullptr;
DrawIndexedPrimitiveFunction originalDrawIndexedPrimitive = nullptr;
DrawPrimitiveUPFunction originalDrawPrimitiveUP = nullptr;
DrawIndexedPrimitiveUPFunction originalDrawIndexedPrimitiveUP = nullptr;
thread_local unsigned presentDepth = 0;

// Under this key a resource holds a LiveResource, which Direct3D lets go of when the resource ends.
const GUID liveResourceKey = { 0x9a7c2f51, 0x3b0e, 0x4d7e, { 0x8f, 0x11, 0x5c, 0x62, 0x0b, 0x7e, 0x43, 0xa9 } };

enum class ResourceKind { texture, cubeTexture, volumeTexture, vertexBuffer, indexBuffer, renderTarget, depthStencil, plainSurface };
const char* const resourceKindNames[] = { "texture", "cubeTexture", "volumeTexture", "vertexBuffer", "indexBuffer", "renderTarget",
  "depthStencil", "plainSurface" };

struct ResourceGroup {
  ResourceKind kind;
  D3DPOOL pool;
  bool isDynamic;
  D3DFORMAT format;
  UINT width;
  UINT height;

  bool operator<(const ResourceGroup& other) const {
    return std::tie(kind, pool, isDynamic, format, width, height) <
      std::tie(other.kind, other.pool, other.isDynamic, other.format, other.width, other.height);
  }
};

struct Held {
  size_t count = 0;
  size_t bytes = 0;
};

// Direct3D takes this lock inside its own, so Direct3D is never called with it held.
SRWLOCK liveLock = SRWLOCK_INIT;
std::map<ResourceGroup, Held> liveGroups;

void changeLive(const ResourceGroup& group, size_t bytes, bool isAdded) {
  const int64_t count = isAdded ? 1 : -1;
  const int64_t change = count * static_cast<int64_t>(bytes);
  if (group.kind == ResourceKind::vertexBuffer || group.kind == ResourceKind::indexBuffer) {
    changeLiveBuffers(count, change);
  } else if (group.kind == ResourceKind::renderTarget || group.kind == ResourceKind::depthStencil) {
    changeLiveRenderTargets(count, change);
  } else {
    changeLiveTextures(count, change);
  }
  AcquireSRWLockExclusive(&liveLock);
  Held& held = liveGroups[group];
  held.count += static_cast<size_t>(count);
  held.bytes += static_cast<size_t>(change);
  if (held.count == 0) {
    liveGroups.erase(group);
  }
  ReleaseSRWLockExclusive(&liveLock);
}

class LiveResource final : public IUnknown {
public:
  LiveResource(const ResourceGroup& resourceGroup, size_t resourceBytes) : group(resourceGroup), bytes(resourceBytes) {
    changeLive(group, bytes, true);
  }
  ~LiveResource() {
    changeLive(group, bytes, false);
  }
  LiveResource(const LiveResource&) = delete;
  LiveResource& operator=(const LiveResource&) = delete;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** object) override {
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(InterlockedIncrement(&references));
  }
  ULONG STDMETHODCALLTYPE Release() override {
    const LONG left = InterlockedDecrement(&references);
    if (left == 0) {
      delete this;
    }
    return static_cast<ULONG>(left);
  }

private:
  const ResourceGroup group;
  const size_t bytes;
  LONG references = 1;
};

void follow(IDirect3DResource9* resource, const ResourceGroup& group, size_t bytes) {
  LiveResource* const live = new LiveResource(group, bytes);
  const HRESULT result = resource->SetPrivateData(liveResourceKey, live, sizeof(IUnknown*), D3DSPD_IUNKNOWN);
  if (FAILED(result)) {
    fatalError("SetPrivateData failed (0x%08lX)", static_cast<unsigned long>(result));
  }
  live->Release();
}

size_t chainBytes(D3DFORMAT format, UINT width, UINT height, UINT depth, UINT levels) {
  if (direct3D9SurfaceBytes(format, 4, 4) == 0) {
    countUnsizedResource();
    return 0;
  }
  size_t total = 0;
  for (UINT level = 0; level < levels; level++) {
    total += direct3D9SurfaceBytes(format, std::max(1u, width >> level), std::max(1u, height >> level)) * std::max(1u, depth >> level);
  }
  return total;
}

void followTexture(IDirect3DBaseTexture9* texture, ResourceKind kind, UINT width, UINT height, UINT depth, UINT faces, DWORD usage,
    D3DFORMAT format, D3DPOOL pool) {
  const size_t bytes = faces * chainBytes(format, width, height, depth, texture->GetLevelCount());
  const bool isTarget = (usage & D3DUSAGE_RENDERTARGET) != 0;
  const bool isDepth = (usage & D3DUSAGE_DEPTHSTENCIL) != 0;
  if (isTarget || isDepth) {
    countRenderTargetAllocation(bytes);
  } else {
    countTextureUpload(bytes);
  }
  follow(texture, { isTarget ? ResourceKind::renderTarget : isDepth ? ResourceKind::depthStencil : kind, pool,
    (usage & D3DUSAGE_DYNAMIC) != 0, format, width, height }, bytes);
}

void followSurface(IDirect3DSurface9* surface, ResourceKind kind, UINT width, UINT height, D3DFORMAT format, D3DPOOL pool,
    D3DMULTISAMPLE_TYPE multisample) {
  const size_t bytes = chainBytes(format, width, height, 1, 1) * std::max<size_t>(1, multisample);
  countRenderTargetAllocation(bytes);
  follow(surface, { kind, pool, false, format, width, height }, bytes);
}

void followBuffer(IDirect3DResource9* buffer, ResourceKind kind, UINT length, DWORD usage, D3DPOOL pool) {
  countBufferUpload(length);
  follow(buffer, { kind, pool, (usage & D3DUSAGE_DYNAMIC) != 0, D3DFMT_UNKNOWN, 0, 0 }, length);
}

const char* poolName(D3DPOOL pool) {
  return pool == D3DPOOL_DEFAULT ? "default" : pool == D3DPOOL_MANAGED ? "managed" : pool == D3DPOOL_SYSTEMMEM ? "systemMemory" : "scratch";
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
    followTexture(*texture, ResourceKind::texture, width, height, 1, 1, usage, format, pool);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createVolumeTextureDetour(IDirect3DDevice9* device, UINT width, UINT height, UINT depth, UINT levels,
    DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DVolumeTexture9** texture, HANDLE* shared) {
  const HRESULT result = originalCreateVolumeTexture(device, width, height, depth, levels, usage, format, pool, texture, shared);
  if (SUCCEEDED(result)) {
    followTexture(*texture, ResourceKind::volumeTexture, width, height, depth, 1, usage, format, pool);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createCubeTextureDetour(IDirect3DDevice9* device, UINT edge, UINT levels, DWORD usage,
    D3DFORMAT format, D3DPOOL pool, IDirect3DCubeTexture9** texture, HANDLE* shared) {
  const HRESULT result = originalCreateCubeTexture(device, edge, levels, usage, format, pool, texture, shared);
  if (SUCCEEDED(result)) {
    const UINT faces = 6;
    followTexture(*texture, ResourceKind::cubeTexture, edge, edge, 1, faces, usage, format, pool);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createVertexBufferDetour(IDirect3DDevice9* device, UINT length, DWORD usage, DWORD vertexFormat,
    D3DPOOL pool, IDirect3DVertexBuffer9** buffer, HANDLE* shared) {
  const HRESULT result = originalCreateVertexBuffer(device, length, usage, vertexFormat, pool, buffer, shared);
  if (SUCCEEDED(result)) {
    followBuffer(*buffer, ResourceKind::vertexBuffer, length, usage, pool);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createIndexBufferDetour(IDirect3DDevice9* device, UINT length, DWORD usage, D3DFORMAT format,
    D3DPOOL pool, IDirect3DIndexBuffer9** buffer, HANDLE* shared) {
  const HRESULT result = originalCreateIndexBuffer(device, length, usage, format, pool, buffer, shared);
  if (SUCCEEDED(result)) {
    followBuffer(*buffer, ResourceKind::indexBuffer, length, usage, pool);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createRenderTargetDetour(IDirect3DDevice9* device, UINT width, UINT height, D3DFORMAT format,
    D3DMULTISAMPLE_TYPE multisample, DWORD quality, BOOL lockable, IDirect3DSurface9** surface, HANDLE* shared) {
  const HRESULT result = originalCreateRenderTarget(device, width, height, format, multisample, quality, lockable, surface, shared);
  if (SUCCEEDED(result)) {
    followSurface(*surface, ResourceKind::renderTarget, width, height, format, D3DPOOL_DEFAULT, multisample);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createDepthStencilSurfaceDetour(IDirect3DDevice9* device, UINT width, UINT height, D3DFORMAT format,
    D3DMULTISAMPLE_TYPE multisample, DWORD quality, BOOL discard, IDirect3DSurface9** surface, HANDLE* shared) {
  const HRESULT result = originalCreateDepthStencilSurface(device, width, height, format, multisample, quality, discard, surface,
    shared);
  if (SUCCEEDED(result)) {
    followSurface(*surface, ResourceKind::depthStencil, width, height, format, D3DPOOL_DEFAULT, multisample);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createOffscreenPlainSurfaceDetour(IDirect3DDevice9* device, UINT width, UINT height, D3DFORMAT format,
    D3DPOOL pool, IDirect3DSurface9** surface, HANDLE* shared) {
  const HRESULT result = originalCreateOffscreenPlainSurface(device, width, height, format, pool, surface, shared);
  if (SUCCEEDED(result)) {
    followSurface(*surface, ResourceKind::plainSurface, width, height, format, pool, D3DMULTISAMPLE_NONE);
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
    queueHooks();
    hookPresents(created, &presentDetour, &originalPresent, &swapChainPresentDetour, &originalSwapChainPresent);
    hookMethod("IDirect3DDevice9::CreateTexture", created, createTextureSlot, &createTextureDetour, &originalCreateTexture);
    hookMethod("IDirect3DDevice9::CreateVolumeTexture", created, createVolumeTextureSlot, &createVolumeTextureDetour,
      &originalCreateVolumeTexture);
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
    hookMethod("IDirect3DDevice9::CreateOffscreenPlainSurface", created, createOffscreenPlainSurfaceSlot,
      &createOffscreenPlainSurfaceDetour, &originalCreateOffscreenPlainSurface);
    hookMethod("IDirect3DDevice9::DrawPrimitive", created, drawPrimitiveSlot, &drawPrimitiveDetour, &originalDrawPrimitive);
    hookMethod("IDirect3DDevice9::DrawIndexedPrimitive", created, drawIndexedPrimitiveSlot, &drawIndexedPrimitiveDetour,
      &originalDrawIndexedPrimitive);
    hookMethod("IDirect3DDevice9::DrawPrimitiveUP", created, drawPrimitiveUPSlot, &drawPrimitiveUPDetour,
      &originalDrawPrimitiveUP);
    hookMethod("IDirect3DDevice9::DrawIndexedPrimitiveUP", created, drawIndexedPrimitiveUPSlot, &drawIndexedPrimitiveUPDetour,
      &originalDrawIndexedPrimitiveUP);
    applyQueuedHooks();
    writeLogLine("INFO", "direct3D9Hooked creationsCountAsUploads=1");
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

void writeDirect3D9Resources() {
  const double bytesPerMegabyte = 1024.0 * 1024.0;
  const size_t largestWritten = 15;
  AcquireSRWLockShared(&liveLock);
  const std::vector<std::pair<ResourceGroup, Held>> groups(liveGroups.begin(), liveGroups.end());
  ReleaseSRWLockShared(&liveLock);
  std::map<ResourceGroup, Held> kinds;
  for (const auto& [group, held] : groups) {
    Held& kind = kinds[{ group.kind, group.pool, group.isDynamic, D3DFMT_UNKNOWN, 0, 0 }];
    kind.count += held.count;
    kind.bytes += held.bytes;
  }
  for (const auto& [kind, held] : kinds) {
    writeLogLine("INFO", "liveResources kind=%s pool=%s dynamic=%d count=%zu MB=%.1f", resourceKindNames[static_cast<size_t>(kind.kind)],
      poolName(kind.pool), kind.isDynamic, held.count, held.bytes / bytesPerMegabyte);
  }
  std::vector<std::pair<ResourceGroup, Held>> largest = groups;
  std::sort(largest.begin(), largest.end(), [](const auto& left, const auto& right) { return left.second.bytes > right.second.bytes; });
  largest.resize(std::min(largest.size(), largestWritten));
  for (const auto& [group, held] : largest) {
    const DWORD format = static_cast<DWORD>(group.format);
    char formatName[8] = {};
    if (format > 0xFFFF) {
      memcpy(formatName, &format, sizeof(format));
    } else {
      snprintf(formatName, sizeof(formatName), "%lu", format);
    }
    writeLogLine("INFO", "liveResourcesOfSize kind=%s pool=%s dynamic=%d format=%s width=%u height=%u count=%zu MB=%.1f",
      resourceKindNames[static_cast<size_t>(group.kind)], poolName(group.pool), group.isDynamic, formatName, group.width, group.height,
      held.count, held.bytes / bytesPerMegabyte);
  }
}

void installDirect3D9Report() {
  whenDirect3D9IsCreated(&onDirect3DCreated);
}
