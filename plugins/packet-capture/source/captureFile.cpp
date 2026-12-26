#include "captureFile.h"

#include "fatalError.h"

#include <windows.h>

#include <cstring>

static const uint32_t pcapMagic = 0xA1B2C3D4;
static const uint32_t linkTypeRaw = 101;
static const uint32_t snapshotLength = 65535;
static const size_t ipv4HeaderLength = 20;
static const size_t udpHeaderLength = 8;
static const size_t tcpHeaderLength = 20;

static CRITICAL_SECTION captureLock;
static HANDLE captureHandle = INVALID_HANDLE_VALUE;
static unsigned long long recordCount = 0;
static unsigned long long byteCount = 0;

static void writeAll(const void* data, size_t length) {
  DWORD written = 0;
  if (!WriteFile(captureHandle, data, static_cast<DWORD>(length), &written, nullptr) || written != length) {
    fatalError("writing the capture file failed (error %lu)", GetLastError());
  }
}

static void putBigEndian16(unsigned char* destination, uint16_t value) {
  destination[0] = static_cast<unsigned char>(value >> 8);
  destination[1] = static_cast<unsigned char>(value & 0xFF);
}

static void putBigEndian32(unsigned char* destination, uint32_t value) {
  putBigEndian16(destination, static_cast<uint16_t>(value >> 16));
  putBigEndian16(destination + 2, static_cast<uint16_t>(value & 0xFFFF));
}

void openCaptureFile(const std::string& path) {
  InitializeCriticalSection(&captureLock);
  captureHandle = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (captureHandle == INVALID_HANDLE_VALUE) {
    fatalError("cannot create the capture file %s (error %lu)", path.c_str(), GetLastError());
  }
  const uint32_t header[6] = { pcapMagic, 0x00040002, 0, 0, snapshotLength, linkTypeRaw };
  writeAll(header, sizeof(header));
}

void closeCaptureFile() {
  EnterCriticalSection(&captureLock);
  if (captureHandle != INVALID_HANDLE_VALUE) {
    CloseHandle(captureHandle);
    captureHandle = INVALID_HANDLE_VALUE;
  }
  LeaveCriticalSection(&captureLock);
}

static void writeRecord(unsigned char protocol, const unsigned char* transportHeader, size_t transportLength,
    const sockaddr_in& source, const sockaddr_in& destination, const char* payload, size_t length) {
  const size_t packetLength = ipv4HeaderLength + transportLength + length;
  if (packetLength > snapshotLength) {
    fatalError("a payload of %zu bytes does not fit a capture record", length);
  }
  unsigned char ipv4Header[ipv4HeaderLength] = {};
  ipv4Header[0] = 0x45;
  putBigEndian16(ipv4Header + 2, static_cast<uint16_t>(packetLength));
  ipv4Header[8] = 64;
  ipv4Header[9] = protocol;
  memcpy(ipv4Header + 12, &source.sin_addr.s_addr, 4);
  memcpy(ipv4Header + 16, &destination.sin_addr.s_addr, 4);

  FILETIME now;
  GetSystemTimePreciseAsFileTime(&now);
  const unsigned long long ticks = (static_cast<unsigned long long>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
  const unsigned long long unixMicroseconds = (ticks - 116444736000000000ULL) / 10ULL;
  const uint32_t record[4] = { static_cast<uint32_t>(unixMicroseconds / 1000000ULL),
    static_cast<uint32_t>(unixMicroseconds % 1000000ULL), static_cast<uint32_t>(packetLength),
    static_cast<uint32_t>(packetLength) };

  EnterCriticalSection(&captureLock);
  if (captureHandle != INVALID_HANDLE_VALUE) {
    writeAll(record, sizeof(record));
    writeAll(ipv4Header, sizeof(ipv4Header));
    writeAll(transportHeader, transportLength);
    writeAll(payload, length);
    recordCount++;
    byteCount += length;
  }
  LeaveCriticalSection(&captureLock);
}

void writeCapturedUdp(const sockaddr_in& source, const sockaddr_in& destination, const char* payload, size_t length) {
  unsigned char udpHeader[udpHeaderLength] = {};
  memcpy(udpHeader, &source.sin_port, 2);
  memcpy(udpHeader + 2, &destination.sin_port, 2);
  putBigEndian16(udpHeader + 4, static_cast<uint16_t>(udpHeaderLength + length));
  writeRecord(IPPROTO_UDP, udpHeader, sizeof(udpHeader), source, destination, payload, length);
}

void writeCapturedTcp(const sockaddr_in& source, const sockaddr_in& destination, uint32_t sequence,
    uint32_t acknowledgment, const char* payload, size_t length) {
  unsigned char tcpHeader[tcpHeaderLength] = {};
  memcpy(tcpHeader, &source.sin_port, 2);
  memcpy(tcpHeader + 2, &destination.sin_port, 2);
  putBigEndian32(tcpHeader + 4, sequence);
  putBigEndian32(tcpHeader + 8, acknowledgment);
  tcpHeader[12] = 0x50;
  tcpHeader[13] = 0x18;
  putBigEndian16(tcpHeader + 14, 0xFFFF);
  writeRecord(IPPROTO_TCP, tcpHeader, sizeof(tcpHeader), source, destination, payload, length);
}

unsigned long long capturedRecordCount() {
  return recordCount;
}

unsigned long long capturedByteCount() {
  return byteCount;
}
