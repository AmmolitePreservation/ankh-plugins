#pragma once

#include <string>
#include <vector>

// Hooks KernelBase's file calls, which every module's CreateFile, DeleteFile and GetFileAttributes (the
// game's own ANSI calls, and every C runtime's fopen) reach. A file directly in the game folder whose name matches
// one of gameFiles is opened, deleted or looked up in gameFileFolder instead. Every other path passes
// through. Each distinct call on a file in the game folder is logged once, and a write to a file there
// that is not redirected is logged as a warning, so the log lists what the game reads and writes there.
void installGameFileHooks(const std::vector<std::string>& gameFiles, const std::string& gameFileFolder);
