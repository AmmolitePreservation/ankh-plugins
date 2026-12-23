#include "textureHooks.h"

#include "cardTexture.h"
#include "direct3D9.h"
#include "fatalError.h"
#include "hookRegistry.h"
#include "methodTable.h"
#include "sessionLog.h"
#include "swappableMemory.h"
#include "systemTexture.h"

#include <atomic>
#include <cstdio>
#include <vector>

namespace {

const size_t deviceCreateTextureSlot = 23;
const size_t deviceUpdateSurfaceSlot = 30;
const size_t deviceUpdateTextureSlot = 31;
const size_t deviceGetRenderTargetDataSlot = 32;
const size_t deviceGetFrontBufferDataSlot = 33;
const size_t deviceStretchRectSlot = 34;
const size_t deviceBeginStateBlockSlot = 60;
const size_t deviceEndStateBlockSlot = 61;
const size_t deviceGetTextureSlot = 64;
const size_t deviceSetTextureSlot = 65;
const size_t textureLockSlot = 19;
const size_t textureUnlockSlot = 20;
const size_t textureAddDirtySlot = 21;
const size_t surfaceLockSlot = 13;
const size_t surfaceUnlockSlot = 14;
const size_t surfaceGetDCSlot = 15;
const size_t surfaceReleaseDCSlot = 16;

// Under these keys a texture, and a system texture's surface, holds what this plugin knows of it.
const GUID systemTextureKey = { 0x2f0d6a1c, 0x7c55, 0x4e0f, { 0xa4, 0x1b, 0x90, 0x3e, 0x6d, 0x12, 0x58, 0xc7 } };
const GUID cardTextureKey = { 0x2f0d6a1d, 0x7c55, 0x4e0f, { 0xa4, 0x1b, 0x90, 0x3e, 0x6d, 0x12, 0x58, 0xc7 } };
// What stands in for a card texture, held by the game's own, and in the stand-in the way back.
const GUID standInKey = { 0x2f0d6a1e, 0x7c55, 0x4e0f, { 0xa4, 0x1b, 0x90, 0x3e, 0x6d, 0x12, 0x58, 0xc7 } };
const GUID stoodInForKey = { 0x2f0d6a1f, 0x7c55, 0x4e0f, { 0xa4, 0x1b, 0x90, 0x3e, 0x6d, 0x12, 0x58, 0xc7 } };

typedef HRESULT (STDMETHODCALLTYPE* CreateTextureFunction)(IDirect3DDevice9*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
  IDirect3DTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* UpdateSurfaceFunction)(IDirect3DDevice9*, IDirect3DSurface9*, const RECT*, IDirect3DSurface9*,
  const POINT*);
typedef HRESULT (STDMETHODCALLTYPE* UpdateTextureFunction)(IDirect3DDevice9*, IDirect3DBaseTexture9*, IDirect3DBaseTexture9*);
typedef HRESULT (STDMETHODCALLTYPE* GetRenderTargetDataFunction)(IDirect3DDevice9*, IDirect3DSurface9*, IDirect3DSurface9*);
typedef HRESULT (STDMETHODCALLTYPE* GetFrontBufferDataFunction)(IDirect3DDevice9*, UINT, IDirect3DSurface9*);
typedef HRESULT (STDMETHODCALLTYPE* StretchRectFunction)(IDirect3DDevice9*, IDirect3DSurface9*, const RECT*, IDirect3DSurface9*,
  const RECT*, D3DTEXTUREFILTERTYPE);
typedef HRESULT (STDMETHODCALLTYPE* BeginStateBlockFunction)(IDirect3DDevice9*);
typedef HRESULT (STDMETHODCALLTYPE* EndStateBlockFunction)(IDirect3DDevice9*, IDirect3DStateBlock9**);
typedef HRESULT (STDMETHODCALLTYPE* GetTextureFunction)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9**);
typedef HRESULT (STDMETHODCALLTYPE* SetTextureFunction)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
typedef HRESULT (STDMETHODCALLTYPE* LockTextureFunction)(IDirect3DTexture9*, UINT, D3DLOCKED_RECT*, const RECT*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockTextureFunction)(IDirect3DTexture9*, UINT);
typedef HRESULT (STDMETHODCALLTYPE* AddDirtyFunction)(IDirect3DTexture9*, const RECT*);
typedef HRESULT (STDMETHODCALLTYPE* LockSurfaceFunction)(IDirect3DSurface9*, D3DLOCKED_RECT*, const RECT*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* UnlockSurfaceFunction)(IDirect3DSurface9*);
typedef HRESULT (STDMETHODCALLTYPE* GetDCFunction)(IDirect3DSurface9*, HDC*);
typedef HRESULT (STDMETHODCALLTYPE* ReleaseDCFunction)(IDirect3DSurface9*, HDC);

