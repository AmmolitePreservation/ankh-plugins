#pragma once

#include <cstddef>

// An OpenGL game: frames at its own import of SwapBuffers, draw calls, and the textures, buffers and renderbuffers it
// creates and deletes, through opengl32.dll's exports and the extension functions wglGetProcAddress hands out. Hooks
// opengl32.dll when it loads; initializeHookRegistry comes first.
void installOpenGLReport();

// Bytes one pixel of an uncompressed internal format takes in graphics memory (three-byte formats are stored as four);
// 4 for a format it does not know.
size_t openGLPixelBytes(int internalFormat);

// Bytes of one image of a texture level of this internal format and size, compressed (S3TC) formats included.
size_t openGLImageBytes(int internalFormat, int width, int height);
