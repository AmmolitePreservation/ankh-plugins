#include "registryFile.h"

#include "fatalError.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace {

const char variablesSection[] = "variables";
const char defaultValueName[] = "@";
const char gameFolderVariable[] = "gamefolder";

struct ParsedValue {
  size_t lineIndex;
  RegistryValue value;
};

struct ParsedKey {
  std::string path;
  size_t headerLineIndex;
  size_t lastLineIndex;  // the key's last value line, or its header
  std::map<std::string, ParsedValue> values;  // by lowercased value name
};

std::string filePath;
std::string gameFolderPath;
std::string launchServerVariableName;
std::string launchServerHostName;
std::vector<std::string> virtualRoots;
std::vector<std::string> fileLines;
std::map<std::string, std::string> variables;
std::map<std::string, ParsedKey> parsedKeys;  // by lowercased path

std::string trim(const std::string& text) {
  const size_t first = text.find_first_not_of(" \t");
  if (first == std::string::npos) {
    return "";
  }
  return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

bool startsWith(const std::string& text, const char* prefix) {
  return text.compare(0, strlen(prefix), prefix) == 0;
}

int hexDigit(char character) {
  if (character >= '0' && character <= '9') return character - '0';
  if (character >= 'a' && character <= 'f') return character - 'a' + 10;
  if (character >= 'A' && character <= 'F') return character - 'A' + 10;
  return -1;
}

bool isUnderVirtualRoot(const std::string& keyPath) {
  const std::string folded = foldCase(keyPath);
  for (const std::string& root : virtualRoots) {
    if (folded == root || startsWith(folded, (root + "\\").c_str())) {
      return true;
    }
  }
  return false;
}

std::string expandVariables(const std::string& text, size_t lineNumber) {
  std::string expanded;
  size_t position = 0;
  for (;;) {
    const size_t start = text.find("${", position);
    if (start == std::string::npos) {
      return expanded + text.substr(position);
    }
    const size_t end = text.find('}', start);
    if (end == std::string::npos) {
      fatalError("registry.cfg line %zu: ${ without a closing }", lineNumber);
    }
    const std::string name = foldCase(text.substr(start + 2, end - start - 2));
    const auto variable = variables.find(name);
    if (variable == variables.end()) {
      fatalError("registry.cfg line %zu: ${%s} is not in [variables]", lineNumber, name.c_str());
    }
    expanded += text.substr(position, start - position) + variable->second;
    position = end + 1;
  }
}

RegistryValue parseData(const std::string& data, size_t lineNumber) {
  if (startsWith(data, "dword:")) {
    const std::string digits = data.substr(6);
    if (digits.empty() || digits.size() > 8) {
      fatalError("registry.cfg line %zu: dword: takes 1-8 hex digits", lineNumber);
    }
    DWORD number = 0;
    for (char character : digits) {
      const int digit = hexDigit(character);
      if (digit < 0) {
        fatalError("registry.cfg line %zu: dword: takes hex digits only", lineNumber);
      }
      number = number * 16 + static_cast<DWORD>(digit);
    }
    return { REG_DWORD, std::string(reinterpret_cast<const char*>(&number), sizeof(number)) };
  }
  if (startsWith(data, "binary:")) {
    std::string bytes;
    int pending = -1;
    for (char character : data.substr(7)) {
      if (character == ' ' || character == ',') {
        if (pending >= 0) {
          fatalError("registry.cfg line %zu: binary: takes whole bytes (two hex digits each)", lineNumber);
        }
        continue;
      }
      const int digit = hexDigit(character);
      if (digit < 0) {
        fatalError("registry.cfg line %zu: binary: takes hex bytes only", lineNumber);
      }
      if (pending < 0) {
        pending = digit;
      } else {
        bytes += static_cast<char>(pending * 16 + digit);
        pending = -1;
      }
    }
    if (pending >= 0) {
      fatalError("registry.cfg line %zu: binary: takes whole bytes (two hex digits each)", lineNumber);
    }
    return { REG_BINARY, bytes };
  }
  const std::string text = startsWith(data, "text:") ? data.substr(5) : data;
  return { REG_SZ, expandVariables(text, lineNumber) };
}

std::string formatData(const RegistryValue& value) {
  if (value.type == REG_DWORD) {
    DWORD number = 0;
    memcpy(&number, value.data.data(), sizeof(number));
    char text[24];
    snprintf(text, sizeof(text), "dword:%08lx", number);
    return text;
  }
  if (value.type == REG_BINARY) {
    std::string text = "binary:";
    char pair[4];
    for (size_t index = 0; index < value.data.size(); index++) {
      snprintf(pair, sizeof(pair), index == 0 ? "%02x" : " %02x", static_cast<unsigned char>(value.data[index]));
      text += pair;
    }
    return text;
  }
  const bool isAmbiguous = startsWith(value.data, "dword:") || startsWith(value.data, "binary:") || startsWith(value.data, "text:");
  return (isAmbiguous ? "text:" : "") + value.data;
}

void parseLines() {
  variables.clear();
  parsedKeys.clear();
  variables[gameFolderVariable] = gameFolderPath;
  // Variables first, so a value may use one defined further down.
  bool isInVariables = false;
  for (size_t index = 0; index < fileLines.size(); index++) {
    const std::string line = trim(fileLines[index]);
    if (line.empty() || line[0] == ';' || line[0] == '#') {
      continue;
    }
    if (line[0] == '[') {
      isInVariables = foldCase(line) == std::string("[") + variablesSection + "]";
      continue;
    }
    if (isInVariables) {
      const size_t separator = line.find('=');
      if (separator == std::string::npos || trim(line.substr(0, separator)).empty()) {
        fatalError("registry.cfg line %zu: expected <name>=<text> in [variables]", index + 1);
      }
      const std::string name = foldCase(trim(line.substr(0, separator)));
      if (!variables.emplace(name, line.substr(separator + 1)).second) {
        fatalError("registry.cfg line %zu: variable %s is defined twice, or is the built-in gameFolder", index + 1, name.c_str());
      }
    }
  }
  if (!launchServerHostName.empty()) {
    const auto server = variables.find(foldCase(launchServerVariableName));
    if (server == variables.end()) {
      fatalError("registry.cfg has no variable %s for the launcher's server address", launchServerVariableName.c_str());
    }
    server->second = launchServerHostName;
  }

  ParsedKey* currentKey = nullptr;
  isInVariables = false;
  for (size_t index = 0; index < fileLines.size(); index++) {
    const size_t lineNumber = index + 1;
    const std::string line = trim(fileLines[index]);
    if (line.empty() || line[0] == ';' || line[0] == '#') {
      continue;
    }
    if (line[0] == '[') {
      if (line.back() != ']' || line.size() < 3) {
        fatalError("registry.cfg line %zu: a key line is [<key path>]", lineNumber);
      }
      const std::string path = line.substr(1, line.size() - 2);
      isInVariables = foldCase(path) == variablesSection;
      if (isInVariables) {
        currentKey = nullptr;
        continue;
      }
      if (path.back() == '\\' || path.find("\\\\") != std::string::npos) {
        fatalError("registry.cfg line %zu: %s is not a key path", lineNumber, path.c_str());
      }
      if (!isUnderVirtualRoot(path)) {
        fatalError("registry.cfg line %zu: %s is outside the keys registry-guard serves (virtualKeys)", lineNumber, path.c_str());
      }
      const auto inserted = parsedKeys.emplace(foldCase(path), ParsedKey{ path, index, index, {} });
      if (!inserted.second) {
        fatalError("registry.cfg line %zu: key %s appears twice", lineNumber, path.c_str());
      }
      currentKey = &inserted.first->second;
      continue;
    }
    if (isInVariables) {
      continue;
    }
    if (currentKey == nullptr) {
      fatalError("registry.cfg line %zu: a value before any [key]", lineNumber);
    }
    const size_t separator = line.find('=');
    if (separator == std::string::npos || trim(line.substr(0, separator)).empty()) {
      fatalError("registry.cfg line %zu: expected <value name>=<data>", lineNumber);
    }
    std::string name = trim(line.substr(0, separator));
    if (name == defaultValueName) {
      name = "";
    }
    const std::string data = line.substr(separator + 1);
    if (!currentKey->values.emplace(foldCase(name), ParsedValue{ index, parseData(data, lineNumber) }).second) {
      fatalError("registry.cfg line %zu: value %s appears twice in [%s]", lineNumber,
        name.empty() ? defaultValueName : name.c_str(), currentKey->path.c_str());
    }
    currentKey->lastLineIndex = index;
  }
}

void saveFile() {
  std::string contents;
  for (const std::string& line : fileLines) {
    contents += line + "\r\n";
  }
  const std::string stagedPath = filePath + ".new";
  FILE* file = fopen(stagedPath.c_str(), "wb");
  if (file == nullptr) {
    fatalError("Could not write %s (error %lu)", stagedPath.c_str(), GetLastError());
  }
  const size_t written = fwrite(contents.data(), 1, contents.size(), file);
  const bool isClosed = fclose(file) == 0;
  if (written != contents.size() || !isClosed) {
    fatalError("Could not write all of %s", stagedPath.c_str());
  }
  if (!MoveFileExA(stagedPath.c_str(), filePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    fatalError("Could not replace %s (error %lu)", filePath.c_str(), GetLastError());
  }
  parseLines();
}

ParsedKey* findKey(const std::string& keyPath) {
  const auto key = parsedKeys.find(foldCase(keyPath));
  return key == parsedKeys.end() ? nullptr : &key->second;
}

}

std::string foldCase(const std::string& text) {
  std::string folded = text;
  for (char& character : folded) {
    if (character >= 'A' && character <= 'Z') {
      character = static_cast<char>(character - 'A' + 'a');
    }
  }
  return folded;
}

void loadRegistryFile(const std::string& path, const std::string* virtualKeys, size_t virtualKeyCount,
    const std::string& gameFolder, const std::string& launchServerVariable, const std::string& launchServerHost) {
  filePath = path;
  gameFolderPath = gameFolder;
  launchServerVariableName = launchServerVariable;
  launchServerHostName = launchServerHost;
  for (size_t index = 0; index < virtualKeyCount; index++) {
    virtualRoots.push_back(foldCase(virtualKeys[index]));
  }
  FILE* file = fopen(path.c_str(), "rb");
  if (file == nullptr) {
    fatalError("Could not open %s, the registry trees registry-guard serves", path.c_str());
  }
  std::string contents;
  char chunk[4096];
  size_t bytesRead;
  while ((bytesRead = fread(chunk, 1, sizeof(chunk), file)) > 0) {
    contents.append(chunk, bytesRead);
  }
  fclose(file);
  size_t lineStart = 0;
  while (lineStart < contents.size()) {
    size_t lineEnd = contents.find('\n', lineStart);
    if (lineEnd == std::string::npos) {
      lineEnd = contents.size();
    }
    std::string line = contents.substr(lineStart, lineEnd - lineStart);
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    fileLines.push_back(line);
    lineStart = lineEnd + 1;
  }
  parseLines();
}

bool registryKeyExists(const std::string& keyPath) {
  const std::string folded = foldCase(keyPath);
  for (const auto& key : parsedKeys) {
    if (key.first == folded || startsWith(key.first, (folded + "\\").c_str())) {
      return true;
    }
  }
  return false;
}

bool createRegistryKey(const std::string& keyPath) {
  if (findKey(keyPath) != nullptr) {
    return false;
  }
  if (!fileLines.empty() && !trim(fileLines.back()).empty()) {
    fileLines.push_back("");
  }
  fileLines.push_back("[" + keyPath + "]");
  saveFile();
  return true;
}

bool findRegistryValue(const std::string& keyPath, const std::string& valueName, RegistryValue* value) {
  const ParsedKey* key = findKey(keyPath);
  if (key == nullptr) {
    return false;
  }
  const auto found = key->values.find(foldCase(valueName));
  if (found == key->values.end()) {
    return false;
  }
  *value = found->second.value;
  return true;
}

void setRegistryValue(const std::string& keyPath, const std::string& valueName, const RegistryValue& value) {
  if (value.type == REG_SZ && (value.data.find("${") != std::string::npos ||
      value.data.find_first_of("\r\n") != std::string::npos)) {
    fatalError("The game wrote %s\\%s as text registry.cfg cannot hold (a line break or ${)", keyPath.c_str(), valueName.c_str());
  }
  createRegistryKey(keyPath);
  const ParsedKey* key = findKey(keyPath);
  const std::string line = (valueName.empty() ? defaultValueName : valueName) + "=" + formatData(value);
  const auto found = key->values.find(foldCase(valueName));
  if (found != key->values.end()) {
    if (found->second.value.type == value.type && found->second.value.data == value.data) {
      return;
    }
    fileLines[found->second.lineIndex] = line;
  } else {
    fileLines.insert(fileLines.begin() + static_cast<std::ptrdiff_t>(key->lastLineIndex + 1), line);
  }
  saveFile();
}

bool deleteRegistryValue(const std::string& keyPath, const std::string& valueName) {
  const ParsedKey* key = findKey(keyPath);
  if (key == nullptr) {
    return false;
  }
  const auto found = key->values.find(foldCase(valueName));
  if (found == key->values.end()) {
    return false;
  }
  fileLines.erase(fileLines.begin() + static_cast<std::ptrdiff_t>(found->second.lineIndex));
  saveFile();
  return true;
}
