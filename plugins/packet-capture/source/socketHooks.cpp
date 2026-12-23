#include "socketHooks.h"

#include "captureFile.h"
#include "datagramFraming.h"
#include "fatalError.h"
#include "hookRegistry.h"
#include "messageFraming.h"
#include "sessionLog.h"

#include <winsock2.h>
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

typedef int (WSAAPI* ConnectFunction)(SOCKET, const sockaddr*, int);
typedef int (WSAAPI* SendFunction)(SOCKET, const char*, int, int);
typedef int (WSAAPI* RecvFunction)(SOCKET, char*, int, int);
typedef int (WSAAPI* SendToFunction)(SOCKET, const char*, int, int, const sockaddr*, int);
typedef int (WSAAPI* RecvFromFunction)(SOCKET, char*, int, int, sockaddr*, int*);
typedef int (WSAAPI* WsaSendToFunction)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const sockaddr*, int,
  LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int (WSAAPI* WsaRecvFromFunction)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, sockaddr*, LPINT,
  LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int (WSAAPI* CloseSocketFunction)(SOCKET);

enum Direction { directionIn = 0, directionOut = 1 };
static const char* const directionNames[] = { "in", "out" };

struct DatagramFlow {
  unsigned long number;
  sockaddr_in remote;
  std::unique_ptr<DatagramDecoder> decoder;
  unsigned long long byteCount[2];
  unsigned long datagramCount[2];
};

struct TracedSocket {
  unsigned long number;
  bool isStream;
  sockaddr_in local;
  unsigned long long byteCount[2];
  unsigned long callCount[2];
  unsigned long stacksLogged[2];
  // A stream: the game's framing and the bytes of a message not yet whole, and the pcap's running sequence numbers.
  Framing framing;
  std::string pending[2];
  unsigned long messageCount[2];
  uint32_t captureSequence[2];
  // Datagrams: one flow per remote endpoint, by address and port.
  std::map<unsigned long long, DatagramFlow> flows;
};

// One set of originals per module. WSOCK32.dll has its own recv and recvfrom on current Windows rather than
// forwarding to ws2_32, so both modules are hooked.
struct SocketFunctions {
  ConnectFunction connect;
  SendFunction send;
  RecvFunction recv;
  SendToFunction sendTo;
  RecvFromFunction recvFrom;
  CloseSocketFunction closeSocket;
};
static SocketFunctions ws2Originals = {};
static SocketFunctions wsockOriginals = {};
static WsaSendToFunction originalWsaSendTo = nullptr;
static WsaRecvFromFunction originalWsaRecvFrom = nullptr;

// A wsock32 call that lands in a hooked ws2_32 function is one call from the game's point of view: only the
// outermost hook on a thread traces it.
static thread_local int hookDepth = 0;

static Configuration settings;
static CRITICAL_SECTION socketLock;
static std::map<SOCKET, TracedSocket> sockets;
static unsigned long nextSocketNumber = 1;
static unsigned long nextFlowNumber = 1;
static bool isOverlappedWarned = false;
static std::vector<DatagramRecord> datagramRecords;

static void formatEndpoint(const sockaddr_in& address, char* buffer, size_t bufferSize) {
  const unsigned char* octets = reinterpret_cast<const unsigned char*>(&address.sin_addr.s_addr);
  snprintf(buffer, bufferSize, "%u.%u.%u.%u:%u", octets[0], octets[1], octets[2], octets[3], ntohs(address.sin_port));
}

static void formatHex(const char* bytes, size_t length, char* buffer, size_t bufferSize) {
  static const char digits[] = "0123456789abcdef";
  size_t hexLength = length < settings.maxHexBytes ? length : settings.maxHexBytes;
  if (hexLength * 2 + 1 > bufferSize) {
    hexLength = (bufferSize - 1) / 2;
  }
  for (size_t index = 0; index < hexLength; index++) {
    const unsigned char value = static_cast<unsigned char>(bytes[index]);
    buffer[index * 2] = digits[value >> 4];
    buffer[index * 2 + 1] = digits[value & 0x0F];
  }
  buffer[hexLength * 2] = '\0';
}

static bool isIPv4(const sockaddr* address, int length) {
  return address != nullptr && length >= static_cast<int>(sizeof(sockaddr_in)) && address->sa_family == AF_INET;
}

static sockaddr_in unknownAddress() {
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  return address;
}

