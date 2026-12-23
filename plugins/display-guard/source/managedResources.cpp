#include "managedResources.h"

#include "fatalError.h"
#include "methodTable.h"
#include "sessionLog.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <list>
#include <memory>
#include <vector>

namespace {

const size_t deviceCreateTextureSlot = 23;
const size_t deviceCreateVolumeTextureSlot = 24;
const size_t deviceCreateCubeTextureSlot = 25;
const size_t deviceCreateVertexBufferSlot = 26;
const size_t deviceCreateIndexBufferSlot = 27;
const size_t deviceSetStreamSourceSlot = 100;
const size_t deviceSetIndicesSlot = 104;
// The same slots in the tables of flat, cube and volume textures.
const size_t textureSetLODSlot = 11;
const size_t textureGetLODSlot = 12;
const size_t textureGetLevelDescriptionSlot = 17;
const size_t textureLockSlot = 19;
const size_t textureUnlockSlot = 20;
const size_t textureAddDirtySlot = 21;
const size_t surfaceGetDescriptionSlot = 12;
const size_t surfaceLockSlot = 13;
const size_t surfaceUnlockSlot = 14;
const size_t surfaceGetDCSlot = 15;
const size_t surfaceReleaseDCSlot = 16;
const size_t volumeGetDescriptionSlot = 8;
const size_t volumeLockSlot = 9;
const size_t volumeUnlockSlot = 10;
const size_t bufferLockSlot = 11;
const size_t bufferUnlockSlot = 12;
const size_t bufferGetDescriptionSlot = 13;

const UINT cubeFaces = 6;

// Under this key a managed resource holds its Contents, and lets them go when it ends.
const GUID contentsKey = { 0x4c1b4c0e, 0x6e9b, 0x4d0b, { 0x9d, 0x5c, 0x6e, 0x2f, 0x0c, 0x8a, 0x7b, 0x31 } };

std::atomic<long> textureCount = 0;
std::atomic<long> bufferCount = 0;
std::atomic<long long> copyBytes = 0;
std::atomic<long long> uploadCount = 0;
std::atomic<long long> uploadedBytes = 0;
// Buffers with a copy that the game has not bound yet.
std::atomic<long> unboundBuffers = 0;
// Set while this file calls Direct3D on a resource of the game's, whose hooks then stand aside.
thread_local bool isOwnCall = false;

class OwnCalls {
public:
  OwnCalls() : wasOwnCall(isOwnCall) {
    isOwnCall = true;
  }
  ~OwnCalls() {
    isOwnCall = wasOwnCall;
  }
  OwnCalls(const OwnCalls&) = delete;
  OwnCalls& operator=(const OwnCalls&) = delete;

private:
  const bool wasOwnCall;
};

void requireResult(HRESULT result, const char* what) {
  if (FAILED(result)) {
    fatalError("Managed resources on Direct3D 9Ex: %s failed (0x%08lX)", what, static_cast<unsigned long>(result));
  }
}

// How a format lays its pixels out: in blocks of so many pixels and bytes.
struct PixelLayout {
  UINT blockWidth;
  UINT blockHeight;
  UINT blockBytes;
};

PixelLayout layoutOf(D3DFORMAT format) {
  switch (static_cast<DWORD>(format)) {
    case D3DFMT_A8:
    case D3DFMT_L8:
    case D3DFMT_P8:
    case D3DFMT_A4L4:
    case D3DFMT_R3G3B2:
      return { 1, 1, 1 };
    case D3DFMT_R5G6B5:
    case D3DFMT_X1R5G5B5:
    case D3DFMT_A1R5G5B5:
    case D3DFMT_A4R4G4B4:
    case D3DFMT_X4R4G4B4:
    case D3DFMT_A8R3G3B2:
    case D3DFMT_A8P8:
    case D3DFMT_A8L8:
    case D3DFMT_L16:
    case D3DFMT_V8U8:
    case D3DFMT_L6V5U5:
    case D3DFMT_R16F:
    case D3DFMT_CxV8U8:
      return { 1, 1, 2 };
    case D3DFMT_R8G8B8:
      return { 1, 1, 3 };
    case D3DFMT_A8R8G8B8:
    case D3DFMT_X8R8G8B8:
    case D3DFMT_A8B8G8R8:
    case D3DFMT_X8B8G8R8:
    case D3DFMT_A2R10G10B10:
    case D3DFMT_A2B10G10R10:
    case D3DFMT_G16R16:
    case D3DFMT_G16R16F:
    case D3DFMT_R32F:
    case D3DFMT_X8L8V8U8:
    case D3DFMT_Q8W8V8U8:
    case D3DFMT_V16U16:
    case D3DFMT_A2W10V10U10:
      return { 1, 1, 4 };
    case D3DFMT_A16B16G16R16:
    case D3DFMT_A16B16G16R16F:
    case D3DFMT_Q16W16V16U16:
    case D3DFMT_G32R32F:
      return { 1, 1, 8 };
    case D3DFMT_A32B32G32R32F:
      return { 1, 1, 16 };
    case D3DFMT_UYVY:
    case D3DFMT_YUY2:
    case D3DFMT_R8G8_B8G8:
    case D3DFMT_G8R8_G8B8:
      return { 2, 1, 4 };
    case D3DFMT_DXT1:
    case MAKEFOURCC('A', 'T', 'I', '1'):
      return { 4, 4, 8 };
    case D3DFMT_DXT2:
    case D3DFMT_DXT3:
    case D3DFMT_DXT4:
    case D3DFMT_DXT5:
    case MAKEFOURCC('A', 'T', 'I', '2'):
      return { 4, 4, 16 };
    default:
      fatalError("The game has a managed texture of a format display-guard's presentation=flip does not know (%lu). Set "
        "presentation=copy in display-guard.cfg.", static_cast<unsigned long>(format));
  }
}

// One level of a texture, of one face of a cube texture, or a buffer: its bytes and what the game has locked of them.
struct Part {
  UINT width = 0;
  UINT height = 1;
  UINT depth = 1;
  UINT rowBytes = 0;
  UINT sliceBytes = 0;
  UINT byteCount = 0;
  std::unique_ptr<BYTE[]> bytes;
  unsigned locks = 0;
  // What to hand over at the last unlock.
  D3DBOX written = {};
  bool isWritten = false;
  // What the game draws into with GDI, between GetDC and ReleaseDC.
  IDirect3DSurface9* drawing = nullptr;
};

D3DBOX allOf(const Part& part) {
  return { 0, 0, part.width, part.height, 0, part.depth };
}

class Contents final : public IUnknown {
public:
  explicit Contents(bool isOfBuffer) : isBuffer(isOfBuffer) {
    (isBuffer ? bufferCount : textureCount)++;
  }
  ~Contents() {
    for (const Part& part : parts) {
      if (part.bytes != nullptr) {
        copyBytes -= part.byteCount;
      }
    }
    if (isUnbound) {
      unboundBuffers--;
    }
    (isBuffer ? bufferCount : textureCount)--;
  }
  Contents(const Contents&) = delete;
  Contents& operator=(const Contents&) = delete;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** object) override {
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(InterlockedIncrement(&references));
  }
  // Direct3D calls the last one inside its own lock as the resource ends, so nothing here takes another or calls it.
  ULONG STDMETHODCALLTYPE Release() override {
    const LONG left = InterlockedDecrement(&references);
    if (left == 0) {
      delete this;
    }
    return static_cast<ULONG>(left);
  }

