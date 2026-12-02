#include "openGLReport.h"

#include "fatalError.h"
#include "hookRegistry.h"
#include "moduleWatch.h"
#include "reportCounters.h"
#include "sessionLog.h"

#include <windows.h>
#include <GL/gl.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <unordered_map>
#include <vector>

namespace {

typedef BOOL (WINAPI* SwapBuffersFunction)(HDC);
typedef PROC (WINAPI* GetProcAddressGLFunction)(LPCSTR);
typedef void (APIENTRY* BindTextureFunction)(GLenum, GLuint);
typedef void (APIENTRY* TexImage2DFunction)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
typedef void (APIENTRY* TexSubImage2DFunction)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
typedef void (APIENTRY* CompressedTexImage2DFunction)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void*);
typedef void (APIENTRY* DeleteNamesFunction)(GLsizei, const GLuint*);
typedef void (APIENTRY* DrawElementsFunction)(GLenum, GLsizei, GLenum, const void*);
typedef void (APIENTRY* DrawArraysFunction)(GLenum, GLint, GLsizei);
typedef void (APIENTRY* DrawRangeElementsFunction)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void*);
typedef void (APIENTRY* BeginFunction)(GLenum);
typedef void (APIENTRY* CallListFunction)(GLuint);
typedef void (APIENTRY* CallListsFunction)(GLsizei, GLenum, const void*);
typedef void (APIENTRY* ActiveTextureFunction)(GLenum);
typedef void (APIENTRY* BindNameFunction)(GLenum, GLuint);
typedef void (APIENTRY* BufferDataFunction)(GLenum, ptrdiff_t, const void*, GLenum);
typedef void (APIENTRY* BufferSubDataFunction)(GLenum, ptrdiff_t, ptrdiff_t, const void*);
typedef void (APIENTRY* RenderbufferStorageFunction)(GLenum, GLenum, GLsizei, GLsizei);

const GLenum textureZero = 0x84C0;
const GLenum textureCubeMap = 0x8513;
const GLenum textureCubeMapFirstFace = 0x8515;
const GLenum textureCubeMapLastFace = 0x851A;
const GLenum textureRectangle = 0x84F5;
const GLenum pixelUnpackBuffer = 0x88EC;
const size_t textureUnitCount = 32;
const size_t levelsPerFace = 64;
const DWORD breakdownPeriodMilliseconds = 30000;
const double bytesPerMegabyte = 1024.0 * 1024.0;

struct TextureRecord {
  std::map<size_t, size_t> imageBytes;
  GLint internalFormat = 0;
  GLsizei width = 0;
  GLsizei height = 0;
};

SRWLOCK stateLock = SRWLOCK_INIT;
std::unordered_map<GLuint, TextureRecord> textures;
std::unordered_map<GLuint, size_t> buffers;
std::unordered_map<GLuint, size_t> renderbuffers;
GLuint boundTextures[textureUnitCount][4] = {};
size_t activeUnit = 0;
std::unordered_map<GLenum, GLuint> boundBuffers;
GLuint boundRenderbuffer = 0;
ULONGLONG lastBreakdownAt = 0;

SwapBuffersFunction originalSwapBuffers = nullptr;
GetProcAddressGLFunction originalGetProcAddress = nullptr;
BindTextureFunction originalBindTexture = nullptr;
TexImage2DFunction originalTexImage2D = nullptr;
TexSubImage2DFunction originalTexSubImage2D = nullptr;
DeleteNamesFunction originalDeleteTextures = nullptr;
DrawElementsFunction originalDrawElements = nullptr;
DrawArraysFunction originalDrawArrays = nullptr;
BeginFunction originalBegin = nullptr;
CallListFunction originalCallList = nullptr;
CallListsFunction originalCallLists = nullptr;
typedef HGLRC (WINAPI* GetCurrentContextFunction)();
GetCurrentContextFunction getCurrentContext = nullptr;

enum ExtensionSlot {
  compressedTexImage2DSlot,
  drawRangeElementsSlot,
  activeTextureSlot,
  bindBufferSlot,
  bufferDataSlot,
  bufferSubDataSlot,
  deleteBuffersSlot,
  bindRenderbufferSlot,
  renderbufferStorageSlot,
  deleteRenderbuffersSlot,
  extensionSlotCount
};

// wglGetProcAddress may give each context its own address for a function, and a game may call one it asked for in
// another context of the same pixel format; the address asked for in the current context is called, else the latest.
struct ExtensionAddresses {
  std::vector<std::pair<HGLRC, PROC>> byContext;
  PROC latest = nullptr;
};

