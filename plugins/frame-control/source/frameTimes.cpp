#include "frameTimes.h"

#include "fatalError.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

struct Frame {
  LONGLONG presentedAt;
  // Of all the game's threads since it started, in 100 nanoseconds.
  unsigned long long processorTime;
};

const unsigned long defaultSeconds = 10;
const unsigned long mostSeconds = 60;
const size_t frameCapacity = 16384;
SRWLOCK framesLock = SRWLOCK_INIT;
std::vector<Frame> frames;
size_t nextFrame = 0;
LONGLONG countsPerSecond = 0;

LONGLONG counterNow() {
  LARGE_INTEGER counter = {};
  QueryPerformanceCounter(&counter);
  return counter.QuadPart;
}

unsigned long long processorTimeNow() {
  FILETIME created = {};
  FILETIME exited = {};
  FILETIME kernel = {};
  FILETIME user = {};
  GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
  const auto ticks = [](const FILETIME& time) { return (static_cast<unsigned long long>(time.dwHighDateTime) << 32) | time.dwLowDateTime; };
  return ticks(kernel) + ticks(user);
}

// Oldest first.
std::vector<Frame> framesSince(LONGLONG start) {
  std::vector<Frame> found;
  AcquireSRWLockShared(&framesLock);
  for (size_t index = 0; index < frames.size(); index++) {
    const Frame& frame = frames[(nextFrame + index) % frames.size()];
    if (frame.presentedAt >= start) {
      found.push_back(frame);
    }
  }
  ReleaseSRWLockShared(&framesLock);
  return found;
}

int framesCommand(const char* argument, char* reply, int replyCapacity) {
  const size_t capacity = static_cast<size_t>(replyCapacity);
  char* end = nullptr;
  const unsigned long seconds = *argument == '\0' ? defaultSeconds : strtoul(argument, &end, 10);
  if ((end != nullptr && *end != '\0') || seconds == 0 || seconds > mostSeconds) {
    return snprintf(reply, capacity, "error frames takes a number of seconds from 1 to %lu", mostSeconds);
  }
  const std::vector<Frame> recent = framesSince(counterNow() - static_cast<LONGLONG>(seconds) * countsPerSecond);
  const size_t fewest = 2;
  if (recent.size() < fewest) {
    return snprintf(reply, capacity, "ok seconds=0 frames=%zu", recent.size());
  }
  const double millisecondsPerCount = 1000.0 / static_cast<double>(countsPerSecond);
  std::vector<double> times;
  for (size_t index = 1; index < recent.size(); index++) {
    times.push_back(static_cast<double>(recent[index].presentedAt - recent[index - 1].presentedAt) * millisecondsPerCount);
  }
  std::sort(times.begin(), times.end());
  const double covered = static_cast<double>(recent.back().presentedAt - recent.front().presentedAt) * millisecondsPerCount / 1000.0;
  const double ticksPerMillisecond = 10000.0;
  const double processor = static_cast<double>(recent.back().processorTime - recent.front().processorTime) / ticksPerMillisecond;
  const double count = static_cast<double>(times.size());
  return snprintf(reply, capacity, "ok seconds=%.1f frames=%zu perSecond=%.1f median=%.2f slowest1Percent=%.2f longest=%.2f processor=%.2f",
    covered, times.size(), count / covered, times[times.size() / 2], times[times.size() - 1 - times.size() / 100], times.back(), processor / count);
}

}

void installFrameTimes(const PluginHost* host) {
  LARGE_INTEGER frequency = {};
  if (!QueryPerformanceFrequency(&frequency)) {
    fatalError("QueryPerformanceFrequency failed (%lu)", GetLastError());
  }
  countsPerSecond = frequency.QuadPart;
  frames.reserve(frameCapacity);
  host->registerCommand("frames", &framesCommand);
}

void noteFrame() {
  const Frame frame = { counterNow(), processorTimeNow() };
  AcquireSRWLockExclusive(&framesLock);
  if (frames.size() < frameCapacity) {
    frames.push_back(frame);
  } else {
    frames[nextFrame] = frame;
    nextFrame = (nextFrame + 1) % frameCapacity;
  }
  ReleaseSRWLockExclusive(&framesLock);
}
