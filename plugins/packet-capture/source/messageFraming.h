#pragma once

#include <cstddef>
#include <string>

// How the bytes of a TCP connection divide into messages. A connection is undecided until enough bytes have come
// to tell, then raw (logged as the bytes arrive, as for HTTP and HTTPS) or one of the game's own framings, which a
// game's handlers/packet-capture/messageFraming.cpp numbers from firstGameFraming. The plugin's own handler knows no
// game and calls every connection raw.
typedef int Framing;
const Framing framingUndecided = 0;
const Framing framingRaw = 1;
const Framing firstGameFraming = 2;

const char* framingName(Framing framing);

// Picks the framing from the first bytes seen on a connection. Returns framingUndecided while too few bytes have
// arrived to tell.
Framing detectFraming(unsigned short remotePort, const std::string& firstBytes);

struct FramedMessage {
  size_t length;
  // The bytes the log may show: all of them, or only the header of a message that carries credentials.
  size_t loggableLength;
  // Fields for the message's log line, each with a leading space, such as " messageID=0x0501".
  std::string fields;
};

enum class FrameResult { needMoreBytes, complete, malformed };

// Looks at the front of pending, for one of the game's framings: whether a whole message is there and how long it is.
FrameResult peekMessage(Framing framing, const std::string& pending, FramedMessage* message);