static bool localAddress(SOCKET socket, sockaddr_in* local) {
  int length = sizeof(*local);
  return getsockname(socket, reinterpret_cast<sockaddr*>(local), &length) == 0 && local->sin_family == AF_INET;
}

static bool peerAddress(SOCKET socket, sockaddr_in* peer) {
  int length = sizeof(*peer);
  return getpeername(socket, reinterpret_cast<sockaddr*>(peer), &length) == 0 && peer->sin_family == AF_INET;
}

// Called with socketLock held. The first time the game uses a socket, records what it is.
static TracedSocket& tracedSocket(SOCKET socket) {
  auto found = sockets.find(socket);
  if (found != sockets.end()) {
    return found->second;
  }
  int type = 0;
  int typeLength = sizeof(type);
  if (getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &typeLength) != 0) {
    type = 0;
  }
  TracedSocket& traced = sockets[socket];
  traced.number = nextSocketNumber++;
  traced.isStream = type == SOCK_STREAM;
  traced.local = unknownAddress();
  localAddress(socket, &traced.local);
  traced.framing = framingUndecided;
  traced.captureSequence[directionIn] = 1;
  traced.captureSequence[directionOut] = 1;
  char localText[32];
  formatEndpoint(traced.local, localText, sizeof(localText));
  sockaddr_in peer = {};
  char peerText[32] = "none";
  if (peerAddress(socket, &peer)) {
    formatEndpoint(peer, peerText, sizeof(peerText));
  }
  writeLogLine("INFO", "socketSeen socket=%lu type=%s local=%s peer=%s", traced.number,
    traced.isStream ? "tcp" : (type == SOCK_DGRAM ? "udp" : "other"), localText, peerText);
  return traced;
}

// The game code that sent or received a call's bytes: the first few calls each way per socket name their callers.
static void writeCallStack(const TracedSocket& traced, Direction direction, size_t length) {
  static const unsigned long stackFrameLimit = 24;
  void* frames[stackFrameLimit] = {};
  const USHORT frameCount = RtlCaptureStackBackTrace(3, stackFrameLimit, frames, nullptr);
  std::string described;
  for (USHORT index = 0; index < frameCount; index++) {
    HMODULE module = nullptr;
    char line[MAX_PATH + 40];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        static_cast<LPCSTR>(frames[index]), &module)) {
      char modulePath[MAX_PATH] = {};
      GetModuleFileNameA(module, modulePath, MAX_PATH);
      const char* moduleName = strrchr(modulePath, '\\');
      snprintf(line, sizeof(line), " %s+0x%llx", moduleName != nullptr ? moduleName + 1 : modulePath,
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(frames[index]) - reinterpret_cast<uintptr_t>(module)));
    } else {
      snprintf(line, sizeof(line), " 0x%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(frames[index])));
    }
    described += line;
  }
  writeLogLine("INFO", "callStack socket=%lu direction=%s length=%zu frames=%s", traced.number, directionNames[direction],
    length, described.c_str());
}

// Appends bytes to one direction of a stream and logs every message they complete.
static void traceStreamBytes(TracedSocket& traced, unsigned short remotePort, Direction direction, const char* data,
    size_t length) {
  std::string& pending = traced.pending[direction];
  pending.append(data, length);

  if (traced.framing == framingUndecided) {
    traced.framing = detectFraming(remotePort, pending);
  }

  unsigned long completedMessages = 0;
  char hex[2 * 400 + 1];
  if (traced.framing == framingUndecided) {
    // Waiting for enough bytes to tell the framing; the chunk line below still records the call.
  } else if (traced.framing == framingRaw) {
    formatHex(pending.data(), pending.size(), hex, sizeof(hex));
    writeLogLine("INFO", "rawBytes socket=%lu direction=%s length=%lu hex=%s",
      traced.number, directionNames[direction], static_cast<unsigned long>(pending.size()), hex);
    pending.clear();
  } else {
    for (;;) {
      FramedMessage message;
      const FrameResult result = peekMessage(traced.framing, pending, &message);
      if (result == FrameResult::needMoreBytes) {
        break;
      }
      if (result == FrameResult::malformed) {
        // Out of step with the stream; everything after this is logged raw.
        formatHex(pending.data(), pending.size(), hex, sizeof(hex));
        writeLogLine("WARN", "framingLost socket=%lu direction=%s framing=%s pendingBytes=%lu hex=%s",
          traced.number, directionNames[direction], framingName(traced.framing),
          static_cast<unsigned long>(pending.size()), hex);
        traced.framing = framingRaw;
        pending.clear();
        break;
      }
      formatHex(pending.data(), message.loggableLength, hex, sizeof(hex));
      writeLogLine("INFO", "message socket=%lu direction=%s framing=%s length=%lu%s hex=%s",
        traced.number, directionNames[direction], framingName(traced.framing),
        static_cast<unsigned long>(message.length), message.fields.c_str(), hex);
      pending.erase(0, message.length);
      traced.messageCount[direction]++;
      completedMessages++;
    }
  }

  if (settings.logChunks) {
    writeLogLine("INFO", "chunk socket=%lu direction=%s bytes=%lu messagesCompleted=%lu pendingBytes=%lu",
      traced.number, directionNames[direction], static_cast<unsigned long>(length), completedMessages,
      static_cast<unsigned long>(pending.size()));
  }
}

