#include "managedResources.h"

#include "fatalError.h"
#include "methodTable.h"

#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace {

const size_t deviceCreateTextureSlot = 23;
const size_t deviceCreateVolumeTextureSlot = 24;
const size_t deviceCreateCubeTextureSlot = 25;
const size_t deviceCreateVertexBufferSlot = 26;
const size_t deviceCreateIndexBufferSlot = 27;
const size_t deviceGetTextureSlot = 64;
const size_t deviceSetTextureSlot = 65;
const size_t deviceDrawPrimitiveSlot = 81;
const size_t deviceDrawIndexedPrimitiveSlot = 82;
const size_t deviceDrawPrimitiveUPSlot = 83;
const size_t deviceDrawIndexedPrimitiveUPSlot = 84;
const size_t deviceSetStreamSourceSlot = 100;
const size_t deviceGetStreamSourceSlot = 101;
const size_t deviceSetIndicesSlot = 104;
const size_t deviceGetIndicesSlot = 105;
const size_t deviceDrawRectPatchSlot = 115;
const size_t deviceDrawTriPatchSlot = 116;
const size_t releaseSlot = 2;
// The same slots in the tables of flat, cube and volume textures.
const size_t textureSetLODSlot = 11;
const size_t textureGetLODSlot = 12;
const size_t textureLockSlot = 19;
const size_t textureUnlockSlot = 20;
const size_t textureAddDirtySlot = 21;
const size_t surfaceLockSlot = 13;
const size_t surfaceUnlockSlot = 14;
const size_t surfaceGetDCSlot = 15;
const size_t surfaceReleaseDCSlot = 16;
const size_t volumeLockSlot = 9;
const size_t volumeUnlockSlot = 10;
const size_t bufferLockSlot = 11;
const size_t bufferUnlockSlot = 12;

// What the game holds, with one reference of ours, and its twin on the graphics card.
struct Pair {
  IDirect3DResource9* owner = nullptr;
  IDirect3DResource9* twin = nullptr;
  IDirect3DDevice9* device = nullptr;
  D3DRESOURCETYPE type = D3DRTYPE_TEXTURE;
  DWORD usage = 0;
  D3DFORMAT format = D3DFMT_UNKNOWN;
  UINT bufferLength = 0;
  DWORD vertexFormat = 0;
  // Of a texture's levels, the first the graphics card holds (SetLOD).
  DWORD firstLevel = 0;
  unsigned locks = 0;
  bool isWrittenTo = false;
  bool isWaiting = false;
  bool wasBound = false;
  bool isDynamic = false;
  // The next time the game binds it, it gets a new twin: smaller, or dynamic.
  bool isReplacementDue = false;
};

bool isBuffer(const Pair& pair) {
  return pair.type == D3DRTYPE_VERTEXBUFFER || pair.type == D3DRTYPE_INDEXBUFFER;
}

SRWLOCK pairsLock = SRWLOCK_INIT;
std::unordered_map<void*, std::unique_ptr<Pair>> pairsByOwner;
std::unordered_map<void*, Pair*> pairsByTwin;
std::vector<Pair*> waiting;
volatile LONG waitingCount = 0;
ManagedTotals totals = {};
// Set on a thread that holds the lock and calls Direct3D, whose hooks here then leave the pairs alone.
thread_local bool isOwnCall = false;

class PairsLocked {
public:
  PairsLocked() {
    AcquireSRWLockExclusive(&pairsLock);
  }
  ~PairsLocked() {
    ReleaseSRWLockExclusive(&pairsLock);
  }
  PairsLocked(const PairsLocked&) = delete;
  PairsLocked& operator=(const PairsLocked&) = delete;
};

// One method of Direct3D may call another that is hooked too; only the game's own call counts.
thread_local unsigned callDepth = 0;

class HookedCall {
public:
  HookedCall() {
    callDepth++;
  }
  ~HookedCall() {
    callDepth--;
  }
  bool isTheGames() const {
    return callDepth == 1 && !isOwnCall;
  }
  HookedCall(const HookedCall&) = delete;
  HookedCall& operator=(const HookedCall&) = delete;
};

class OwnCalls {
public:
  OwnCalls() {
    isOwnCall = true;
  }
  ~OwnCalls() {
    isOwnCall = false;
  }
  OwnCalls(const OwnCalls&) = delete;
  OwnCalls& operator=(const OwnCalls&) = delete;
};

typedef HRESULT (STDMETHODCALLTYPE* CreateTextureFunction)(IDirect3DDevice9*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateVolumeTextureFunction)(IDirect3DDevice9*, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT,
  D3DPOOL, IDirect3DVolumeTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateCubeTextureFunction)(IDirect3DDevice9*, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DCubeTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateVertexBufferFunction)(IDirect3DDevice9*, UINT, DWORD, DWORD, D3DPOOL,
  IDirect3DVertexBuffer9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateIndexBufferFunction)(IDirect3DDevice9*, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DIndexBuffer9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* GetTextureFunction)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9**);
typedef HRESULT (STDMETHODCALLTYPE* SetTextureFunction)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
typedef HRESULT (STDMETHODCALLTYPE* DrawPrimitiveFunction)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE* DrawIndexedPrimitiveFunction)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE* DrawPrimitiveUPFunction)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
typedef HRESULT (STDMETHODCALLTYPE* DrawIndexedPrimitiveUPFunction)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT, UINT,
  const void*, D3DFORMAT, const void*, UINT);
