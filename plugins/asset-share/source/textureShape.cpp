#include "textureShape.h"

#include <cstdio>

static size_t rowBytes(const TextureShape& shape, const PixelLayout& layout) {
  return static_cast<size_t>((shape.width + layout.blockWidth - 1) / layout.blockWidth) * layout.blockBytes;
}

size_t TextureShape::byteCount() const {
  const PixelLayout layout = pixelLayoutOf(format);
  return rowBytes(*this, layout) * ((height + layout.blockHeight - 1) / layout.blockHeight);
}

std::string TextureShape::text() const {
  char name[64];
  snprintf(name, sizeof(name), "%ux%u-%lx", width, height, static_cast<unsigned long>(format));
  return name;
}

bool isWorthSharing(const TextureShape& shape) {
  const size_t least = 64 * 1024;
  return shape.byteCount() >= least && rowBytes(shape, pixelLayoutOf(shape.format)) % 4 == 0;
}
