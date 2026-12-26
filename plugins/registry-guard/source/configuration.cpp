#include "configuration.h"

#include "fatalError.h"
#include "settingsFile.h"

#include <cstring>

static const char* const rootNames[] = {
  "HKEY_LOCAL_MACHINE\\", "HKEY_CURRENT_USER\\", "HKEY_CLASSES_ROOT\\", "HKEY_USERS\\", "HKEY_CURRENT_CONFIG\\",
};

static bool isKeyPath(const std::string& path) {
  if (path.empty() || path.back() == '\\' || path.find("\\\\") != std::string::npos) {
    return false;
  }
  for (const char* rootName : rootNames) {
    if (path.compare(0, strlen(rootName), rootName) == 0 && path.size() > strlen(rootName)) {
      return true;
    }
  }
  return false;
}

Configuration loadConfiguration(const std::string& pluginDirectory) {
  Configuration configuration;
  std::string virtualKeyList;
  const SettingDefinition definitions[] = {
    { "virtualKeys", SettingKind::anyText, &virtualKeyList, false },
    { "registryFile", SettingKind::text, &configuration.registryFile, false },
    { "launchServerVariable", SettingKind::anyText, &configuration.launchServerVariable, false },
  };
  loadSettingsFile(pluginDirectory, "registry-guard.cfg", definitions, sizeof(definitions) / sizeof(definitions[0]));
  size_t start = 0;
  while (!virtualKeyList.empty()) {
    const size_t end = virtualKeyList.find('|', start);
    const std::string key = virtualKeyList.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (!isKeyPath(key)) {
      fatalError("registry-guard.cfg: virtualKeys holds '%s', which is not <HKEY_ root>\\<key path>", key.c_str());
    }
    configuration.virtualKeys.push_back(key);
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  if (configuration.registryFile.find_first_of("\\/:") != std::string::npos) {
    fatalError("registry-guard.cfg: registryFile is a file name in the ankh-plugins folder, not '%s'", configuration.registryFile.c_str());
  }
  return configuration;
}
