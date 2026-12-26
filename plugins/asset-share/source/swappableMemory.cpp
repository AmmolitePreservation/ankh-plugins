#include "swappableMemory.h"

#include "fatalError.h"

#include <cstring>

typedef PVOID (WINAPI* VirtualAlloc2Function)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
typedef PVOID (WINAPI* MapViewOfFile3Function)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
typedef BOOL (WINAPI* UnmapViewOfFile2Function)(HANDLE, PVOID, ULONG);

struct MemoryFunctions {
  VirtualAlloc2Function allocate;
  MapViewOfFile3Function map;
  UnmapViewOfFile2Function unmap;
};

// Not in the import libraries of older Windows, so asked for by name.
static const MemoryFunctions& memoryFunctions() {
  static const MemoryFunctions functions = [] {
    const HMODULE module = GetModuleHandleA("kernelbase.dll");
    return MemoryFunctions{ reinterpret_cast<VirtualAlloc2Function>(GetProcAddress(module, "VirtualAlloc2")),
      reinterpret_cast<MapViewOfFile3Function>(GetProcAddress(module, "MapViewOfFile3")),
      reinterpret_cast<UnmapViewOfFile2Function>(GetProcAddress(module, "UnmapViewOfFile2")) };
  }();
  return functions;
}

static size_t wholePages(size_t byteCount) {
  const size_t page = 4096;
  return (byteCount + page - 1) / page * page;
}

static void allocateIn(void* placeholder, size_t byteCount) {
  if (memoryFunctions().allocate(GetCurrentProcess(), placeholder, byteCount, MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE,
      nullptr, 0) == nullptr) {
    fatalError("No memory for a texture of %zu bytes (error %lu)", byteCount, GetLastError());
  }
}

bool SwappableMemory::isAvailable() {
  const MemoryFunctions& functions = memoryFunctions();
  return functions.allocate != nullptr && functions.map != nullptr && functions.unmap != nullptr;
}

SwappableMemory::SwappableMemory(size_t byteCount) : pageBytes(wholePages(byteCount)) {
  place = memoryFunctions().allocate(GetCurrentProcess(), nullptr, pageBytes, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0);
  if (place == nullptr) {
    fatalError("No addresses left for a texture of %zu bytes (error %lu)", byteCount, GetLastError());
  }
  allocateIn(place, pageBytes);
}

SwappableMemory::~SwappableMemory() {
  if (isView) {
    UnmapViewOfFile(place);
  } else {
    VirtualFree(place, 0, MEM_RELEASE);
  }
}

void SwappableMemory::show(HANDLE section) {
  if (!VirtualFree(place, pageBytes, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
    fatalError("A texture's memory could not be given back (error %lu)", GetLastError());
  }
  if (memoryFunctions().map(section, GetCurrentProcess(), place, 0, pageBytes, MEM_REPLACE_PLACEHOLDER, PAGE_READONLY, nullptr, 0) != place) {
    fatalError("A texture's shared memory could not be shown (error %lu)", GetLastError());
  }
  isView = true;
}

void SwappableMemory::takeBack(HANDLE section) {
  if (!memoryFunctions().unmap(GetCurrentProcess(), place, MEM_PRESERVE_PLACEHOLDER)) {
    fatalError("A texture's shared memory could not be left (error %lu)", GetLastError());
  }
  allocateIn(place, pageBytes);
  isView = false;
  const void* const contents = MapViewOfFile(section, FILE_MAP_READ, 0, 0, pageBytes);
  if (contents == nullptr) {
    fatalError("A texture's shared memory could not be read (error %lu)", GetLastError());
  }
  memcpy(place, contents, pageBytes);
  UnmapViewOfFile(contents);
}
