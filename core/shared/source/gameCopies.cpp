#include "gameCopies.h"

#include "fatalError.h"
#include "sessionLog.h"

#include <sddl.h>

#include <algorithm>
#include <cstring>
#include <cwctype>

namespace {

// Named in the shared memory's name, so copies whose plugins lay it out differently do not meet in it.
const unsigned layoutVersion = 1;
const size_t slotCount = 128;
const size_t inboxCount = 4;
const size_t channelNameSize = 32;
const size_t inboxSize = 16384;
const size_t textSize = 8192;
const DWORD mutexWaitMilliseconds = 1000;
const unsigned readAttempts = 2000;

// The messages wait in bytes between the two indexes, which only grow and wrap at 2^32; the sender moves writeIndex
// once a message is whole.
struct Inbox {
  char channel[channelNameSize];
  volatile LONG writeIndex;
  volatile LONG readIndex;
  BYTE bytes[inboxSize];
};

struct MessageHeader {
  DWORD size;
  DWORD senderProcessID;
};

struct Slot {
  // Together the owner; zero for a slot never used. Its presence event says whether it still runs.
  ULONGLONG startedAt;
  volatile LONG64 lastFrameAt;
  DWORD processID;
  // Odd while text is being written. Readers take no lock, so a copy that hangs or dies while it writes holds up nobody.
  volatile LONG sequence;
  DWORD textLength;
  DWORD reserved;
  char text[textSize];
  Inbox inboxes[inboxCount];
};
static_assert(sizeof(Slot) == 32 + textSize + inboxCount * (channelNameSize + 8 + inboxSize), "32-bit and 64-bit copies lay out a slot alike");

struct OwnerID {
  DWORD processID;
  ULONGLONG startedAt;
};

typedef std::map<std::string, std::string> Values;
const char stateKey[] = "state";
const char serverKey[] = "server";
const char accountKey[] = "account";
const char characterKey[] = "character";
const char teamsKey[] = "teams";
const char factPrefix[] = "fact.";

const char lineRequest[] = "line ";
const char endRequest[] = "end";

struct Listener {
  size_t inboxIndex;
  HANDLE arrived;
  CopyMessageHandler handler;
};

SRWLOCK openLock = SRWLOCK_INIT;
Slot* slots = nullptr;
std::string namePrefix;
PSECURITY_DESCRIPTOR securityDescriptor = nullptr;

OwnerID thisProcess() {
  static OwnerID owner = {};
  if (owner.processID == 0) {
    FILETIME created = {};
    FILETIME unused = {};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &unused, &unused, &unused)) {
      fatalError("The game's start time could not be read (error %lu)", GetLastError());
    }
    owner.startedAt = (static_cast<ULONGLONG>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    owner.processID = GetCurrentProcessId();
  }
  return owner;
}

std::string currentUserSID() {
  HANDLE account = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &account)) {
    fatalError("The game's Windows account could not be read (error %lu)", GetLastError());
  }
  alignas(8) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
  DWORD size = 0;
  if (!GetTokenInformation(account, TokenUser, user, sizeof(user), &size)) {
    fatalError("The game's Windows account could not be read (error %lu)", GetLastError());
  }
  CloseHandle(account);
  char* text = nullptr;
  if (!ConvertSidToStringSidA(reinterpret_cast<const TOKEN_USER*>(user)->User.Sid, &text)) {
    fatalError("The game's Windows account could not be named (error %lu)", GetLastError());
  }
  const std::string sid = text;
  LocalFree(text);
  return sid;
}

std::string gameExecutableName() {
  std::string path(32768, '\0');
  const DWORD length = GetModuleFileNameA(nullptr, &path[0], static_cast<DWORD>(path.size()));
  if (length == 0 || length >= path.size()) {
    fatalError("The game's executable could not be named (error %lu)", GetLastError());
  }
  path.resize(length);
  std::string name = path.substr(path.find_last_of('\\') + 1);
  CharLowerBuffA(&name[0], static_cast<DWORD>(name.size()));
  return name;
}