typedef HRESULT (STDMETHODCALLTYPE* DrawRectPatchFunction)(IDirect3DDevice9*, UINT, const float*, const D3DRECTPATCH_INFO*);
typedef HRESULT (STDMETHODCALLTYPE* DrawTriPatchFunction)(IDirect3DDevice9*, UINT, const float*, const D3DTRIPATCH_INFO*);
typedef HRESULT (STDMETHODCALLTYPE* SetStreamSourceFunction)(IDirect3DDevice9*, UINT, IDirect3DVertexBuffer9*, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE* GetStreamSourceFunction)(IDirect3DDevice9*, UINT, IDirect3DVertexBuffer9**, UINT*, UINT*);
typedef HRESULT (STDMETHODCALLTYPE* SetIndicesFunction)(IDirect3DDevice9*, IDirect3DIndexBuffer9*);
typedef HRESULT (STDMETHODCALLTYPE* GetIndicesFunction)(IDirect3DDevice9*, IDirect3DIndexBuffer9**);
typedef ULONG (STDMETHODCALLTYPE* ReleaseFunction)(IUnknown*);
typedef DWORD (STDMETHODCALLTYPE* SetLODFunction)(IDirect3DBaseTexture9*, DWORD);
typedef DWORD (STDMETHODCALLTYPE* GetLODFunction)(IDirect3DBaseTexture9*);
typedef HRESULT (STDMETHODCALLTYPE* LockLevelFunction)(IDirect3DBaseTexture9*, UINT, void*, const void*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockLevelFunction)(IDirect3DBaseTexture9*, UINT);
typedef HRESULT (STDMETHODCALLTYPE* AddDirtyFunction)(IDirect3DBaseTexture9*, const void*);
typedef HRESULT (STDMETHODCALLTYPE* LockCubeFunction)(IDirect3DCubeTexture9*, D3DCUBEMAP_FACES, UINT, D3DLOCKED_RECT*, const RECT*,
  DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockCubeFunction)(IDirect3DCubeTexture9*, D3DCUBEMAP_FACES, UINT);
typedef HRESULT (STDMETHODCALLTYPE* AddDirtyCubeFunction)(IDirect3DCubeTexture9*, D3DCUBEMAP_FACES, const RECT*);
typedef HRESULT (STDMETHODCALLTYPE* LockSurfaceFunction)(IDirect3DSurface9*, D3DLOCKED_RECT*, const RECT*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockSurfaceFunction)(IDirect3DSurface9*);
typedef HRESULT (STDMETHODCALLTYPE* GetSurfaceDCFunction)(IDirect3DSurface9*, HDC*);
typedef HRESULT (STDMETHODCALLTYPE* ReleaseSurfaceDCFunction)(IDirect3DSurface9*, HDC);
typedef HRESULT (STDMETHODCALLTYPE* LockVolumeFunction)(IDirect3DVolume9*, D3DLOCKED_BOX*, const D3DBOX*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockVolumeFunction)(IDirect3DVolume9*);
typedef HRESULT (STDMETHODCALLTYPE* LockBufferFunction)(IDirect3DResource9*, UINT, UINT, void**, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockBufferFunction)(IDirect3DResource9*);

CreateTextureFunction originalCreateTexture = nullptr;
CreateVolumeTextureFunction originalCreateVolumeTexture = nullptr;
CreateCubeTextureFunction originalCreateCubeTexture = nullptr;
CreateVertexBufferFunction originalCreateVertexBuffer = nullptr;
CreateIndexBufferFunction originalCreateIndexBuffer = nullptr;
GetTextureFunction originalGetTexture = nullptr;
DrawPrimitiveFunction originalDrawPrimitive = nullptr;
DrawIndexedPrimitiveFunction originalDrawIndexedPrimitive = nullptr;
DrawPrimitiveUPFunction originalDrawPrimitiveUP = nullptr;
DrawIndexedPrimitiveUPFunction originalDrawIndexedPrimitiveUP = nullptr;
DrawRectPatchFunction originalDrawRectPatch = nullptr;
DrawTriPatchFunction originalDrawTriPatch = nullptr;
GetStreamSourceFunction originalGetStreamSource = nullptr;
GetIndicesFunction originalGetIndices = nullptr;
LockCubeFunction originalLockCube = nullptr;
UnlockCubeFunction originalUnlockCube = nullptr;
AddDirtyCubeFunction originalAddDirtyCube = nullptr;
LockVolumeFunction originalLockVolume = nullptr;
UnlockVolumeFunction originalUnlockVolume = nullptr;

void requireResult(HRESULT result, const char* what) {
  if (FAILED(result)) {
    fatalError("Managed resources on Direct3D 9Ex: %s failed (0x%08lX)", what, static_cast<unsigned long>(result));
  }
}

// The functions down to updateWaiting are called with the lock held. Direct3D has a lock of its own, which it holds while it
// destroys an object; nothing here is ever called from inside it, or the two locks could wait for each other.
Pair* pairOfOwner(void* owner) {
  const auto found = pairsByOwner.find(owner);
  return found == pairsByOwner.end() ? nullptr : found->second.get();
}

void wait(Pair& pair) {
  if (!pair.isWaiting) {
    pair.isWaiting = true;
    waiting.push_back(&pair);
    InterlockedIncrement(&waitingCount);
  }
}

void stopWaiting(Pair& pair) {
  for (size_t index = 0; pair.isWaiting && index < waiting.size(); index++) {
    if (waiting[index] == &pair) {
      waiting[index] = waiting.back();
      waiting.pop_back();
      pair.isWaiting = false;
      InterlockedDecrement(&waitingCount);
    }
  }
}

// After the game's last reference: only ours is left.
void forget(Pair* pair) {
  const OwnCalls own;
  stopWaiting(*pair);
  IDirect3DResource9* const owner = pair->owner;
  IDirect3DResource9* const twin = pair->twin;
  (isBuffer(*pair) ? totals.buffers : totals.textures)--;
  pairsByTwin.erase(twin);
  pairsByOwner.erase(owner);
  // Where the device still has it bound it stays, as a managed one would, until something else is.
  twin->Release();
  owner->Release();
}

void keep(const Pair& made) {
  const PairsLocked locked;
  made.owner->AddRef();
  Pair* const pair = (pairsByOwner[made.owner] = std::make_unique<Pair>(made)).get();
  pairsByTwin[made.twin] = pair;
  (isBuffer(made) ? totals.buffers : totals.textures)++;
}

HRESULT createBufferTwin(const Pair& pair, IDirect3DResource9** twin) {
  const DWORD usage = pair.usage | D3DUSAGE_WRITEONLY | (pair.isDynamic ? D3DUSAGE_DYNAMIC : 0);
  if (pair.type == D3DRTYPE_VERTEXBUFFER) {
    return originalCreateVertexBuffer(pair.device, pair.bufferLength, usage, pair.vertexFormat, D3DPOOL_DEFAULT,
      reinterpret_cast<IDirect3DVertexBuffer9**>(twin), nullptr);
  }
  return originalCreateIndexBuffer(pair.device, pair.bufferLength, usage, pair.format, D3DPOOL_DEFAULT,
    reinterpret_cast<IDirect3DIndexBuffer9**>(twin), nullptr);
}

