#include "cardTexture.h"

#include "fatalError.h"

#include <atomic>

namespace {

// In a section named by the contents, alive for as long as a process that has the texture keeps it open. Whoever ends
// without a word closes it with everything else.
struct Offer {
  volatile LONG holders;
  // Direct3D's handles for this are numbers of 32 bits that mean the same in every process.
  DWORD shareHandle;
};

class OfferView {
public:
  explicit OfferView(HANDLE section) : offer(static_cast<Offer*>(MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(Offer)))) {
    if (offer == nullptr) {
      fatalError("A shared texture's section could not be read (error %lu)", GetLastError());
    }
  }
  ~OfferView() {
    UnmapViewOfFile(offer);
  }
  OfferView(const OfferView&) = delete;
  OfferView& operator=(const OfferView&) = delete;
  Offer* operator->() const {
    return offer;
  }

private:
  Offer* const offer;
};

std::string offerName(const std::string& adapter, const CardFormat& format, const ContentKey& key) {
  return "Local\\ankh-asset-card-" + adapter + "-" + format.shape.text() + "-" + std::to_string(format.levels) + "-" +
    std::to_string(format.usage) + "-" + contentKeyText(key);
}

std::atomic<unsigned long long> numbersGiven = 0;
std::atomic<long> cardTextures = 0;
std::atomic<long> openedTextures = 0;
std::atomic<long long> openedBytes = 0;
std::atomic<long> offeredTextures = 0;
std::atomic<long long> offeredBytes = 0;

class Locked {
public:
  explicit Locked(SRWLOCK& heldLock) : lock(heldLock) {
    AcquireSRWLockExclusive(&lock);
  }
  ~Locked() {
    ReleaseSRWLockExclusive(&lock);
  }
  Locked(const Locked&) = delete;
  Locked& operator=(const Locked&) = delete;

private:
  SRWLOCK& lock;
};

}

CardTexture::CardTexture(const CardFormat& cardFormat, IDirect3DTexture9* gamesTexture, HANDLE gamesHandle) : texture(gamesTexture),
    format(cardFormat), number(++numbersGiven), ownHandle(gamesHandle) {
  cardTextures++;
}

CardTexture::~CardTexture() {
  if (section != nullptr) {
    leaveOffer();
  }
  cardTextures--;
}

void CardTexture::leaveOffer() {
  InterlockedDecrement(&OfferView(section)->holders);
  closeOffer();
}

void CardTexture::closeOffer() {
  CloseHandle(section);
  section = nullptr;
  (isOpened ? openedTextures : offeredTextures)--;
  (isOpened ? openedBytes : offeredBytes) -= static_cast<long long>(format.byteCount());
}

void CardTexture::noteContents(const ContentKey* contents) {
  const Locked held(lock);
  changes++;
  isKnown = contents != nullptr;
  if (isKnown) {
    key = *contents;
  }
}

void CardTexture::offer(const std::string& adapter, unsigned long long offeredVersion) {
  const Locked held(lock);
  const HANDLE handle = standIn != nullptr ? standInHandle : ownHandle;
  if (offeredVersion != changes || section != nullptr || !isKnown || handle == nullptr) {
    return;
  }
  const std::string name = offerName(adapter, format, key);
  const HANDLE made = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Offer), name.c_str());
  const DWORD error = GetLastError();
  if (made == nullptr) {
    fatalError("The section %s could not be made (error %lu)", name.c_str(), error);
  }
  if (error == ERROR_ALREADY_EXISTS) {
    CloseHandle(made);
    return;
  }
  const OfferView view(made);
  view->shareHandle = static_cast<DWORD>(reinterpret_cast<uintptr_t>(handle));
  InterlockedExchange(&view->holders, 1);
  section = made;
  isOpened = false;
  offeredTextures++;
  offeredBytes += static_cast<long long>(format.byteCount());
}

bool CardTexture::makeExclusive() {
  const Locked held(lock);
  changes++;
  if (section == nullptr) {
    return true;
  }
  if (InterlockedCompareExchange(&OfferView(section)->holders, 0, 1) == 1) {
    closeOffer();
    return true;
  }
  leaveOffer();
  isOwnGone = isOwnGone || standIn == nullptr;
  standIn = nullptr;
  standInHandle = nullptr;
  return false;
}

void CardTexture::useOpened(IDirect3DTexture9* opened, HANDLE openedSection, const ContentKey& contents) {
  const Locked held(lock);
  changes++;
  standIn = opened;
  standInHandle = nullptr;
  section = openedSection;
  isOpened = true;
  key = contents;
  isKnown = true;
  openedTextures++;
  openedBytes += static_cast<long long>(format.byteCount());
}

void CardTexture::useNew(IDirect3DTexture9* made, HANDLE madeHandle) {
  const Locked held(lock);
  standIn = made;
  standInHandle = madeHandle;
}

OfferedTexture::OfferedTexture(const std::string& adapter, const CardFormat& format, const ContentKey& key)
    : section(OpenFileMappingA(FILE_MAP_WRITE, FALSE, offerName(adapter, format, key).c_str())) {
  if (section != nullptr) {
    const OfferView offer(section);
    if (offer->holders > 0) {
      shareHandle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(offer->shareHandle));
    }
  }
}

OfferedTexture::~OfferedTexture() {
  if (section != nullptr) {
    CloseHandle(section);
  }
}

HANDLE OfferedTexture::accept() {
  const OfferView offer(section);
  LONG holders = offer->holders;
  while (holders > 0) {
    const LONG seen = InterlockedCompareExchange(&offer->holders, holders + 1, holders);
    if (seen == holders) {
      const HANDLE accepted = section;
      section = nullptr;
      return accepted;
    }
    holders = seen;
  }
  return nullptr;
}

CardTotals cardTotals() {
  return { cardTextures, openedTextures, openedBytes, offeredTextures, offeredBytes };
}