  const bool isBuffer;
  D3DFORMAT format = D3DFMT_UNKNOWN;
  PixelLayout layout = { 1, 1, 1 };
  bool makesOwnLevels = false;
  // Levels of the first face, then those of the next.
  UINT levelCount = 1;
  // None for a buffer the game only writes to, which it locks itself.
  std::vector<Part> parts;
  DWORD detail = 0;
  // A buffer's contents wait until the game first binds it: some load a place's meshes into their buffers one lock at a
  // time, thousands of them.
  bool isUnbound = false;

private:
  LONG references = 1;
};

// The memory comes when the game first locks a part; many it never does.
BYTE* bytesOf(Part& part) {
  if (part.bytes == nullptr) {
    part.bytes = std::make_unique<BYTE[]>(part.byteCount);
    copyBytes += part.byteCount;
  }
  return part.bytes.get();
}

// Of a resource, for as long as this lives; none for one that is not managed.
class HeldContents {
public:
  explicit HeldContents(IDirect3DResource9* resource) {
    DWORD size = sizeof(contents);
    if (resource == nullptr || isOwnCall || FAILED(resource->GetPrivateData(contentsKey, &contents, &size))) {
      contents = nullptr;
    }
  }
  ~HeldContents() {
    if (contents != nullptr) {
      contents->Release();
    }
  }
  HeldContents(const HeldContents&) = delete;
  HeldContents& operator=(const HeldContents&) = delete;
  explicit operator bool() const {
    return contents != nullptr;
  }
  Contents* operator->() const {
    return contents;
  }
  Contents& operator*() const {
    return *contents;
  }

private:
  Contents* contents = nullptr;
};

void attach(IDirect3DResource9* resource, Contents* contents) {
  requireResult(resource->SetPrivateData(contentsKey, contents, sizeof(IUnknown*), D3DSPD_IUNKNOWN), "SetPrivateData");
  contents->Release();
}

HRESULT lockPart(Contents& contents, UINT index, const D3DBOX* box, DWORD flags, D3DLOCKED_BOX* locked) {
  if (index >= contents.parts.size() || locked == nullptr) {
    return D3DERR_INVALIDCALL;
  }
  Part& part = contents.parts[index];
  const D3DBOX asked = box != nullptr ? *box : allOf(part);
  if (part.drawing != nullptr || asked.Left >= asked.Right || asked.Top >= asked.Bottom || asked.Front >= asked.Back ||
      asked.Right > part.width || asked.Bottom > part.height || asked.Back > part.depth) {
    return D3DERR_INVALIDCALL;
  }
  const PixelLayout& layout = contents.layout;
  locked->pBits = bytesOf(part) + static_cast<size_t>(asked.Front) * part.sliceBytes +
    static_cast<size_t>(asked.Top / layout.blockHeight) * part.rowBytes + static_cast<size_t>(asked.Left / layout.blockWidth) * layout.blockBytes;
  locked->RowPitch = static_cast<INT>(part.rowBytes);
  locked->SlicePitch = static_cast<INT>(part.sliceBytes);
  part.locks++;
  if ((flags & (D3DLOCK_READONLY | D3DLOCK_NO_DIRTY_UPDATE)) == 0) {
    const D3DBOX& before = part.written;
    part.written = !part.isWritten ? asked : D3DBOX{ std::min(before.Left, asked.Left), std::min(before.Top, asked.Top),
      std::max(before.Right, asked.Right), std::max(before.Bottom, asked.Bottom), std::min(before.Front, asked.Front),
      std::max(before.Back, asked.Back) };
    part.isWritten = true;
  }
  return D3D_OK;
}

// True when that was the last lock and the game has written something, which written then says.
bool unlockPart(Contents& contents, UINT index, D3DBOX* written) {
  if (index >= contents.parts.size() || contents.parts[index].locks == 0) {
    return false;
  }
  Part& part = contents.parts[index];
  part.locks--;
  if (part.locks != 0 || !part.isWritten) {
    return false;
  }
  *written = part.written;
  part.isWritten = false;
  return true;
}

// box is in whole blocks, and target the place of its first.
void copyRows(const Contents& contents, const Part& part, const D3DBOX& box, const D3DLOCKED_BOX& target) {
  const PixelLayout& layout = contents.layout;
  const UINT firstRow = box.Top / layout.blockHeight;
  const UINT rows = (box.Bottom + layout.blockHeight - 1) / layout.blockHeight - firstRow;
  const size_t left = static_cast<size_t>(box.Left / layout.blockWidth) * layout.blockBytes;
  const size_t width = static_cast<size_t>((box.Right + layout.blockWidth - 1) / layout.blockWidth) * layout.blockBytes - left;
  for (UINT slice = 0; slice < box.Back - box.Front; slice++) {
    const BYTE* source = part.bytes.get() + static_cast<size_t>(box.Front + slice) * part.sliceBytes +
      static_cast<size_t>(firstRow) * part.rowBytes + left;
    BYTE* destination = static_cast<BYTE*>(target.pBits) + static_cast<ptrdiff_t>(slice) * target.SlicePitch;
    for (UINT row = 0; row < rows; row++) {
      memcpy(destination, source, width);
      source += part.rowBytes;
      destination += target.RowPitch;
    }
  }
  uploadCount++;
  uploadedBytes += static_cast<long long>(width) * rows * (box.Back - box.Front);
}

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
CreateTextureFunction originalCreateTexture = nullptr;
CreateVolumeTextureFunction originalCreateVolumeTexture = nullptr;
CreateCubeTextureFunction originalCreateCubeTexture = nullptr;
CreateVertexBufferFunction originalCreateVertexBuffer = nullptr;
CreateIndexBufferFunction originalCreateIndexBuffer = nullptr;

// A texture in system memory, which is what Direct3D copies from to the graphics card. Those used last are kept: games load
// many of the same shape. The device can end on a thread that has Direct3D's own lock, so its count of them is not under
// passagesLock.
struct Passage {
  D3DFORMAT format;
  UINT width;
  UINT height;
  UINT levels;
  size_t weight;
  IDirect3DTexture9* texture;
};
SRWLOCK passagesLock = SRWLOCK_INIT;
std::list<Passage> passages;
size_t passagesWeight = 0;
std::atomic<IDirect3DDevice9*> passagesDevice = nullptr;
std::atomic<ULONG> passageCount = 0;

// The caller holds passagesLock. The count goes down first: the device must never seem to have a reference fewer of the
// game's than it has.
void dropLastPassage() {
  const Passage last = passages.back();
  passages.pop_back();
  passagesWeight -= last.weight;
  passageCount--;
  last.texture->Release();
}

// A level smaller than a block can only be had as a level of a larger texture.
UINT levelInPassage(const PixelLayout& layout, UINT width, UINT height) {
  UINT level = 0;
  while ((width << level) % layout.blockWidth != 0 || (height << level) % layout.blockHeight != 0) {
    level++;
  }
  return level;
}

