#include "sharedFile.h"

#include "settingsFile.h"

#include <windows.h>

#include <cstdio>

namespace {

const DWORD turnWaitMilliseconds = 5000;
const unsigned replaceAttempts = 10;
const DWORD replaceRetryMilliseconds = 50;

// A mutex's name holds no backslash and is short, which a path need not be.
std::string turnName(const std::string& path) {
  std::string lowercased = path;
  CharLowerBuffA(&lowercased[0], static_cast<DWORD>(lowercased.size()));
  unsigned long long hash = 14695981039346656037ULL;
  for (const char character : lowercased) {
    hash = (hash ^ static_cast<unsigned char>(character)) * 1099511628211ULL;
  }
  return formattedText("Local\\ankh-plugins.file.%016llx", hash);
}

std::string replaceFile(const std::string& path, const std::string& label, const std::string& contents) {
  const std::string temporaryPath = path + "." + std::to_string(GetCurrentProcessId()) + ".tmp";
  FILE* const file = fopen(temporaryPath.c_str(), "wb");
  if (file == nullptr) {
    return formattedText("Could not create a temporary copy of %s", label.c_str());
  }
  const bool isWritten = fwrite(contents.data(), 1, contents.size(), file) == contents.size();
  const bool isClosed = fclose(file) == 0;
  if (!isWritten || !isClosed) {
    DeleteFileA(temporaryPath.c_str());
    return formattedText("Could not write a temporary copy of %s", label.c_str());
  }
  // Another game starting up may have the file open to read it for a moment, which blocks the replace.
  for (unsigned attempt = 1;; attempt++) {
    if (MoveFileExA(temporaryPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      return "";
    }
    const DWORD moveError = GetLastError();
    if ((moveError != ERROR_SHARING_VIOLATION && moveError != ERROR_ACCESS_DENIED) || attempt == replaceAttempts) {
      DeleteFileA(temporaryPath.c_str());
      return formattedText("Could not replace %s (error %lu)", label.c_str(), moveError);
    }
    Sleep(replaceRetryMilliseconds);
  }
}

std::string editFile(const std::string& path, const std::string& label, const FileEdit& edit) {
  std::string original;
  if (!isPathMissing(path)) {
    const std::string readProblem = readWholeFile(path, label, original);
    if (!readProblem.empty()) {
      return readProblem;
    }
  }
  std::string contents = original;
  const std::string problem = edit(contents);
  if (!problem.empty() || contents == original) {
    return problem;
  }
  return replaceFile(path, label, contents);
}

}

std::string editFileInTurn(const std::string& path, const std::string& label, const FileEdit& edit) {
  const HANDLE turn = CreateMutexA(nullptr, FALSE, turnName(path).c_str());
  if (turn == nullptr) {
    return formattedText("Could not create the mutex that orders writes to %s (error %lu)", label.c_str(), GetLastError());
  }
  const DWORD waitResult = WaitForSingleObject(turn, turnWaitMilliseconds);
  // An abandoned turn belonged to a game that ended mid-edit; the replace never leaves a half-written file.
  if (waitResult != WAIT_OBJECT_0 && waitResult != WAIT_ABANDONED) {
    CloseHandle(turn);
    return formattedText("Another game kept %s busy for %lu ms", label.c_str(), turnWaitMilliseconds);
  }
  const std::string problem = editFile(path, label, edit);
  ReleaseMutex(turn);
  CloseHandle(turn);
  return problem;
}

bool isPathMissing(const std::string& path) {
  if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
    return false;
  }
  const DWORD error = GetLastError();
  return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}
