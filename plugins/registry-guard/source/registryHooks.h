#pragma once

#include <string>
#include <vector>

// Loads registryFilePath and hooks the ANSI registry calls the game and its DLLs import. Keys at or
// under the virtual keys are served from that file and never reach the Windows registry; every other
// key passes through. The first time each distinct call from a module in the game's folder is seen,
// or any call on a virtual key, it is logged, so the log lists every key and value the game touches.
void installRegistryHooks(const std::vector<std::string>& virtualKeys, const std::string& registryFilePath,
  const std::string& launchServerVariable, const std::string& launchServerHost);