// Every object is open to this Windows account, whichever of its programs made it: an elevated game's objects are
// otherwise closed to the ones started normally.
SECURITY_ATTRIBUTES sharedAttributes() {
  return { sizeof(SECURITY_ATTRIBUTES), securityDescriptor, FALSE };
}

void openSlots() {
  AcquireSRWLockExclusive(&openLock);
  if (slots == nullptr) {
    const std::string sid = currentUserSID();
    const std::string access = "D:P(A;;GA;;;" + sid + ")";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(access.c_str(), SDDL_REVISION_1, &securityDescriptor, nullptr)) {
      fatalError("The access to the list of running games could not be set up (error %lu)", GetLastError());
    }
    namePrefix = "Local\\ankh-plugins.copies." + std::to_string(layoutVersion) + "." + sid + "." + gameExecutableName();
    SECURITY_ATTRIBUTES attributes = sharedAttributes();
    const HANDLE section = CreateFileMappingA(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, 0, sizeof(Slot) * slotCount, namePrefix.c_str());
    if (section == nullptr) {
      fatalError("The list of running games could not be opened (error %lu)", GetLastError());
    }
    // The handle stays open with the view for as long as the process runs: the name goes with the last open handle.
    slots = static_cast<Slot*>(MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Slot) * slotCount));
    if (slots == nullptr) {
      fatalError("The list of running games could not be mapped (error %lu)", GetLastError());
    }
  }
  ReleaseSRWLockExclusive(&openLock);
}

std::string presenceName(const OwnerID& owner) {
  return namePrefix + "." + std::to_string(owner.processID) + "." + std::to_string(owner.startedAt);
}

std::string arrivalName(const OwnerID& owner, const std::string& channel) {
  return presenceName(owner) + "." + channel;
}

// Windows destroys a process's presence event with it, however it ends.
bool isRunning(const OwnerID& owner) {
  if (owner.processID == 0) {
    return false;
  }
  const HANDLE presence = OpenEventA(SYNCHRONIZE, FALSE, presenceName(owner).c_str());
  if (presence == nullptr) {
    const DWORD openError = GetLastError();
    if (openError != ERROR_FILE_NOT_FOUND) {
      fatalError("Whether another copy of the game runs could not be told (error %lu)", openError);
    }
    return false;
  }
  CloseHandle(presence);
  return true;
}

// Held for the few instructions a change of a slot or of the list takes. A holder that died leaves it to the next one.
class NamedMutex {
public:
  explicit NamedMutex(const std::string& suffix) {
    SECURITY_ATTRIBUTES attributes = sharedAttributes();
    mutex = CreateMutexA(&attributes, FALSE, (namePrefix + suffix).c_str());
    if (mutex == nullptr) {
      fatalError("The lock of the list of running games could not be opened (error %lu)", GetLastError());
    }
    const DWORD waitResult = WaitForSingleObject(mutex, mutexWaitMilliseconds);
    if (waitResult == WAIT_FAILED) {
      fatalError("The lock of the list of running games could not be taken (error %lu)", GetLastError());
    }
    isHeld = waitResult != WAIT_TIMEOUT;
  }
  ~NamedMutex() {
    if (isHeld) {
      ReleaseMutex(mutex);
    }
    CloseHandle(mutex);
  }
  NamedMutex(const NamedMutex&) = delete;
  NamedMutex& operator=(const NamedMutex&) = delete;
  bool isHeld = false;

private:
  HANDLE mutex = nullptr;
};

std::string slotMutexSuffix(size_t index) {
  return ".slot" + std::to_string(index);
}

bool isOwnedBy(const Slot& slot, const OwnerID& owner) {
  return slot.processID == owner.processID && slot.startedAt == owner.startedAt;
}

