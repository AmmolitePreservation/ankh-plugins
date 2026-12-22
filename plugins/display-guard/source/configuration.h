#pragma once

#include <string>
#include <vector>

enum class RenderResolution { native, game };
enum class Presentation { copy, flip };

struct Configuration {
  std::string monitor;
  RenderResolution renderResolution;
  Presentation presentation;
  bool startMinimized;
  bool releaseInput;
  bool confineCursor;
  std::vector<std::string> windowModules;
};

// Reads display-guard.cfg from the ankh-plugins folder. Any problem is fatal.
Configuration loadConfiguration(const std::string& pluginDirectory);