SRWLOCK extensionLock = SRWLOCK_INIT;
ExtensionAddresses extensionAddresses[extensionSlotCount];

template <typename Function>
Function realFunction(ExtensionSlot slot) {
  const HGLRC context = getCurrentContext();
  AcquireSRWLockShared(&extensionLock);
  const ExtensionAddresses& addresses = extensionAddresses[slot];
  PROC address = addresses.latest;
  for (const auto& entry : addresses.byContext) {
    if (entry.first == context) {
      address = entry.second;
    }
  }
  ReleaseSRWLockShared(&extensionLock);
  if (address == nullptr) {
    fatalError("an OpenGL extension function was called before wglGetProcAddress gave it");
  }
  return reinterpret_cast<Function>(address);
}

class StateLock {
public:
  StateLock() { AcquireSRWLockExclusive(&stateLock); }
  ~StateLock() { ReleaseSRWLockExclusive(&stateLock); }
};

size_t bindingIndex(GLenum target) {
  if (target == GL_TEXTURE_1D) {
    return 0;
  }
  if (target == GL_TEXTURE_2D) {
    return 1;
  }
  if (target == textureCubeMap || (target >= textureCubeMapFirstFace && target <= textureCubeMapLastFace)) {
    return 2;
  }
  if (target == textureRectangle) {
    return 3;
  }
  return SIZE_MAX;
}

size_t faceOf(GLenum target) {
  return target >= textureCubeMapFirstFace && target <= textureCubeMapLastFace ? target - textureCubeMapFirstFace : 0;
}

size_t uploadBytes(GLenum format, GLsizei width, GLsizei height) {
  size_t pixel = 4;
  if (format == GL_ALPHA || format == GL_LUMINANCE || format == GL_RED || format == GL_DEPTH_COMPONENT) {
    pixel = 1;
  } else if (format == GL_LUMINANCE_ALPHA) {
    pixel = 2;
  } else if (format == GL_RGB || format == 0x80E0) {
    pixel = 3;
  }
  return pixel * static_cast<size_t>(width) * static_cast<size_t>(height);
}

void recordTextureImage(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, size_t bytes) {
  const size_t binding = bindingIndex(target);
  if (binding == SIZE_MAX || level < 0 || static_cast<size_t>(level) >= levelsPerFace) {
    return;
  }
  StateLock lock;
  const GLuint name = boundTextures[activeUnit][binding];
  auto found = textures.find(name);
  if (found == textures.end()) {
    found = textures.emplace(name, TextureRecord()).first;
    changeLiveTextures(1, 0);
  }
  TextureRecord& record = found->second;
  const size_t key = faceOf(target) * levelsPerFace + static_cast<size_t>(level);
  const auto image = record.imageBytes.find(key);
  const size_t previous = image == record.imageBytes.end() ? 0 : image->second;
  record.imageBytes[key] = bytes;
  if (level == 0) {
    record.internalFormat = internalFormat;
    record.width = width;
    record.height = height;
  }
  changeLiveTextures(0, static_cast<int64_t>(bytes) - static_cast<int64_t>(previous));
}

size_t recordBytes(const TextureRecord& record) {
  size_t total = 0;
  for (const auto& image : record.imageBytes) {
    total += image.second;
  }
  return total;
}

void deleteNames(std::unordered_map<GLuint, size_t>& records, GLsizei count, const GLuint* names,
    void (*change)(int64_t, int64_t)) {
  StateLock lock;
  for (GLsizei index = 0; index < count; index++) {
    const auto found = records.find(names[index]);
    if (found != records.end()) {
      change(-1, -static_cast<int64_t>(found->second));
      records.erase(found);
    }
  }
}

void writeBreakdown() {
  std::map<GLint, std::pair<size_t, size_t>> byFormat;
  std::map<GLsizei, std::pair<size_t, size_t>> bySide;
  size_t mipmapped = 0;
  {
    StateLock lock;
    for (const auto& texture : textures) {
      const TextureRecord& record = texture.second;
      const size_t bytes = recordBytes(record);
      auto& format = byFormat[record.internalFormat];
      format.first++;
      format.second += bytes;
      GLsizei bucket = 1;
      while (bucket < std::max(record.width, record.height)) {
        bucket *= 2;
      }
      auto& side = bySide[bucket];
      side.first++;
      side.second += bytes;
      mipmapped += record.imageBytes.size() > 1 ? 1 : 0;
    }
  }
  for (const auto& format : byFormat) {
    writeLogLine("INFO", "liveTexturesByFormat internalFormat=0x%04X textures=%zu MB=%.1f", static_cast<unsigned>(format.first),
      format.second.first, format.second.second / bytesPerMegabyte);
  }
  for (const auto& side : bySide) {
    writeLogLine("INFO", "liveTexturesBySize longestSideUpTo=%ld textures=%zu MB=%.1f", static_cast<long>(side.first),
      side.second.first, side.second.second / bytesPerMegabyte);
  }
  writeLogLine("INFO", "liveTexturesWithLevels textures=%zu withMoreThanOneImage=%zu", textures.size(), mipmapped);
}