// The index of the owner's slot, or slotCount.
size_t slotOf(const OwnerID& owner) {
  openSlots();
  for (size_t index = 0; index < slotCount; index++) {
    if (isOwnedBy(slots[index], owner)) {
      return index;
    }
  }
  return slotCount;
}

size_t ownSlot() {
  static volatile LONG found = static_cast<LONG>(slotCount);
  LONG index = InterlockedCompareExchange(&found, 0, 0);
  if (index == static_cast<LONG>(slotCount)) {
    index = static_cast<LONG>(slotOf(thisProcess()));
    InterlockedExchange(&found, index);
  }
  return static_cast<size_t>(index);
}

// Each value after its name, both as a two-byte length and their bytes.
std::string packed(const Values& values) {
  std::string text;
  const auto append = [&text](const std::string& part) {
    text += static_cast<char>(part.size() & 0xFF);
    text += static_cast<char>(part.size() >> 8);
    text += part;
  };
  for (const auto& entry : values) {
    append(entry.first);
    append(entry.second);
  }
  return text;
}

bool unpack(const std::string& text, Values& values) {
  size_t position = 0;
  const auto take = [&](std::string& part) {
    if (position + 2 > text.size()) {
      return false;
    }
    const size_t length = static_cast<BYTE>(text[position]) | (static_cast<size_t>(static_cast<BYTE>(text[position + 1])) << 8);
    if (position + 2 + length > text.size()) {
      return false;
    }
    part = text.substr(position + 2, length);
    position += 2 + length;
    return true;
  };
  while (position < text.size()) {
    std::string name;
    std::string value;
    if (!take(name) || !take(value)) {
      return false;
    }
    values[name] = value;
  }
  return true;
}

// What the slot's owner says of itself, whole. False when it changed under every attempt, as a copy that hangs in the
// middle of a change leaves it.
bool readValues(const Slot& slot, Values& values) {
  for (unsigned attempt = 0; attempt < readAttempts; attempt++) {
    const LONG before = InterlockedCompareExchange(const_cast<volatile LONG*>(&slot.sequence), 0, 0);
    if ((before & 1) != 0) {
      SwitchToThread();
      continue;
    }
    std::string text(slot.text, std::min<size_t>(slot.textLength, textSize));
    MemoryBarrier();
    if (InterlockedCompareExchange(const_cast<volatile LONG*>(&slot.sequence), 0, 0) == before) {
      return unpack(text, values);
    }
  }
  return false;
}

void writeText(Slot& slot, const std::string& text) {
  InterlockedIncrement(&slot.sequence);
  memcpy(slot.text, text.data(), text.size());
  slot.textLength = static_cast<DWORD>(text.size());
  InterlockedIncrement(&slot.sequence);
}

// change edits this copy's values and returns whether to keep them.
template <typename Change>
bool changeOwnValues(Change change) {
  const size_t index = ownSlot();
  if (index == slotCount) {
    return false;
  }
  NamedMutex mutex(slotMutexSuffix(index));
  if (!mutex.isHeld) {
    return false;
  }
  Values values;
  if (!unpack(std::string(slots[index].text, slots[index].textLength), values)) {
    fatalError("What this game says of itself to the other running ones is damaged");
  }
  if (!change(values)) {
    return false;
  }
  const std::string text = packed(values);
  if (text.size() > textSize) {
    return false;
  }
  writeText(slots[index], text);
  return true;
}

std::vector<std::string> splitAtCommas(const std::string& text) {
  std::vector<std::string> parts;
  size_t start = 0;
  while (start <= text.size()) {
    const size_t comma = std::min(text.find(',', start), text.size());
    if (comma > start) {
      parts.push_back(text.substr(start, comma - start));
    }
    start = comma + 1;
  }
  return parts;
}

std::string joinedWithCommas(const std::vector<std::string>& parts) {
  std::string text;
  for (const std::string& part : parts) {
    text += (text.empty() ? "" : ",") + part;
  }
  return text;
}

