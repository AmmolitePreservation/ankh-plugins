#pragma once

#include "contentKey.h"
#include "countedObject.h"
#include "textureShape.h"

#include <string>

// A texture on the graphics card as the game asks for it: with one level it fills, and the others, if any, made by Direct3D.
struct CardFormat {
  TextureShape shape;
  UINT levels;
  DWORD usage;

  bool makesOwnLevels() const {
    return (usage & D3DUSAGE_AUTOGENMIPMAP) != 0;
  }
  // About a third more with the smaller levels.
  size_t byteCount() const {
    return makesOwnLevels() ? shape.byteCount() * 4 / 3 : shape.byteCount();
  }
};

// A texture with some contents that a copy of the game has on the graphics card, this one or another.
class OfferedTexture {
public:
  OfferedTexture(const std::string& adapter, const CardFormat& format, const ContentKey& key);
  ~OfferedTexture();
  OfferedTexture(const OfferedTexture&) = delete;
  OfferedTexture& operator=(const OfferedTexture&) = delete;

  // What Direct3D opens it by; null when there is none.
  HANDLE handle() const {
    return shareHandle;
  }
  // Counts this process among those that have it, now that Direct3D has opened it: the section to keep for as long, or null
  // when nobody else had it any more, for then the handle may already mean another texture.
  HANDLE accept();

private:
  HANDLE section = nullptr;
  HANDLE shareHandle = nullptr;
};

// One of the game's textures on the graphics card. While another one stands in for it, its own is never touched, and one
// never touched takes no memory there. The lock keeps the frame that offers it and the thread that changes it apart.
class CardTexture final : public CountedObject {
public:
  CardTexture(const CardFormat& cardFormat, IDirect3DTexture9* gamesTexture, HANDLE gamesHandle);

  // What is bound and changed: the stand-in, or the game's own.
  IDirect3DTexture9* inUse() const {
    return standIn != nullptr ? standIn : texture;
  }

  // The contents the one in use has: key's, or some that are not known.
  void noteContents(const ContentKey* contents);
  bool isKnownToBeWhole() const {
    return isKnown;
  }
  bool hasContents(const ContentKey& contents) const {
    return isKnown && key == contents;
  }
  // Grows with every change.
  unsigned long long version() const {
    return changes;
  }

  // Lets other copies open the one in use, unless it has changed since version.
  void offer(const std::string& adapter, unsigned long long offeredVersion);

  // Before the one in use changes. False when others have it open, which must not see the change: then it is left to them,
  // and the game's own is in use again unless that is the one left.
  bool makeExclusive();
  bool isOwnLeft() const {
    return isOwnGone;
  }

  // Has another texture stand in: one opened from an offer, with its section, or a new one with its handle. The game's
  // texture must hold it.
  void useOpened(IDirect3DTexture9* opened, HANDLE openedSection, const ContentKey& contents);
  void useNew(IDirect3DTexture9* made, HANDLE madeHandle);

  // The game's; gone when this is only held by an offer under way.
  IDirect3DTexture9* const texture;
  const CardFormat format;
  // Of this process's card textures.
  const unsigned long long number;

protected:
  ~CardTexture() override;

private:
  void leaveOffer();
  void closeOffer();

  SRWLOCK lock = SRWLOCK_INIT;
  const HANDLE ownHandle;
  IDirect3DTexture9* standIn = nullptr;
  // Of the stand-in, if it was made here.
  HANDLE standInHandle = nullptr;
  bool isOwnGone = false;
  HANDLE section = nullptr;
  bool isOpened = false;
  ContentKey key = {};
  bool isKnown = false;
  unsigned long long changes = 0;
};

struct CardTotals {
  long textures;
  long openedTextures;
  long long openedBytes;
  long offeredTextures;
  long long offeredBytes;
};

CardTotals cardTotals();
