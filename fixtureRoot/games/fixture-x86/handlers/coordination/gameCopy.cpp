#include "gameCopy.h"

#include "mainThreadQueue.h"
#include "sessionLog.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

// A game with a chat for the tests: commands of the control pipe set who is signed in ("fixture-identity
// <state>|<server>|<account>|<character>"), publish a fact, enter a line in its chat ("fixture-enter <line>"), make it
// hang and end other copies, and what the game would run or show is in the plugin's log.

namespace {

const unsigned long mainThreadMilliseconds = 10000;
PlayerLineHandler takePlayerLine = nullptr;
CopyIdentity identity;

int runCommand(const std::function<std::string()>& work, char* reply, int replyCapacity) {
  std::string result;
  if (!runOnMainThread(work, mainThreadMilliseconds, &result)) {
    result = "error the main thread did not run it";
  }
  return snprintf(reply, static_cast<size_t>(replyCapacity), "%s", result.c_str());
}

int identityCommand(const char* argument, char* reply, int replyCapacity) {
  const std::string text = argument;
  return runCommand([&text]() -> std::string {
    std::string fields[4];
    size_t start = 0;
    for (std::string& field : fields) {
      const size_t bar = std::min(text.find('|', start), text.size());
      field = text.substr(start, bar - start);
      start = bar + 1;
    }
    for (const CopyState state : { CopyState::running, CopyState::signedOut, CopyState::characterSelect, CopyState::inWorld }) {
      if (fields[0] == copyStateName(state)) {
        identity = { state, fields[1], fields[2], fields[3] };
        return "ok";
      }
    }
    return "error no such state";
  }, reply, replyCapacity);
}

int enterCommand(const char* argument, char* reply, int replyCapacity) {
  const std::string line = argument;
  return runCommand([&line]() -> std::string {
    runGameLine(line);
    return "ok";
  }, reply, replyCapacity);
}

// The main thread stands still for as many milliseconds, as a game that hangs does.
volatile LONG hangMilliseconds = 0;

void hangWhenAsked() {
  const LONG milliseconds = InterlockedExchange(&hangMilliseconds, 0);
  if (milliseconds != 0) {
    Sleep(static_cast<DWORD>(milliseconds));
  }
}

int hangCommand(const char* argument, char* reply, int replyCapacity) {
  InterlockedExchange(&hangMilliseconds, strtol(argument, nullptr, 10));
  return snprintf(reply, static_cast<size_t>(replyCapacity), "ok");
}

// "fixture-fact <name>=<value>".
int factCommand(const char* argument, char* reply, int replyCapacity) {
  const std::string text = argument;
  const size_t equals = text.find('=');
  const bool isPublished = equals != std::string::npos && publishFact(text.substr(0, equals), text.substr(equals + 1));
  return snprintf(reply, static_cast<size_t>(replyCapacity), isPublished ? "ok" : "error the fact was not published");
}

// "fixture-end <who>".
int endCommand(const char* argument, char* reply, int replyCapacity) {
  size_t sent = 0;
  for (const GameCopy& copy : chooseCopies(runningCopies(), argument)) {
    sent += endCopy(copy) == SendResult::sent ? 1 : 0;
  }
  return snprintf(reply, static_cast<size_t>(replyCapacity), "ok sent=%zu", sent);
}

}

void installGameCopy(const PluginHost* host, PlayerLineHandler handler) {
  takePlayerLine = handler;
  installMainThreadQueue(*host);
  host->registerCommand("fixture-identity", &identityCommand);
  host->registerCommand("fixture-enter", &enterCommand);
  host->registerCommand("fixture-hang", &hangCommand);
  host->registerCommand("fixture-fact", &factCommand);
  host->registerCommand("fixture-end", &endCommand);
  host->addPumpCallback(&hangWhenAsked);
}

CopyIdentity currentGameIdentity() {
  return identity;
}

void runGameLine(const std::string& line) {
  if (!takePlayerLine(line)) {
    writeLogLine("INFO", "fixtureLineRun text=\"%s\"", line.c_str());
  }
}

void printGameLine(const std::string& line) {
  writeLogLine("INFO", "fixtureLineShown text=\"%s\"", line.c_str());
}
