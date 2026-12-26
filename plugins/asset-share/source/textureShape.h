#pragma once

#include "pixelLayout.h"

#include <cstddef>
#include <string>

// A texture of one level, by what two of them must have in common to be the same.
struct TextureShape {
  UINT width;
  UINT height;
  D3DFORMAT format;

  bool operator==(const TextureShape& other) const {
    return width == other.width && height == other.height && format == other.format;
  }
  // Without space between rows, as Direct3D takes them in memory it is given.
  size_t byteCount() const;
  // Part of the names the copies of the game find each other's textures by.
  std::string text() const;
};

// Smaller ones cost as much in objects and pages as they would save, and Direct3D takes memory it is given only with rows of
// whole 4-byte units.
bool isWorthSharing(const TextureShape& shape);
