#include "configuration.h"

#include "fatalError.h"
#include "settingsFile.h"

Configuration loadConfiguration(const std::string& pluginDirectory) {
  Configuration configuration;
  std::string gameFileList;
  const SettingDefinition definitions[] = {
    { "gameFiles", SettingKind::anyText, &gameFileList, false },
  };
  loadSettingsFile(pluginDirectory, "log-guard.cfg", definitions, sizeof(definitions) / sizeof(definitions[0]));
  if (gameFileList.empty()) {
    return configuration;
  }
  size_t start = 0;
  for (;;) {
    const size_t end = gameFileList.find('|', start);
    const std::string pattern = gameFileList.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (pattern.empty() || pattern.find_first_of("\\/:") != std::string::npos) {
      fatalError("log-guard.cfg: gameFiles holds '%s', which is not a file name", pattern.c_str());
    }
    configuration.gameFiles.push_back(pattern);
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  return configuration;
}
