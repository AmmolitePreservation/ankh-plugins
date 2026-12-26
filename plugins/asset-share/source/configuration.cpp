#include "configuration.h"

#include "settingsFile.h"

Configuration loadConfiguration(const std::string& pluginDirectory) {
  Configuration configuration = {};
  const SettingDefinition definitions[] = {
    { "shareSystemMemory", SettingKind::boolean, &configuration.shareSystemMemory, false },
    { "shareGraphicsMemory", SettingKind::boolean, &configuration.shareGraphicsMemory, false },
  };
  loadSettingsFile(pluginDirectory, "asset-share.cfg", definitions, sizeof(definitions) / sizeof(definitions[0]));
  return configuration;
}
