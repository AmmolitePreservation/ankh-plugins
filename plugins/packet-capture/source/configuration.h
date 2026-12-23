#pragma once

#include <string>

struct Configuration {
  bool logMessages;
  unsigned long maxHexBytes;
  bool logChunks;
  bool writeCaptureFile;
  unsigned long callStacksPerDirection;
};

// Reads packet-capture.cfg from the ankh-plugins folder. Any problem is fatal.
Configuration loadConfiguration(const std::string& pluginDirectory);