// A twin without the levels before pair.firstLevel; everything in the game's texture is due to be copied to it.
IDirect3DResource9* createTextureTwin(const Pair& pair) {
  if (pair.type == D3DRTYPE_TEXTURE) {
    IDirect3DTexture9* const owner = static_cast<IDirect3DTexture9*>(pair.owner);
    D3DSURFACE_DESC level = {};
    IDirect3DTexture9* twin = nullptr;
    requireResult(owner->GetLevelDesc(pair.firstLevel, &level), "GetLevelDesc");
    requireResult(originalCreateTexture(pair.device, level.Width, level.Height, owner->GetLevelCount() - pair.firstLevel, pair.usage,
      pair.format, D3DPOOL_DEFAULT, &twin, nullptr), "CreateTexture");
    requireResult(owner->AddDirtyRect(nullptr), "AddDirtyRect");
    return twin;
  }
  if (pair.type == D3DRTYPE_CUBETEXTURE) {
    IDirect3DCubeTexture9* const owner = static_cast<IDirect3DCubeTexture9*>(pair.owner);
    D3DSURFACE_DESC level = {};
    IDirect3DCubeTexture9* twin = nullptr;
    requireResult(owner->GetLevelDesc(pair.firstLevel, &level), "GetLevelDesc");
    requireResult(originalCreateCubeTexture(pair.device, level.Width, owner->GetLevelCount() - pair.firstLevel, pair.usage, pair.format,
      D3DPOOL_DEFAULT, &twin, nullptr), "CreateCubeTexture");
    for (int face = D3DCUBEMAP_FACE_POSITIVE_X; face <= D3DCUBEMAP_FACE_NEGATIVE_Z; face++) {
      requireResult(owner->AddDirtyRect(static_cast<D3DCUBEMAP_FACES>(face), nullptr), "AddDirtyRect");
    }
    return twin;
  }
  IDirect3DVolumeTexture9* const owner = static_cast<IDirect3DVolumeTexture9*>(pair.owner);
  D3DVOLUME_DESC level = {};
  IDirect3DVolumeTexture9* twin = nullptr;
  requireResult(owner->GetLevelDesc(pair.firstLevel, &level), "GetLevelDesc");
  requireResult(originalCreateVolumeTexture(pair.device, level.Width, level.Height, level.Depth, owner->GetLevelCount() - pair.firstLevel,
    pair.usage, pair.format, D3DPOOL_DEFAULT, &twin, nullptr), "CreateVolumeTexture");
  requireResult(owner->AddDirtyBox(nullptr), "AddDirtyBox");
  return twin;
}

void replaceTwin(Pair& pair) {
  const OwnCalls own;
  IDirect3DResource9* twin = nullptr;
  if (isBuffer(pair)) {
    pair.isDynamic = true;
    requireResult(createBufferTwin(pair, &twin), "A dynamic buffer");
  } else {
    twin = createTextureTwin(pair);
  }
  pairsByTwin.erase(pair.twin);
  pair.twin->Release();
  pair.twin = twin;
  pairsByTwin[twin] = &pair;
  pair.isReplacementDue = false;
  wait(pair);
}

template <typename Buffer>
void copyBuffer(const Pair& pair) {
  void* source = nullptr;
  void* target = nullptr;
  requireResult(static_cast<Buffer*>(pair.owner)->Lock(0, 0, &source, D3DLOCK_READONLY), "Lock of the game's buffer");
  requireResult(static_cast<Buffer*>(pair.twin)->Lock(0, 0, &target, pair.isDynamic ? D3DLOCK_DISCARD : 0), "Lock of a buffer's twin");
  memcpy(target, source, pair.bufferLength);
  static_cast<Buffer*>(pair.twin)->Unlock();
  static_cast<Buffer*>(pair.owner)->Unlock();
}

void update(Pair& pair) {
  if (!isBuffer(pair)) {
    requireResult(pair.device->UpdateTexture(static_cast<IDirect3DBaseTexture9*>(pair.owner),
      static_cast<IDirect3DBaseTexture9*>(pair.twin)), "UpdateTexture");
    totals.textureUpdates++;
    return;
  }
  // A buffer the game keeps writing to is better off dynamic: filling it anew does not wait for the graphics card.
  if (pair.wasBound && !pair.isDynamic) {
    pair.isReplacementDue = true;
    totals.bufferWaits++;
  }
  if (pair.type == D3DRTYPE_VERTEXBUFFER) {
    copyBuffer<IDirect3DVertexBuffer9>(pair);
  } else {
    copyBuffer<IDirect3DIndexBuffer9>(pair);
  }
  totals.bufferUpdates++;
  totals.bufferUpdateBytes += pair.bufferLength;
}

// Before a draw, what the game has written goes to the graphics card; what it still has locked waits for its unlock.
void updateWaiting() {
  if (waitingCount == 0) {
    return;
  }
  const PairsLocked locked;
  const OwnCalls own;
  size_t kept = 0;
  for (Pair* const pair : waiting) {
    if (pair->locks != 0) {
      waiting[kept++] = pair;
    } else {
      pair->isWaiting = false;
      update(*pair);
    }
  }
  waiting.resize(kept);
  InterlockedExchange(&waitingCount, static_cast<LONG>(kept));
}

void noteLock(void* owner, bool isWriting) {
  const PairsLocked locked;
  if (Pair* const pair = pairOfOwner(owner)) {
    pair->locks++;
    pair->isWrittenTo = pair->isWrittenTo || isWriting;
  }
}

void noteUnlock(void* owner) {
  const PairsLocked locked;
  Pair* const pair = pairOfOwner(owner);
  if (pair != nullptr && pair->locks != 0 && --pair->locks == 0 && pair->isWrittenTo) {
    pair->isWrittenTo = false;
    wait(*pair);
  }
}

void noteWritten(void* owner) {
  const PairsLocked locked;
  if (Pair* const pair = pairOfOwner(owner)) {
    wait(*pair);
  }
}

// The texture a surface or volume belongs to, for its address only; null for one of its own.
template <typename Part>
void* textureOf(Part* part) {
  const OwnCalls own;
  IDirect3DBaseTexture9* texture = nullptr;
  if (FAILED(part->GetContainer(__uuidof(IDirect3DBaseTexture9), reinterpret_cast<void**>(&texture)))) {
    return nullptr;
  }
  texture->Release();
  return texture;
}