CreateDeviceFunction originalCreateDevice = nullptr;
PresentFunction originalPresent = nullptr;
SwapChainPresentFunction originalSwapChainPresent = nullptr;
CreateTextureFunction originalCreateTexture = nullptr;
UpdateSurfaceFunction originalUpdateSurface = nullptr;
UpdateTextureFunction originalUpdateTexture = nullptr;
GetRenderTargetDataFunction originalGetRenderTargetData = nullptr;
GetFrontBufferDataFunction originalGetFrontBufferData = nullptr;
StretchRectFunction originalStretchRect = nullptr;
BeginStateBlockFunction originalBeginStateBlock = nullptr;
EndStateBlockFunction originalEndStateBlock = nullptr;
GetTextureFunction originalGetTexture = nullptr;
LockTextureFunction originalLockTexture = nullptr;
UnlockTextureFunction originalUnlockTexture = nullptr;
AddDirtyFunction originalAddDirty = nullptr;
LockSurfaceFunction originalLockSurface = nullptr;
UnlockSurfaceFunction originalUnlockSurface = nullptr;
GetDCFunction originalGetDC = nullptr;
ReleaseDCFunction originalReleaseDC = nullptr;

Configuration configuration = {};
// The graphics card, as part of the names card textures are found by.
std::string adapterName;
bool isRecordingState = false;
std::atomic<long long> skippedUploadBytes = 0;

// What the game has bound to each sampler, by its own texture.
const DWORD pixelSamplerCount = 16;
const size_t samplerCount = pixelSamplerCount + D3DVERTEXTEXTURESAMPLER3 - D3DDMAPSAMPLER + 1;
IDirect3DBaseTexture9* boundTextures[samplerCount] = {};

size_t samplerIndex(DWORD sampler) {
  if (sampler < pixelSamplerCount) {
    return sampler;
  }
  return sampler >= D3DDMAPSAMPLER && sampler <= D3DVERTEXTEXTURESAMPLER3 ? pixelSamplerCount + sampler - D3DDMAPSAMPLER : samplerCount;
}

DWORD samplerOf(size_t index) {
  return static_cast<DWORD>(index < pixelSamplerCount ? index : D3DDMAPSAMPLER + index - pixelSamplerCount);
}

void requireResult(HRESULT result, const char* what) {
  if (FAILED(result)) {
    fatalError("%s failed (0x%08lX)", what, static_cast<unsigned long>(result));
  }
}

// The object a resource holds under a key, with a reference; null for none.
template <typename Object>
Object* objectOf(IDirect3DResource9* resource, const GUID& key) {
  Object* object = nullptr;
  DWORD size = sizeof(object);
  return resource != nullptr && SUCCEEDED(resource->GetPrivateData(key, &object, &size)) ? object : nullptr;
}

SystemTexture* systemTextureOf(IDirect3DResource9* resource) {
  return objectOf<SystemTexture>(resource, systemTextureKey);
}

CardTexture* cardTextureOf(IDirect3DResource9* texture) {
  return objectOf<CardTexture>(texture, cardTextureKey);
}

CardTexture* cardTextureOfSurface(IDirect3DSurface9* surface) {
  IDirect3DTexture9* texture = nullptr;
  if (surface == nullptr || FAILED(surface->GetContainer(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&texture)))) {
    return nullptr;
  }
  CardTexture* const card = cardTextureOf(texture);
  texture->Release();
  return card;
}

void hold(IDirect3DResource9* resource, const GUID& key, IUnknown* object) {
  requireResult(resource->SetPrivateData(key, object, sizeof(object), D3DSPD_IUNKNOWN), "SetPrivateData");
}

