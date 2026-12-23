#pragma once

#include <d3d9.h>

// Direct3D 9Ex has no managed pool. Where the game asks for a managed texture or buffer it gets one on the graphics card,
// with a copy of its contents in plain memory beside it: that is what the game locks, reads and writes, and what it has
// written goes to the graphics card at the unlock. A buffer the game only writes to needs no copy. (A texture of Direct3D's
// own in system memory in place of the copy takes about 40 KB more than its pixels, and games have thousands.)

// Installs the hooks with resources of the device the game is about to get, made with these behavior flags. Direct3D has
// other code for locking buffers on a device with its own lock (D3DCREATE_MULTITHREADED) and on one that processes vertices
// in software.
void installManagedResources(IDirect3DDevice9* device, DWORD behaviorFlags);

// The textures kept for passing contents to the graphics card each hold a reference on the device, which the game's own
// count must leave out, and end with it.
ULONG managedPassageReferences(IDirect3DDevice9* device);
void releaseManagedPassages(IDirect3DDevice9* device);

struct ManagedTotals {
  long textures;
  long buffers;
  // What the copies take, and what has gone to the graphics card since the start.
  long long copyBytes;
  long long uploads;
  long long uploadedBytes;
};

ManagedTotals managedTotals();
