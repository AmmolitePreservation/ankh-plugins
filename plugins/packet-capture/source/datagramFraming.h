#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

enum class DatagramDirection { in = 0, out = 1 };

// One line of the log from a datagram: one of the game's messages, or the transport's own traffic.
struct DatagramRecord {
  // The line's first word, such as "message". At most maxDatagramEventLength characters.
  std::string event;
  // Fields with a leading space each, such as " opcode=0x7dfc". At most maxDatagramFieldsLength characters.
  std::string fields;
  // The bytes the log may show as hex: all of the record's, or only the header of one that carries credentials.
  std::string loggableBytes;
  size_t length = 0;
  bool isWarning = false;
};

const size_t maxDatagramEventLength = 24;
const size_t maxDatagramFieldsLength = 96;

// What a game knows of the datagrams of one flow (a local and a remote endpoint), with the state its protocol keeps
// from one datagram to the next. A game's handlers/packet-capture/datagramFraming.cpp makes its own; the plugin's own
// handler knows no game and logs each datagram whole.
class DatagramDecoder {
public:
  virtual ~DatagramDecoder() {}
  virtual void decode(DatagramDirection direction, const unsigned char* datagram, size_t length,
    std::vector<DatagramRecord>* records) = 0;
  // Fields for the flow's last line, each with a leading space.
  virtual std::string summary() const = 0;
};

std::unique_ptr<DatagramDecoder> createDatagramDecoder(unsigned short localPort, unsigned short remotePort);
