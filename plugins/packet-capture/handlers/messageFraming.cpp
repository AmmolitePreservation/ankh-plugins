#include "messageFraming.h"

const char* framingName(Framing framing) {
  return framing == framingRaw ? "raw" : "undecided";
}

Framing detectFraming(unsigned short, const std::string&) {
  return framingRaw;
}

FrameResult peekMessage(Framing, const std::string&, FramedMessage*) {
  return FrameResult::malformed;
}
