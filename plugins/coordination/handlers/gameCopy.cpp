#include "gameCopy.h"

#include "fatalError.h"

// A game nothing is known of: its copies find each other, and it has no chat to run a line in.
void installGameCopy(const PluginHost*, PlayerLineHandler) {}

CopyIdentity currentGameIdentity() {
  return {};
}

void runGameLine(const std::string&) {
  fatalError("This game has no chat to run a line in");
}

void printGameLine(const std::string&) {
  fatalError("This game has no chat to show a line in");
}
