#include "reportCounters.h"

#include "direct3D9Report.h"
#include "fatalError.h"
#include "processMemory.h"
#include "sessionLog.h"

#include <windows.h>
#include <psapi.h>

#include <atomic>

namespace {

const DWORD samplePeriodMilliseconds = 1000;
const unsigned samplesPerBreakdown = 30;
const double bytesPerMegabyte = 1024.0 * 1024.0;

std::atomic<uint64_t> frames(0);
std::atomic<uint64_t> frameMicrosecondsTotal(0);
std::atomic<uint64_t> frameMicrosecondsLongest(0);
std::atomic<uint64_t> drawCalls(0);
std::atomic<uint64_t> textureUploads(0);
std::atomic<uint64_t> textureUploadBytes(0);
std::atomic<uint64_t> bufferUploads(0);
std::atomic<uint64_t> bufferUploadBytes(0);
std::atomic<uint64_t> renderTargetBytesAllocated(0);
std::atomic<uint64_t> unsizedResources(0);
std::atomic<int64_t> liveTextureCount(0);
std::atomic<int64_t> liveTextureBytes(0);
std::atomic<int64_t> liveBufferCount(0);
std::atomic<int64_t> liveBufferBytes(0);
std::atomic<int64_t> liveRenderTargetCount(0);
std::atomic<int64_t> liveRenderTargetBytes(0);
LARGE_INTEGER counterFrequency = {};
LARGE_INTEGER lastFrameAt = {};

uint64_t processorMicroseconds() {
  FILETIME created = {};
  FILETIME exited = {};
  FILETIME kernel = {};
  FILETIME user = {};
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
    fatalError("GetProcessTimes failed (error %lu)", GetLastError());
  }
  const uint64_t kernelTicks = (static_cast<uint64_t>(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
  const uint64_t userTicks = (static_cast<uint64_t>(user.dwHighDateTime) << 32) | user.dwLowDateTime;
  return (kernelTicks + userTicks) / 10;
}

DWORD WINAPI samplerThread(void*) {
  uint64_t lastProcessorMicroseconds = processorMicroseconds();
  for (unsigned sample = 1;; sample++) {
    Sleep(samplePeriodMilliseconds);
    const uint64_t frameCount = frames.exchange(0);
    const uint64_t frameTotal = frameMicrosecondsTotal.exchange(0);
    const uint64_t frameLongest = frameMicrosecondsLongest.exchange(0);
    const uint64_t drawCount = drawCalls.exchange(0);
    PROCESS_MEMORY_COUNTERS_EX memory = {};
    memory.cb = sizeof(memory);
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
      fatalError("GetProcessMemoryInfo failed (error %lu)", GetLastError());
    }
    const uint64_t processorNow = processorMicroseconds();
    writeLogLine("INFO",
      "second frames=%llu frameMsAverage=%.2f frameMsLongest=%.2f drawCallsPerFrame=%.1f textureUploads=%llu "
      "textureUploadMB=%.2f bufferUploads=%llu bufferUploadMB=%.2f renderTargetMBAllocated=%.2f liveTextures=%lld "
      "liveTextureMB=%.1f liveBuffers=%lld liveBufferMB=%.1f liveRenderTargets=%lld liveRenderTargetMB=%.1f "
      "privateMB=%.1f workingSetMB=%.1f pageFaults=%lu processorMs=%llu unsizedResources=%llu",
      frameCount, frameCount == 0 ? 0.0 : frameTotal / 1000.0 / frameCount, frameLongest / 1000.0,
      frameCount == 0 ? 0.0 : static_cast<double>(drawCount) / frameCount, textureUploads.exchange(0),
      textureUploadBytes.exchange(0) / bytesPerMegabyte, bufferUploads.exchange(0), bufferUploadBytes.exchange(0) / bytesPerMegabyte,
      renderTargetBytesAllocated.exchange(0) / bytesPerMegabyte, liveTextureCount.load(), liveTextureBytes.load() / bytesPerMegabyte,
      liveBufferCount.load(), liveBufferBytes.load() / bytesPerMegabyte, liveRenderTargetCount.load(),
      liveRenderTargetBytes.load() / bytesPerMegabyte, memory.PrivateUsage / bytesPerMegabyte,
      memory.WorkingSetSize / bytesPerMegabyte, memory.PageFaultCount, (processorNow - lastProcessorMicroseconds) / 1000,
      unsizedResources.exchange(0));
    lastProcessorMicroseconds = processorNow;
    if (sample % samplesPerBreakdown == 0) {
      writeDirect3D9Resources();
      writeProcessMemory();
    }
  }
}

}

void countFrame() {
  LARGE_INTEGER now = {};
  QueryPerformanceCounter(&now);
  if (lastFrameAt.QuadPart != 0) {
    const uint64_t microseconds = static_cast<uint64_t>((now.QuadPart - lastFrameAt.QuadPart) * 1000000 / counterFrequency.QuadPart);
    frameMicrosecondsTotal += microseconds;
    uint64_t longest = frameMicrosecondsLongest.load();
    while (microseconds > longest && !frameMicrosecondsLongest.compare_exchange_weak(longest, microseconds)) {
    }
  }
  lastFrameAt = now;
  frames++;
}

void countDrawCall() {
  drawCalls++;
}

void countTextureUpload(size_t bytes) {
  textureUploads++;
  textureUploadBytes += bytes;
}

void countBufferUpload(size_t bytes) {
  bufferUploads++;
  bufferUploadBytes += bytes;
}

void countRenderTargetAllocation(size_t bytes) {
  renderTargetBytesAllocated += bytes;
}

void countUnsizedResource() {
  unsizedResources++;
}

void changeLiveTextures(int64_t count, int64_t bytes) {
  liveTextureCount += count;
  liveTextureBytes += bytes;
}

void changeLiveBuffers(int64_t count, int64_t bytes) {
  liveBufferCount += count;
  liveBufferBytes += bytes;
}

void changeLiveRenderTargets(int64_t count, int64_t bytes) {
  liveRenderTargetCount += count;
  liveRenderTargetBytes += bytes;
}

void startSampler() {
  QueryPerformanceFrequency(&counterFrequency);
  HANDLE thread = CreateThread(nullptr, 0, &samplerThread, nullptr, 0, nullptr);
  if (thread == nullptr) {
    fatalError("CreateThread failed for the sampler (error %lu)", GetLastError());
  }
  CloseHandle(thread);
}