bool changeTeams(const std::string& team, bool isJoining) {
  if (team.empty() || team.find(',') != std::string::npos) {
    return false;
  }
  return changeOwnValues([&](Values& values) {
    std::vector<std::string> teams = splitAtCommas(values[teamsKey]);
    const auto found = std::find(teams.begin(), teams.end(), team);
    if (isJoining && found == teams.end()) {
      teams.push_back(team);
    } else if (!isJoining && found != teams.end()) {
      teams.erase(found);
    }
    values[teamsKey] = joinedWithCommas(teams);
    return true;
  });
}

std::wstring upperCased(const std::string& text) {
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring wide(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &wide[0], length);
  CharUpperBuffW(&wide[0], static_cast<DWORD>(wide.size()));
  return wide;
}

bool isMatch(const std::wstring& pattern, const std::wstring& text) {
  size_t patternIndex = 0;
  size_t textIndex = 0;
  size_t starIndex = std::wstring::npos;
  size_t starTextIndex = 0;
  while (textIndex < text.size()) {
    if (patternIndex < pattern.size() && pattern[patternIndex] == L'*') {
      starIndex = patternIndex++;
      starTextIndex = textIndex;
    } else if (patternIndex < pattern.size() && (pattern[patternIndex] == L'?' || pattern[patternIndex] == text[textIndex])) {
      patternIndex++;
      textIndex++;
    } else if (starIndex != std::wstring::npos) {
      patternIndex = starIndex + 1;
      textIndex = ++starTextIndex;
    } else {
      return false;
    }
  }
  return pattern.find_first_not_of(L'*', patternIndex) == std::wstring::npos;
}

std::string trimmedSpaces(const std::string& text) {
  const size_t first = text.find_first_not_of(' ');
  return first == std::string::npos ? "" : text.substr(first, text.find_last_not_of(' ') - first + 1);
}

bool isChosenBy(const GameCopy& copy, const std::wstring& choice) {
  static const std::wstring teamPrefix = L"TEAM:";
  if (choice == L"ALL" || (choice == L"OTHERS" && !copy.isThisCopy)) {
    return true;
  }
  if (choice.compare(0, teamPrefix.size(), teamPrefix) == 0) {
    const std::wstring team = choice.substr(teamPrefix.size());
    return std::any_of(copy.teams.begin(), copy.teams.end(), [&team](const std::string& own) { return upperCased(own) == team; });
  }
  return choice != L"OTHERS" && !copy.identity.character.empty() && isMatch(choice, upperCased(copy.identity.character));
}

void copyIntoInbox(Inbox& inbox, ULONG index, const void* data, size_t size) {
  const size_t start = index % inboxSize;
  const size_t untilEnd = std::min(size, inboxSize - start);
  memcpy(inbox.bytes + start, data, untilEnd);
  memcpy(inbox.bytes, static_cast<const BYTE*>(data) + untilEnd, size - untilEnd);
}

void copyFromInbox(const Inbox& inbox, ULONG index, void* data, size_t size) {
  const size_t start = index % inboxSize;
  const size_t untilEnd = std::min(size, inboxSize - start);
  memcpy(data, inbox.bytes + start, untilEnd);
  memcpy(static_cast<BYTE*>(data) + untilEnd, inbox.bytes, size - untilEnd);
}

// The next waiting message; false when none waits. An inbox another program damaged is emptied.
bool takeMessage(Inbox& inbox, DWORD& senderProcessID, std::string& message) {
  const ULONG readIndex = static_cast<ULONG>(inbox.readIndex);
  const ULONG waiting = static_cast<ULONG>(InterlockedCompareExchange(&inbox.writeIndex, 0, 0)) - readIndex;
  if (waiting == 0) {
    return false;
  }
  MessageHeader header = {};
  if (waiting >= sizeof(header) && waiting <= inboxSize) {
    copyFromInbox(inbox, readIndex, &header, sizeof(header));
  }
  if (header.size == 0 || header.size > waiting - sizeof(header)) {
    writeLogLine("ERROR", "copyMessagesDamaged channel=%s bytes=%lu", inbox.channel, waiting);
    InterlockedExchange(&inbox.readIndex, static_cast<LONG>(readIndex + waiting));
    return false;
  }
  message.resize(header.size);
  copyFromInbox(inbox, readIndex + sizeof(header), &message[0], message.size());
  senderProcessID = header.senderProcessID;
  InterlockedExchange(&inbox.readIndex, static_cast<LONG>(readIndex + sizeof(header) + header.size));
  return true;
}