// Direct3D makes the smaller levels of an AUTOGENMIPMAP texture itself, and the game sees the first alone.
UINT ownerLevels(UINT levels, DWORD usage) {
  return (usage & D3DUSAGE_AUTOGENMIPMAP) != 0 ? 1 : levels;
}

// The twin comes first: a format the graphics card does not have fails here as it would for a managed texture.
template <typename Texture, typename Create>
HRESULT createTexturePair(IDirect3DDevice9* device, D3DRESOURCETYPE type, DWORD usage, D3DFORMAT format, UINT levels, Texture** texture,
    const Create& create) {
  Texture* twin = nullptr;
  HRESULT result = create(levels, usage, D3DPOOL_DEFAULT, &twin);
  if (FAILED(result)) {
    return result;
  }
  const DWORD ownerUsage = 0;
  result = create(ownerLevels(levels, usage), ownerUsage, D3DPOOL_SYSTEMMEM, texture);
  if (FAILED(result)) {
    twin->Release();
    return result;
  }
  Pair pair;
  pair.owner = *texture;
  pair.twin = twin;
  pair.device = device;
  pair.type = type;
  pair.usage = usage;
  pair.format = format;
  keep(pair);
  return result;
}

HRESULT STDMETHODCALLTYPE createTextureDetour(IDirect3DDevice9* device, UINT width, UINT height, UINT levels, DWORD usage,
    D3DFORMAT format, D3DPOOL pool, IDirect3DTexture9** texture, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED || texture == nullptr) {
    return originalCreateTexture(device, width, height, levels, usage, format, pool, texture, sharedHandle);
  }
  return createTexturePair(device, D3DRTYPE_TEXTURE, usage, format, levels, texture,
    [&](UINT ownLevels, DWORD ownUsage, D3DPOOL ownPool, IDirect3DTexture9** made) {
      return originalCreateTexture(device, width, height, ownLevels, ownUsage, format, ownPool, made, nullptr);
    });
}

HRESULT STDMETHODCALLTYPE createCubeTextureDetour(IDirect3DDevice9* device, UINT edge, UINT levels, DWORD usage, D3DFORMAT format,
    D3DPOOL pool, IDirect3DCubeTexture9** texture, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED || texture == nullptr) {
    return originalCreateCubeTexture(device, edge, levels, usage, format, pool, texture, sharedHandle);
  }
  return createTexturePair(device, D3DRTYPE_CUBETEXTURE, usage, format, levels, texture,
    [&](UINT ownLevels, DWORD ownUsage, D3DPOOL ownPool, IDirect3DCubeTexture9** made) {
      return originalCreateCubeTexture(device, edge, ownLevels, ownUsage, format, ownPool, made, nullptr);
    });
}

HRESULT STDMETHODCALLTYPE createVolumeTextureDetour(IDirect3DDevice9* device, UINT width, UINT height, UINT depth, UINT levels,
    DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DVolumeTexture9** texture, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED || texture == nullptr) {
    return originalCreateVolumeTexture(device, width, height, depth, levels, usage, format, pool, texture, sharedHandle);
  }
  return createTexturePair(device, D3DRTYPE_VOLUMETEXTURE, usage, format, levels, texture,
    [&](UINT ownLevels, DWORD ownUsage, D3DPOOL ownPool, IDirect3DVolumeTexture9** made) {
      return originalCreateVolumeTexture(device, width, height, depth, ownLevels, ownUsage, format, ownPool, made, nullptr);
    });
}

HRESULT finishBufferPair(Pair& pair) {
  const HRESULT result = createBufferTwin(pair, &pair.twin);
  if (FAILED(result)) {
    pair.owner->Release();
    return result;
  }
  keep(pair);
  return result;
}

HRESULT STDMETHODCALLTYPE createVertexBufferDetour(IDirect3DDevice9* device, UINT length, DWORD usage, DWORD vertexFormat, D3DPOOL pool,
    IDirect3DVertexBuffer9** buffer, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED || buffer == nullptr) {
    return originalCreateVertexBuffer(device, length, usage, vertexFormat, pool, buffer, sharedHandle);
  }
  const DWORD ownerUsage = usage & D3DUSAGE_SOFTWAREPROCESSING;
  const HRESULT result = originalCreateVertexBuffer(device, length, ownerUsage, vertexFormat, D3DPOOL_SYSTEMMEM, buffer, nullptr);
  if (FAILED(result)) {
    return result;
  }
  Pair pair;
  pair.owner = *buffer;
  pair.device = device;
  pair.type = D3DRTYPE_VERTEXBUFFER;
  pair.usage = usage;
  pair.bufferLength = length;
  pair.vertexFormat = vertexFormat;
  return finishBufferPair(pair);
}

HRESULT STDMETHODCALLTYPE createIndexBufferDetour(IDirect3DDevice9* device, UINT length, DWORD usage, D3DFORMAT format, D3DPOOL pool,
    IDirect3DIndexBuffer9** buffer, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED || buffer == nullptr) {
    return originalCreateIndexBuffer(device, length, usage, format, pool, buffer, sharedHandle);
  }
  const DWORD ownerUsage = usage & D3DUSAGE_SOFTWAREPROCESSING;
  const HRESULT result = originalCreateIndexBuffer(device, length, ownerUsage, format, D3DPOOL_SYSTEMMEM, buffer, nullptr);
  if (FAILED(result)) {
    return result;
  }
  Pair pair;
  pair.owner = *buffer;
  pair.device = device;
  pair.type = D3DRTYPE_INDEXBUFFER;
  pair.usage = usage;
  pair.bufferLength = length;
  pair.format = format;
  return finishBufferPair(pair);
}

// The twin of what the game binds, or the object itself when it has none.
template <typename Resource>
Resource* toBind(Resource* resource) {
  if (resource == nullptr) {
    return nullptr;
  }
  const PairsLocked locked;
  Pair* const pair = pairOfOwner(resource);
  if (pair == nullptr) {
    return resource;
  }
  if (pair->isReplacementDue) {
    replaceTwin(*pair);
  }
  pair->wasBound = true;
  return static_cast<Resource*>(pair->twin);
}