// The way from a stand-in back to the game's own texture, which the game must get when it asks what is bound.
class StoodInFor final : public CountedObject {
public:
  explicit StoodInFor(IDirect3DTexture9* gamesTexture) : texture(gamesTexture) {
  }
  IDirect3DTexture9* const texture;
};

// While Direct3D is at a system texture's memory.
class Use {
public:
  Use(SystemTexture* usedTexture, bool isWriting) : texture(usedTexture) {
    if (texture != nullptr) {
      texture->beginUse(isWriting);
    }
  }
  ~Use() {
    if (texture != nullptr) {
      texture->endUse();
    }
  }
  Use(const Use&) = delete;
  Use& operator=(const Use&) = delete;

private:
  SystemTexture* const texture;
};

// Card textures whose contents are on their way to the graphics card. Others may open them once they are there.
struct OfferToCome {
  CardTexture* card;
  unsigned long long version;
};
SRWLOCK offersLock = SRWLOCK_INIT;
std::vector<OfferToCome> offersToCome;

void offerLater(CardTexture* card) {
  if (card->format.makesOwnLevels()) {
    card->inUse()->GenerateMipSubLevels();
  }
  card->AddRef();
  AcquireSRWLockExclusive(&offersLock);
  offersToCome.push_back({ card, card->version() });
  ReleaseSRWLockExclusive(&offersLock);
}

void offerArrived(IDirect3DDevice9* device) {
  static std::vector<OfferToCome> underWay;
  static IDirect3DQuery9* arrival = nullptr;
  if (arrival != nullptr) {
    const HRESULT result = arrival->GetData(nullptr, 0, D3DGETDATA_FLUSH);
    if (result == S_FALSE) {
      return;
    }
    for (const OfferToCome& offer : underWay) {
      if (result == S_OK) {
        offer.card->offer(adapterName, offer.version);
      }
      offer.card->Release();
    }
    underWay.clear();
    arrival->Release();
    arrival = nullptr;
  }
  AcquireSRWLockExclusive(&offersLock);
  underWay.swap(offersToCome);
  ReleaseSRWLockExclusive(&offersLock);
  if (!underWay.empty()) {
    requireResult(device->CreateQuery(D3DQUERYTYPE_EVENT, &arrival), "CreateQuery");
    requireResult(arrival->Issue(D3DISSUE_END), "Issue");
  }
}

void logTotals() {
  static ULONGLONG loggedAt = 0;
  const ULONGLONG millisecondsBetween = 60000;
  const ULONGLONG now = GetTickCount64();
  if (now - loggedAt < millisecondsBetween) {
    return;
  }
  loggedAt = now;
  const long long megabyte = 1024 * 1024;
  const SystemTotals system = systemTotals();
  const CardTotals card = cardTotals();
  writeLogLine("INFO", "shared systemTextures=%zu systemMB=%lld ofThoseShared=%zu sharedMB=%lld cardTextures=%ld opened=%ld openedMB=%lld "
    "offered=%ld offeredMB=%lld uploadsSkippedMB=%lld", system.textures, static_cast<long long>(system.bytes) / megabyte,
    system.sharedTextures, static_cast<long long>(system.sharedBytes) / megabyte, card.textures, card.openedTextures, card.openedBytes / megabyte,
    card.offeredTextures, card.offeredBytes / megabyte, skippedUploadBytes / megabyte);
}

void onFrame(IDirect3DDevice9* device) {
  if (configuration.shareSystemMemory) {
    shareIdleTextures();
  }
  offerArrived(device);
  logTotals();
}

HRESULT STDMETHODCALLTYPE presentDetour(IDirect3DDevice9* device, const RECT* source, const RECT* destination, HWND window,
    const RGNDATA* dirtyRegion) {
  onFrame(device);
  return originalPresent(device, source, destination, window, dirtyRegion);
}