static unsigned long long endpointKey(const sockaddr_in& address) {
  return (static_cast<unsigned long long>(address.sin_addr.s_addr) << 16) | address.sin_port;
}

static void traceDatagram(TracedSocket& traced, const sockaddr_in& remote, Direction direction, const char* data,
    size_t length) {
  char localText[32];
  char remoteText[32];
  formatEndpoint(traced.local, localText, sizeof(localText));
  formatEndpoint(remote, remoteText, sizeof(remoteText));
  auto found = traced.flows.find(endpointKey(remote));
  if (found == traced.flows.end()) {
    DatagramFlow flow = {};
    flow.number = nextFlowNumber++;
    flow.remote = remote;
    flow.decoder = createDatagramDecoder(ntohs(traced.local.sin_port), ntohs(remote.sin_port));
    found = traced.flows.emplace(endpointKey(remote), std::move(flow)).first;
    writeLogLine("INFO", "flowOpened flow=%lu socket=%lu local=%s remote=%s", found->second.number, traced.number,
      localText, remoteText);
  }
  DatagramFlow& flow = found->second;
  flow.byteCount[direction] += length;
  flow.datagramCount[direction]++;
  datagramRecords.clear();
  flow.decoder->decode(static_cast<DatagramDirection>(direction), reinterpret_cast<const unsigned char*>(data), length,
    &datagramRecords);
  char hex[2 * 400 + 1];
  for (const DatagramRecord& record : datagramRecords) {
    if (record.event.size() > maxDatagramEventLength || record.fields.size() > maxDatagramFieldsLength) {
      fatalError("a datagram record is longer than its log line allows: %s%s", record.event.c_str(),
        record.fields.c_str());
    }
    formatHex(record.loggableBytes.data(), record.loggableBytes.size(), hex, sizeof(hex));
    writeLogLine(record.isWarning ? "WARN" : "INFO", "%s flow=%lu direction=%s local=%s remote=%s length=%zu%s hex=%s",
      record.event.c_str(), flow.number, directionNames[direction], localText, remoteText, record.length,
      record.fields.c_str(), hex);
  }
  if (settings.logChunks) {
    writeLogLine("INFO", "chunk flow=%lu direction=%s bytes=%zu records=%zu", flow.number, directionNames[direction],
      length, datagramRecords.size());
  }
}

// Everything a call carried, once the call has returned it: remote is the address the call names, or null for a
// connected socket.
static void trace(SOCKET socket, Direction direction, const sockaddr* remote, int remoteLength, const char* data,
    size_t length) {
  if (length == 0) {
    return;
  }
  EnterCriticalSection(&socketLock);
  TracedSocket& traced = tracedSocket(socket);
  if (traced.local.sin_port == 0) {
    localAddress(socket, &traced.local);
  }
  sockaddr_in peer = unknownAddress();
  if (isIPv4(remote, remoteLength)) {
    peer = *reinterpret_cast<const sockaddr_in*>(remote);
  } else {
    peerAddress(socket, &peer);
  }
  traced.byteCount[direction] += length;
  traced.callCount[direction]++;
  if (settings.writeCaptureFile) {
    const sockaddr_in& source = direction == directionOut ? traced.local : peer;
    const sockaddr_in& destination = direction == directionOut ? peer : traced.local;
    if (traced.isStream) {
      writeCapturedTcp(source, destination, traced.captureSequence[direction],
        traced.captureSequence[direction == directionOut ? directionIn : directionOut], data, length);
      traced.captureSequence[direction] += static_cast<uint32_t>(length);
    } else {
      writeCapturedUdp(source, destination, data, length);
    }
  }
  if (traced.stacksLogged[direction] < settings.callStacksPerDirection) {
    traced.stacksLogged[direction]++;
    writeCallStack(traced, direction, length);
  }
  if (settings.logMessages) {
    if (traced.isStream) {
      traceStreamBytes(traced, ntohs(peer.sin_port), direction, data, length);
    } else {
      traceDatagram(traced, peer, direction, data, length);
    }
  }
  LeaveCriticalSection(&socketLock);
}

