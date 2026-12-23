#pragma once

#include <string>
#include <vector>

struct Configuration {
  std::vector<std::string> gameFiles;
};

// Reads log-guard.cfg from the ankh-plugins folder. Any problem is fatal.
Configuration loadConfiguration(const std::string& pluginDirectory);
