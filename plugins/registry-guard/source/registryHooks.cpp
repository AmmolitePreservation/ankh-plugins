#include "registryHooks.h"

#include "fatalError.h"
#include "hookRegistry.h"
#include "registryFile.h"
#include "sessionLog.h"

#include <windows.h>
#include <intrin.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace {

typedef LSTATUS(WINAPI* RegOpenKeyExAFunction)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
typedef LSTATUS(WINAPI* RegOpenKeyAFunction)(HKEY, LPCSTR, PHKEY);
typedef LSTATUS(WINAPI* RegCreateKeyExAFunction)(HKEY, LPCSTR, DWORD, LPSTR, DWORD, REGSAM, const LPSECURITY_ATTRIBUTES,
  PHKEY, LPDWORD);
typedef LSTATUS(WINAPI* RegQueryValueExAFunction)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LSTATUS(WINAPI* RegQueryValueAFunction)(HKEY, LPCSTR, LPSTR, PLONG);
typedef LSTATUS(WINAPI* RegSetValueExAFunction)(HKEY, LPCSTR, DWORD, DWORD, const BYTE*, DWORD);
typedef LSTATUS(WINAPI* RegDeleteValueAFunction)(HKEY, LPCSTR);
typedef LSTATUS(WINAPI* RegKeyFunction)(HKEY);

RegOpenKeyExAFunction originalRegOpenKeyExA = nullptr;
RegOpenKeyAFunction originalRegOpenKeyA = nullptr;
RegCreateKeyExAFunction originalRegCreateKeyExA = nullptr;
RegOpenKeyAFunction originalRegCreateKeyA = nullptr;
RegQueryValueExAFunction originalRegQueryValueExA = nullptr;
RegQueryValueAFunction originalRegQueryValueA = nullptr;
RegSetValueExAFunction originalRegSetValueExA = nullptr;
RegDeleteValueAFunction originalRegDeleteValueA = nullptr;
RegKeyFunction originalRegFlushKey = nullptr;
RegKeyFunction originalRegCloseKey = nullptr;

// Handles of virtual keys are tagged values far above any kernel handle a process reaches.
const ULONG_PTR virtualHandleBase = 0x7F000000;
const size_t maximumLoggedTextBytes = 160;

// Guards everything below and registryFile. Never held while calling into Windows, which may take
// the loader lock.
CRITICAL_SECTION stateLock;
std::vector<std::string> virtualRoots;
std::map<HKEY, std::string> virtualKeyPaths;
std::map<HKEY, std::string> realKeyPaths;
ULONG_PTR virtualHandleCount = 0;
std::set<std::string> loggedCalls;
std::map<HMODULE, bool> gameModules;
std::string gameFolder;

class StateLock {
 public:
  StateLock() { EnterCriticalSection(&stateLock); }
  ~StateLock() { LeaveCriticalSection(&stateLock); }
  StateLock(const StateLock&) = delete;
  StateLock& operator=(const StateLock&) = delete;
};

const char* predefinedKeyName(HKEY key) {
  if (key == HKEY_CLASSES_ROOT) return "HKEY_CLASSES_ROOT";
  if (key == HKEY_CURRENT_USER) return "HKEY_CURRENT_USER";
  if (key == HKEY_LOCAL_MACHINE) return "HKEY_LOCAL_MACHINE";
  if (key == HKEY_USERS) return "HKEY_USERS";
  if (key == HKEY_CURRENT_CONFIG) return "HKEY_CURRENT_CONFIG";
  return nullptr;
}

// A key handle's path as the game names it; empty for a handle opened outside these hooks.
std::string pathOf(HKEY key) {
  const char* predefined = predefinedKeyName(key);
  if (predefined != nullptr) {
    return predefined;
  }
  StateLock lock;
  const auto virtualKey = virtualKeyPaths.find(key);
  if (virtualKey != virtualKeyPaths.end()) {
    return virtualKey->second;
  }
  const auto realKey = realKeyPaths.find(key);
  return realKey == realKeyPaths.end() ? "" : realKey->second;
}

std::string joinPath(const std::string& base, LPCSTR subKey) {
  if (base.empty() || subKey == nullptr || subKey[0] == '\0') {
    return base;
  }
  return base + "\\" + subKey;
}

bool isVirtualPath(const std::string& path) {
  if (path.empty()) {
    return false;
  }
  const std::string folded = foldCase(path);
  for (const std::string& root : virtualRoots) {
    if (folded == root || folded.compare(0, root.size() + 1, root + "\\") == 0) {
      return true;
    }
  }
  return false;
}