static void writeSocketSummary(const char* event, const TracedSocket& traced) {
  if (traced.isStream) {
    writeLogLine("INFO", "%s socket=%lu framing=%s bytesIn=%llu bytesOut=%llu callsIn=%lu callsOut=%lu "
      "messagesIn=%lu messagesOut=%lu pendingIn=%lu pendingOut=%lu", event, traced.number,
      framingName(traced.framing), traced.byteCount[directionIn], traced.byteCount[directionOut],
      traced.callCount[directionIn], traced.callCount[directionOut], traced.messageCount[directionIn],
      traced.messageCount[directionOut], static_cast<unsigned long>(traced.pending[directionIn].size()),
      static_cast<unsigned long>(traced.pending[directionOut].size()));
    return;
  }
  writeLogLine("INFO", "%s socket=%lu bytesIn=%llu bytesOut=%llu callsIn=%lu callsOut=%lu flows=%zu", event,
    traced.number, traced.byteCount[directionIn], traced.byteCount[directionOut], traced.callCount[directionIn],
    traced.callCount[directionOut], traced.flows.size());
  for (const auto& entry : traced.flows) {
    const DatagramFlow& flow = entry.second;
    char remoteText[32];
    formatEndpoint(flow.remote, remoteText, sizeof(remoteText));
    writeLogLine("INFO", "flowSummary flow=%lu socket=%lu remote=%s bytesIn=%llu bytesOut=%llu datagramsIn=%lu "
      "datagramsOut=%lu%s", flow.number, traced.number, remoteText, flow.byteCount[directionIn],
      flow.byteCount[directionOut], flow.datagramCount[directionIn], flow.datagramCount[directionOut],
      flow.decoder->summary().c_str());
  }
}

static int tracedConnect(ConnectFunction original, SOCKET socket, const sockaddr* name, int nameLength) {
  hookDepth++;
  const int result = original(socket, name, nameLength);
  hookDepth--;
  const DWORD lastError = GetLastError();
  if (hookDepth == 0 && isIPv4(name, nameLength)) {
    char remoteText[32];
    formatEndpoint(*reinterpret_cast<const sockaddr_in*>(name), remoteText, sizeof(remoteText));
    if (result == 0 || lastError == WSAEWOULDBLOCK) {
      EnterCriticalSection(&socketLock);
      const TracedSocket& traced = tracedSocket(socket);
      writeLogLine("INFO", "connectionOpened socket=%lu remote=%s status=%s", traced.number, remoteText,
        result == 0 ? "connected" : "pending");
      LeaveCriticalSection(&socketLock);
    } else {
      writeLogLine("WARN", "connectFailed remote=%s error=%lu", remoteText, lastError);
    }
  }
  SetLastError(lastError);
  return result;
}

static int tracedSend(SendFunction original, SOCKET socket, const char* buffer, int length, int flags) {
  hookDepth++;
  const int result = original(socket, buffer, length, flags);
  hookDepth--;
  const DWORD lastError = GetLastError();
  if (hookDepth == 0 && result > 0) {
    trace(socket, directionOut, nullptr, 0, buffer, static_cast<size_t>(result));
  }
  SetLastError(lastError);
  return result;
}

static int tracedRecv(RecvFunction original, SOCKET socket, char* buffer, int length, int flags) {
  hookDepth++;
  const int result = original(socket, buffer, length, flags);
  hookDepth--;
  const DWORD lastError = GetLastError();
  if (hookDepth == 0 && result > 0 && (flags & MSG_PEEK) == 0) {
    trace(socket, directionIn, nullptr, 0, buffer, static_cast<size_t>(result));
  }
  SetLastError(lastError);
  return result;
}

static int tracedSendTo(SendToFunction original, SOCKET socket, const char* buffer, int length, int flags,
    const sockaddr* to, int toLength) {
  hookDepth++;
  const int result = original(socket, buffer, length, flags, to, toLength);
  hookDepth--;
  const DWORD lastError = GetLastError();
  if (hookDepth == 0 && result > 0) {
    trace(socket, directionOut, to, toLength, buffer, static_cast<size_t>(result));
  }
  SetLastError(lastError);
  return result;
}

