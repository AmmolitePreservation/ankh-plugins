#include "copyCommands.h"

#include "gameCopies.h"
#include "sessionLog.h"
#include "settingsFile.h"

#include <windows.h>

#include <cstring>

namespace {

const char commandName[] = "copies";
const char* const usage[] = {
  "/copies: the running copies of the game",
  "/copies send <who> <line>: they enter the line in their chat. Who is all, others, team:<name> or a character's name",
  "with * and ? for any text, several separated by commas, in double quotes when it has a space: \"Tom*,Old Bob\"",
  "/copies join <team>, /copies leave <team>: this copy's teams",
};

std::string firstWord(const std::string& text, std::string& rest) {
  const size_t space = text.find_first_of(" \t");
  rest = space == std::string::npos ? "" : trimWhitespace(text.substr(space));
  return text.substr(0, space);
}

bool isWord(const std::string& text, const char* word) {
  return _stricmp(text.c_str(), word) == 0;
}

std::string listed(const std::vector<std::string>& names) {
  std::string text;
  for (const std::string& name : names) {
    text += (text.empty() ? "" : ", ") + name;
  }
  return text;
}

std::string shownName(const GameCopy& copy) {
  if (!copy.identity.character.empty()) {
    return copy.identity.character;
  }
  return "process " + std::to_string(copy.processID) + (copy.identity.account.empty() ? "" : " (" + copy.identity.account + ")");
}

const ULONGLONG hangingMilliseconds = 5000;

std::string describe(const GameCopy& copy) {
  std::string text = shownName(copy);
  if (!copy.identity.server.empty()) {
    text += " on " + copy.identity.server;
  }
  switch (copy.identity.state) {
    case CopyState::running:
      break;
    case CopyState::signedOut:
      text += ", signed out";
      break;
    case CopyState::characterSelect:
      text += ", choosing a character";
      break;
    case CopyState::inWorld:
      text += ", in the world";
      break;
  }
  if (!copy.teams.empty()) {
    text += ", teams " + listed(copy.teams);
  }
  if (copy.millisecondsSinceFrame > hangingMilliseconds) {
    text += ", not responding for " + std::to_string(copy.millisecondsSinceFrame / 1000) + " seconds";
  }
  return text + (copy.isThisCopy ? " (this one)" : "");
}

// ASCII alone, as the control pipe's clients read it.
std::string jsonText(const std::string& text) {
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring wide(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &wide[0], length);
  std::string quoted = "\"";
  for (const wchar_t character : wide) {
    if (character < 0x20 || character > 0x7E || character == L'"' || character == L'\\') {
      quoted += formattedText("\\u%04x", static_cast<unsigned>(character));
    } else {
      quoted += static_cast<char>(character);
    }
  }
  return quoted + "\"";
}

void changeTeam(const std::string& team, bool isJoining, std::vector<std::string>& shown) {
  if (!hasJoinedCopies()) {
    shown.push_back("This copy is not on the list: 128 copies of the game were running when it started.");
    return;
  }
  if (!(isJoining ? joinTeam(team) : leaveTeam(team))) {
    shown.push_back("A team's name is not empty and has no comma in it.");
    return;
  }
  for (const GameCopy& copy : runningCopies()) {
    if (copy.isThisCopy) {
      shown.push_back("Teams: " + (copy.teams.empty() ? "none" : listed(copy.teams)));
    }
  }
  writeLogLine("INFO", "teamsChanged joining=%d", isJoining ? 1 : 0);
}

void carryOut(const std::string& command, std::vector<std::string>& shown) {
  std::string argument;
  const std::string verb = firstWord(command, argument);
  if (verb.empty()) {
    for (const GameCopy& copy : runningCopies()) {
      shown.push_back(describe(copy));
    }
  } else if (isWord(verb, "send")) {
    SentLine sent;
    const std::string problem = sendLine(argument, sent);
    if (!problem.empty()) {
      shown.push_back(problem);
      return;
    }
    shown.push_back(sent.sentTo.empty() ? "Sent to no copy." : "Sent to " + listed(sent.sentTo) + ".");
    if (!sent.notInWorld.empty()) {
      shown.push_back("Not in the world: " + listed(sent.notInWorld) + ".");
    }
    if (!sent.notSent.empty()) {
      shown.push_back("Did not take it: " + listed(sent.notSent) + ".");
    }
  } else if (isWord(verb, "join") || isWord(verb, "leave")) {
    changeTeam(argument, isWord(verb, "join"), shown);
  } else {
    shown.insert(shown.end(), std::begin(usage), std::end(usage));
  }
}

}

bool takeCopiesCommand(const std::string& line, std::vector<std::string>& shown) {
  const std::string text = trimWhitespace(line);
  if (text.empty() || (text[0] != '/' && text[0] != '@')) {
    return false;
  }
  std::string command;
  if (!isWord(firstWord(text.substr(1), command), commandName)) {
    return false;
  }
  carryOut(command, shown);
  return true;
}

std::string runningCopiesJSON() {
  std::string list;
  for (const GameCopy& copy : runningCopies()) {
    std::string teams;
    for (const std::string& team : copy.teams) {
      teams += (teams.empty() ? "" : ",") + jsonText(team);
    }
    std::string facts;
    for (const auto& fact : copy.facts) {
      facts += (facts.empty() ? "" : ",") + jsonText(fact.first) + ":" + jsonText(fact.second);
    }
    list += (list.empty() ? "" : ",") + formattedText("{\"processID\":%lu,\"isThisCopy\":%s,\"state\":\"%s\",\"millisecondsSinceFrame\":%llu,",
      copy.processID, copy.isThisCopy ? "true" : "false", copyStateName(copy.identity.state), copy.millisecondsSinceFrame) +
      "\"server\":" + jsonText(copy.identity.server) + ",\"account\":" + jsonText(copy.identity.account) + ",\"character\":" +
      jsonText(copy.identity.character) + ",\"teams\":[" + teams + "],\"facts\":{" + facts + "}}";
  }
  return "[" + list + "]";
}

std::string sendLine(const std::string& argument, SentLine& sent) {
  std::string who;
  std::string line;
  if (!argument.empty() && argument[0] == '"') {
    const size_t quote = argument.find('"', 1);
    if (quote == std::string::npos) {
      return "The quote around who to send it to is not closed.";
    }
    who = argument.substr(1, quote - 1);
    line = trimWhitespace(argument.substr(quote + 1));
  } else {
    who = firstWord(argument, line);
  }
  if (who.empty() || line.empty()) {
    return "Say who to send it to and the line: /copies send <who> <line>";
  }
  const std::vector<GameCopy> chosen = chooseCopies(runningCopies(), who);
  for (const GameCopy& copy : chosen) {
    if (copy.identity.state != CopyState::inWorld) {
      sent.notInWorld.push_back(shownName(copy));
      continue;
    }
    const SendResult result = sendLineToCopy(copy, line);
    if (result == SendResult::sent) {
      sent.sentTo.push_back(shownName(copy));
    } else {
      sent.notSent.push_back(shownName(copy) + " (" + sendResultName(result) + ")");
      writeLogLine("WARN", "lineNotSent pid=%lu result=%s", copy.processID, sendResultName(result));
    }
  }
  writeLogLine("INFO", "lineSent chosen=%zu sent=%zu notInWorld=%zu notSent=%zu bytes=%zu", chosen.size(), sent.sentTo.size(),
    sent.notInWorld.size(), sent.notSent.size(), line.size());
  return "";
}
