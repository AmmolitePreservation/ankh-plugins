#pragma once

#include "contentKey.h"
#include "countedObject.h"
#include "swappableMemory.h"
#include "textureShape.h"

#include <vector>

// The memory of one of the game's textures in system memory. While nobody has written to it for a while it is a view of
// contents every copy of the game shares.
class SystemTexture final : public CountedObject {
public:
  explicit SystemTexture(const TextureShape& textureShape);

  void* address() const {
    return memory.address();
  }

  // Around every use the game or Direct3D makes of the memory. A write makes it private first.
  void beginUse(bool isWriting);
  void endUse();

  // What the game told Direct3D of its writes, which is all UpdateTexture copies.
  void noteDirty(bool isWhole);
  void noteHiddenWrite();

  // Of the contents now; nobody may be writing.
  ContentKey key();

  // The part of its contents a texture on the graphics card has. target: the card texture's number.
  bool isAllIn(unsigned long long target, bool wasAllIn) const {
    return !hasHiddenWrites && (isWhollyDirty || (lastTarget == target && wasAllIn));
  }
  void noteCopied(unsigned long long target);
  void noteSkipped(unsigned long long target) {
    lastTarget = target;
  }

  bool isLeftAlone(ULONGLONG now) const;
  // Shares it if it has been left alone long enough; the bytes this has read, 0 when it did nothing.
  size_t shareWhenIdle(ULONGLONG now);

  const TextureShape shape;

protected:
  ~SystemTexture() override;

private:
  SRWLOCK lock = SRWLOCK_INIT;
  SwappableMemory memory;
  HANDLE section = nullptr;
  unsigned users = 0;
  bool isBeingWritten = false;
  unsigned long long version = 1;
  unsigned long long keyVersion = 0;
  ContentKey knownKey = {};
  ULONGLONG usedAt = 0;
  unsigned timesTakenBack = 0;
  bool isWhollyDirty = true;
  bool hasHiddenWrites = false;
  unsigned long long lastTarget = 0;
};

// Shares some that are idle, a few milliseconds' worth; to be called every frame.
void shareIdleTextures();

struct SystemTotals {
  size_t textures;
  size_t bytes;
  size_t sharedTextures;
  size_t sharedBytes;
};

SystemTotals systemTotals();
