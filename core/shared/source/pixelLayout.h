#pragma once

#include <windows.h>
#include <d3d9.h>

// How a Direct3D 9 format lays its pixels out in memory: in blocks of so many pixels and bytes.
struct PixelLayout {
  UINT blockWidth;
  UINT blockHeight;
  UINT blockBytes;
};

// Of a color format; blockBytes is 0 for one it does not know, depth formats among them.
PixelLayout pixelLayoutOf(D3DFORMAT format);
