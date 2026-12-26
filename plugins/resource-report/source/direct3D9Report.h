#pragma once

#include <cstddef>

// A Direct3D 9 game: frames at its presents, draw calls, and the textures, buffers and surfaces it creates, by size, until
// they end. What it writes into them is not followed, so its uploads are creations. initializeHookRegistry comes first.
void installDirect3D9Report();

// The resources alive now, by kind and pool, and the kinds of texture and surface that take the most.
void writeDirect3D9Resources();

// Bytes one level-0 surface of a Direct3D 9 format and size takes, compressed (DXT) formats included; 0 for a format it
// does not know.
size_t direct3D9SurfaceBytes(unsigned long format, unsigned width, unsigned height);