HRESULT STDMETHODCALLTYPE swapChainPresentDetour(IDirect3DSwapChain9* swapChain, const RECT* source, const RECT* destination,
    HWND window, const RGNDATA* dirtyRegion, DWORD flags) {
  IDirect3DDevice9* device = nullptr;
  requireResult(swapChain->GetDevice(&device), "GetDevice");
  onFrame(device);
  device->Release();
  return originalSwapChainPresent(swapChain, source, destination, window, dirtyRegion, flags);
}

HRESULT createSystemTexture(IDirect3DDevice9* device, const TextureShape& shape, IDirect3DTexture9** texture) {
  const Held<SystemTexture> system(new SystemTexture(shape));
  HANDLE memory = system->address();
  const HRESULT result = originalCreateTexture(device, shape.width, shape.height, 1, 0, shape.format, D3DPOOL_SYSTEMMEM, texture, &memory);
  if (FAILED(result)) {
    return result;
  }
  IDirect3DSurface9* surface = nullptr;
  requireResult((*texture)->GetSurfaceLevel(0, &surface), "GetSurfaceLevel");
  hold(*texture, systemTextureKey, system.get());
  hold(surface, systemTextureKey, system.get());
  surface->Release();
  return result;
}

HRESULT createOnCard(IDirect3DDevice9* device, const CardFormat& format, IDirect3DTexture9** texture, HANDLE* handle) {
  return originalCreateTexture(device, format.shape.width, format.shape.height, format.levels, format.usage, format.shape.format,
    D3DPOOL_DEFAULT, texture, handle);
}

HRESULT createCardTexture(IDirect3DDevice9* device, const CardFormat& format, IDirect3DTexture9** texture) {
  HANDLE handle = nullptr;
  const HRESULT result = createOnCard(device, format, texture, &handle);
  if (SUCCEEDED(result)) {
    const Held<CardTexture> card(new CardTexture(format, *texture, handle));
    hold(*texture, cardTextureKey, card.get());
  }
  return result;
}

HRESULT STDMETHODCALLTYPE createTextureDetour(IDirect3DDevice9* device, UINT width, UINT height, UINT levels, DWORD usage,
    D3DFORMAT format, D3DPOOL pool, IDirect3DTexture9** texture, HANDLE* sharedHandle) {
  const TextureShape shape = { width, height, format };
  if (texture != nullptr && sharedHandle == nullptr && isWorthSharing(shape)) {
    if (pool == D3DPOOL_SYSTEMMEM && levels == 1 && usage == 0) {
      return createSystemTexture(device, shape, texture);
    }
    if (pool == D3DPOOL_DEFAULT && configuration.shareGraphicsMemory && ((levels == 1 && usage == 0) || usage == D3DUSAGE_AUTOGENMIPMAP)) {
      return createCardTexture(device, { shape, levels, usage }, texture);
    }
  }
  return originalCreateTexture(device, width, height, levels, usage, format, pool, texture, sharedHandle);
}

// Direct3D lets go of the one before.
void holdStandIn(CardTexture& card, IDirect3DTexture9* standIn) {
  const Held<StoodInFor> wayBack(new StoodInFor(card.texture));
  hold(standIn, stoodInForKey, wayBack.get());
  hold(card.texture, standInKey, standIn);
  standIn->Release();
}

// What is in use for a card texture has become another one, so where it is bound that one is.
void bindAgain(IDirect3DDevice9* device, const CardTexture& card) {
  for (size_t index = 0; index < samplerCount; index++) {
    if (boundTextures[index] == card.texture) {
      device->SetTexture(samplerOf(index), card.texture);
    }
  }
}

// True when a copy of the game has a texture with these contents on the graphics card and it now stands in.
bool useOffered(IDirect3DDevice9* device, CardTexture& card, const ContentKey& key) {
  OfferedTexture offered(adapterName, card.format, key);
  HANDLE handle = offered.handle();
  IDirect3DTexture9* opened = nullptr;
  if (handle == nullptr || FAILED(createOnCard(device, card.format, &opened, &handle))) {
    return false;
  }
  const HANDLE section = offered.accept();
  if (section == nullptr) {
    opened->Release();
    return false;
  }
  card.makeExclusive();
  holdStandIn(card, opened);
  card.useOpened(opened, section, key);
  bindAgain(device, card);
  return true;
}