static int tracedRecvFrom(RecvFromFunction original, SOCKET socket, char* buffer, int length, int flags,
    sockaddr* from, int* fromLength) {
  hookDepth++;
  const int result = original(socket, buffer, length, flags, from, fromLength);
  hookDepth--;
  const DWORD lastError = GetLastError();
  if (hookDepth == 0 && result > 0 && (flags & MSG_PEEK) == 0) {
    trace(socket, directionIn, from, fromLength != nullptr ? *fromLength : 0, buffer, static_cast<size_t>(result));
  }
  SetLastError(lastError);
  return result;
}

static int tracedCloseSocket(CloseSocketFunction original, SOCKET socket) {
  if (hookDepth == 0) {
    EnterCriticalSection(&socketLock);
    const auto found = sockets.find(socket);
    if (found != sockets.end()) {
      writeSocketSummary("socketClosed", found->second);
      sockets.erase(found);
    }
    LeaveCriticalSection(&socketLock);
  }
  hookDepth++;
  const int result = original(socket);
  hookDepth--;
  return result;
}

static void warnOverlapped(const char* functionName) {
  if (!isOverlappedWarned) {
    isOverlappedWarned = true;
    writeLogLine("WARN", "overlappedNotTraced function=%s", functionName);
  }
}

static int WSAAPI wsaSendToDetour(SOCKET socket, LPWSABUF buffers, DWORD bufferCount, LPDWORD sentBytes, DWORD flags,
    const sockaddr* to, int toLength, LPWSAOVERLAPPED overlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE completion) {
  hookDepth++;
  const int result = originalWsaSendTo(socket, buffers, bufferCount, sentBytes, flags, to, toLength, overlapped, completion);
  hookDepth--;
  const DWORD lastError = GetLastError();
  if (hookDepth == 0) {
    if (result == 0 && sentBytes != nullptr) {
      std::string joined;
      for (DWORD index = 0; index < bufferCount; index++) {
        joined.append(buffers[index].buf, buffers[index].len);
      }
      joined.resize(*sentBytes < joined.size() ? *sentBytes : joined.size());
      trace(socket, directionOut, to, toLength, joined.data(), joined.size());
    } else if (overlapped != nullptr) {
      warnOverlapped("WSASendTo");
    }
  }
  SetLastError(lastError);
  return result;
}

static int WSAAPI wsaRecvFromDetour(SOCKET socket, LPWSABUF buffers, DWORD bufferCount, LPDWORD receivedBytes,
    LPDWORD flags, sockaddr* from, LPINT fromLength, LPWSAOVERLAPPED overlapped,
    LPWSAOVERLAPPED_COMPLETION_ROUTINE completion) {
  hookDepth++;
  const int result = originalWsaRecvFrom(socket, buffers, bufferCount, receivedBytes, flags, from, fromLength,
    overlapped, completion);
  hookDepth--;
  const DWORD lastError = GetLastError();
  if (hookDepth == 0) {
    if (result == 0 && receivedBytes != nullptr && overlapped == nullptr) {
      std::string joined;
      DWORD remaining = *receivedBytes;
      for (DWORD index = 0; index < bufferCount && remaining > 0; index++) {
        const DWORD take = buffers[index].len < remaining ? buffers[index].len : remaining;
        joined.append(buffers[index].buf, take);
        remaining -= take;
      }
      trace(socket, directionIn, from, fromLength != nullptr ? *fromLength : 0, joined.data(), joined.size());
    } else if (overlapped != nullptr) {
      warnOverlapped("WSARecvFrom");
    }
  }
  SetLastError(lastError);
  return result;
}

