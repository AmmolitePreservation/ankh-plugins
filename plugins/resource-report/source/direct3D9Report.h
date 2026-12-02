#pragma once

#include <cstddef>

// A Direct3D 9 game: frames at its presents, draw calls, and the textures, buffers and render targets it creates, by
// size. Direct3D 9 frees a resource at its last Release, which the report does not follow, so its uploads are
// creations and it counts nothing live. initializeHookRegistry comes first.
void installDirect3D9Report();

// Bytes one level-0 surface of a Direct3D 9 format and size takes, compressed (DXT) formats included; 4 a pixel for a
// format it does not know.
size_t direct3D9SurfaceBytes(unsigned long format, unsigned width, unsigned height);