// The one in use is open in other copies and stays as it is for them. The game's own takes its place, or a new one if the
// game's own is what the others have; all the contents go there.
void useAnother(IDirect3DDevice9* device, CardTexture& card, IDirect3DTexture9* source) {
  if (card.isOwnLeft()) {
    IDirect3DTexture9* made = nullptr;
    HANDLE handle = nullptr;
    requireResult(createOnCard(device, card.format, &made, &handle), "A texture in place of a shared one");
    holdStandIn(card, made);
    card.useNew(made, handle);
  } else {
    requireResult(card.texture->FreePrivateData(standInKey), "FreePrivateData");
  }
  requireResult(originalAddDirty(source, nullptr), "AddDirtyRect");
  bindAgain(device, card);
}

HRESULT STDMETHODCALLTYPE updateTextureDetour(IDirect3DDevice9* device, IDirect3DBaseTexture9* source, IDirect3DBaseTexture9* target) {
  // One that changes more often than this is the game's drawing, not an asset.
  const unsigned long long changesOfAnAsset = 6;
  const Held<SystemTexture> system(systemTextureOf(source));
  const Held<CardTexture> card(cardTextureOf(target));
  if (!card) {
    const Use reading(system.get(), false);
    const HRESULT result = originalUpdateTexture(device, source, target);
    if (system && SUCCEEDED(result)) {
      system->noteCopied(0);
    }
    return result;
  }
  const bool isAllIn = system && system->isAllIn(card->number, card->isKnownToBeWhole());
  const bool isAsset = isAllIn && card->version() < changesOfAnAsset;
  const ContentKey key = isAsset ? system->key() : ContentKey{};
  if (isAsset && (card->hasContents(key) || useOffered(device, *card.get(), key))) {
    system->noteSkipped(card->number);
    skippedUploadBytes += static_cast<long long>(card->format.shape.byteCount());
    return D3D_OK;
  }
  if (!card->makeExclusive()) {
    if (!isAllIn) {
      fatalError("The game changes part of a texture other copies of it use, from another source than before. Set "
        "shareGraphicsMemory=false in asset-share.cfg.");
    }
    useAnother(device, *card.get(), static_cast<IDirect3DTexture9*>(source));
  }
  HRESULT result = D3D_OK;
  {
    const Use reading(system.get(), false);
    result = originalUpdateTexture(device, source, card->inUse());
  }
  if (FAILED(result)) {
    card->noteContents(nullptr);
    return result;
  }
  if (system) {
    system->noteCopied(card->number);
  }
  card->noteContents(isAsset ? &key : nullptr);
  if (isAsset) {
    offerLater(card.get());
  }
  return result;
}

// The surface to read or change in place of one of the game's; the caller releases it.
IDirect3DSurface9* surfaceInUse(const CardTexture& card) {
  IDirect3DSurface9* surface = nullptr;
  requireResult(card.inUse()->GetSurfaceLevel(0, &surface), "GetSurfaceLevel");
  return surface;
}

HRESULT STDMETHODCALLTYPE updateSurfaceDetour(IDirect3DDevice9* device, IDirect3DSurface9* source, const RECT* rectangle,
    IDirect3DSurface9* target, const POINT* corner) {
  const Held<SystemTexture> system(systemTextureOf(source));
  const Held<CardTexture> card(cardTextureOfSurface(target));
  const Use reading(system.get(), false);
  if (!card) {
    return originalUpdateSurface(device, source, rectangle, target, corner);
  }
  if (!card->makeExclusive()) {
    fatalError("The game changes the surface of a texture other copies of it use. Set shareGraphicsMemory=false in asset-share.cfg.");
  }
  card->noteContents(nullptr);
  const Held<IDirect3DSurface9> changed(surfaceInUse(*card.get()));
  return originalUpdateSurface(device, source, rectangle, changed.get(), corner);
}

HRESULT STDMETHODCALLTYPE stretchRectDetour(IDirect3DDevice9* device, IDirect3DSurface9* source, const RECT* from,
    IDirect3DSurface9* target, const RECT* to, D3DTEXTUREFILTERTYPE filter) {
  const Held<CardTexture> card(cardTextureOfSurface(source));
  if (!card) {
    return originalStretchRect(device, source, from, target, to, filter);
  }
  const Held<IDirect3DSurface9> read(surfaceInUse(*card.get()));
  return originalStretchRect(device, read.get(), from, target, to, filter);
}

