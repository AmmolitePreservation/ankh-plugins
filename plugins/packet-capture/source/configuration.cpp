#include "configuration.h"

#include "fatalError.h"
#include "settingsFile.h"

// Keeps a whole message line, its endpoints and fields included, inside the session log's line buffer.
static const unsigned long maxHexBytesLimit = 384;

Configuration loadConfiguration(const std::string& pluginDirectory) {
  Configuration configuration = {};
  const SettingDefinition definitions[] = {
    { "logMessages", SettingKind::boolean, &configuration.logMessages },
    { "maxHexBytes", SettingKind::positiveInteger, &configuration.maxHexBytes },
    { "logChunks", SettingKind::boolean, &configuration.logChunks },
    { "writeCaptureFile", SettingKind::boolean, &configuration.writeCaptureFile },
    { "callStacksPerDirection", SettingKind::wholeNumber, &configuration.callStacksPerDirection },
  };
  loadSettingsFile(pluginDirectory, "packet-capture.cfg", definitions, sizeof(definitions) / sizeof(definitions[0]));
  if (configuration.maxHexBytes > maxHexBytesLimit) {
    fatalError("packet-capture.cfg: maxHexBytes must be at most %lu", maxHexBytesLimit);
  }
  return configuration;
}