static int WSAAPI ws2ConnectDetour(SOCKET s, const sockaddr* n, int l) { return tracedConnect(ws2Originals.connect, s, n, l); }
static int WSAAPI ws2SendDetour(SOCKET s, const char* b, int l, int f) { return tracedSend(ws2Originals.send, s, b, l, f); }
static int WSAAPI ws2RecvDetour(SOCKET s, char* b, int l, int f) { return tracedRecv(ws2Originals.recv, s, b, l, f); }
static int WSAAPI ws2SendToDetour(SOCKET s, const char* b, int l, int f, const sockaddr* t, int tl) {
  return tracedSendTo(ws2Originals.sendTo, s, b, l, f, t, tl);
}
static int WSAAPI ws2RecvFromDetour(SOCKET s, char* b, int l, int f, sockaddr* fr, int* fl) {
  return tracedRecvFrom(ws2Originals.recvFrom, s, b, l, f, fr, fl);
}
static int WSAAPI ws2CloseSocketDetour(SOCKET s) { return tracedCloseSocket(ws2Originals.closeSocket, s); }
static int WSAAPI wsockConnectDetour(SOCKET s, const sockaddr* n, int l) {
  return tracedConnect(wsockOriginals.connect, s, n, l);
}
static int WSAAPI wsockSendDetour(SOCKET s, const char* b, int l, int f) { return tracedSend(wsockOriginals.send, s, b, l, f); }
static int WSAAPI wsockRecvDetour(SOCKET s, char* b, int l, int f) { return tracedRecv(wsockOriginals.recv, s, b, l, f); }
static int WSAAPI wsockSendToDetour(SOCKET s, const char* b, int l, int f, const sockaddr* t, int tl) {
  return tracedSendTo(wsockOriginals.sendTo, s, b, l, f, t, tl);
}
static int WSAAPI wsockRecvFromDetour(SOCKET s, char* b, int l, int f, sockaddr* fr, int* fl) {
  return tracedRecvFrom(wsockOriginals.recvFrom, s, b, l, f, fr, fl);
}
static int WSAAPI wsockCloseSocketDetour(SOCKET s) { return tracedCloseSocket(wsockOriginals.closeSocket, s); }

// The hook registry keeps each name's pointer for the life of the process.
static std::deque<std::string> hookNames;

static void hookExport(const char* moduleName, const char* exportName, void* detour, void** original) {
  hookNames.push_back(std::string(moduleName) + "!" + exportName);
  installHook(hookNames.back().c_str(), resolveLoadedExport(moduleName, exportName), detour, original);
}

// A wsock32 export that only forwards resolves to the ws2_32 function itself; the registry reports it as shared
// and the ws2_32 hook covers it.
static void hookModule(const char* moduleName, SocketFunctions* originals, void* connectDetour, void* sendDetour,
    void* recvDetour, void* sendToDetour, void* recvFromDetour, void* closeSocketDetour) {
  hookExport(moduleName, "connect", connectDetour, reinterpret_cast<void**>(&originals->connect));
  hookExport(moduleName, "send", sendDetour, reinterpret_cast<void**>(&originals->send));
  hookExport(moduleName, "recv", recvDetour, reinterpret_cast<void**>(&originals->recv));
  hookExport(moduleName, "sendto", sendToDetour, reinterpret_cast<void**>(&originals->sendTo));
  hookExport(moduleName, "recvfrom", recvFromDetour, reinterpret_cast<void**>(&originals->recvFrom));
  hookExport(moduleName, "closesocket", closeSocketDetour, reinterpret_cast<void**>(&originals->closeSocket));
}

void installSocketHooks(const Configuration& configuration) {
  settings = configuration;
  InitializeCriticalSection(&socketLock);
  hookModule("ws2_32.dll", &ws2Originals, reinterpret_cast<void*>(&ws2ConnectDetour),
    reinterpret_cast<void*>(&ws2SendDetour), reinterpret_cast<void*>(&ws2RecvDetour),
    reinterpret_cast<void*>(&ws2SendToDetour), reinterpret_cast<void*>(&ws2RecvFromDetour),
    reinterpret_cast<void*>(&ws2CloseSocketDetour));
  hookExport("ws2_32.dll", "WSASendTo", reinterpret_cast<void*>(&wsaSendToDetour),
    reinterpret_cast<void**>(&originalWsaSendTo));
  hookExport("ws2_32.dll", "WSARecvFrom", reinterpret_cast<void*>(&wsaRecvFromDetour),
    reinterpret_cast<void**>(&originalWsaRecvFrom));
  hookModule("wsock32.dll", &wsockOriginals, reinterpret_cast<void*>(&wsockConnectDetour),
    reinterpret_cast<void*>(&wsockSendDetour), reinterpret_cast<void*>(&wsockRecvDetour),
    reinterpret_cast<void*>(&wsockSendToDetour), reinterpret_cast<void*>(&wsockRecvFromDetour),
    reinterpret_cast<void*>(&wsockCloseSocketDetour));
}

// At process exit other threads are gone and may have died holding the lock, so it is not taken.
void writeOpenSockets() {
  for (const auto& entry : sockets) {
    writeSocketSummary("socketOpenAtExit", entry.second);
  }
}