HRESULT STDMETHODCALLTYPE getRenderTargetDataDetour(IDirect3DDevice9* device, IDirect3DSurface9* source, IDirect3DSurface9* target) {
  const Held<SystemTexture> system(systemTextureOf(target));
  const Use writing(system.get(), true);
  if (system) {
    system->noteDirty(true);
  }
  return originalGetRenderTargetData(device, source, target);
}

HRESULT STDMETHODCALLTYPE getFrontBufferDataDetour(IDirect3DDevice9* device, UINT chain, IDirect3DSurface9* target) {
  const Held<SystemTexture> system(systemTextureOf(target));
  const Use writing(system.get(), true);
  if (system) {
    system->noteDirty(true);
  }
  return originalGetFrontBufferData(device, chain, target);
}

HRESULT STDMETHODCALLTYPE beginStateBlockDetour(IDirect3DDevice9* device) {
  isRecordingState = true;
  return originalBeginStateBlock(device);
}

HRESULT STDMETHODCALLTYPE endStateBlockDetour(IDirect3DDevice9* device, IDirect3DStateBlock9** block) {
  isRecordingState = false;
  return originalEndStateBlock(device, block);
}

HRESULT STDMETHODCALLTYPE getTextureDetour(IDirect3DDevice9* device, DWORD sampler, IDirect3DBaseTexture9** texture) {
  const HRESULT result = originalGetTexture(device, sampler, texture);
  if (SUCCEEDED(result)) {
    const Held<StoodInFor> own(objectOf<StoodInFor>(*texture, stoodInForKey));
    if (own) {
      (*texture)->Release();
      *texture = own->texture;
      (*texture)->AddRef();
    }
  }
  return result;
}

// On a device with its own lock, and on any while the game records a state block, SetTexture has other code.
template <bool isLocking>
struct BindDetour {
  static inline SetTextureFunction originalSetTexture = nullptr;

  static HRESULT STDMETHODCALLTYPE setTexture(IDirect3DDevice9* device, DWORD sampler, IDirect3DBaseTexture9* texture) {
    const size_t index = samplerIndex(sampler);
    if (!isRecordingState && index < samplerCount) {
      boundTextures[index] = texture;
    }
    const Held<CardTexture> card(cardTextureOf(texture));
    return originalSetTexture(device, sampler, card ? card->inUse() : texture);
  }

  static void install(IDirect3DDevice9* device) {
    hookMethod(isLocking ? "IDirect3DDevice9::SetTexture (locking)" : "IDirect3DDevice9::SetTexture", device, deviceSetTextureSlot,
      &setTexture, &originalSetTexture);
  }
};

void beginLock(SystemTexture& system, const RECT* rectangle, DWORD flags) {
  const bool isWriting = (flags & D3DLOCK_READONLY) == 0;
  system.beginUse(isWriting);
  if (isWriting && (flags & D3DLOCK_NO_DIRTY_UPDATE) != 0) {
    system.noteHiddenWrite();
  } else if (isWriting) {
    system.noteDirty(rectangle == nullptr);
  }
}

HRESULT STDMETHODCALLTYPE lockTextureDetour(IDirect3DTexture9* texture, UINT level, D3DLOCKED_RECT* locked, const RECT* rectangle,
    DWORD flags) {
  const Held<SystemTexture> system(systemTextureOf(texture));
  if (system) {
    beginLock(*system.get(), rectangle, flags);
  }
  const HRESULT result = originalLockTexture(texture, level, locked, rectangle, flags);
  if (system && FAILED(result)) {
    system->endUse();
  }
  return result;
}

HRESULT STDMETHODCALLTYPE unlockTextureDetour(IDirect3DTexture9* texture, UINT level) {
  const HRESULT result = originalUnlockTexture(texture, level);
  const Held<SystemTexture> system(systemTextureOf(texture));
  if (system && SUCCEEDED(result)) {
    system->endUse();
  }
  return result;
}

