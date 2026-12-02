#pragma once

#include <cstddef>
#include <cstdint>

// Counts of what the game drew and loaded, kept by the graphics hooks and written by a sampler thread once a second
// as one "second" line: frames and their times, draw calls, uploads, the graphics resources alive at that moment
// and the process's memory and processor time.

void countFrame();
void countDrawCall();
void countTextureUpload(size_t bytes);
void countBufferUpload(size_t bytes);
void countRenderTargetAllocation(size_t bytes);
// A texture image, upload or surface in a format or type the report cannot size: counted, its bytes left out.
void countUnsizedResource();

// The resources alive now, as the graphics hooks track them; a change is the difference to add (negative to remove).
void changeLiveTextures(int64_t count, int64_t bytes);
void changeLiveBuffers(int64_t count, int64_t bytes);
void changeLiveRenderTargets(int64_t count, int64_t bytes);

void startSampler();