BOOL WINAPI swapBuffersDetour(HDC deviceContext) {
  countFrame();
  const ULONGLONG now = GetTickCount64();
  if (now - lastBreakdownAt >= breakdownPeriodMilliseconds) {
    lastBreakdownAt = now;
    writeBreakdown();
  }
  return originalSwapBuffers(deviceContext);
}

void APIENTRY bindTextureDetour(GLenum target, GLuint name) {
  const size_t binding = bindingIndex(target);
  if (binding != SIZE_MAX) {
    StateLock lock;
    boundTextures[activeUnit][binding] = name;
  }
  originalBindTexture(target, name);
}

void APIENTRY texImage2DDetour(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint border,
    GLenum format, GLenum type, const void* pixels) {
  originalTexImage2D(target, level, internalFormat, width, height, border, format, type, pixels);
  const size_t bytes = openGLImageBytes(internalFormat, width, height);
  recordTextureImage(target, level, internalFormat, width, height, bytes);
  if (pixels != nullptr) {
    countTextureUpload(uploadBytes(format, width, height));
  }
}

void APIENTRY texSubImage2DDetour(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format,
    GLenum type, const void* pixels) {
  originalTexSubImage2D(target, level, x, y, width, height, format, type, pixels);
  countTextureUpload(uploadBytes(format, width, height));
}

void APIENTRY compressedTexImage2DDetour(GLenum target, GLint level, GLenum internalFormat, GLsizei width, GLsizei height,
    GLint border, GLsizei imageSize, const void* data) {
  realFunction<CompressedTexImage2DFunction>(compressedTexImage2DSlot)(target, level, internalFormat, width, height, border, imageSize, data);
  recordTextureImage(target, level, static_cast<GLint>(internalFormat), width, height, static_cast<size_t>(imageSize));
  countTextureUpload(static_cast<size_t>(imageSize));
}

void APIENTRY deleteTexturesDetour(GLsizei count, const GLuint* names) {
  {
    StateLock lock;
    for (GLsizei index = 0; index < count; index++) {
      const auto found = textures.find(names[index]);
      if (found != textures.end()) {
        changeLiveTextures(-1, -static_cast<int64_t>(recordBytes(found->second)));
        textures.erase(found);
      }
    }
  }
  originalDeleteTextures(count, names);
}

void APIENTRY drawElementsDetour(GLenum mode, GLsizei count, GLenum type, const void* indices) {
  countDrawCall();
  originalDrawElements(mode, count, type, indices);
}

void APIENTRY drawArraysDetour(GLenum mode, GLint first, GLsizei count) {
  countDrawCall();
  originalDrawArrays(mode, first, count);
}

void APIENTRY drawRangeElementsDetour(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void* indices) {
  countDrawCall();
  realFunction<DrawRangeElementsFunction>(drawRangeElementsSlot)(mode, start, end, count, type, indices);
}

void APIENTRY beginDetour(GLenum mode) {
  countDrawCall();
  originalBegin(mode);
}

void APIENTRY callListDetour(GLuint list) {
  countDrawCall();
  originalCallList(list);
}

void APIENTRY callListsDetour(GLsizei count, GLenum type, const void* lists) {
  for (GLsizei index = 0; index < count; index++) {
    countDrawCall();
  }
  originalCallLists(count, type, lists);
}

void APIENTRY activeTextureDetour(GLenum texture) {
  const size_t unit = texture - textureZero;
  if (unit >= textureUnitCount) {
    fatalError("glActiveTexture with texture unit %zu; the report tracks %zu", unit, textureUnitCount);
  }
  {
    StateLock lock;
    activeUnit = unit;
  }
  realFunction<ActiveTextureFunction>(activeTextureSlot)(texture);
}

void APIENTRY bindBufferDetour(GLenum target, GLuint name) {
  {
    StateLock lock;
    boundBuffers[target] = name;
  }
  realFunction<BindNameFunction>(bindBufferSlot)(target, name);
}

