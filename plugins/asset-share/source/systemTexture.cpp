#include "systemTexture.h"

#include "fatalError.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>

static const ULONGLONG idleMilliseconds = 5000;
// One the game keeps writing to is left private.
static const unsigned timesTakenBackLimit = 3;

static SRWLOCK listLock = SRWLOCK_INIT;
static std::vector<SystemTexture*> systemTextures;
static std::atomic<size_t> totalBytes = 0;
static std::atomic<size_t> sharedCount = 0;
static std::atomic<size_t> sharedBytes = 0;

namespace {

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

// The section with these contents, made if there is none. Another copy of the game may still be filling the one there is;
// only equal contents prove that it is done, and that the key does not deceive. Null for not now.
HANDLE sectionWith(const std::string& name, const void* contents, size_t byteCount) {
  const HANDLE section = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(byteCount), name.c_str());
  const DWORD error = GetLastError();
  if (section == nullptr) {
    fatalError("The shared memory %s could not be made (error %lu)", name.c_str(), error);
  }
  const bool isNew = error != ERROR_ALREADY_EXISTS;
  void* const view = MapViewOfFile(section, isNew ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, byteCount);
  if (view == nullptr) {
    fatalError("The shared memory %s could not be opened (error %lu)", name.c_str(), GetLastError());
  }
  if (isNew) {
    memcpy(view, contents, byteCount);
  }
  const bool isSame = isNew || memcmp(view, contents, byteCount) == 0;
  UnmapViewOfFile(view);
  if (!isSame) {
    CloseHandle(section);
    return nullptr;
  }
  return section;
}

}

SystemTexture::SystemTexture(const TextureShape& textureShape) : shape(textureShape), memory(textureShape.byteCount()), usedAt(GetTickCount64()) {
  totalBytes += memory.size();
  const Locked held(listLock);
  systemTextures.push_back(this);
}

SystemTexture::~SystemTexture() {
  {
    const Locked held(listLock);
    const auto place = std::find(systemTextures.begin(), systemTextures.end(), this);
    *place = systemTextures.back();
    systemTextures.pop_back();
  }
  totalBytes -= memory.size();
  if (memory.isShared()) {
    sharedCount--;
    sharedBytes -= memory.size();
    CloseHandle(section);
  }
}

void SystemTexture::beginUse(bool isWriting) {
  const Locked held(lock);
  if (isWriting && memory.isShared()) {
    memory.takeBack(section);
    CloseHandle(section);
    section = nullptr;
    sharedCount--;
    sharedBytes -= memory.size();
    timesTakenBack++;
  }
  isBeingWritten = isBeingWritten || isWriting;
  users++;
}

void SystemTexture::endUse() {
  const Locked held(lock);
  users--;
  if (users == 0) {
    usedAt = GetTickCount64();
    if (isBeingWritten) {
      isBeingWritten = false;
      version++;
    }
  }
}

void SystemTexture::noteDirty(bool isWhole) {
  if (isWhole) {
    isWhollyDirty = true;
    hasHiddenWrites = false;
  }
}

void SystemTexture::noteHiddenWrite() {
  hasHiddenWrites = true;
}

ContentKey SystemTexture::key() {
  const Locked held(lock);
  if (keyVersion != version) {
    knownKey = contentKeyOf(memory.address(), shape.byteCount());
    keyVersion = version;
  }
  return knownKey;
}

void SystemTexture::noteCopied(unsigned long long target) {
  isWhollyDirty = false;
  lastTarget = target;
}

bool SystemTexture::isLeftAlone(ULONGLONG now) const {
  return users == 0 && !memory.isShared() && timesTakenBack < timesTakenBackLimit && now >= usedAt + idleMilliseconds;
}

size_t SystemTexture::shareWhenIdle(ULONGLONG now) {
  const Locked held(lock);
  if (!isLeftAlone(now)) {
    return 0;
  }
  if (keyVersion != version) {
    knownKey = contentKeyOf(memory.address(), shape.byteCount());
    keyVersion = version;
  }
  section = sectionWith("Local\\ankh-asset-memory-" + shape.text() + "-" + contentKeyText(knownKey), memory.address(), memory.size());
  if (section == nullptr) {
    usedAt = now;
    return memory.size();
  }
  memory.show(section);
  sharedCount++;
  sharedBytes += memory.size();
  return memory.size();
}

void shareIdleTextures() {
  static ULONGLONG lookedAt = 0;
  static std::vector<SystemTexture*> candidates;
  const ULONGLONG millisecondsBetweenLooks = 1000;
  const size_t bytesPerFrame = 8 * 1024 * 1024;
  const ULONGLONG now = GetTickCount64();
  if (candidates.empty()) {
    if (now - lookedAt < millisecondsBetweenLooks) {
      return;
    }
    lookedAt = now;
    const Locked held(listLock);
    for (SystemTexture* const texture : systemTextures) {
      if (texture->isLeftAlone(now) && texture->holdIfAlive()) {
        candidates.push_back(texture);
      }
    }
  }
  for (size_t bytes = 0; !candidates.empty() && bytes < bytesPerFrame;) {
    const Held<SystemTexture> texture(candidates.back());
    candidates.pop_back();
    bytes += texture->shareWhenIdle(now);
  }
}

SystemTotals systemTotals() {
  const Locked held(listLock);
  return { systemTextures.size(), totalBytes, sharedCount, sharedBytes };
}