// The caller holds passagesLock and releases the surface, which is of the size asked for.
IDirect3DSurface9* passageFor(IDirect3DDevice9* device, const Contents& contents, const Part& part) {
  const size_t objectWeight = 40 * 1024;
  const size_t keptWeight = 4 * 1024 * 1024;
  const UINT level = levelInPassage(contents.layout, part.width, part.height);
  const UINT width = part.width << level;
  const UINT height = part.height << level;
  if (passagesDevice != device) {
    while (!passages.empty()) {
      dropLastPassage();
    }
    passagesDevice = device;
  }
  const auto found = std::find_if(passages.begin(), passages.end(), [&](const Passage& passage) {
    return passage.format == contents.format && passage.width == width && passage.height == height && passage.levels == level + 1;
  });
  if (found != passages.end()) {
    passages.splice(passages.begin(), passages, found);
  } else {
    const size_t weight = objectWeight + (static_cast<size_t>(part.byteCount) << (2 * level));
    while (!passages.empty() && passagesWeight + weight > keptWeight) {
      dropLastPassage();
    }
    Passage passage = { contents.format, width, height, level + 1, weight, nullptr };
    requireResult(originalCreateTexture(device, width, height, level + 1, 0, contents.format, D3DPOOL_SYSTEMMEM, &passage.texture, nullptr),
      "A texture to pass contents through");
    passages.push_front(passage);
    passagesWeight += weight;
    passageCount++;
  }
  IDirect3DSurface9* surface = nullptr;
  requireResult(passages.front().texture->GetSurfaceLevel(level, &surface), "GetSurfaceLevel");
  return surface;
}

// box in whole blocks, or up to the edge of a level that ends inside one.
D3DBOX blockAligned(const Contents& contents, const Part& part, const D3DBOX& box) {
  const PixelLayout& layout = contents.layout;
  D3DBOX aligned = box;
  aligned.Left -= aligned.Left % layout.blockWidth;
  aligned.Top -= aligned.Top % layout.blockHeight;
  aligned.Right = std::min(part.width, (aligned.Right + layout.blockWidth - 1) / layout.blockWidth * layout.blockWidth);
  aligned.Bottom = std::min(part.height, (aligned.Bottom + layout.blockHeight - 1) / layout.blockHeight * layout.blockHeight);
  return aligned;
}

void uploadSurface(IDirect3DDevice9* device, const Contents& contents, const Part& part, const D3DBOX& written, IDirect3DSurface9* target) {
  const D3DBOX box = blockAligned(contents, part, written);
  const bool isWhole = box.Left == 0 && box.Top == 0 && box.Right == part.width && box.Bottom == part.height;
  const RECT rectangle = { static_cast<LONG>(box.Left), static_cast<LONG>(box.Top), static_cast<LONG>(box.Right), static_cast<LONG>(box.Bottom) };
  const POINT corner = { rectangle.left, rectangle.top };
  AcquireSRWLockExclusive(&passagesLock);
  IDirect3DSurface9* const passage = passageFor(device, contents, part);
  D3DLOCKED_RECT locked = {};
  requireResult(passage->LockRect(&locked, isWhole ? nullptr : &rectangle, 0), "Lock of a passage");
  copyRows(contents, part, box, { locked.Pitch, 0, locked.pBits });
  passage->UnlockRect();
  requireResult(device->UpdateSurface(passage, isWhole ? nullptr : &rectangle, target, isWhole ? nullptr : &corner), "UpdateSurface");
  passage->Release();
  ReleaseSRWLockExclusive(&passagesLock);
}

IDirect3DSurface9* surfaceOf(IDirect3DBaseTexture9* texture, const Contents& contents, UINT index) {
  IDirect3DSurface9* surface = nullptr;
  if (texture->GetType() == D3DRTYPE_CUBETEXTURE) {
    requireResult(static_cast<IDirect3DCubeTexture9*>(texture)->GetCubeMapSurface(static_cast<D3DCUBEMAP_FACES>(index / contents.levelCount),
      index % contents.levelCount, &surface), "GetCubeMapSurface");
  } else {
    requireResult(static_cast<IDirect3DTexture9*>(texture)->GetSurfaceLevel(index, &surface), "GetSurfaceLevel");
  }
  return surface;
}

// Direct3D fills volumes from a whole volume texture alone, and copies all of a new one.
void uploadVolumes(IDirect3DDevice9* device, IDirect3DVolumeTexture9* texture, const Contents& contents) {
  D3DVOLUME_DESC size = {};
  IDirect3DVolumeTexture9* passage = nullptr;
  requireResult(texture->GetLevelDesc(0, &size), "GetLevelDesc");
  requireResult(originalCreateVolumeTexture(device, size.Width, size.Height, size.Depth, contents.levelCount, 0, contents.format,
    D3DPOOL_SYSTEMMEM, &passage, nullptr), "A volume texture to pass contents through");
  for (UINT index = 0; index < contents.levelCount; index++) {
    const Part& part = contents.parts[index];
    if (part.bytes != nullptr) {
      D3DLOCKED_BOX locked = {};
      requireResult(passage->LockBox(index, &locked, nullptr, 0), "Lock of a passage");
      copyRows(contents, part, allOf(part), locked);
      passage->UnlockBox(index);
    }
  }
  requireResult(device->UpdateTexture(passage, texture), "UpdateTexture");
  passage->Release();
}

void upload(IDirect3DBaseTexture9* texture, const Contents& contents, UINT index, const D3DBOX& written) {
  const OwnCalls own;
  IDirect3DDevice9* device = nullptr;
  requireResult(texture->GetDevice(&device), "GetDevice");
  if (texture->GetType() == D3DRTYPE_VOLUMETEXTURE) {
    uploadVolumes(device, static_cast<IDirect3DVolumeTexture9*>(texture), contents);
  } else {
    IDirect3DSurface9* const target = surfaceOf(texture, contents, index);
    uploadSurface(device, contents, contents.parts[index], written, target);
    target->Release();
    if (contents.makesOwnLevels) {
      texture->GenerateMipSubLevels();
    }
  }
  device->Release();
}

HRESULT unlockTexture(IDirect3DBaseTexture9* texture, Contents& contents, UINT index) {
  D3DBOX written = {};
  if (unlockPart(contents, index, &written)) {
    upload(texture, contents, index, written);
  }
  return D3D_OK;
}

// What the game wrote under D3DLOCK_NO_DIRTY_UPDATE it announces itself, for all levels at once.
HRESULT uploadAnnounced(IDirect3DBaseTexture9* texture, Contents& contents, UINT first) {
  for (UINT index = first; index < first + contents.levelCount; index++) {
    Part& part = contents.parts[index];
    if (part.locks != 0) {
      part.written = allOf(part);
      part.isWritten = true;
    } else if (part.bytes != nullptr) {
      upload(texture, contents, index, allOf(part));
    }
  }
  return D3D_OK;
}

Contents* textureContents(D3DFORMAT format, DWORD usage, UINT levels, UINT faces, UINT width, UINT height, UINT depth) {
  const UINT rowAlignment = 4;
  Contents* const contents = new Contents(false);
  contents->format = format;
  contents->layout = layoutOf(format);
  contents->makesOwnLevels = (usage & D3DUSAGE_AUTOGENMIPMAP) != 0;
  contents->levelCount = levels;
  contents->parts.resize(static_cast<size_t>(levels) * faces);
  const PixelLayout& layout = contents->layout;
  for (UINT index = 0; index < contents->parts.size(); index++) {
    const UINT level = index % levels;
    Part& part = contents->parts[index];
    part.width = std::max(1u, width >> level);
    part.height = std::max(1u, height >> level);
    part.depth = std::max(1u, depth >> level);
    const UINT rowBytes = (part.width + layout.blockWidth - 1) / layout.blockWidth * layout.blockBytes;
    part.rowBytes = (rowBytes + rowAlignment - 1) / rowAlignment * rowAlignment;
    part.sliceBytes = part.rowBytes * ((part.height + layout.blockHeight - 1) / layout.blockHeight);
    part.byteCount = part.sliceBytes * part.depth;
  }
  return contents;
}

