#pragma once

#include <string>
#include <vector>

// "/copies ..." or "@copies ..." entered in the game's chat: carries it out and answers in shown. False for any other line.
bool takeCopiesCommand(const std::string& line, std::vector<std::string>& shown);

// The running copies as a JSON list.
std::string runningCopiesJSON();

// "<who> <line>", who in double quotes when it has a space in it: sends the line to the copies it names that are in the
// world. Returns what is wrong with the argument, or an empty string.
struct SentLine {
  std::vector<std::string> sentTo;
  std::vector<std::string> notInWorld;
  // With why.
  std::vector<std::string> notSent;
};
std::string sendLine(const std::string& argument, SentLine& sent);