HRESULT STDMETHODCALLTYPE addDirtyDetour(IDirect3DTexture9* texture, const RECT* rectangle) {
  const Held<SystemTexture> system(systemTextureOf(texture));
  if (system) {
    system->noteDirty(rectangle == nullptr);
  }
  return originalAddDirty(texture, rectangle);
}

HRESULT STDMETHODCALLTYPE lockSurfaceDetour(IDirect3DSurface9* surface, D3DLOCKED_RECT* locked, const RECT* rectangle, DWORD flags) {
  const Held<SystemTexture> system(systemTextureOf(surface));
  if (system) {
    beginLock(*system.get(), rectangle, flags);
  }
  const HRESULT result = originalLockSurface(surface, locked, rectangle, flags);
  if (system && FAILED(result)) {
    system->endUse();
  }
  return result;
}

HRESULT STDMETHODCALLTYPE unlockSurfaceDetour(IDirect3DSurface9* surface) {
  const HRESULT result = originalUnlockSurface(surface);
  const Held<SystemTexture> system(systemTextureOf(surface));
  if (system && SUCCEEDED(result)) {
    system->endUse();
  }
  return result;
}

HRESULT STDMETHODCALLTYPE getDCDetour(IDirect3DSurface9* surface, HDC* context) {
  const Held<SystemTexture> system(systemTextureOf(surface));
  if (system) {
    beginLock(*system.get(), nullptr, 0);
  }
  const HRESULT result = originalGetDC(surface, context);
  if (system && FAILED(result)) {
    system->endUse();
  }
  return result;
}

HRESULT STDMETHODCALLTYPE releaseDCDetour(IDirect3DSurface9* surface, HDC context) {
  const HRESULT result = originalReleaseDC(surface, context);
  const Held<SystemTexture> system(systemTextureOf(surface));
  if (system && SUCCEEDED(result)) {
    system->endUse();
  }
  return result;
}

void hookSampleTexture(IDirect3DDevice9* device) {
  const UINT size = 4;
  IDirect3DTexture9* texture = nullptr;
  IDirect3DSurface9* surface = nullptr;
  requireResult(device->CreateTexture(size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &texture, nullptr), "A sample texture");
  requireResult(texture->GetSurfaceLevel(0, &surface), "A sample surface");
  hookMethod("IDirect3DTexture9::LockRect", texture, textureLockSlot, &lockTextureDetour, &originalLockTexture);
  hookMethod("IDirect3DTexture9::UnlockRect", texture, textureUnlockSlot, &unlockTextureDetour, &originalUnlockTexture);
  hookMethod("IDirect3DTexture9::AddDirtyRect", texture, textureAddDirtySlot, &addDirtyDetour, &originalAddDirty);
  hookMethod("IDirect3DSurface9::LockRect", surface, surfaceLockSlot, &lockSurfaceDetour, &originalLockSurface);
  hookMethod("IDirect3DSurface9::UnlockRect", surface, surfaceUnlockSlot, &unlockSurfaceDetour, &originalUnlockSurface);
  hookMethod("IDirect3DSurface9::GetDC", surface, surfaceGetDCSlot, &getDCDetour, &originalGetDC);
  hookMethod("IDirect3DSurface9::ReleaseDC", surface, surfaceReleaseDCSlot, &releaseDCDetour, &originalReleaseDC);
  surface->Release();
  texture->Release();
}

