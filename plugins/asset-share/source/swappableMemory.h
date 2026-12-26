#pragma once

#include <windows.h>

#include <cstddef>

// Memory at an address that stays the same while what is behind it changes: private pages, or a read-only view of a section
// other processes see too. Windows keeps the address taken in between (placeholders, Windows 10 version 1803 on).
class SwappableMemory {
public:
  static bool isAvailable();

  // Private, zeroed.
  explicit SwappableMemory(size_t byteCount);
  ~SwappableMemory();
  SwappableMemory(const SwappableMemory&) = delete;
  SwappableMemory& operator=(const SwappableMemory&) = delete;

  void* address() const {
    return place;
  }
  // What was asked for, up to a whole page.
  size_t size() const {
    return pageBytes;
  }
  bool isShared() const {
    return isView;
  }

  // The private pages go; the section, of size() bytes, holds the same contents. Nothing may use the memory meanwhile.
  void show(HANDLE section);
  // Private pages again, with the contents the section has.
  void takeBack(HANDLE section);

private:
  void* place = nullptr;
  size_t pageBytes;
  bool isView = false;
};