DWORD WINAPI listen(LPVOID parameter) {
  const Listener& listener = *static_cast<const Listener*>(parameter);
  Inbox& inbox = slots[ownSlot()].inboxes[listener.inboxIndex];
  for (;;) {
    if (WaitForSingleObject(listener.arrived, INFINITE) != WAIT_OBJECT_0) {
      fatalError("Waiting for the other running games' messages failed (error %lu)", GetLastError());
    }
    DWORD senderProcessID = 0;
    std::string message;
    while (takeMessage(inbox, senderProcessID, message)) {
      listener.handler(senderProcessID, message);
    }
  }
}

}

const char* const coordinationChannel = "coordination";

const char* copyStateName(CopyState state) {
  switch (state) {
    case CopyState::running:
      return "running";
    case CopyState::signedOut:
      return "signedOut";
    case CopyState::characterSelect:
      return "characterSelect";
    case CopyState::inWorld:
      return "inWorld";
  }
  fatalError("There is no copy state %lu", static_cast<DWORD>(state));
}

const char* sendResultName(SendResult result) {
  switch (result) {
    case SendResult::sent:
      return "sent";
    case SendResult::gone:
      return "gone";
    case SendResult::notListening:
      return "notListening";
    case SendResult::busy:
      return "busy";
    case SendResult::tooLong:
      return "tooLong";
  }
  fatalError("There is no send result %d", static_cast<int>(result));
}

std::string joinCopies() {
  openSlots();
  if (ownSlot() != slotCount) {
    fatalError("The game joined the list of running games twice");
  }
  const OwnerID owner = thisProcess();
  NamedMutex listMutex(".list");
  if (!listMutex.isHeld) {
    return "another copy holds the list of running games";
  }
  for (size_t index = 0; index < slotCount; index++) {
    Slot& slot = slots[index];
    if (isRunning({ slot.processID, slot.startedAt })) {
      continue;
    }
    NamedMutex slotMutex(slotMutexSuffix(index));
    if (!slotMutex.isHeld) {
      continue;
    }
    SECURITY_ATTRIBUTES attributes = sharedAttributes();
    // Kept open for as long as the process runs: it is what says that it does.
    if (CreateEventA(&attributes, TRUE, FALSE, presenceName(owner).c_str()) == nullptr) {
      fatalError("The game could not be added to the list of running games (error %lu)", GetLastError());
    }
    slot.processID = 0;
    slot.startedAt = 0;
    slot.sequence = 0;
    slot.textLength = 0;
    for (Inbox& inbox : slot.inboxes) {
      inbox.channel[0] = '\0';
      inbox.writeIndex = 0;
      inbox.readIndex = 0;
    }
    InterlockedExchange64(&slot.lastFrameAt, static_cast<LONG64>(GetTickCount64()));
    slot.startedAt = owner.startedAt;
    MemoryBarrier();
    slot.processID = owner.processID;
    return "";
  }
  return "128 copies of the game are running already";
}

bool hasJoinedCopies() {
  return ownSlot() != slotCount;
}

bool publishIdentity(const CopyIdentity& identity) {
  return changeOwnValues([&identity](Values& values) {
    values[stateKey] = std::to_string(static_cast<DWORD>(identity.state));
    values[serverKey] = identity.server;
    values[accountKey] = identity.account;
    values[characterKey] = identity.character;
    return true;
  });
}