bool isVirtualHandle(HKEY key) {
  StateLock lock;
  return virtualKeyPaths.count(key) != 0;
}

HKEY newVirtualHandle(const std::string& path) {
  StateLock lock;
  virtualHandleCount++;
  const HKEY handle = reinterpret_cast<HKEY>(virtualHandleBase + 4 * virtualHandleCount);
  virtualKeyPaths[handle] = path;
  return handle;
}

void rememberRealKey(HKEY key, const std::string& path) {
  if (!path.empty()) {
    StateLock lock;
    realKeyPaths[key] = path;
  }
}

bool isGameCaller(void* returnAddress) {
  HMODULE caller = nullptr;
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
      static_cast<LPCSTR>(returnAddress), &caller)) {
    return false;
  }
  {
    StateLock lock;
    const auto known = gameModules.find(caller);
    if (known != gameModules.end()) {
      return known->second;
    }
  }
  char callerPath[MAX_PATH];
  const DWORD length = GetModuleFileNameA(caller, callerPath, sizeof(callerPath));
  const bool isGame = length > 0 && length < sizeof(callerPath) && foldCase(callerPath).compare(0, gameFolder.size(), gameFolder) == 0;
  StateLock lock;
  gameModules[caller] = isGame;
  return isGame;
}

std::string encodeField(const std::string& text) {
  std::string encoded;
  char escape[4];
  for (unsigned char character : text) {
    if (character > 0x20 && character < 0x7F && character != '%' && character != '=') {
      encoded += static_cast<char>(character);
    } else {
      snprintf(escape, sizeof(escape), "%%%02X", character);
      encoded += escape;
    }
  }
  return encoded;
}

bool isSecretValueName(const std::string& valueName) {
  const std::string folded = foldCase(valueName);
  for (const char* word : { "pass", "pwd", "ticket", "token", "secret", "key", "serial" }) {
    if (folded.find(word) != std::string::npos) {
      return true;
    }
  }
  return false;
}

// " type=... data=..." for a value, its data redacted when the name suggests a secret.
std::string describeValue(const std::string& valueName, DWORD type, const BYTE* data, DWORD size) {
  char text[64];
  if (data == nullptr) {
    snprintf(text, sizeof(text), " type=%lu bytes=%lu", type, size);
    return text;
  }
  if (type == REG_DWORD && size == sizeof(DWORD)) {
    DWORD number = 0;
    memcpy(&number, data, sizeof(number));
    snprintf(text, sizeof(text), " type=REG_DWORD data=%lu", number);
    return isSecretValueName(valueName) ? " type=REG_DWORD data=<redacted>" : text;
  }
  if (type == REG_SZ || type == REG_EXPAND_SZ) {
    std::string value(reinterpret_cast<const char*>(data), size);
    value = value.substr(0, value.find('\0')).substr(0, maximumLoggedTextBytes);
    return std::string(type == REG_SZ ? " type=REG_SZ" : " type=REG_EXPAND_SZ") + " data=" +
      (isSecretValueName(valueName) ? "<redacted>" : encodeField(value));
  }
  snprintf(text, sizeof(text), " type=%lu bytes=%lu", type, size);
  return text;
}

void logCall(void* returnAddress, const char* function, const std::string& path, LPCSTR valueName, LSTATUS status,
    bool isVirtual, const std::string& detail) {
  if (!isVirtual && !isGameCaller(returnAddress)) {
    return;
  }
  const std::string value = valueName == nullptr ? "" : (valueName[0] == '\0' ? "@" : valueName);
  char statusText[16];
  snprintf(statusText, sizeof(statusText), "%ld", status);
  {
    StateLock lock;
    if (!loggedCalls.insert(std::string(function) + "|" + foldCase(path) + "|" + foldCase(value) + "|" + statusText).second) {
      return;
    }
  }
  writeLogLine("INFO", "registryCall function=%s key=%s%s%s result=%ld source=%s%s", function,
    encodeField(path.empty() ? "(a handle opened elsewhere)" : path).c_str(), valueName == nullptr ? "" : " value=",
    valueName == nullptr ? "" : encodeField(value).c_str(), status, isVirtual ? "file" : "registry", detail.c_str());
}

LSTATUS openVirtualKey(const std::string& path, PHKEY result) {
  if (result == nullptr) {
    return ERROR_INVALID_PARAMETER;
  }
  {
    StateLock lock;
    if (!registryKeyExists(path)) {
      return ERROR_FILE_NOT_FOUND;
    }
  }
  *result = newVirtualHandle(path);
  return ERROR_SUCCESS;
}