void hookDevice(IDirect3DDevice9* device, bool isLocking) {
  IDirect3DStateBlock9* recorded = nullptr;
  queueHooks();
  if (!isLocking) {
    BindDetour<false>::install(device);
  }
  requireResult(device->BeginStateBlock(), "BeginStateBlock");
  BindDetour<true>::install(device);
  requireResult(device->EndStateBlock(&recorded), "EndStateBlock");
  recorded->Release();
  hookSampleTexture(device);
  hookMethod("IDirect3DDevice9::CreateTexture", device, deviceCreateTextureSlot, &createTextureDetour, &originalCreateTexture);
  hookMethod("IDirect3DDevice9::UpdateSurface", device, deviceUpdateSurfaceSlot, &updateSurfaceDetour, &originalUpdateSurface);
  hookMethod("IDirect3DDevice9::UpdateTexture", device, deviceUpdateTextureSlot, &updateTextureDetour, &originalUpdateTexture);
  hookMethod("IDirect3DDevice9::GetRenderTargetData", device, deviceGetRenderTargetDataSlot, &getRenderTargetDataDetour,
    &originalGetRenderTargetData);
  hookMethod("IDirect3DDevice9::GetFrontBufferData", device, deviceGetFrontBufferDataSlot, &getFrontBufferDataDetour,
    &originalGetFrontBufferData);
  hookMethod("IDirect3DDevice9::StretchRect", device, deviceStretchRectSlot, &stretchRectDetour, &originalStretchRect);
  hookMethod("IDirect3DDevice9::BeginStateBlock", device, deviceBeginStateBlockSlot, &beginStateBlockDetour, &originalBeginStateBlock);
  hookMethod("IDirect3DDevice9::EndStateBlock", device, deviceEndStateBlockSlot, &endStateBlockDetour, &originalEndStateBlock);
  hookMethod("IDirect3DDevice9::GetTexture", device, deviceGetTextureSlot, &getTextureDetour, &originalGetTexture);
  hookPresents(device, &presentDetour, &originalPresent, &swapChainPresentDetour, &originalSwapChainPresent);
  applyQueuedHooks();
}

// The same for every process that draws on the same card.
std::string nameOfAdapter(IDirect3DDevice9* device) {
  D3DDEVICE_CREATION_PARAMETERS creation = {};
  IDirect3D9* direct3D = nullptr;
  IDirect3D9Ex* extended = nullptr;
  LUID identifier = {};
  requireResult(device->GetCreationParameters(&creation), "GetCreationParameters");
  requireResult(device->GetDirect3D(&direct3D), "GetDirect3D");
  requireResult(direct3D->QueryInterface(__uuidof(IDirect3D9Ex), reinterpret_cast<void**>(&extended)), "QueryInterface");
  requireResult(extended->GetAdapterLUID(creation.AdapterOrdinal, &identifier), "GetAdapterLUID");
  extended->Release();
  direct3D->Release();
  char name[32];
  snprintf(name, sizeof(name), "%lx.%lx", static_cast<unsigned long>(identifier.HighPart), identifier.LowPart);
  return name;
}

const char* reasonNotToShare(IDirect3DDevice9* device) {
  IDirect3DDevice9Ex* extended = nullptr;
  if (FAILED(device->QueryInterface(__uuidof(IDirect3DDevice9Ex), reinterpret_cast<void**>(&extended)))) {
    return "displayGuardDoesNotFlip";
  }
  extended->Release();
  return !SwappableMemory::isAvailable() ? "windowsTooOld" : !hasContentKeys() ? "processorTooOld" : nullptr;
}

HRESULT STDMETHODCALLTYPE createDeviceDetour(IDirect3D9* direct3D, UINT adapter, D3DDEVTYPE type, HWND window, DWORD behavior,
    D3DPRESENT_PARAMETERS* parameters, IDirect3DDevice9** device) {
  const HRESULT result = originalCreateDevice(direct3D, adapter, type, window, behavior, parameters, device);
  if (FAILED(result) || device == nullptr) {
    return result;
  }
  const char* const reason = reasonNotToShare(*device);
  if (reason != nullptr) {
    writeLogLine("WARN", "nothingShared reason=%s", reason);
    return result;
  }
  adapterName = nameOfAdapter(*device);
  hookDevice(*device, (behavior & D3DCREATE_MULTITHREADED) != 0);
  writeLogLine("INFO", "sharing adapter=%s", adapterName.c_str());
  return result;
}

void onDirect3DCreated(IDirect3D9* direct3D) {
  hookMethod("IDirect3D9::CreateDevice", direct3D, direct3DCreateDeviceSlot, &createDeviceDetour, &originalCreateDevice);
}

}

void installTextureHooks(const Configuration& loadedConfiguration) {
  configuration = loadedConfiguration;
  if (!configuration.shareSystemMemory && !configuration.shareGraphicsMemory) {
    writeLogLine("INFO", "assetShareOff");
    return;
  }
  whenDirect3D9IsCreated(&onDirect3DCreated);
}
