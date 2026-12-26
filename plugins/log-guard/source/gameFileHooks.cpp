#include "gameFileHooks.h"

#include "fatalError.h"
#include "hookRegistry.h"
#include "modulePath.h"
#include "sessionLog.h"

#include <windows.h>

#include <set>

namespace {

typedef HANDLE(WINAPI* CreateFileFunction)(LPCWSTR path, DWORD access, DWORD shareMode, LPSECURITY_ATTRIBUTES security,
  DWORD disposition, DWORD flags, HANDLE templateFile);
typedef BOOL(WINAPI* DeleteFileFunction)(LPCWSTR path);
typedef DWORD(WINAPI* GetFileAttributesFunction)(LPCWSTR path);
typedef HANDLE(WINAPI* FindFirstFileExFunction)(LPCWSTR pattern, FINDEX_INFO_LEVELS infoLevel, LPVOID foundFile,
  FINDEX_SEARCH_OPS searchOperation, LPVOID searchFilter, DWORD additionalFlags);

CreateFileFunction originalCreateFile = nullptr;
DeleteFileFunction originalDeleteFile = nullptr;
GetFileAttributesFunction originalGetFileAttributes = nullptr;
FindFirstFileExFunction originalFindFirstFileEx = nullptr;

std::vector<std::wstring> gameFilePatterns;
std::wstring foldedGameFolder;
std::wstring redirectFolder;
SRWLOCK loggedCallsLock = SRWLOCK_INIT;
std::set<std::wstring> loggedCalls;

wchar_t foldCharacter(wchar_t character) {
  return character >= L'A' && character <= L'Z' ? static_cast<wchar_t>(character - L'A' + L'a') : character;
}

std::wstring foldCase(const std::wstring& text) {
  std::wstring folded = text;
  for (wchar_t& character : folded) {
    character = foldCharacter(character);
  }
  return folded;
}

std::wstring widen(const std::string& text) {
  const int length = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
  if (length <= 0) {
    fatalError("Could not convert %s to UTF-16 (error %lu)", text.c_str(), GetLastError());
  }
  std::wstring converted(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, text.c_str(), static_cast<int>(text.size()), &converted[0], length);
  return converted;
}

std::string narrow(const std::wstring& text) {
  const int length = WideCharToMultiByte(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string converted(static_cast<size_t>(length > 0 ? length : 0), '\0');
  if (length > 0) {
    WideCharToMultiByte(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()), &converted[0], length, nullptr, nullptr);
  }
  return converted;
}

bool matchesPattern(const wchar_t* name, const wchar_t* pattern) {
  for (;;) {
    if (*pattern == L'*') {
      ++pattern;
      for (;; ++name) {
        if (matchesPattern(name, pattern)) {
          return true;
        }
        if (*name == L'\0') {
          return false;
        }
      }
    }
    if (*name == L'\0') {
      return *pattern == L'\0';
    }
    if (*pattern == L'\0' || (*pattern != L'?' && foldCharacter(*pattern) != foldCharacter(*name))) {
      return false;
    }
    ++name;
    ++pattern;
  }
}

struct GameFolderFile {
  bool isInGameFolder;
  std::wstring name;
  // Empty unless the name is one of the game's generated files.
  std::wstring redirectedPath;
};

// A path the system cannot resolve is left to the original call, which reports it.
GameFolderFile locate(LPCWSTR path) {
  GameFolderFile located = { false, std::wstring(), std::wstring() };
  if (path == nullptr) {
    return located;
  }
  const DWORD size = GetFullPathNameW(path, 0, nullptr, nullptr);
  if (size == 0) {
    return located;
  }
  std::wstring fullPath(size, L'\0');
  const DWORD length = GetFullPathNameW(path, size, &fullPath[0], nullptr);
  if (length == 0 || length >= size) {
    return located;
  }
  fullPath.resize(length);
  const size_t separator = fullPath.find_last_of(L'\\');
  if (separator == std::wstring::npos || foldCase(fullPath.substr(0, separator)) != foldedGameFolder) {
    return located;
  }
  located.isInGameFolder = true;
  located.name = fullPath.substr(separator + 1);
  for (const std::wstring& pattern : gameFilePatterns) {
    if (matchesPattern(located.name.c_str(), pattern.c_str())) {
      located.redirectedPath = redirectFolder + L"\\" + located.name;
      break;
    }
  }
  return located;
}

// succeeded is whether the call worked; a write that worked on a file left in the game folder is a warning.
void noteCall(const char* function, const GameFolderFile& file, bool writes, bool succeeded) {
  const std::wstring key = widen(function) + L"|" + foldCase(file.name) + (writes ? L"|write" : L"|read") +
    (succeeded ? L"|succeeded" : L"|failed");
  AcquireSRWLockExclusive(&loggedCallsLock);
  const bool isNew = loggedCalls.insert(key).second;
  ReleaseSRWLockExclusive(&loggedCallsLock);
  if (!isNew) {
    return;
  }
  const std::string name = narrow(file.name);
  if (writes && succeeded && file.redirectedPath.empty()) {
    writeLogLine("WARN", "gameFolderWrite function=%s name=%s", function, name.c_str());
  } else {
    writeLogLine("INFO", "gameFolderCall function=%s name=%s access=%s redirected=%s result=%s", function, name.c_str(),
      writes ? "write" : "read", file.redirectedPath.empty() ? "false" : "true", succeeded ? "succeeded" : "failed");
  }
}

bool isWriteOpen(DWORD access, DWORD disposition) {
  return (access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0 || disposition == CREATE_ALWAYS ||
    disposition == CREATE_NEW || disposition == TRUNCATE_EXISTING;
}

HANDLE WINAPI createFileDetour(LPCWSTR path, DWORD access, DWORD shareMode, LPSECURITY_ATTRIBUTES security, DWORD disposition,
    DWORD flags, HANDLE templateFile) {
  const GameFolderFile file = locate(path);
  if (!file.isInGameFolder) {
    return originalCreateFile(path, access, shareMode, security, disposition, flags, templateFile);
  }
  const HANDLE handle = originalCreateFile(file.redirectedPath.empty() ? path : file.redirectedPath.c_str(), access, shareMode,
    security, disposition, flags, templateFile);
  const DWORD error = GetLastError();
  noteCall("CreateFile", file, isWriteOpen(access, disposition), handle != INVALID_HANDLE_VALUE);
  SetLastError(error);
  return handle;
}

BOOL WINAPI deleteFileDetour(LPCWSTR path) {
  const GameFolderFile file = locate(path);
  if (!file.isInGameFolder) {
    return originalDeleteFile(path);
  }
  const BOOL isDeleted = originalDeleteFile(file.redirectedPath.empty() ? path : file.redirectedPath.c_str());
  const DWORD error = GetLastError();
  noteCall("DeleteFile", file, true, isDeleted != FALSE);
  SetLastError(error);
  return isDeleted;
}

DWORD WINAPI getFileAttributesDetour(LPCWSTR path) {
  const GameFolderFile file = locate(path);
  if (!file.isInGameFolder) {
    return originalGetFileAttributes(path);
  }
  const DWORD attributes = originalGetFileAttributes(file.redirectedPath.empty() ? path : file.redirectedPath.c_str());
  const DWORD error = GetLastError();
  noteCall("GetFileAttributes", file, false, attributes != INVALID_FILE_ATTRIBUTES);
  SetLastError(error);
  return attributes;
}

// Searches are only logged: a pattern names no single file to redirect.
HANDLE WINAPI findFirstFileExDetour(LPCWSTR pattern, FINDEX_INFO_LEVELS infoLevel, LPVOID foundFile,
    FINDEX_SEARCH_OPS searchOperation, LPVOID searchFilter, DWORD additionalFlags) {
  const GameFolderFile file = locate(pattern);
  const HANDLE search = originalFindFirstFileEx(pattern, infoLevel, foundFile, searchOperation, searchFilter, additionalFlags);
  if (file.isInGameFolder) {
    const DWORD error = GetLastError();
    noteCall("FindFirstFile", file, false, search != INVALID_HANDLE_VALUE);
    SetLastError(error);
  }
  return search;
}

}

void installGameFileHooks(const std::vector<std::string>& gameFiles, const std::string& gameFileFolder) {
  for (const std::string& pattern : gameFiles) {
    gameFilePatterns.push_back(widen(pattern));
  }
  redirectFolder = widen(gameFileFolder);
  foldedGameFolder = foldCase(widen(resolveModuleDirectory(nullptr)));
  // KernelBase's ANSI calls convert their paths and call these, so hooking the wide calls covers both
  // and every C runtime's fopen.
  installHook("KernelBase!CreateFileW", resolveLoadedExport("kernelbase.dll", "CreateFileW"),
    reinterpret_cast<void*>(&createFileDetour), reinterpret_cast<void**>(&originalCreateFile));
  installHook("KernelBase!DeleteFileW", resolveLoadedExport("kernelbase.dll", "DeleteFileW"),
    reinterpret_cast<void*>(&deleteFileDetour), reinterpret_cast<void**>(&originalDeleteFile));
  installHook("KernelBase!GetFileAttributesW", resolveLoadedExport("kernelbase.dll", "GetFileAttributesW"),
    reinterpret_cast<void*>(&getFileAttributesDetour), reinterpret_cast<void**>(&originalGetFileAttributes));
  installHook("KernelBase!FindFirstFileExW", resolveLoadedExport("kernelbase.dll", "FindFirstFileExW"),
    reinterpret_cast<void*>(&findFirstFileExDetour), reinterpret_cast<void**>(&originalFindFirstFileEx));
  writeLogLine("INFO", "gameFileHooksInstalled gameFiles=%zu folder=%s", gameFilePatterns.size(), gameFileFolder.c_str());
}