LSTATUS createVirtualKey(const std::string& path, PHKEY result, LPDWORD disposition) {
  if (result == nullptr) {
    return ERROR_INVALID_PARAMETER;
  }
  bool isExisting;
  {
    StateLock lock;
    isExisting = registryKeyExists(path);
    if (!isExisting) {
      createRegistryKey(path);
    }
  }
  if (disposition != nullptr) {
    *disposition = isExisting ? REG_OPENED_EXISTING_KEY : REG_CREATED_NEW_KEY;
  }
  *result = newVirtualHandle(path);
  return ERROR_SUCCESS;
}

// The registry's answer for a value of the given bytes, filling type, data and size as
// RegQueryValueEx does.
LSTATUS copyValue(const RegistryValue& value, LPDWORD type, LPBYTE data, LPDWORD size) {
  std::string bytes = value.data;
  if (value.type == REG_SZ) {
    bytes.push_back('\0');
  }
  if (type != nullptr) {
    *type = value.type;
  }
  if (data == nullptr) {
    if (size != nullptr) {
      *size = static_cast<DWORD>(bytes.size());
    }
    return ERROR_SUCCESS;
  }
  if (size == nullptr) {
    return ERROR_INVALID_PARAMETER;
  }
  if (*size < bytes.size()) {
    *size = static_cast<DWORD>(bytes.size());
    return ERROR_MORE_DATA;
  }
  memcpy(data, bytes.data(), bytes.size());
  *size = static_cast<DWORD>(bytes.size());
  return ERROR_SUCCESS;
}

LSTATUS WINAPI regOpenKeyExADetour(HKEY key, LPCSTR subKey, DWORD options, REGSAM access, PHKEY result) {
  void* returnAddress = _ReturnAddress();
  const std::string path = joinPath(pathOf(key), subKey);
  if (isVirtualPath(path)) {
    const LSTATUS status = openVirtualKey(path, result);
    logCall(returnAddress, "RegOpenKeyExA", path, nullptr, status, true, "");
    return status;
  }
  const LSTATUS status = originalRegOpenKeyExA(key, subKey, options, access, result);
  if (status == ERROR_SUCCESS) {
    rememberRealKey(*result, path);
  }
  logCall(returnAddress, "RegOpenKeyExA", path, nullptr, status, false, "");
  return status;
}

LSTATUS WINAPI regOpenKeyADetour(HKEY key, LPCSTR subKey, PHKEY result) {
  void* returnAddress = _ReturnAddress();
  const std::string path = joinPath(pathOf(key), subKey);
  if (isVirtualPath(path)) {
    const LSTATUS status = openVirtualKey(path, result);
    logCall(returnAddress, "RegOpenKeyA", path, nullptr, status, true, "");
    return status;
  }
  const LSTATUS status = originalRegOpenKeyA(key, subKey, result);
  if (status == ERROR_SUCCESS) {
    rememberRealKey(*result, path);
  }
  logCall(returnAddress, "RegOpenKeyA", path, nullptr, status, false, "");
  return status;
}

LSTATUS WINAPI regCreateKeyExADetour(HKEY key, LPCSTR subKey, DWORD reserved, LPSTR keyClass, DWORD options, REGSAM access,
    const LPSECURITY_ATTRIBUTES security, PHKEY result, LPDWORD disposition) {
  void* returnAddress = _ReturnAddress();
  const std::string path = joinPath(pathOf(key), subKey);
  if (isVirtualPath(path)) {
    const LSTATUS status = createVirtualKey(path, result, disposition);
    logCall(returnAddress, "RegCreateKeyExA", path, nullptr, status, true, "");
    return status;
  }
  const LSTATUS status = originalRegCreateKeyExA(key, subKey, reserved, keyClass, options, access, security, result, disposition);
  if (status == ERROR_SUCCESS) {
    rememberRealKey(*result, path);
  }
  logCall(returnAddress, "RegCreateKeyExA", path, nullptr, status, false, "");
  return status;
}

LSTATUS WINAPI regCreateKeyADetour(HKEY key, LPCSTR subKey, PHKEY result) {
  void* returnAddress = _ReturnAddress();
  const std::string path = joinPath(pathOf(key), subKey);
  if (isVirtualPath(path)) {
    const LSTATUS status = createVirtualKey(path, result, nullptr);
    logCall(returnAddress, "RegCreateKeyA", path, nullptr, status, true, "");
    return status;
  }
  const LSTATUS status = originalRegCreateKeyA(key, subKey, result);
  if (status == ERROR_SUCCESS) {
    rememberRealKey(*result, path);
  }
  logCall(returnAddress, "RegCreateKeyA", path, nullptr, status, false, "");
  return status;
}

