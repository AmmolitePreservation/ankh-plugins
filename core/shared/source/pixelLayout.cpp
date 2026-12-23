#include "pixelLayout.h"

PixelLayout pixelLayoutOf(D3DFORMAT format) {
  switch (static_cast<DWORD>(format)) {
    case D3DFMT_A8:
    case D3DFMT_L8:
    case D3DFMT_P8:
    case D3DFMT_A4L4:
    case D3DFMT_R3G3B2:
      return { 1, 1, 1 };
    case D3DFMT_R5G6B5:
    case D3DFMT_X1R5G5B5:
    case D3DFMT_A1R5G5B5:
    case D3DFMT_A4R4G4B4:
    case D3DFMT_X4R4G4B4:
    case D3DFMT_A8R3G3B2:
    case D3DFMT_A8P8:
    case D3DFMT_A8L8:
    case D3DFMT_L16:
    case D3DFMT_V8U8:
    case D3DFMT_L6V5U5:
    case D3DFMT_R16F:
    case D3DFMT_CxV8U8:
      return { 1, 1, 2 };
    case D3DFMT_R8G8B8:
      return { 1, 1, 3 };
    case D3DFMT_A8R8G8B8:
    case D3DFMT_X8R8G8B8:
    case D3DFMT_A8B8G8R8:
    case D3DFMT_X8B8G8R8:
    case D3DFMT_A2R10G10B10:
    case D3DFMT_A2B10G10R10:
    case D3DFMT_G16R16:
    case D3DFMT_G16R16F:
    case D3DFMT_R32F:
    case D3DFMT_X8L8V8U8:
    case D3DFMT_Q8W8V8U8:
    case D3DFMT_V16U16:
    case D3DFMT_A2W10V10U10:
      return { 1, 1, 4 };
    case D3DFMT_A16B16G16R16:
    case D3DFMT_A16B16G16R16F:
    case D3DFMT_Q16W16V16U16:
    case D3DFMT_G32R32F:
      return { 1, 1, 8 };
    case D3DFMT_A32B32G32R32F:
      return { 1, 1, 16 };
    case D3DFMT_UYVY:
    case D3DFMT_YUY2:
    case D3DFMT_R8G8_B8G8:
    case D3DFMT_G8R8_G8B8:
      return { 2, 1, 4 };
    case D3DFMT_DXT1:
    case MAKEFOURCC('A', 'T', 'I', '1'):
      return { 4, 4, 8 };
    case D3DFMT_DXT2:
    case D3DFMT_DXT3:
    case D3DFMT_DXT4:
    case D3DFMT_DXT5:
    case MAKEFOURCC('A', 'T', 'I', '2'):
      return { 4, 4, 16 };
    default:
      return { 1, 1, 0 };
  }
}