void APIENTRY bufferDataDetour(GLenum target, ptrdiff_t size, const void* data, GLenum usage) {
  realFunction<BufferDataFunction>(bufferDataSlot)(target, size, data, usage);
  {
    StateLock lock;
    const GLuint name = boundBuffers[target];
    const auto found = buffers.find(name);
    if (found == buffers.end()) {
      buffers.emplace(name, static_cast<size_t>(size));
      changeLiveBuffers(1, size);
    } else {
      changeLiveBuffers(0, static_cast<int64_t>(size) - static_cast<int64_t>(found->second));
      found->second = static_cast<size_t>(size);
    }
  }
  if (data != nullptr && target != pixelUnpackBuffer) {
    countBufferUpload(static_cast<size_t>(size));
  }
}

void APIENTRY bufferSubDataDetour(GLenum target, ptrdiff_t offset, ptrdiff_t size, const void* data) {
  realFunction<BufferSubDataFunction>(bufferSubDataSlot)(target, offset, size, data);
  countBufferUpload(static_cast<size_t>(size));
}

void APIENTRY deleteBuffersDetour(GLsizei count, const GLuint* names) {
  deleteNames(buffers, count, names, &changeLiveBuffers);
  realFunction<DeleteNamesFunction>(deleteBuffersSlot)(count, names);
}

void APIENTRY bindRenderbufferDetour(GLenum target, GLuint name) {
  {
    StateLock lock;
    boundRenderbuffer = name;
  }
  realFunction<BindNameFunction>(bindRenderbufferSlot)(target, name);
}

void APIENTRY renderbufferStorageDetour(GLenum target, GLenum internalFormat, GLsizei width, GLsizei height) {
  realFunction<RenderbufferStorageFunction>(renderbufferStorageSlot)(target, internalFormat, width, height);
  const size_t bytes = openGLImageBytes(static_cast<int>(internalFormat), width, height);
  {
    StateLock lock;
    const auto found = renderbuffers.find(boundRenderbuffer);
    if (found == renderbuffers.end()) {
      renderbuffers.emplace(boundRenderbuffer, bytes);
      changeLiveRenderTargets(1, static_cast<int64_t>(bytes));
    } else {
      changeLiveRenderTargets(0, static_cast<int64_t>(bytes) - static_cast<int64_t>(found->second));
      found->second = bytes;
    }
  }
  countRenderTargetAllocation(bytes);
}

void APIENTRY deleteRenderbuffersDetour(GLsizei count, const GLuint* names) {
  deleteNames(renderbuffers, count, names, &changeLiveRenderTargets);
  realFunction<DeleteNamesFunction>(deleteRenderbuffersSlot)(count, names);
}

struct ExtensionWrapper {
  const char* name;
  ExtensionSlot slot;
  PROC detour;
};

const ExtensionWrapper extensionWrappers[] = {
  { "glCompressedTexImage2D", compressedTexImage2DSlot, reinterpret_cast<PROC>(&compressedTexImage2DDetour) },
  { "glCompressedTexImage2DARB", compressedTexImage2DSlot, reinterpret_cast<PROC>(&compressedTexImage2DDetour) },
  { "glDrawRangeElements", drawRangeElementsSlot, reinterpret_cast<PROC>(&drawRangeElementsDetour) },
  { "glDrawRangeElementsEXT", drawRangeElementsSlot, reinterpret_cast<PROC>(&drawRangeElementsDetour) },
  { "glActiveTexture", activeTextureSlot, reinterpret_cast<PROC>(&activeTextureDetour) },
  { "glActiveTextureARB", activeTextureSlot, reinterpret_cast<PROC>(&activeTextureDetour) },
  { "glBindBuffer", bindBufferSlot, reinterpret_cast<PROC>(&bindBufferDetour) },
  { "glBindBufferARB", bindBufferSlot, reinterpret_cast<PROC>(&bindBufferDetour) },
  { "glBufferData", bufferDataSlot, reinterpret_cast<PROC>(&bufferDataDetour) },
  { "glBufferDataARB", bufferDataSlot, reinterpret_cast<PROC>(&bufferDataDetour) },
  { "glBufferSubData", bufferSubDataSlot, reinterpret_cast<PROC>(&bufferSubDataDetour) },
  { "glBufferSubDataARB", bufferSubDataSlot, reinterpret_cast<PROC>(&bufferSubDataDetour) },
  { "glDeleteBuffers", deleteBuffersSlot, reinterpret_cast<PROC>(&deleteBuffersDetour) },
  { "glDeleteBuffersARB", deleteBuffersSlot, reinterpret_cast<PROC>(&deleteBuffersDetour) },
  { "glBindRenderbuffer", bindRenderbufferSlot, reinterpret_cast<PROC>(&bindRenderbufferDetour) },
  { "glBindRenderbufferEXT", bindRenderbufferSlot, reinterpret_cast<PROC>(&bindRenderbufferDetour) },
  { "glRenderbufferStorage", renderbufferStorageSlot, reinterpret_cast<PROC>(&renderbufferStorageDetour) },
  { "glRenderbufferStorageEXT", renderbufferStorageSlot, reinterpret_cast<PROC>(&renderbufferStorageDetour) },
  { "glDeleteRenderbuffers", deleteRenderbuffersSlot, reinterpret_cast<PROC>(&deleteRenderbuffersDetour) },
  { "glDeleteRenderbuffersEXT", deleteRenderbuffersSlot, reinterpret_cast<PROC>(&deleteRenderbuffersDetour) },
};