LSTATUS WINAPI regQueryValueExADetour(HKEY key, LPCSTR valueName, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size) {
  void* returnAddress = _ReturnAddress();
  const std::string name = valueName == nullptr ? "" : valueName;
  const std::string path = pathOf(key);
  if (isVirtualHandle(key)) {
    RegistryValue value;
    bool isFound;
    {
      StateLock lock;
      isFound = findRegistryValue(path, name, &value);
    }
    const LSTATUS status = isFound ? copyValue(value, type, data, size) : ERROR_FILE_NOT_FOUND;
    logCall(returnAddress, "RegQueryValueExA", path, name.c_str(), status, true, isFound
      ? describeValue(name, value.type, reinterpret_cast<const BYTE*>(value.data.data()), static_cast<DWORD>(value.data.size()))
      : "");
    return status;
  }
  const LSTATUS status = originalRegQueryValueExA(key, valueName, reserved, type, data, size);
  const bool isDescribed = status == ERROR_SUCCESS && type != nullptr && data != nullptr && size != nullptr;
  logCall(returnAddress, "RegQueryValueExA", path, name.c_str(), status, false,
    isDescribed ? describeValue(name, *type, data, *size) : "");
  return status;
}

LSTATUS WINAPI regQueryValueADetour(HKEY key, LPCSTR subKey, LPSTR data, PLONG size) {
  void* returnAddress = _ReturnAddress();
  const std::string path = joinPath(pathOf(key), subKey);
  if (isVirtualPath(path)) {
    LSTATUS status = ERROR_FILE_NOT_FOUND;
    RegistryValue value = { REG_SZ, "" };
    {
      StateLock lock;
      if (registryKeyExists(path)) {
        // A key without a default value reads as empty text, as in the registry.
        findRegistryValue(path, "", &value);
        status = ERROR_SUCCESS;
      }
    }
    if (status == ERROR_SUCCESS) {
      if (value.type != REG_SZ) {
        fatalError("The game read %s's default value as text, but registry.cfg holds it as type %lu", path.c_str(), value.type);
      }
      DWORD byteCount = size == nullptr ? 0 : static_cast<DWORD>(*size);
      status = copyValue(value, nullptr, reinterpret_cast<LPBYTE>(data), size == nullptr ? nullptr : &byteCount);
      if (size != nullptr) {
        *size = static_cast<LONG>(byteCount);
      }
    }
    logCall(returnAddress, "RegQueryValueA", path, "", status, true, status == ERROR_SUCCESS
      ? describeValue("", REG_SZ, reinterpret_cast<const BYTE*>(value.data.data()), static_cast<DWORD>(value.data.size()))
      : "");
    return status;
  }
  const LSTATUS status = originalRegQueryValueA(key, subKey, data, size);
  logCall(returnAddress, "RegQueryValueA", path, "", status, false, "");
  return status;
}

LSTATUS WINAPI regSetValueExADetour(HKEY key, LPCSTR valueName, DWORD reserved, DWORD type, const BYTE* data, DWORD size) {
  void* returnAddress = _ReturnAddress();
  const std::string name = valueName == nullptr ? "" : valueName;
  const std::string path = pathOf(key);
  if (isVirtualHandle(key)) {
    if (data == nullptr && size != 0) {
      return ERROR_INVALID_PARAMETER;
    }
    RegistryValue value = { type, std::string(reinterpret_cast<const char*>(data), size) };
    if (type == REG_SZ) {
      value.data = value.data.substr(0, value.data.find('\0'));
    } else if (type == REG_DWORD) {
      if (size != sizeof(DWORD)) {
        fatalError("The game set %s\\%s as a REG_DWORD of %lu bytes", path.c_str(), name.c_str(), size);
      }
    } else if (type != REG_BINARY) {
      fatalError("The game set %s\\%s as registry type %lu, which registry.cfg does not hold", path.c_str(), name.c_str(), type);
    }
    {
      StateLock lock;
      setRegistryValue(path, name, value);
    }
    logCall(returnAddress, "RegSetValueExA", path, name.c_str(), ERROR_SUCCESS, true, describeValue(name, type, data, size));
    return ERROR_SUCCESS;
  }
  const LSTATUS status = originalRegSetValueExA(key, valueName, reserved, type, data, size);
  logCall(returnAddress, "RegSetValueExA", path, name.c_str(), status, false, describeValue(name, type, data, size));
  return status;
}

