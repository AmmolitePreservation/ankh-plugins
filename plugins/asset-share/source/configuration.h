#pragma once

#include <string>

struct Configuration {
  bool shareSystemMemory;
  bool shareGraphicsMemory;
};

// Reads asset-share.cfg from the ankh-plugins folder. Any problem is fatal.
Configuration loadConfiguration(const std::string& pluginDirectory);
