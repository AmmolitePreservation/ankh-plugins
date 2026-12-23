#pragma once

#include <cstddef>
#include <string>

// 128 bits that stand for some contents: other contents have another key, short of a chance of about 1 in 2^64 among
// billions. For telling a game's assets apart, not for anything secret.
struct ContentKey {
  unsigned long long parts[2];

  bool operator==(const ContentKey& other) const {
    return parts[0] == other.parts[0] && parts[1] == other.parts[1];
  }
};

// Whether the processor has the AES instructions the key is made with; every one since about 2011 does.
bool hasContentKeys();

ContentKey contentKeyOf(const void* contents, size_t byteCount);

// 32 hexadecimal digits.
std::string contentKeyText(const ContentKey& key);