PROC WINAPI getProcAddressDetour(LPCSTR name) {
  const PROC real = originalGetProcAddress(name);
  if (real == nullptr || name == nullptr || reinterpret_cast<uintptr_t>(name) <= 0xFFFF) {
    return real;
  }
  for (const ExtensionWrapper& wrapper : extensionWrappers) {
    if (strcmp(name, wrapper.name) == 0) {
      const HGLRC context = getCurrentContext();
      AcquireSRWLockExclusive(&extensionLock);
      ExtensionAddresses& addresses = extensionAddresses[wrapper.slot];
      bool isKnown = false;
      for (auto& entry : addresses.byContext) {
        if (entry.first == context) {
          entry.second = real;
          isKnown = true;
        }
      }
      if (!isKnown) {
        addresses.byContext.push_back({ context, real });
      }
      addresses.latest = real;
      ReleaseSRWLockExclusive(&extensionLock);
      return wrapper.detour;
    }
  }
  return real;
}

template <typename Function>
void hookExport(const char* exportName, Function detour, Function* original) {
  installExportHook("opengl32.dll", exportName, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}

void hookOpenGL() {
  getCurrentContext = reinterpret_cast<GetCurrentContextFunction>(resolveLoadedExport("opengl32.dll", "wglGetCurrentContext"));
  hookExport("wglGetProcAddress", &getProcAddressDetour, &originalGetProcAddress);
  hookExport("glBindTexture", &bindTextureDetour, &originalBindTexture);
  hookExport("glTexImage2D", &texImage2DDetour, &originalTexImage2D);
  hookExport("glTexSubImage2D", &texSubImage2DDetour, &originalTexSubImage2D);
  hookExport("glDeleteTextures", &deleteTexturesDetour, &originalDeleteTextures);
  hookExport("glDrawElements", &drawElementsDetour, &originalDrawElements);
  hookExport("glDrawArrays", &drawArraysDetour, &originalDrawArrays);
  hookExport("glBegin", &beginDetour, &originalBegin);
  hookExport("glCallList", &callListDetour, &originalCallList);
  hookExport("glCallLists", &callListsDetour, &originalCallLists);
  writeLogLine("INFO", "openGLHooked");
}

}

size_t openGLPixelBytes(int internalFormat) {
  switch (internalFormat) {
    case 1: case GL_ALPHA: case GL_ALPHA8: case GL_LUMINANCE: case GL_LUMINANCE8: case GL_INTENSITY: case GL_INTENSITY8:
      return 1;
    case 2: case GL_LUMINANCE_ALPHA: case GL_LUMINANCE8_ALPHA8: case GL_RGB5: case GL_RGB5_A1: case GL_RGBA4:
    case 0x8D62: case 0x81A5:
      return 2;
    case 0x881A: case 0x881B:
      return 8;
    case 0x8814: case 0x8815:
      return 16;
    default:
      return 4;
  }
}

size_t openGLImageBytes(int internalFormat, int width, int height) {
  const size_t blocks = static_cast<size_t>((width + 3) / 4) * static_cast<size_t>((height + 3) / 4);
  switch (internalFormat) {
    case 0x83F0: case 0x83F1:
      return blocks * 8;
    case 0x83F2: case 0x83F3:
      return blocks * 16;
    default:
      return openGLPixelBytes(internalFormat) * static_cast<size_t>(width) * static_cast<size_t>(height);
  }
}

void installOpenGLReport() {
  if (installImportHook(GetModuleHandleA(nullptr), "gdi32.dll", "SwapBuffers", reinterpret_cast<void*>(&swapBuffersDetour),
      reinterpret_cast<void**>(&originalSwapBuffers))) {
    writeLogLine("INFO", "swapBuffersHooked");
  }
  whenModuleLoads("opengl32.dll", &hookOpenGL);
}
