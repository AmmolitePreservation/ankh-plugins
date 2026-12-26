#include "coordination.h"

#include "copyCommands.h"
#include "fatalError.h"
#include "gameCopies.h"
#include "gameCopy.h"
#include "sessionLog.h"

#include <windows.h>

#include <cstring>
#include <deque>

namespace {

struct ReceivedLine {
  DWORD senderProcessID;
  std::string line;
};

SRWLOCK receivedLock = SRWLOCK_INIT;
std::deque<ReceivedLine> received;
CopyIdentity published;
// A line's own commands pump messages in some games, which must not start the next line inside it.
bool isRunningLines = false;

bool isSameIdentity(const CopyIdentity& first, const CopyIdentity& second) {
  return first.state == second.state && first.server == second.server && first.account == second.account && first.character == second.character;
}

void takeRequest(DWORD senderProcessID, const std::string& message) {
  std::string line;
  switch (readCoordinationRequest(message, line)) {
    case CoordinationRequest::runLine:
      AcquireSRWLockExclusive(&receivedLock);
      received.push_back({ senderProcessID, line });
      ReleaseSRWLockExclusive(&receivedLock);
      break;
    case CoordinationRequest::end:
      writeLogLine("INFO", "endedByCopy senderPID=%lu", senderProcessID);
      TerminateProcess(GetCurrentProcess(), 0);
      break;
    case CoordinationRequest::unknown:
      writeLogLine("WARN", "requestUnknown senderPID=%lu bytes=%zu", senderProcessID, message.size());
      break;
  }
}

bool takeReceived(ReceivedLine& next) {
  AcquireSRWLockExclusive(&receivedLock);
  const bool isWaiting = !received.empty();
  if (isWaiting) {
    next = received.front();
    received.pop_front();
  }
  ReleaseSRWLockExclusive(&receivedLock);
  return isWaiting;
}

void onFrame() {
  publishFrame();
  const CopyIdentity identity = currentGameIdentity();
  if (!isSameIdentity(identity, published)) {
    if (!publishIdentity(identity)) {
      writeLogLine("ERROR", "identityNotPublished state=%s", copyStateName(identity.state));
    } else {
      writeLogLine("INFO", "identityPublished state=%s", copyStateName(identity.state));
    }
    published = identity;
  }
  if (isRunningLines) {
    return;
  }
  isRunningLines = true;
  ReceivedLine next;
  while (takeReceived(next)) {
    const bool isInWorld = currentGameIdentity().state == CopyState::inWorld;
    writeLogLine("INFO", "%s senderPID=%lu bytes=%zu", isInWorld ? "receivedLineRun" : "receivedLineRefusedOutsideWorld", next.senderProcessID,
      next.line.size());
    if (isInWorld) {
      runGameLine(next.line);
    }
  }
  isRunningLines = false;
}

bool takePlayerLine(const std::string& line) {
  std::vector<std::string> shown;
  if (!takeCopiesCommand(line, shown)) {
    return false;
  }
  for (const std::string& shownLine : shown) {
    printGameLine(shownLine);
  }
  return true;
}

int writeReply(const std::string& text, char* reply, int replyCapacity) {
  if (text.size() >= static_cast<size_t>(replyCapacity)) {
    return -1;
  }
  memcpy(reply, text.data(), text.size());
  return static_cast<int>(text.size());
}

int copiesCommand(const char*, char* reply, int replyCapacity) {
  return writeReply("ok " + runningCopiesJSON(), reply, replyCapacity);
}

int copiesSendCommand(const char* argument, char* reply, int replyCapacity) {
  SentLine sent;
  const std::string problem = sendLine(argument, sent);
  if (!problem.empty()) {
    return writeReply("error " + problem, reply, replyCapacity);
  }
  return writeReply("ok sent=" + std::to_string(sent.sentTo.size()) + " notInWorld=" + std::to_string(sent.notInWorld.size()) + " notSent=" +
    std::to_string(sent.notSent.size()), reply, replyCapacity);
}

}

void installCoordination(const PluginHost* host) {
  installGameCopy(host, &takePlayerLine);
  const std::string problem = joinCopies();
  if (!problem.empty()) {
    writeLogLine("ERROR", "copiesNotJoined reason=\"%s\"", problem.c_str());
    return;
  }
  listenToCopies(coordinationChannel, &takeRequest);
  host->registerCommand("copies", &copiesCommand);
  host->registerCommand("copies-send", &copiesSendCommand);
  host->addPumpCallback(&onFrame);
  writeLogLine("INFO", "copiesJoined running=%zu", runningCopies().size());
}
