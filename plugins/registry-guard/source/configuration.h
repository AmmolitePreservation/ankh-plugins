#pragma once

#include <string>
#include <vector>

struct Configuration {
  std::vector<std::string> virtualKeys;
  std::string registryFile;
  std::string launchServerVariable;
};

// Reads registry-guard.cfg from the ankh-plugins folder. Any problem is fatal.
Configuration loadConfiguration(const std::string& pluginDirectory);
