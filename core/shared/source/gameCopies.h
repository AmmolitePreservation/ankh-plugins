#pragma once

#include <windows.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

// The copies of one game running on this PC under one Windows account, started from any folder, elevated or not: which
// they are, what each says of itself, and messages from one to another. They meet in shared memory named after the
// game's executable; nothing listens on the network. Every copy that joined has a place there, and one that ends, however
// it ends, is gone from the list at once. Any plugin may read the list, publish facts and send; one plugin in a game, the
// coordination plugin, joins it. All of it may be called on any thread. Texts are UTF-8.

enum class CopyState : DWORD {
  // The game says nothing of itself: no handler of the coordination plugin knows it.
  running,
  signedOut,
  characterSelect,
  inWorld,
};

const char* copyStateName(CopyState state);

struct CopyIdentity {
  CopyState state = CopyState::running;
  std::string server;
  std::string account;
  std::string character;
};

struct GameCopy {
  DWORD processID = 0;
  // When its process was created, as Windows counts it: with the process ID, one process for good.
  ULONGLONG startedAt = 0;
  bool isThisCopy = false;
  CopyIdentity identity;
  std::vector<std::string> teams;
  // What its plugins publish, by name.
  std::map<std::string, std::string> facts;
  // Since its main thread last ran the plugins: a copy that hangs or loads falls behind.
  ULONGLONG millisecondsSinceFrame = 0;
};

// Gives this copy its place, once per process. Returns why it could not, or an empty string: the list holds 128 copies.
std::string joinCopies();
bool hasJoinedCopies();

// What this copy says of itself. False, with nothing changed, before joinCopies, or when it no longer fits this copy's
// place (8 KB holds everything it says) or a team's name is empty or has a comma in it.
bool publishIdentity(const CopyIdentity& identity);
// An empty value removes the fact.
bool publishFact(const std::string& name, const std::string& value);
bool joinTeam(const std::string& team);
bool leaveTeam(const std::string& team);
// The main thread is alive; nothing before joinCopies.
void publishFrame();

// Every running copy that joined, this one included, the longest running first.
std::vector<GameCopy> runningCopies();

// The copies who names: all, others (all but this one), team:<name>, or a character's name, in which * stands for any
// text and ? for any one character; several separated by commas. Case does not matter. A copy named twice is chosen once.
std::vector<GameCopy> chooseCopies(const std::vector<GameCopy>& copies, const std::string& who);

enum class SendResult {
  sent,
  // The copy has ended.
  gone,
  // None of its plugins listens on the channel.
  notListening,
  // It has not taken its messages for too long to hold another.
  busy,
  tooLong,
};

const char* sendResultName(SendResult result);

// Leaves the message for the copy's plugin that listens on the channel, without waiting for it.
SendResult sendToCopy(const GameCopy& copy, const std::string& channel, const std::string& message);

// Runs handler for every message sent to this copy on the channel, in the order they came, on a thread of its own, which
// goes on while the game's main thread hangs. After joinCopies; only one plugin of a copy may listen on a channel, and
// one that does cannot be unloaded.
typedef std::function<void(DWORD senderProcessID, const std::string& message)> CopyMessageHandler;
void listenToCopies(const std::string& channel, const CopyMessageHandler& handler);

// What the coordination plugin does for the others: runs the line as if the player had typed it in the game's chat, once
// the game's main thread gets to it, unless the copy is not in the world by then; and ends the copy's process at once,
// hanging or not. Their channel is the coordination plugin's own.
SendResult sendLineToCopy(const GameCopy& copy, const std::string& line);
SendResult endCopy(const GameCopy& copy);
enum class CoordinationRequest {
  runLine,
  end,
  // From a copy whose coordination plugin knows more than this one's.
  unknown,
};
extern const char* const coordinationChannel;
CoordinationRequest readCoordinationRequest(const std::string& message, std::string& line);