// What the game bound, in place of the twin the device gives; the reference moves over with it.
template <typename Resource>
void giveOwner(Resource** resource) {
  if (resource == nullptr || *resource == nullptr) {
    return;
  }
  Resource* owner = nullptr;
  {
    const PairsLocked locked;
    const auto found = pairsByTwin.find(*resource);
    if (found == pairsByTwin.end()) {
      return;
    }
    owner = static_cast<Resource*>(found->second->owner);
    owner->AddRef();
  }
  (*resource)->Release();
  *resource = owner;
}

// With the device's lock and without it.
template <bool isLocking>
struct BindDetours {
  static inline SetTextureFunction originalSetTexture = nullptr;
  static inline SetStreamSourceFunction originalSetStreamSource = nullptr;
  static inline SetIndicesFunction originalSetIndices = nullptr;

  static HRESULT STDMETHODCALLTYPE setTexture(IDirect3DDevice9* device, DWORD stage, IDirect3DBaseTexture9* texture) {
    const HookedCall call;
    return originalSetTexture(device, stage, call.isTheGames() ? toBind(texture) : texture);
  }

  static HRESULT STDMETHODCALLTYPE setStreamSource(IDirect3DDevice9* device, UINT stream, IDirect3DVertexBuffer9* buffer, UINT offset,
      UINT stride) {
    const HookedCall call;
    return originalSetStreamSource(device, stream, call.isTheGames() ? toBind(buffer) : buffer, offset, stride);
  }

  static HRESULT STDMETHODCALLTYPE setIndices(IDirect3DDevice9* device, IDirect3DIndexBuffer9* buffer) {
    const HookedCall call;
    return originalSetIndices(device, call.isTheGames() ? toBind(buffer) : buffer);
  }

  static void install(IDirect3DDevice9* device) {
    const char* const names[] = { isLocking ? "IDirect3DDevice9::SetTexture (locking)" : "IDirect3DDevice9::SetTexture",
      isLocking ? "IDirect3DDevice9::SetStreamSource (locking)" : "IDirect3DDevice9::SetStreamSource",
      isLocking ? "IDirect3DDevice9::SetIndices (locking)" : "IDirect3DDevice9::SetIndices" };
    hookMethod(names[0], device, deviceSetTextureSlot, &setTexture, &originalSetTexture);
    hookMethod(names[1], device, deviceSetStreamSourceSlot, &setStreamSource, &originalSetStreamSource);
    hookMethod(names[2], device, deviceSetIndicesSlot, &setIndices, &originalSetIndices);
  }
};

