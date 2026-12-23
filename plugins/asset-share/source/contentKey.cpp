#include "contentKey.h"

#include <intrin.h>

#include <cstdio>
#include <cstring>

bool hasContentKeys() {
  const int aesBit = 1 << 25;
  const int ssse3Bit = 1 << 9;
  int registers[4] = {};
  __cpuid(registers, 1);
  return (registers[2] & aesBit) != 0 && (registers[2] & ssse3Bit) != 0;
}

// Two states a lane, one through an AES round and one added up shuffled, so a change that one of them cancels shows in the
// other.
struct Lane {
  __m128i encrypted;
  __m128i sum;
};

static void take(Lane& lane, __m128i block) {
  const __m128i shuffle = _mm_setr_epi8(7, 12, 1, 10, 14, 3, 8, 5, 0, 15, 6, 9, 2, 13, 4, 11);
  lane.encrypted = _mm_aesenc_si128(lane.encrypted, block);
  lane.sum = _mm_add_epi64(_mm_shuffle_epi8(lane.sum, shuffle), block);
}

ContentKey contentKeyOf(const void* contents, size_t byteCount) {
  const size_t laneCount = 4;
  const size_t blockBytes = sizeof(__m128i);
  const size_t stride = laneCount * blockBytes;
  Lane lanes[laneCount];
  for (size_t index = 0; index < laneCount; index++) {
    lanes[index].encrypted = _mm_set_epi32(0x243F6A88 + static_cast<int>(index), 0x13198A2E, 0x03707344, static_cast<int>(byteCount));
    lanes[index].sum = _mm_set_epi32(0x082EFA98, static_cast<int>(index) * 0x4E6C89 + 0x452821E6, 0x38D01377, 0x34E90C6C);
  }
  const char* source = static_cast<const char*>(contents);
  size_t left = byteCount;
  for (; left >= stride; left -= stride, source += stride) {
    for (size_t index = 0; index < laneCount; index++) {
      take(lanes[index], _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + index * blockBytes)));
    }
  }
  if (left != 0) {
    char rest[stride] = {};
    memcpy(rest, source, left);
    for (size_t index = 0; index < laneCount; index++) {
      take(lanes[index], _mm_loadu_si128(reinterpret_cast<const __m128i*>(rest + index * blockBytes)));
    }
  }
  Lane all = lanes[0];
  for (size_t index = 0; index < laneCount; index++) {
    take(all, lanes[index].encrypted);
    take(all, lanes[index].sum);
  }
  const int finalRounds = 4;
  __m128i mixed = _mm_xor_si128(all.encrypted, _mm_set1_epi32(0x3F84D5B5));
  for (int round = 0; round < finalRounds; round++) {
    mixed = _mm_aesenc_si128(mixed, all.sum);
  }
  ContentKey key = {};
  memcpy(key.parts, &mixed, sizeof(key.parts));
  return key;
}

std::string contentKeyText(const ContentKey& key) {
  char text[33];
  snprintf(text, sizeof(text), "%016llx%016llx", key.parts[0], key.parts[1]);
  return text;
}
