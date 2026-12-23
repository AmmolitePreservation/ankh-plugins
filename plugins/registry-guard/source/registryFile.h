#pragma once

#include <windows.h>

#include <string>

// registry.cfg, the registry trees registry-guard serves in place of the Windows registry.
// [<key path, as the game names it>] starts a key; each line under it is <value name>=<data>, with
// @ naming the default value. Data is text unless it starts with dword: (1-8 hex digits) or binary:
// (hex bytes); text that itself starts with dword:, binary: or text: is written after text:. ${name}
// in text stands for that entry of the [variables] section, and ${gameFolder} for the folder the game
// runs from, without a trailing backslash. Lines starting with ; or # are comments.
// Paths and value names match without regard to case, as in the registry.

struct RegistryValue {
  DWORD type;        // REG_SZ, REG_DWORD or REG_BINARY
  std::string data;  // what the registry would return; REG_SZ without its NUL
};

// Registry paths and value names compare in this folded (lowercase ASCII) form.
std::string foldCase(const std::string& text);

// Reads the file. Every key must lie at or under one of the virtual keys. Any problem is fatal. A non-empty
// launchServerHost stands in for the [variables] entry launchServerVariable names, for this launch only.
void loadRegistryFile(const std::string& path, const std::string* virtualKeys, size_t virtualKeyCount,
  const std::string& gameFolder, const std::string& launchServerVariable, const std::string& launchServerHost);

// A key exists when the file has it or any key under it.
bool registryKeyExists(const std::string& keyPath);

// Adds the key to the file unless it exists; true when it was added.
bool createRegistryKey(const std::string& keyPath);

bool findRegistryValue(const std::string& keyPath, const std::string& valueName, RegistryValue* value);

// Writes the value into the file, adding its key when needed. Writing the value a line already
// yields leaves the line, and so any variable in it, as it is.
void setRegistryValue(const std::string& keyPath, const std::string& valueName, const RegistryValue& value);

// False when the key has no such value.
bool deleteRegistryValue(const std::string& keyPath, const std::string& valueName);
