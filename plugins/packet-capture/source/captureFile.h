#pragma once

#include <winsock2.h>

#include <cstddef>
#include <cstdint>
#include <string>

// A classic pcap file (link type RAW: each record is an IPv4 packet) that holds everything the game sends and
// receives. Each record carries a synthetic IPv4 header with the real addresses and a synthetic UDP or TCP header,
// so standard programs open it; TCP records carry running sequence numbers so a stream reassembles. Writes are
// serialized; a failed write is fatal.
void openCaptureFile(const std::string& path);
void closeCaptureFile();
void writeCapturedUdp(const sockaddr_in& source, const sockaddr_in& destination, const char* payload, size_t length);
void writeCapturedTcp(const sockaddr_in& source, const sockaddr_in& destination, uint32_t sequence,
  uint32_t acknowledgment, const char* payload, size_t length);
unsigned long long capturedRecordCount();
unsigned long long capturedByteCount();
