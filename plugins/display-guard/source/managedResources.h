#pragma once

#include <d3d9.h>

#include <cstddef>

// Direct3D 9Ex has no managed pool. Where the game asks for a managed texture or buffer it gets one in system memory,
// which it locks, reads and releases like any other; binding it binds its twin on the graphics card, brought up to date
// before the next draw.
//
// Direct3D has two versions of the methods that bind something or lock a buffer: one that takes the device's lock, for
// devices made with D3DCREATE_MULTITHREADED and while a state block is recorded, and one that does not. A device of each
// kind gives the hooks both.
void installManagedResources(IDirect3DDevice9* device, IDirect3DDevice9* multithreadedDevice);

struct ManagedTotals {
  size_t textures;
  size_t buffers;
  unsigned long long textureUpdates;
  unsigned long long bufferUpdates;
  unsigned long long bufferUpdateBytes;
  // Buffers filled again while the graphics card may have been reading them, which waits for it.
  unsigned long long bufferWaits;
};

ManagedTotals managedTotals();
