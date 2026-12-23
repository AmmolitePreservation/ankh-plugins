#include "processMemory.h"

#include "fatalError.h"
#include "sessionLog.h"

#include <windows.h>

#include <algorithm>
#include <map>
#include <vector>

namespace {

const double bytesPerMegabyte = 1024.0 * 1024.0;

struct Allocation {
  void* base;
  size_t committed;
  size_t reserved;
  bool hasGuard;
};

struct HeapTotals {
  size_t heaps;
  size_t allocated;
  size_t committed;
};

HeapTotals heapTotals() {
  HeapTotals totals = {};
  std::vector<HANDLE> heaps(GetProcessHeaps(0, nullptr) + 16);
  const DWORD count = GetProcessHeaps(static_cast<DWORD>(heaps.size()), heaps.data());
  heaps.resize(std::min<size_t>(count, heaps.size()));
  for (HANDLE heap : heaps) {
    HEAP_SUMMARY summary = {};
    summary.cb = sizeof(summary);
    if (HeapSummary(heap, 0, &summary)) {
      totals.heaps++;
      totals.allocated += summary.cbAllocated;
      totals.committed += summary.cbCommitted;
    }
  }
  return totals;
}

}

void writeProcessMemory() {
  size_t image = 0;
  size_t mapped = 0;
  size_t freeTotal = 0;
  size_t freeLargest = 0;
  std::vector<Allocation> allocations;
  MEMORY_BASIC_INFORMATION region = {};
  for (const char* address = nullptr; VirtualQuery(address, &region, sizeof(region)) != 0;
      address = static_cast<const char*>(region.BaseAddress) + region.RegionSize) {
    if (region.State == MEM_FREE) {
      freeTotal += region.RegionSize;
      freeLargest = std::max<size_t>(freeLargest, region.RegionSize);
      continue;
    }
    const size_t committed = region.State == MEM_COMMIT ? region.RegionSize : 0;
    if (region.Type == MEM_IMAGE) {
      image += committed;
    } else if (region.Type == MEM_MAPPED) {
      mapped += committed;
    } else {
      if (allocations.empty() || allocations.back().base != region.AllocationBase) {
        allocations.push_back({ region.AllocationBase, 0, 0, false });
      }
      Allocation& allocation = allocations.back();
      allocation.committed += committed;
      allocation.reserved += region.RegionSize;
      allocation.hasGuard = allocation.hasGuard || (region.State == MEM_COMMIT && (region.Protect & PAGE_GUARD) != 0);
    }
  }
  const HeapTotals heaps = heapTotals();
  size_t privateTotal = 0;
  size_t stacks = 0;
  size_t stackCount = 0;
  std::map<size_t, std::pair<size_t, size_t>> bySize;
  for (const Allocation& allocation : allocations) {
    privateTotal += allocation.committed;
    if (allocation.hasGuard) {
      stacks += allocation.committed;
      stackCount++;
      continue;
    }
    size_t sizeUpTo = 64 * 1024;
    while (sizeUpTo < allocation.reserved) {
      sizeUpTo *= 4;
    }
    bySize[sizeUpTo].first++;
    bySize[sizeUpTo].second += allocation.committed;
  }
  writeLogLine("INFO", "processMemory privateMB=%.1f heapCommittedMB=%.1f heapAllocatedMB=%.1f heaps=%zu stackMB=%.1f stacks=%zu imageMB=%.1f "
    "mappedMB=%.1f freeMB=%.1f largestFreeMB=%.1f", privateTotal / bytesPerMegabyte, heaps.committed / bytesPerMegabyte,
    heaps.allocated / bytesPerMegabyte, heaps.heaps, stacks / bytesPerMegabyte, stackCount, image / bytesPerMegabyte, mapped / bytesPerMegabyte,
    freeTotal / bytesPerMegabyte, freeLargest / bytesPerMegabyte);
  for (const auto& [sizeUpTo, held] : bySize) {
    writeLogLine("INFO", "privateAllocations sizeUpToKB=%zu count=%zu committedMB=%.1f", sizeUpTo / 1024, held.first, held.second / bytesPerMegabyte);
  }
}