bool publishFact(const std::string& name, const std::string& value) {
  return changeOwnValues([&](Values& values) {
    if (value.empty()) {
      values.erase(factPrefix + name);
    } else {
      values[factPrefix + name] = value;
    }
    return true;
  });
}

bool joinTeam(const std::string& team) {
  return changeTeams(team, true);
}

bool leaveTeam(const std::string& team) {
  return changeTeams(team, false);
}

void publishFrame() {
  const size_t index = ownSlot();
  if (index != slotCount) {
    InterlockedExchange64(&slots[index].lastFrameAt, static_cast<LONG64>(GetTickCount64()));
  }
}

std::vector<GameCopy> runningCopies() {
  openSlots();
  std::vector<GameCopy> copies;
  const OwnerID self = thisProcess();
  for (size_t index = 0; index < slotCount; index++) {
    const Slot& slot = slots[index];
    const OwnerID owner = { slot.processID, slot.startedAt };
    Values values;
    if (!isRunning(owner)) {
      continue;
    }
    if (!readValues(slot, values)) {
      writeLogLine("WARN", "copyUnreadable pid=%lu", owner.processID);
      continue;
    }
    if (!isOwnedBy(slot, owner)) {
      continue;
    }
    GameCopy copy;
    copy.processID = owner.processID;
    copy.startedAt = owner.startedAt;
    copy.isThisCopy = isOwnedBy(slot, self);
    copy.identity.state = static_cast<CopyState>(strtoul(values[stateKey].c_str(), nullptr, 10));
    copy.identity.server = values[serverKey];
    copy.identity.account = values[accountKey];
    copy.identity.character = values[characterKey];
    copy.teams = splitAtCommas(values[teamsKey]);
    for (const auto& entry : values) {
      if (entry.first.compare(0, sizeof(factPrefix) - 1, factPrefix) == 0) {
        copy.facts[entry.first.substr(sizeof(factPrefix) - 1)] = entry.second;
      }
    }
    // The owner may publish a frame between the two reads.
    const ULONGLONG lastFrameAt = static_cast<ULONGLONG>(InterlockedCompareExchange64(const_cast<volatile LONG64*>(&slot.lastFrameAt), 0, 0));
    copy.millisecondsSinceFrame = std::max(GetTickCount64(), lastFrameAt) - lastFrameAt;
    copies.push_back(copy);
  }
  std::sort(copies.begin(), copies.end(), [](const GameCopy& first, const GameCopy& second) { return first.startedAt < second.startedAt; });
  return copies;
}

std::vector<GameCopy> chooseCopies(const std::vector<GameCopy>& copies, const std::string& who) {
  std::vector<std::wstring> choices;
  for (const std::string& part : splitAtCommas(who)) {
    choices.push_back(upperCased(trimmedSpaces(part)));
  }
  std::vector<GameCopy> chosen;
  for (const GameCopy& copy : copies) {
    if (std::any_of(choices.begin(), choices.end(), [&copy](const std::wstring& choice) { return isChosenBy(copy, choice); })) {
      chosen.push_back(copy);
    }
  }
  return chosen;
}