LSTATUS WINAPI regDeleteValueADetour(HKEY key, LPCSTR valueName) {
  void* returnAddress = _ReturnAddress();
  const std::string name = valueName == nullptr ? "" : valueName;
  const std::string path = pathOf(key);
  if (isVirtualHandle(key)) {
    bool isDeleted;
    {
      StateLock lock;
      isDeleted = deleteRegistryValue(path, name);
    }
    const LSTATUS status = isDeleted ? ERROR_SUCCESS : ERROR_FILE_NOT_FOUND;
    logCall(returnAddress, "RegDeleteValueA", path, name.c_str(), status, true, "");
    return status;
  }
  const LSTATUS status = originalRegDeleteValueA(key, valueName);
  logCall(returnAddress, "RegDeleteValueA", path, name.c_str(), status, false, "");
  return status;
}

LSTATUS WINAPI regFlushKeyDetour(HKEY key) {
  // registry.cfg is written as each change is made.
  return isVirtualHandle(key) ? ERROR_SUCCESS : originalRegFlushKey(key);
}

LSTATUS WINAPI regCloseKeyDetour(HKEY key) {
  {
    StateLock lock;
    if (virtualKeyPaths.erase(key) != 0) {
      return ERROR_SUCCESS;
    }
  }
  const LSTATUS status = originalRegCloseKey(key);
  if (status == ERROR_SUCCESS) {
    StateLock lock;
    realKeyPaths.erase(key);
  }
  return status;
}

void hookAdvapi(const char* exportName, void* detour, void** original) {
  const std::string targetName = std::string("advapi32!") + exportName;
  installHook(targetName.c_str(), resolveLoadedExport("advapi32.dll", exportName), detour, original);
}

}

void installRegistryHooks(const std::vector<std::string>& virtualKeys, const std::string& registryFilePath,
    const std::string& launchServerVariable, const std::string& launchServerHost) {
  InitializeCriticalSection(&stateLock);
  for (const std::string& key : virtualKeys) {
    virtualRoots.push_back(foldCase(key));
  }
  char executablePath[MAX_PATH];
  const DWORD length = GetModuleFileNameA(nullptr, executablePath, sizeof(executablePath));
  if (length == 0 || length >= sizeof(executablePath)) {
    fatalError("Could not resolve the game executable path (error %lu)", GetLastError());
  }
  const std::string executable = executablePath;
  const std::string executableFolder = executable.substr(0, executable.rfind('\\'));
  gameFolder = foldCase(executableFolder) + "\\";
  loadRegistryFile(registryFilePath, virtualKeys.data(), virtualKeys.size(), executableFolder, launchServerVariable,
    launchServerHost);

  hookAdvapi("RegOpenKeyExA", reinterpret_cast<void*>(&regOpenKeyExADetour), reinterpret_cast<void**>(&originalRegOpenKeyExA));
  hookAdvapi("RegOpenKeyA", reinterpret_cast<void*>(&regOpenKeyADetour), reinterpret_cast<void**>(&originalRegOpenKeyA));
  hookAdvapi("RegCreateKeyExA", reinterpret_cast<void*>(&regCreateKeyExADetour), reinterpret_cast<void**>(&originalRegCreateKeyExA));
  hookAdvapi("RegCreateKeyA", reinterpret_cast<void*>(&regCreateKeyADetour), reinterpret_cast<void**>(&originalRegCreateKeyA));
  hookAdvapi("RegQueryValueExA", reinterpret_cast<void*>(&regQueryValueExADetour), reinterpret_cast<void**>(&originalRegQueryValueExA));
  hookAdvapi("RegQueryValueA", reinterpret_cast<void*>(&regQueryValueADetour), reinterpret_cast<void**>(&originalRegQueryValueA));
  hookAdvapi("RegSetValueExA", reinterpret_cast<void*>(&regSetValueExADetour), reinterpret_cast<void**>(&originalRegSetValueExA));
  hookAdvapi("RegDeleteValueA", reinterpret_cast<void*>(&regDeleteValueADetour), reinterpret_cast<void**>(&originalRegDeleteValueA));
  hookAdvapi("RegFlushKey", reinterpret_cast<void*>(&regFlushKeyDetour), reinterpret_cast<void**>(&originalRegFlushKey));
  hookAdvapi("RegCloseKey", reinterpret_cast<void*>(&regCloseKeyDetour), reinterpret_cast<void**>(&originalRegCloseKey));
}