HRESULT STDMETHODCALLTYPE getTextureDetour(IDirect3DDevice9* device, DWORD stage, IDirect3DBaseTexture9** texture) {
  const HRESULT result = originalGetTexture(device, stage, texture);
  if (SUCCEEDED(result)) {
    giveOwner(texture);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE getStreamSourceDetour(IDirect3DDevice9* device, UINT stream, IDirect3DVertexBuffer9** buffer, UINT* offset,
    UINT* stride) {
  const HRESULT result = originalGetStreamSource(device, stream, buffer, offset, stride);
  if (SUCCEEDED(result)) {
    giveOwner(buffer);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE getIndicesDetour(IDirect3DDevice9* device, IDirect3DIndexBuffer9** buffer) {
  const HRESULT result = originalGetIndices(device, buffer);
  if (SUCCEEDED(result)) {
    giveOwner(buffer);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE drawPrimitiveDetour(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, UINT start, UINT count) {
  updateWaiting();
  return originalDrawPrimitive(device, type, start, count);
}

HRESULT STDMETHODCALLTYPE drawIndexedPrimitiveDetour(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, INT base, UINT least,
    UINT vertexCount, UINT start, UINT count) {
  updateWaiting();
  return originalDrawIndexedPrimitive(device, type, base, least, vertexCount, start, count);
}

HRESULT STDMETHODCALLTYPE drawPrimitiveUPDetour(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, UINT count, const void* vertices,
    UINT stride) {
  updateWaiting();
  return originalDrawPrimitiveUP(device, type, count, vertices, stride);
}

HRESULT STDMETHODCALLTYPE drawIndexedPrimitiveUPDetour(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, UINT least, UINT vertexCount,
    UINT count, const void* indices, D3DFORMAT format, const void* vertices, UINT stride) {
  updateWaiting();
  return originalDrawIndexedPrimitiveUP(device, type, least, vertexCount, count, indices, format, vertices, stride);
}

HRESULT STDMETHODCALLTYPE drawRectPatchDetour(IDirect3DDevice9* device, UINT handle, const float* segments,
    const D3DRECTPATCH_INFO* patch) {
  updateWaiting();
  return originalDrawRectPatch(device, handle, segments, patch);
}

HRESULT STDMETHODCALLTYPE drawTriPatchDetour(IDirect3DDevice9* device, UINT handle, const float* segments,
    const D3DTRIPATCH_INFO* patch) {
  updateWaiting();
  return originalDrawTriPatch(device, handle, segments, patch);
}

HRESULT STDMETHODCALLTYPE lockCubeDetour(IDirect3DCubeTexture9* texture, D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT* locked,
    const RECT* part, DWORD flags) {
  const HookedCall call;
  const HRESULT result = originalLockCube(texture, face, level, locked, part, flags);
  if (SUCCEEDED(result) && call.isTheGames()) {
    noteLock(texture, (flags & D3DLOCK_READONLY) == 0);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE unlockCubeDetour(IDirect3DCubeTexture9* texture, D3DCUBEMAP_FACES face, UINT level) {
  const HookedCall call;
  const HRESULT result = originalUnlockCube(texture, face, level);
  if (SUCCEEDED(result) && call.isTheGames()) {
    noteUnlock(texture);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE addDirtyCubeDetour(IDirect3DCubeTexture9* texture, D3DCUBEMAP_FACES face, const RECT* part) {
  const HookedCall call;
  const HRESULT result = originalAddDirtyCube(texture, face, part);
  if (SUCCEEDED(result) && call.isTheGames()) {
    noteWritten(texture);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE lockVolumeDetour(IDirect3DVolume9* volume, D3DLOCKED_BOX* locked, const D3DBOX* part, DWORD flags) {
  const HookedCall call;
  const HRESULT result = originalLockVolume(volume, locked, part, flags);
  if (SUCCEEDED(result) && call.isTheGames()) {
    noteLock(textureOf(volume), (flags & D3DLOCK_READONLY) == 0);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE unlockVolumeDetour(IDirect3DVolume9* volume) {
  const HookedCall call;
  const HRESULT result = originalUnlockVolume(volume);
  if (SUCCEEDED(result) && call.isTheGames()) {
    noteUnlock(textureOf(volume));
  }
  return result;
}

// Classes that have the same method each have their own code for it, or share it; then the first detour serves all of them,
// as each only looks at the object it is called on.
template <D3DRESOURCETYPE kind>
struct ReleaseDetour {
  static inline ReleaseFunction originalRelease = nullptr;

  static ULONG STDMETHODCALLTYPE release(IUnknown* object) {
    const ULONG left = originalRelease(object);
    return isOwnCall || left == 0 ? left : leftToTheGame(object, left);
  }

  // A texture's surfaces and volumes count their references on the texture.
  static ULONG STDMETHODCALLTYPE releasePart(IUnknown* part) {
    if (isOwnCall) {
      return originalRelease(part);
    }
    void* const texture = kind == D3DRTYPE_VOLUME ? textureOf(static_cast<IDirect3DVolume9*>(part)) : textureOf(static_cast<IDirect3DSurface9*>(part));
    const ULONG left = originalRelease(part);
    return texture == nullptr || left == 0 ? left : leftToTheGame(texture, left);
  }

private:
  static ULONG leftToTheGame(void* owner, ULONG left) {
    const PairsLocked locked;
    Pair* const pair = pairOfOwner(owner);
    if (pair == nullptr) {
      return left;
    }
    if (left == 1) {
      forget(pair);
    }
    return left - 1;
  }
};

template <D3DRESOURCETYPE kind>
struct DetailDetours {
  static inline SetLODFunction originalSetLOD = nullptr;
  static inline GetLODFunction originalGetLOD = nullptr;

  static DWORD STDMETHODCALLTYPE setLOD(IDirect3DBaseTexture9* texture, DWORD level) {
    const PairsLocked locked;
    Pair* const pair = pairOfOwner(texture);
    if (pair == nullptr) {
      return originalSetLOD(texture, level);
    }
    const DWORD before = pair->firstLevel;
    const DWORD last = texture->GetLevelCount() - 1;
    pair->firstLevel = level < last ? level : last;
    pair->isReplacementDue = pair->isReplacementDue || pair->firstLevel != before;
    return before;
  }

  static DWORD STDMETHODCALLTYPE getLOD(IDirect3DBaseTexture9* texture) {
    const PairsLocked locked;
    const Pair* const pair = pairOfOwner(texture);
    return pair == nullptr ? originalGetLOD(texture) : pair->firstLevel;
  }

  static void install(IDirect3DBaseTexture9* texture, const char* setName, const char* getName) {
    hookMethod(setName, texture, textureSetLODSlot, &setLOD, &originalSetLOD);
    hookMethod(getName, texture, textureGetLODSlot, &getLOD, &originalGetLOD);
  }
};

template <D3DRESOURCETYPE kind>
struct LevelDetours {
  static inline LockLevelFunction originalLock = nullptr;
  static inline UnlockLevelFunction originalUnlock = nullptr;
  static inline AddDirtyFunction originalAddDirty = nullptr;

  static HRESULT STDMETHODCALLTYPE lock(IDirect3DBaseTexture9* texture, UINT level, void* locked, const void* part, DWORD flags) {
    const HookedCall call;
    const HRESULT result = originalLock(texture, level, locked, part, flags);
    if (SUCCEEDED(result) && call.isTheGames()) {
      noteLock(texture, (flags & D3DLOCK_READONLY) == 0);
    }
    return result;
  }

  static HRESULT STDMETHODCALLTYPE unlock(IDirect3DBaseTexture9* texture, UINT level) {
    const HookedCall call;
    const HRESULT result = originalUnlock(texture, level);
    if (SUCCEEDED(result) && call.isTheGames()) {
      noteUnlock(texture);
    }
    return result;
  }

  static HRESULT STDMETHODCALLTYPE addDirty(IDirect3DBaseTexture9* texture, const void* part) {
    const HookedCall call;
    const HRESULT result = originalAddDirty(texture, part);
    if (SUCCEEDED(result) && call.isTheGames()) {
      noteWritten(texture);
    }
    return result;
  }

  static void install(IDirect3DBaseTexture9* texture, const char* lockName, const char* unlockName, const char* addDirtyName) {
    hookMethod(lockName, texture, textureLockSlot, &lock, &originalLock);
    hookMethod(unlockName, texture, textureUnlockSlot, &unlock, &originalUnlock);
    hookMethod(addDirtyName, texture, textureAddDirtySlot, &addDirty, &originalAddDirty);
  }
};

// The surfaces of a flat texture and those of a cube texture.
template <D3DRESOURCETYPE kind>
struct SurfaceDetours {
  static inline LockSurfaceFunction originalLock = nullptr;
  static inline UnlockSurfaceFunction originalUnlock = nullptr;
  static inline GetSurfaceDCFunction originalGetDC = nullptr;
  static inline ReleaseSurfaceDCFunction originalReleaseDC = nullptr;

  static HRESULT STDMETHODCALLTYPE lock(IDirect3DSurface9* surface, D3DLOCKED_RECT* locked, const RECT* part, DWORD flags) {
    const HookedCall call;
    const HRESULT result = originalLock(surface, locked, part, flags);
    if (SUCCEEDED(result) && call.isTheGames()) {
      noteLock(textureOf(surface), (flags & D3DLOCK_READONLY) == 0);
    }
    return result;
  }

  static HRESULT STDMETHODCALLTYPE unlock(IDirect3DSurface9* surface) {
    const HookedCall call;
    const HRESULT result = originalUnlock(surface);
    if (SUCCEEDED(result) && call.isTheGames()) {
      noteUnlock(textureOf(surface));
    }
    return result;
  }

  static HRESULT STDMETHODCALLTYPE getDC(IDirect3DSurface9* surface, HDC* context) {
    const HookedCall call;
    const HRESULT result = originalGetDC(surface, context);
    if (SUCCEEDED(result) && call.isTheGames()) {
      noteLock(textureOf(surface), true);
    }
    return result;
  }

  static HRESULT STDMETHODCALLTYPE releaseDC(IDirect3DSurface9* surface, HDC context) {
    const HookedCall call;
    const HRESULT result = originalReleaseDC(surface, context);
    if (SUCCEEDED(result) && call.isTheGames()) {
      noteUnlock(textureOf(surface));
    }
    return result;
  }

  static void install(IDirect3DSurface9* surface, const char* releaseName, const char* lockName, const char* unlockName, const char* getDCName,
      const char* releaseDCName) {
    hookMethod(releaseName, surface, releaseSlot, &ReleaseDetour<kind>::releasePart, &ReleaseDetour<kind>::originalRelease);
    hookMethod(lockName, surface, surfaceLockSlot, &lock, &originalLock);
    hookMethod(unlockName, surface, surfaceUnlockSlot, &unlock, &originalUnlock);
    hookMethod(getDCName, surface, surfaceGetDCSlot, &getDC, &originalGetDC);
    hookMethod(releaseDCName, surface, surfaceReleaseDCSlot, &releaseDC, &originalReleaseDC);
  }
};
// The kinds of the two; a texture's own kind is taken by the texture itself.
const D3DRESOURCETYPE flatSurface = D3DRTYPE_SURFACE;
const D3DRESOURCETYPE cubeSurface = static_cast<D3DRESOURCETYPE>(D3DRTYPE_FORCE_DWORD);

template <D3DRESOURCETYPE kind, bool isLocking>
struct BufferDetours {
  static inline LockBufferFunction originalLock = nullptr;
  static inline UnlockBufferFunction originalUnlock = nullptr;

  static HRESULT STDMETHODCALLTYPE lock(IDirect3DResource9* buffer, UINT offset, UINT size, void** data, DWORD flags) {
    const HookedCall call;
    const HRESULT result = originalLock(buffer, offset, size, data, flags);
    if (SUCCEEDED(result) && call.isTheGames()) {
      noteLock(buffer, (flags & D3DLOCK_READONLY) == 0);
    }
    return result;
  }

  static HRESULT STDMETHODCALLTYPE unlock(IDirect3DResource9* buffer) {
    const HookedCall call;
    const HRESULT result = originalUnlock(buffer);
    if (SUCCEEDED(result) && call.isTheGames()) {
      noteUnlock(buffer);
    }
    return result;
  }

  static void install(IDirect3DResource9* buffer, const char* lockName, const char* unlockName) {
    hookMethod(lockName, buffer, bufferLockSlot, &lock, &originalLock);
    hookMethod(unlockName, buffer, bufferUnlockSlot, &unlock, &originalUnlock);
  }
};

void installResourceHooks(IDirect3DDevice9* device) {
  const UINT size = 4;
  const UINT bytes = 64;
  IDirect3DTexture9* texture = nullptr;
  IDirect3DCubeTexture9* cube = nullptr;
  IDirect3DVolumeTexture9* volumes = nullptr;
  IDirect3DSurface9* surface = nullptr;
  IDirect3DSurface9* face = nullptr;
  IDirect3DVolume9* volume = nullptr;
  IDirect3DVertexBuffer9* vertices = nullptr;
  IDirect3DIndexBuffer9* indices = nullptr;
  requireResult(device->CreateTexture(size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &texture, nullptr), "A sample texture");
  requireResult(device->CreateCubeTexture(size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &cube, nullptr), "A sample cube texture");
  requireResult(device->CreateVolumeTexture(size, size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &volumes, nullptr),
    "A sample volume texture");
  requireResult(texture->GetSurfaceLevel(0, &surface), "A sample surface");
  requireResult(cube->GetCubeMapSurface(D3DCUBEMAP_FACE_POSITIVE_X, 0, &face), "A sample cube surface");
  requireResult(volumes->GetVolumeLevel(0, &volume), "A sample volume");
  requireResult(device->CreateVertexBuffer(bytes, 0, 0, D3DPOOL_SYSTEMMEM, &vertices, nullptr), "A sample vertex buffer");
  requireResult(device->CreateIndexBuffer(bytes, 0, D3DFMT_INDEX16, D3DPOOL_SYSTEMMEM, &indices, nullptr), "A sample index buffer");

  hookMethod("IDirect3DTexture9::Release", texture, releaseSlot, &ReleaseDetour<D3DRTYPE_TEXTURE>::release,
    &ReleaseDetour<D3DRTYPE_TEXTURE>::originalRelease);
  hookMethod("IDirect3DCubeTexture9::Release", cube, releaseSlot, &ReleaseDetour<D3DRTYPE_CUBETEXTURE>::release,
    &ReleaseDetour<D3DRTYPE_CUBETEXTURE>::originalRelease);
  hookMethod("IDirect3DVolumeTexture9::Release", volumes, releaseSlot, &ReleaseDetour<D3DRTYPE_VOLUMETEXTURE>::release,
    &ReleaseDetour<D3DRTYPE_VOLUMETEXTURE>::originalRelease);
  hookMethod("IDirect3DVertexBuffer9::Release", vertices, releaseSlot, &ReleaseDetour<D3DRTYPE_VERTEXBUFFER>::release,
    &ReleaseDetour<D3DRTYPE_VERTEXBUFFER>::originalRelease);
  hookMethod("IDirect3DIndexBuffer9::Release", indices, releaseSlot, &ReleaseDetour<D3DRTYPE_INDEXBUFFER>::release,
    &ReleaseDetour<D3DRTYPE_INDEXBUFFER>::originalRelease);
  hookMethod("IDirect3DVolume9::Release", volume, releaseSlot, &ReleaseDetour<D3DRTYPE_VOLUME>::releasePart,
    &ReleaseDetour<D3DRTYPE_VOLUME>::originalRelease);
  DetailDetours<D3DRTYPE_TEXTURE>::install(texture, "IDirect3DTexture9::SetLOD", "IDirect3DTexture9::GetLOD");
  DetailDetours<D3DRTYPE_CUBETEXTURE>::install(cube, "IDirect3DCubeTexture9::SetLOD", "IDirect3DCubeTexture9::GetLOD");
  DetailDetours<D3DRTYPE_VOLUMETEXTURE>::install(volumes, "IDirect3DVolumeTexture9::SetLOD", "IDirect3DVolumeTexture9::GetLOD");
  LevelDetours<D3DRTYPE_TEXTURE>::install(texture, "IDirect3DTexture9::LockRect", "IDirect3DTexture9::UnlockRect",
    "IDirect3DTexture9::AddDirtyRect");
  LevelDetours<D3DRTYPE_VOLUMETEXTURE>::install(volumes, "IDirect3DVolumeTexture9::LockBox", "IDirect3DVolumeTexture9::UnlockBox",
    "IDirect3DVolumeTexture9::AddDirtyBox");
  hookMethod("IDirect3DCubeTexture9::LockRect", cube, textureLockSlot, &lockCubeDetour, &originalLockCube);
  hookMethod("IDirect3DCubeTexture9::UnlockRect", cube, textureUnlockSlot, &unlockCubeDetour, &originalUnlockCube);
  hookMethod("IDirect3DCubeTexture9::AddDirtyRect", cube, textureAddDirtySlot, &addDirtyCubeDetour, &originalAddDirtyCube);
  SurfaceDetours<flatSurface>::install(surface, "IDirect3DSurface9::Release", "IDirect3DSurface9::LockRect", "IDirect3DSurface9::UnlockRect",
    "IDirect3DSurface9::GetDC", "IDirect3DSurface9::ReleaseDC");
  SurfaceDetours<cubeSurface>::install(face, "Cube IDirect3DSurface9::Release", "Cube IDirect3DSurface9::LockRect",
    "Cube IDirect3DSurface9::UnlockRect", "Cube IDirect3DSurface9::GetDC", "Cube IDirect3DSurface9::ReleaseDC");
  hookMethod("IDirect3DVolume9::LockBox", volume, volumeLockSlot, &lockVolumeDetour, &originalLockVolume);
  hookMethod("IDirect3DVolume9::UnlockBox", volume, volumeUnlockSlot, &unlockVolumeDetour, &originalUnlockVolume);
  BufferDetours<D3DRTYPE_VERTEXBUFFER, false>::install(vertices, "IDirect3DVertexBuffer9::Lock", "IDirect3DVertexBuffer9::Unlock");
  BufferDetours<D3DRTYPE_INDEXBUFFER, false>::install(indices, "IDirect3DIndexBuffer9::Lock", "IDirect3DIndexBuffer9::Unlock");

  indices->Release();
  vertices->Release();
  volume->Release();
  face->Release();
  surface->Release();
  volumes->Release();
  cube->Release();
  texture->Release();
}

void installLockingHooks(IDirect3DDevice9* device) {
  const UINT bytes = 64;
  IDirect3DVertexBuffer9* vertices = nullptr;
  IDirect3DIndexBuffer9* indices = nullptr;
  requireResult(device->CreateVertexBuffer(bytes, 0, 0, D3DPOOL_SYSTEMMEM, &vertices, nullptr), "A sample vertex buffer");
  requireResult(device->CreateIndexBuffer(bytes, 0, D3DFMT_INDEX16, D3DPOOL_SYSTEMMEM, &indices, nullptr), "A sample index buffer");
  BufferDetours<D3DRTYPE_VERTEXBUFFER, true>::install(vertices, "IDirect3DVertexBuffer9::Lock (locking)",
    "IDirect3DVertexBuffer9::Unlock (locking)");
  BufferDetours<D3DRTYPE_INDEXBUFFER, true>::install(indices, "IDirect3DIndexBuffer9::Lock (locking)",
    "IDirect3DIndexBuffer9::Unlock (locking)");
  indices->Release();
  vertices->Release();
  BindDetours<true>::install(device);
}

}

void installManagedResources(IDirect3DDevice9* device, IDirect3DDevice9* multithreadedDevice) {
  installResourceHooks(device);
  installLockingHooks(multithreadedDevice);
  BindDetours<false>::install(device);
  hookMethod("IDirect3DDevice9::CreateTexture", device, deviceCreateTextureSlot, &createTextureDetour, &originalCreateTexture);
  hookMethod("IDirect3DDevice9::CreateVolumeTexture", device, deviceCreateVolumeTextureSlot, &createVolumeTextureDetour,
    &originalCreateVolumeTexture);
  hookMethod("IDirect3DDevice9::CreateCubeTexture", device, deviceCreateCubeTextureSlot, &createCubeTextureDetour,
    &originalCreateCubeTexture);
  hookMethod("IDirect3DDevice9::CreateVertexBuffer", device, deviceCreateVertexBufferSlot, &createVertexBufferDetour,
    &originalCreateVertexBuffer);
  hookMethod("IDirect3DDevice9::CreateIndexBuffer", device, deviceCreateIndexBufferSlot, &createIndexBufferDetour,
    &originalCreateIndexBuffer);
  hookMethod("IDirect3DDevice9::GetTexture", device, deviceGetTextureSlot, &getTextureDetour, &originalGetTexture);
  hookMethod("IDirect3DDevice9::GetStreamSource", device, deviceGetStreamSourceSlot, &getStreamSourceDetour, &originalGetStreamSource);
  hookMethod("IDirect3DDevice9::GetIndices", device, deviceGetIndicesSlot, &getIndicesDetour, &originalGetIndices);
  hookMethod("IDirect3DDevice9::DrawPrimitive", device, deviceDrawPrimitiveSlot, &drawPrimitiveDetour, &originalDrawPrimitive);
  hookMethod("IDirect3DDevice9::DrawIndexedPrimitive", device, deviceDrawIndexedPrimitiveSlot, &drawIndexedPrimitiveDetour,
    &originalDrawIndexedPrimitive);
  hookMethod("IDirect3DDevice9::DrawPrimitiveUP", device, deviceDrawPrimitiveUPSlot, &drawPrimitiveUPDetour, &originalDrawPrimitiveUP);
  hookMethod("IDirect3DDevice9::DrawIndexedPrimitiveUP", device, deviceDrawIndexedPrimitiveUPSlot, &drawIndexedPrimitiveUPDetour,
    &originalDrawIndexedPrimitiveUP);
  hookMethod("IDirect3DDevice9::DrawRectPatch", device, deviceDrawRectPatchSlot, &drawRectPatchDetour, &originalDrawRectPatch);
  hookMethod("IDirect3DDevice9::DrawTriPatch", device, deviceDrawTriPatchSlot, &drawTriPatchDetour, &originalDrawTriPatch);
}

ManagedTotals managedTotals() {
  const PairsLocked locked;
  return totals;
}