SendResult sendToCopy(const GameCopy& copy, const std::string& channel, const std::string& message) {
  if (message.empty()) {
    fatalError("An empty message was sent to another copy of the game");
  }
  if (message.size() > inboxSize - sizeof(MessageHeader)) {
    return SendResult::tooLong;
  }
  const OwnerID owner = { copy.processID, copy.startedAt };
  const size_t index = slotOf(owner);
  if (index == slotCount || !isRunning(owner)) {
    return SendResult::gone;
  }
  Slot& slot = slots[index];
  {
    NamedMutex mutex(slotMutexSuffix(index));
    if (!mutex.isHeld) {
      return SendResult::busy;
    }
    if (!isOwnedBy(slot, owner)) {
      return SendResult::gone;
    }
    Inbox* const inbox = std::find_if(slot.inboxes, slot.inboxes + inboxCount, [&channel](const Inbox& entry) { return channel == entry.channel; });
    if (inbox == slot.inboxes + inboxCount) {
      return SendResult::notListening;
    }
    const ULONG writeIndex = static_cast<ULONG>(inbox->writeIndex);
    const ULONG waiting = writeIndex - static_cast<ULONG>(InterlockedCompareExchange(&inbox->readIndex, 0, 0));
    const MessageHeader header = { static_cast<DWORD>(message.size()), GetCurrentProcessId() };
    if (sizeof(header) + message.size() > inboxSize - waiting) {
      return SendResult::busy;
    }
    copyIntoInbox(*inbox, writeIndex, &header, sizeof(header));
    copyIntoInbox(*inbox, writeIndex + sizeof(header), message.data(), message.size());
    InterlockedExchange(&inbox->writeIndex, static_cast<LONG>(writeIndex + sizeof(header) + message.size()));
  }
  const HANDLE arrived = OpenEventA(EVENT_MODIFY_STATE, FALSE, arrivalName(owner, channel).c_str());
  if (arrived == nullptr) {
    return SendResult::gone;
  }
  SetEvent(arrived);
  CloseHandle(arrived);
  return SendResult::sent;
}

void listenToCopies(const std::string& channel, const CopyMessageHandler& handler) {
  if (channel.empty() || channel.size() >= channelNameSize) {
    fatalError("\"%s\" cannot name a channel between running games", channel.c_str());
  }
  const size_t index = ownSlot();
  if (index == slotCount) {
    fatalError("The game listens to the other running ones before it joined their list");
  }
  SECURITY_ATTRIBUTES attributes = sharedAttributes();
  Listener* const listener = new Listener{ inboxCount, CreateEventA(&attributes, FALSE, FALSE, arrivalName(thisProcess(), channel).c_str()), handler };
  if (listener->arrived == nullptr) {
    fatalError("The channel \"%s\" between running games could not be opened (error %lu)", channel.c_str(), GetLastError());
  }
  {
    NamedMutex mutex(slotMutexSuffix(index));
    if (!mutex.isHeld) {
      fatalError("The channel \"%s\" between running games could not be opened: another copy holds this one's place", channel.c_str());
    }
    for (size_t inboxIndex = 0; inboxIndex < inboxCount; inboxIndex++) {
      Inbox& inbox = slots[index].inboxes[inboxIndex];
      if (channel == inbox.channel) {
        fatalError("Two plugins listen on the channel \"%s\" between running games", channel.c_str());
      }
      if (listener->inboxIndex == inboxCount && inbox.channel[0] == '\0') {
        listener->inboxIndex = inboxIndex;
      }
    }
    if (listener->inboxIndex == inboxCount) {
      fatalError("The game's plugins listen on more than %zu channels between running games", inboxCount);
    }
    memcpy(slots[index].inboxes[listener->inboxIndex].channel, channel.c_str(), channel.size() + 1);
  }
  const HANDLE thread = CreateThread(nullptr, 0, &listen, listener, 0, nullptr);
  if (thread == nullptr) {
    fatalError("The thread listening to the other running games did not start (error %lu)", GetLastError());
  }
  CloseHandle(thread);
}

SendResult sendLineToCopy(const GameCopy& copy, const std::string& line) {
  return sendToCopy(copy, coordinationChannel, lineRequest + line);
}

SendResult endCopy(const GameCopy& copy) {
  return sendToCopy(copy, coordinationChannel, endRequest);
}

CoordinationRequest readCoordinationRequest(const std::string& message, std::string& line) {
  if (message == endRequest) {
    return CoordinationRequest::end;
  }
  if (message.compare(0, sizeof(lineRequest) - 1, lineRequest) != 0) {
    return CoordinationRequest::unknown;
  }
  line = message.substr(sizeof(lineRequest) - 1);
  return CoordinationRequest::runLine;
}