HRESULT STDMETHODCALLTYPE createTextureDetour(IDirect3DDevice9* device, UINT width, UINT height, UINT levels, DWORD usage,
    D3DFORMAT format, D3DPOOL pool, IDirect3DTexture9** texture, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED) {
    return originalCreateTexture(device, width, height, levels, usage, format, pool, texture, sharedHandle);
  }
  const HRESULT result = originalCreateTexture(device, width, height, levels, usage, format, D3DPOOL_DEFAULT, texture, nullptr);
  if (SUCCEEDED(result)) {
    attach(*texture, textureContents(format, usage, (*texture)->GetLevelCount(), 1, width, height, 1));
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createCubeTextureDetour(IDirect3DDevice9* device, UINT edge, UINT levels, DWORD usage, D3DFORMAT format,
    D3DPOOL pool, IDirect3DCubeTexture9** texture, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED) {
    return originalCreateCubeTexture(device, edge, levels, usage, format, pool, texture, sharedHandle);
  }
  const HRESULT result = originalCreateCubeTexture(device, edge, levels, usage, format, D3DPOOL_DEFAULT, texture, nullptr);
  if (SUCCEEDED(result)) {
    attach(*texture, textureContents(format, usage, (*texture)->GetLevelCount(), cubeFaces, edge, edge, 1));
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createVolumeTextureDetour(IDirect3DDevice9* device, UINT width, UINT height, UINT depth, UINT levels,
    DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DVolumeTexture9** texture, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED) {
    return originalCreateVolumeTexture(device, width, height, depth, levels, usage, format, pool, texture, sharedHandle);
  }
  const HRESULT result = originalCreateVolumeTexture(device, width, height, depth, levels, usage, format, D3DPOOL_DEFAULT, texture, nullptr);
  if (SUCCEEDED(result)) {
    attach(*texture, textureContents(format, usage, (*texture)->GetLevelCount(), 1, width, height, depth));
  }
  return result;
}

void attachBufferContents(IDirect3DResource9* buffer, UINT length, DWORD usage) {
  Contents* const contents = new Contents(true);
  if ((usage & D3DUSAGE_WRITEONLY) == 0) {
    contents->parts.resize(1);
    Part& part = contents->parts[0];
    part.width = part.rowBytes = part.sliceBytes = part.byteCount = length;
    contents->isUnbound = true;
    unboundBuffers++;
  }
  attach(buffer, contents);
}

HRESULT STDMETHODCALLTYPE createVertexBufferDetour(IDirect3DDevice9* device, UINT length, DWORD usage, DWORD vertexFormat, D3DPOOL pool,
    IDirect3DVertexBuffer9** buffer, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED) {
    return originalCreateVertexBuffer(device, length, usage, vertexFormat, pool, buffer, sharedHandle);
  }
  const HRESULT result = originalCreateVertexBuffer(device, length, usage | D3DUSAGE_WRITEONLY, vertexFormat, D3DPOOL_DEFAULT, buffer, nullptr);
  if (SUCCEEDED(result)) {
    attachBufferContents(*buffer, length, usage);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createIndexBufferDetour(IDirect3DDevice9* device, UINT length, DWORD usage, D3DFORMAT format, D3DPOOL pool,
    IDirect3DIndexBuffer9** buffer, HANDLE* sharedHandle) {
  if (pool != D3DPOOL_MANAGED) {
    return originalCreateIndexBuffer(device, length, usage, format, pool, buffer, sharedHandle);
  }
  const HRESULT result = originalCreateIndexBuffer(device, length, usage | D3DUSAGE_WRITEONLY, format, D3DPOOL_DEFAULT, buffer, nullptr);
  if (SUCCEEDED(result)) {
    attachBufferContents(*buffer, length, usage);
  }
  return result;
}

HRESULT lockRectangle(Contents& contents, UINT index, D3DLOCKED_RECT* locked, const RECT* rectangle, DWORD flags) {
  if (locked == nullptr) {
    return D3DERR_INVALIDCALL;
  }
  D3DBOX box = {};
  if (rectangle != nullptr) {
    box = { static_cast<UINT>(rectangle->left), static_cast<UINT>(rectangle->top), static_cast<UINT>(rectangle->right),
      static_cast<UINT>(rectangle->bottom), 0, 1 };
  }
  D3DLOCKED_BOX place = {};
  const HRESULT result = lockPart(contents, index, rectangle != nullptr ? &box : nullptr, flags, &place);
  *locked = { place.RowPitch, place.pBits };
  return result;
}

// Each kind of texture has its own code for these, but the last of the kinds may share another's; then that one's detour
// serves both.
template <typename Texture, typename Description>
struct TextureDetours {
  typedef HRESULT (STDMETHODCALLTYPE* DescribeFunction)(Texture*, UINT, Description*);
  typedef DWORD (STDMETHODCALLTYPE* SetLODFunction)(Texture*, DWORD);
  typedef DWORD (STDMETHODCALLTYPE* GetLODFunction)(Texture*);
  static inline DescribeFunction originalDescribe = nullptr;
  static inline SetLODFunction originalSetLOD = nullptr;
  static inline GetLODFunction originalGetLOD = nullptr;

  static HRESULT STDMETHODCALLTYPE describe(Texture* texture, UINT level, Description* description) {
    const HRESULT result = originalDescribe(texture, level, description);
    if (SUCCEEDED(result) && HeldContents(texture)) {
      description->Pool = D3DPOOL_MANAGED;
    }
    return result;
  }

  // It leaves the larger levels of a managed texture off the graphics card to save its memory; here they stay on it.
  static DWORD STDMETHODCALLTYPE setLOD(Texture* texture, DWORD level) {
    const HeldContents contents(texture);
    if (!contents) {
      return originalSetLOD(texture, level);
    }
    static std::atomic<bool> isLogged = false;
    if (level != 0 && !isLogged.exchange(true)) {
      writeLogLine("WARN", "textureDetailKept level=%lu levels=%u", level, contents->levelCount);
    }
    const DWORD before = contents->detail;
    contents->detail = std::min<DWORD>(level, contents->levelCount - 1);
    return before;
  }

  static DWORD STDMETHODCALLTYPE getLOD(Texture* texture) {
    const HeldContents contents(texture);
    return contents ? contents->detail : originalGetLOD(texture);
  }

  static void install(Texture* texture, const char* describeName, const char* setLODName, const char* getLODName) {
    hookMethod(describeName, texture, textureGetLevelDescriptionSlot, &describe, &originalDescribe);
    hookMethod(setLODName, texture, textureSetLODSlot, &setLOD, &originalSetLOD);
    hookMethod(getLODName, texture, textureGetLODSlot, &getLOD, &originalGetLOD);
  }
};

typedef HRESULT (STDMETHODCALLTYPE* LockFlatFunction)(IDirect3DTexture9*, UINT, D3DLOCKED_RECT*, const RECT*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockFlatFunction)(IDirect3DTexture9*, UINT);
typedef HRESULT (STDMETHODCALLTYPE* AddDirtyFlatFunction)(IDirect3DTexture9*, const RECT*);
typedef HRESULT (STDMETHODCALLTYPE* LockCubeFunction)(IDirect3DCubeTexture9*, D3DCUBEMAP_FACES, UINT, D3DLOCKED_RECT*, const RECT*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockCubeFunction)(IDirect3DCubeTexture9*, D3DCUBEMAP_FACES, UINT);
typedef HRESULT (STDMETHODCALLTYPE* AddDirtyCubeFunction)(IDirect3DCubeTexture9*, D3DCUBEMAP_FACES, const RECT*);
typedef HRESULT (STDMETHODCALLTYPE* LockVolumesFunction)(IDirect3DVolumeTexture9*, UINT, D3DLOCKED_BOX*, const D3DBOX*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockVolumesFunction)(IDirect3DVolumeTexture9*, UINT);
typedef HRESULT (STDMETHODCALLTYPE* AddDirtyVolumesFunction)(IDirect3DVolumeTexture9*, const D3DBOX*);
LockFlatFunction originalLockFlat = nullptr;
UnlockFlatFunction originalUnlockFlat = nullptr;
AddDirtyFlatFunction originalAddDirtyFlat = nullptr;
LockCubeFunction originalLockCube = nullptr;
UnlockCubeFunction originalUnlockCube = nullptr;
AddDirtyCubeFunction originalAddDirtyCube = nullptr;
LockVolumesFunction originalLockVolumes = nullptr;
UnlockVolumesFunction originalUnlockVolumes = nullptr;
AddDirtyVolumesFunction originalAddDirtyVolumes = nullptr;

HRESULT STDMETHODCALLTYPE lockFlatDetour(IDirect3DTexture9* texture, UINT level, D3DLOCKED_RECT* locked, const RECT* rectangle, DWORD flags) {
  const HeldContents contents(texture);
  return contents ? lockRectangle(*contents, level, locked, rectangle, flags) : originalLockFlat(texture, level, locked, rectangle, flags);
}

HRESULT STDMETHODCALLTYPE unlockFlatDetour(IDirect3DTexture9* texture, UINT level) {
  const HeldContents contents(texture);
  return contents ? unlockTexture(texture, *contents, level) : originalUnlockFlat(texture, level);
}

HRESULT STDMETHODCALLTYPE addDirtyFlatDetour(IDirect3DTexture9* texture, const RECT* rectangle) {
  const HeldContents contents(texture);
  return contents ? uploadAnnounced(texture, *contents, 0) : originalAddDirtyFlat(texture, rectangle);
}

HRESULT STDMETHODCALLTYPE lockCubeDetour(IDirect3DCubeTexture9* texture, D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT* locked,
    const RECT* rectangle, DWORD flags) {
  const HeldContents contents(texture);
  if (!contents) {
    return originalLockCube(texture, face, level, locked, rectangle, flags);
  }
  return level >= contents->levelCount ? D3DERR_INVALIDCALL : lockRectangle(*contents, static_cast<UINT>(face) * contents->levelCount + level,
    locked, rectangle, flags);
}

HRESULT STDMETHODCALLTYPE unlockCubeDetour(IDirect3DCubeTexture9* texture, D3DCUBEMAP_FACES face, UINT level) {
  const HeldContents contents(texture);
  if (!contents) {
    return originalUnlockCube(texture, face, level);
  }
  return level >= contents->levelCount ? D3DERR_INVALIDCALL
    : unlockTexture(texture, *contents, static_cast<UINT>(face) * contents->levelCount + level);
}

HRESULT STDMETHODCALLTYPE addDirtyCubeDetour(IDirect3DCubeTexture9* texture, D3DCUBEMAP_FACES face, const RECT* rectangle) {
  const HeldContents contents(texture);
  if (!contents) {
    return originalAddDirtyCube(texture, face, rectangle);
  }
  return static_cast<UINT>(face) >= cubeFaces ? D3DERR_INVALIDCALL
    : uploadAnnounced(texture, *contents, static_cast<UINT>(face) * contents->levelCount);
}

HRESULT STDMETHODCALLTYPE lockVolumesDetour(IDirect3DVolumeTexture9* texture, UINT level, D3DLOCKED_BOX* locked, const D3DBOX* box, DWORD flags) {
  const HeldContents contents(texture);
  return contents ? lockPart(*contents, level, box, flags, locked) : originalLockVolumes(texture, level, locked, box, flags);
}

HRESULT STDMETHODCALLTYPE unlockVolumesDetour(IDirect3DVolumeTexture9* texture, UINT level) {
  const HeldContents contents(texture);
  return contents ? unlockTexture(texture, *contents, level) : originalUnlockVolumes(texture, level);
}

HRESULT STDMETHODCALLTYPE addDirtyVolumesDetour(IDirect3DVolumeTexture9* texture, const D3DBOX* box) {
  const HeldContents contents(texture);
  return contents ? uploadAnnounced(texture, *contents, 0) : originalAddDirtyVolumes(texture, box);
}

// The texture a surface or volume belongs to, for as long as this lives; none for one of its own.
class Container {
public:
  template <typename Piece>
  explicit Container(Piece* piece) {
    if (isOwnCall || FAILED(piece->GetContainer(__uuidof(IDirect3DBaseTexture9), reinterpret_cast<void**>(&texture)))) {
      texture = nullptr;
    }
  }
  ~Container() {
    if (texture != nullptr) {
      texture->Release();
    }
  }
  Container(const Container&) = delete;
  Container& operator=(const Container&) = delete;

  IDirect3DBaseTexture9* texture = nullptr;
};

UINT partOf(IDirect3DBaseTexture9* texture, const Contents& contents, IDirect3DSurface9* wanted) {
  const OwnCalls own;
  for (UINT index = 0; index < contents.parts.size(); index++) {
    IDirect3DSurface9* const surface = surfaceOf(texture, contents, index);
    surface->Release();
    if (surface == wanted) {
      return index;
    }
  }
  fatalError("Managed resources on Direct3D 9Ex: a surface is none of its texture's");
}

UINT partOf(IDirect3DBaseTexture9* texture, const Contents& contents, IDirect3DVolume9* wanted) {
  const OwnCalls own;
  for (UINT index = 0; index < contents.parts.size(); index++) {
    IDirect3DVolume9* volume = nullptr;
    requireResult(static_cast<IDirect3DVolumeTexture9*>(texture)->GetVolumeLevel(index, &volume), "GetVolumeLevel");
    volume->Release();
    if (volume == wanted) {
      return index;
    }
  }
  fatalError("Managed resources on Direct3D 9Ex: a volume is none of its texture's");
}

// The game draws into a surface in system memory, whose bytes become the part's when it is done.
HRESULT beginDrawing(IDirect3DBaseTexture9* texture, Contents& contents, UINT index, HDC* context) {
  const OwnCalls own;
  Part& part = contents.parts[index];
  if (part.locks != 0 || part.drawing != nullptr) {
    return D3DERR_INVALIDCALL;
  }
  IDirect3DDevice9* device = nullptr;
  IDirect3DSurface9* drawing = nullptr;
  requireResult(texture->GetDevice(&device), "GetDevice");
  requireResult(device->CreateOffscreenPlainSurface(part.width, part.height, contents.format, D3DPOOL_SYSTEMMEM, &drawing, nullptr),
    "A surface to draw in");
  device->Release();
  D3DLOCKED_RECT locked = {};
  bytesOf(part);
  requireResult(drawing->LockRect(&locked, nullptr, 0), "Lock of a surface to draw in");
  copyRows(contents, part, allOf(part), { locked.Pitch, 0, locked.pBits });
  drawing->UnlockRect();
  const HRESULT result = drawing->GetDC(context);
  if (FAILED(result)) {
    drawing->Release();
    return result;
  }
  part.drawing = drawing;
  return result;
}

HRESULT endDrawing(IDirect3DBaseTexture9* texture, Contents& contents, UINT index, HDC context) {
  Part& part = contents.parts[index];
  if (part.drawing == nullptr) {
    return D3DERR_INVALIDCALL;
  }
  {
    const OwnCalls own;
    const HRESULT result = part.drawing->ReleaseDC(context);
    if (FAILED(result)) {
      return result;
    }
    D3DLOCKED_RECT locked = {};
    requireResult(part.drawing->LockRect(&locked, nullptr, D3DLOCK_READONLY), "Lock of a surface drawn in");
    for (UINT row = 0; row < part.height; row++) {
      memcpy(part.bytes.get() + static_cast<size_t>(row) * part.rowBytes, static_cast<const BYTE*>(locked.pBits) + static_cast<ptrdiff_t>(row) * locked.Pitch,
        static_cast<size_t>(part.width) * contents.layout.blockBytes);
    }
    part.drawing->UnlockRect();
    part.drawing->Release();
    part.drawing = nullptr;
  }
  upload(texture, contents, index, allOf(part));
  return D3D_OK;
}

// The surfaces of a flat texture and those of a cube texture have their own code in Direct3D.
template <D3DRESOURCETYPE textureKind>
struct SurfaceDetours {
  typedef HRESULT (STDMETHODCALLTYPE* DescribeFunction)(IDirect3DSurface9*, D3DSURFACE_DESC*);
  typedef HRESULT (STDMETHODCALLTYPE* LockFunction)(IDirect3DSurface9*, D3DLOCKED_RECT*, const RECT*, DWORD);
  typedef HRESULT (STDMETHODCALLTYPE* UnlockFunction)(IDirect3DSurface9*);
  typedef HRESULT (STDMETHODCALLTYPE* GetDCFunction)(IDirect3DSurface9*, HDC*);
  typedef HRESULT (STDMETHODCALLTYPE* ReleaseDCFunction)(IDirect3DSurface9*, HDC);
  static inline DescribeFunction originalDescribe = nullptr;
  static inline LockFunction originalLock = nullptr;
  static inline UnlockFunction originalUnlock = nullptr;
  static inline GetDCFunction originalGetDC = nullptr;
  static inline ReleaseDCFunction originalReleaseDC = nullptr;

  static HRESULT STDMETHODCALLTYPE describe(IDirect3DSurface9* surface, D3DSURFACE_DESC* description) {
    const HRESULT result = originalDescribe(surface, description);
    if (SUCCEEDED(result)) {
      const Container container(surface);
      if (HeldContents(container.texture)) {
        description->Pool = D3DPOOL_MANAGED;
      }
    }
    return result;
  }

  static HRESULT STDMETHODCALLTYPE lock(IDirect3DSurface9* surface, D3DLOCKED_RECT* locked, const RECT* rectangle, DWORD flags) {
    const Container container(surface);
    const HeldContents contents(container.texture);
    return contents ? lockRectangle(*contents, partOf(container.texture, *contents, surface), locked, rectangle, flags)
      : originalLock(surface, locked, rectangle, flags);
  }

  static HRESULT STDMETHODCALLTYPE unlock(IDirect3DSurface9* surface) {
    const Container container(surface);
    const HeldContents contents(container.texture);
    return contents ? unlockTexture(container.texture, *contents, partOf(container.texture, *contents, surface)) : originalUnlock(surface);
  }

  static HRESULT STDMETHODCALLTYPE getDC(IDirect3DSurface9* surface, HDC* context) {
    const Container container(surface);
    const HeldContents contents(container.texture);
    return contents ? beginDrawing(container.texture, *contents, partOf(container.texture, *contents, surface), context)
      : originalGetDC(surface, context);
  }

  static HRESULT STDMETHODCALLTYPE releaseDC(IDirect3DSurface9* surface, HDC context) {
    const Container container(surface);
    const HeldContents contents(container.texture);
    return contents ? endDrawing(container.texture, *contents, partOf(container.texture, *contents, surface), context)
      : originalReleaseDC(surface, context);
  }

  static void install(IDirect3DSurface9* surface, const char* describeName, const char* lockName, const char* unlockName, const char* getDCName,
      const char* releaseDCName) {
    hookMethod(describeName, surface, surfaceGetDescriptionSlot, &describe, &originalDescribe);
    hookMethod(lockName, surface, surfaceLockSlot, &lock, &originalLock);
    hookMethod(unlockName, surface, surfaceUnlockSlot, &unlock, &originalUnlock);
    hookMethod(getDCName, surface, surfaceGetDCSlot, &getDC, &originalGetDC);
    hookMethod(releaseDCName, surface, surfaceReleaseDCSlot, &releaseDC, &originalReleaseDC);
  }
};

typedef HRESULT (STDMETHODCALLTYPE* DescribeVolumeFunction)(IDirect3DVolume9*, D3DVOLUME_DESC*);
typedef HRESULT (STDMETHODCALLTYPE* LockVolumeFunction)(IDirect3DVolume9*, D3DLOCKED_BOX*, const D3DBOX*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockVolumeFunction)(IDirect3DVolume9*);
DescribeVolumeFunction originalDescribeVolume = nullptr;
LockVolumeFunction originalLockVolume = nullptr;
UnlockVolumeFunction originalUnlockVolume = nullptr;

HRESULT STDMETHODCALLTYPE describeVolumeDetour(IDirect3DVolume9* volume, D3DVOLUME_DESC* description) {
  const HRESULT result = originalDescribeVolume(volume, description);
  if (SUCCEEDED(result)) {
    const Container container(volume);
    if (HeldContents(container.texture)) {
      description->Pool = D3DPOOL_MANAGED;
    }
  }
  return result;
}

HRESULT STDMETHODCALLTYPE lockVolumeDetour(IDirect3DVolume9* volume, D3DLOCKED_BOX* locked, const D3DBOX* box, DWORD flags) {
  const Container container(volume);
  const HeldContents contents(container.texture);
  return contents ? lockPart(*contents, partOf(container.texture, *contents, volume), box, flags, locked)
    : originalLockVolume(volume, locked, box, flags);
}

HRESULT STDMETHODCALLTYPE unlockVolumeDetour(IDirect3DVolume9* volume) {
  const Container container(volume);
  const HeldContents contents(container.texture);
  return contents ? unlockTexture(container.texture, *contents, partOf(container.texture, *contents, volume)) : originalUnlockVolume(volume);
}

// variant: 1 for a device with its own lock, plus 2 for one that processes vertices in software. Where the two kinds of
// buffer share code, the detour of the vertex buffers serves both, so it leaves which it is to the object's own methods.
template <typename Buffer>
void uploadBuffer(Buffer* buffer, Contents& contents) {
  Part& part = contents.parts[0];
  if (part.locks != 0 || !part.isWritten) {
    return;
  }
  const OwnCalls own;
  const D3DBOX written = part.written;
  part.isWritten = false;
  void* target = nullptr;
  requireResult(buffer->Lock(written.Left, written.Right - written.Left, &target, 0), "Lock of a buffer");
  copyRows(contents, part, written, { 0, 0, target });
  buffer->Unlock();
}

template <typename Buffer, int variant>
struct BufferDetours {
  typedef HRESULT (STDMETHODCALLTYPE* LockFunction)(Buffer*, UINT, UINT, void**, DWORD);
  typedef HRESULT (STDMETHODCALLTYPE* UnlockFunction)(Buffer*);
  static inline LockFunction originalLock = nullptr;
  static inline UnlockFunction originalUnlock = nullptr;

  static HRESULT STDMETHODCALLTYPE lock(Buffer* buffer, UINT offset, UINT size, void** data, DWORD flags) {
    const HeldContents contents(buffer);
    if (!contents || contents->parts.empty()) {
      return originalLock(buffer, offset, size, data, flags);
    }
    const UINT length = contents->parts[0].byteCount;
    if (data == nullptr || offset >= length || size > length - offset) {
      return D3DERR_INVALIDCALL;
    }
    // A size of 0 is the rest of the buffer.
    const D3DBOX box = { offset, 0, size == 0 ? length : offset + size, 1, 0, 1 };
    D3DLOCKED_BOX locked = {};
    const HRESULT result = lockPart(*contents, 0, &box, flags, &locked);
    *data = locked.pBits;
    return result;
  }

  static HRESULT STDMETHODCALLTYPE unlock(Buffer* buffer) {
    const HeldContents contents(buffer);
    if (!contents || contents->parts.empty()) {
      return originalUnlock(buffer);
    }
    Part& part = contents->parts[0];
    if (part.locks != 0) {
      part.locks--;
    }
    if (!contents->isUnbound) {
      uploadBuffer(buffer, *contents);
    }
    return D3D_OK;
  }

  static void install(Buffer* buffer, const char* lockName, const char* unlockName) {
    hookMethod(lockName, buffer, bufferLockSlot, &lock, &originalLock);
    hookMethod(unlockName, buffer, bufferUnlockSlot, &unlock, &originalUnlock);
  }
};

template <typename Buffer>
void prepareToBind(Buffer* buffer) {
  if (unboundBuffers == 0) {
    return;
  }
  const HeldContents contents(buffer);
  if (contents && contents->isUnbound) {
    contents->isUnbound = false;
    unboundBuffers--;
    uploadBuffer(buffer, *contents);
  }
}

// On a device with its own lock, and on any while the game records a state block, these have other code.
template <bool isLocking>
struct BindDetours {
  typedef HRESULT (STDMETHODCALLTYPE* SetStreamSourceFunction)(IDirect3DDevice9*, UINT, IDirect3DVertexBuffer9*, UINT, UINT);
  typedef HRESULT (STDMETHODCALLTYPE* SetIndicesFunction)(IDirect3DDevice9*, IDirect3DIndexBuffer9*);
  static inline SetStreamSourceFunction originalSetStreamSource = nullptr;
  static inline SetIndicesFunction originalSetIndices = nullptr;

  static HRESULT STDMETHODCALLTYPE setStreamSource(IDirect3DDevice9* device, UINT stream, IDirect3DVertexBuffer9* buffer, UINT offset,
      UINT stride) {
    prepareToBind(buffer);
    return originalSetStreamSource(device, stream, buffer, offset, stride);
  }

  static HRESULT STDMETHODCALLTYPE setIndices(IDirect3DDevice9* device, IDirect3DIndexBuffer9* buffer) {
    prepareToBind(buffer);
    return originalSetIndices(device, buffer);
  }

  static void install(IDirect3DDevice9* device) {
    hookMethod(isLocking ? "IDirect3DDevice9::SetStreamSource (locking)" : "IDirect3DDevice9::SetStreamSource", device,
      deviceSetStreamSourceSlot, &setStreamSource, &originalSetStreamSource);
    hookMethod(isLocking ? "IDirect3DDevice9::SetIndices (locking)" : "IDirect3DDevice9::SetIndices", device, deviceSetIndicesSlot,
      &setIndices, &originalSetIndices);
  }
};

template <typename Buffer, typename Description>
struct BufferDescription {
  typedef HRESULT (STDMETHODCALLTYPE* DescribeFunction)(Buffer*, Description*);
  static inline DescribeFunction originalDescribe = nullptr;

  static HRESULT STDMETHODCALLTYPE describe(Buffer* buffer, Description* description) {
    const HRESULT result = originalDescribe(buffer, description);
    if (SUCCEEDED(result) && HeldContents(buffer)) {
      description->Pool = D3DPOOL_MANAGED;
    }
    return result;
  }
};

template <int variant>
void installBufferHooks(IDirect3DVertexBuffer9* vertices, IDirect3DIndexBuffer9* indices) {
  static const char* const names[][4] = {
    { "IDirect3DVertexBuffer9::Lock", "IDirect3DVertexBuffer9::Unlock", "IDirect3DIndexBuffer9::Lock", "IDirect3DIndexBuffer9::Unlock" },
    { "IDirect3DVertexBuffer9::Lock (locking)", "IDirect3DVertexBuffer9::Unlock (locking)", "IDirect3DIndexBuffer9::Lock (locking)",
      "IDirect3DIndexBuffer9::Unlock (locking)" },
    { "IDirect3DVertexBuffer9::Lock (software)", "IDirect3DVertexBuffer9::Unlock (software)", "IDirect3DIndexBuffer9::Lock (software)",
      "IDirect3DIndexBuffer9::Unlock (software)" },
    { "IDirect3DVertexBuffer9::Lock (locking software)", "IDirect3DVertexBuffer9::Unlock (locking software)",
      "IDirect3DIndexBuffer9::Lock (locking software)", "IDirect3DIndexBuffer9::Unlock (locking software)" },
  };
  BufferDetours<IDirect3DVertexBuffer9, variant>::install(vertices, names[variant][0], names[variant][1]);
  BufferDetours<IDirect3DIndexBuffer9, variant>::install(indices, names[variant][2], names[variant][3]);
}

void installTextureHooks(IDirect3DDevice9* device) {
  const UINT size = 4;
  IDirect3DTexture9* flat = nullptr;
  IDirect3DCubeTexture9* cube = nullptr;
  IDirect3DVolumeTexture9* volumes = nullptr;
  IDirect3DSurface9* flatSurface = nullptr;
  IDirect3DSurface9* cubeSurface = nullptr;
  IDirect3DVolume9* volume = nullptr;
  requireResult(device->CreateTexture(size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &flat, nullptr), "A sample texture");
  requireResult(device->CreateCubeTexture(size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &cube, nullptr), "A sample cube texture");
  requireResult(device->CreateVolumeTexture(size, size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &volumes, nullptr),
    "A sample volume texture");
  requireResult(flat->GetSurfaceLevel(0, &flatSurface), "A sample surface");
  requireResult(cube->GetCubeMapSurface(D3DCUBEMAP_FACE_POSITIVE_X, 0, &cubeSurface), "A sample cube surface");
  requireResult(volumes->GetVolumeLevel(0, &volume), "A sample volume");

  TextureDetours<IDirect3DTexture9, D3DSURFACE_DESC>::install(flat, "IDirect3DTexture9::GetLevelDesc", "IDirect3DTexture9::SetLOD",
    "IDirect3DTexture9::GetLOD");
  TextureDetours<IDirect3DCubeTexture9, D3DSURFACE_DESC>::install(cube, "IDirect3DCubeTexture9::GetLevelDesc",
    "IDirect3DCubeTexture9::SetLOD", "IDirect3DCubeTexture9::GetLOD");
  TextureDetours<IDirect3DVolumeTexture9, D3DVOLUME_DESC>::install(volumes, "IDirect3DVolumeTexture9::GetLevelDesc",
    "IDirect3DVolumeTexture9::SetLOD", "IDirect3DVolumeTexture9::GetLOD");
  hookMethod("IDirect3DTexture9::LockRect", flat, textureLockSlot, &lockFlatDetour, &originalLockFlat);
  hookMethod("IDirect3DTexture9::UnlockRect", flat, textureUnlockSlot, &unlockFlatDetour, &originalUnlockFlat);
  hookMethod("IDirect3DTexture9::AddDirtyRect", flat, textureAddDirtySlot, &addDirtyFlatDetour, &originalAddDirtyFlat);
  hookMethod("IDirect3DCubeTexture9::LockRect", cube, textureLockSlot, &lockCubeDetour, &originalLockCube);
  hookMethod("IDirect3DCubeTexture9::UnlockRect", cube, textureUnlockSlot, &unlockCubeDetour, &originalUnlockCube);
  hookMethod("IDirect3DCubeTexture9::AddDirtyRect", cube, textureAddDirtySlot, &addDirtyCubeDetour, &originalAddDirtyCube);
  hookMethod("IDirect3DVolumeTexture9::LockBox", volumes, textureLockSlot, &lockVolumesDetour, &originalLockVolumes);
  hookMethod("IDirect3DVolumeTexture9::UnlockBox", volumes, textureUnlockSlot, &unlockVolumesDetour, &originalUnlockVolumes);
  hookMethod("IDirect3DVolumeTexture9::AddDirtyBox", volumes, textureAddDirtySlot, &addDirtyVolumesDetour, &originalAddDirtyVolumes);
  SurfaceDetours<D3DRTYPE_TEXTURE>::install(flatSurface, "IDirect3DSurface9::GetDesc", "IDirect3DSurface9::LockRect",
    "IDirect3DSurface9::UnlockRect", "IDirect3DSurface9::GetDC", "IDirect3DSurface9::ReleaseDC");
  SurfaceDetours<D3DRTYPE_CUBETEXTURE>::install(cubeSurface, "Cube IDirect3DSurface9::GetDesc", "Cube IDirect3DSurface9::LockRect",
    "Cube IDirect3DSurface9::UnlockRect", "Cube IDirect3DSurface9::GetDC", "Cube IDirect3DSurface9::ReleaseDC");
  hookMethod("IDirect3DVolume9::GetDesc", volume, volumeGetDescriptionSlot, &describeVolumeDetour, &originalDescribeVolume);
  hookMethod("IDirect3DVolume9::LockBox", volume, volumeLockSlot, &lockVolumeDetour, &originalLockVolume);
  hookMethod("IDirect3DVolume9::UnlockBox", volume, volumeUnlockSlot, &unlockVolumeDetour, &originalUnlockVolume);

  volume->Release();
  cubeSurface->Release();
  flatSurface->Release();
  volumes->Release();
  cube->Release();
  flat->Release();
}

}

void installManagedResources(IDirect3DDevice9* device, DWORD behaviorFlags) {
  const UINT bytes = 64;
  IDirect3DVertexBuffer9* vertices = nullptr;
  IDirect3DIndexBuffer9* indices = nullptr;
  requireResult(device->CreateVertexBuffer(bytes, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vertices, nullptr), "A sample vertex buffer");
  requireResult(device->CreateIndexBuffer(bytes, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &indices, nullptr), "A sample index buffer");
  const bool isLocking = (behaviorFlags & D3DCREATE_MULTITHREADED) != 0;
  if ((behaviorFlags & D3DCREATE_SOFTWARE_VERTEXPROCESSING) == 0) {
    isLocking ? installBufferHooks<1>(vertices, indices) : installBufferHooks<0>(vertices, indices);
  } else {
    isLocking ? installBufferHooks<3>(vertices, indices) : installBufferHooks<2>(vertices, indices);
  }
  typedef BufferDescription<IDirect3DVertexBuffer9, D3DVERTEXBUFFER_DESC> VertexDescription;
  typedef BufferDescription<IDirect3DIndexBuffer9, D3DINDEXBUFFER_DESC> IndexDescription;
  hookMethod("IDirect3DVertexBuffer9::GetDesc", vertices, bufferGetDescriptionSlot, &VertexDescription::describe,
    &VertexDescription::originalDescribe);
  hookMethod("IDirect3DIndexBuffer9::GetDesc", indices, bufferGetDescriptionSlot, &IndexDescription::describe, &IndexDescription::originalDescribe);
  indices->Release();
  vertices->Release();
  installTextureHooks(device);
  if (!isLocking) {
    BindDetours<false>::install(device);
  }
  IDirect3DStateBlock9* recorded = nullptr;
  requireResult(device->BeginStateBlock(), "BeginStateBlock");
  BindDetours<true>::install(device);
  requireResult(device->EndStateBlock(&recorded), "EndStateBlock");
  recorded->Release();

  hookMethod("IDirect3DDevice9::CreateTexture", device, deviceCreateTextureSlot, &createTextureDetour, &originalCreateTexture);
  hookMethod("IDirect3DDevice9::CreateVolumeTexture", device, deviceCreateVolumeTextureSlot, &createVolumeTextureDetour,
    &originalCreateVolumeTexture);
  hookMethod("IDirect3DDevice9::CreateCubeTexture", device, deviceCreateCubeTextureSlot, &createCubeTextureDetour, &originalCreateCubeTexture);
  hookMethod("IDirect3DDevice9::CreateVertexBuffer", device, deviceCreateVertexBufferSlot, &createVertexBufferDetour,
    &originalCreateVertexBuffer);
  hookMethod("IDirect3DDevice9::CreateIndexBuffer", device, deviceCreateIndexBufferSlot, &createIndexBufferDetour, &originalCreateIndexBuffer);
}

ULONG managedPassageReferences(IDirect3DDevice9* device) {
  return passagesDevice == device ? passageCount.load() : 0;
}

void releaseManagedPassages(IDirect3DDevice9* device) {
  AcquireSRWLockExclusive(&passagesLock);
  if (passagesDevice == device) {
    while (!passages.empty()) {
      dropLastPassage();
    }
    passagesDevice = nullptr;
  }
  ReleaseSRWLockExclusive(&passagesLock);
}

ManagedTotals managedTotals() {
  return { textureCount, bufferCount, copyBytes, uploadCount, uploadedBytes };
}
