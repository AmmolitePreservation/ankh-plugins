#include "buildCommit.h"
#include "configuration.h"
#include "defaultFiles.h"
#include "fatalError.h"
#include "hookRegistry.h"
#include "registryHooks.h"
#include "serverAddress.h"
#include "sessionLog.h"
#include "pluginHost.h"

#include <windows.h>

#include <string>

static const char* const pluginName = "registry-guard";
static const char* const registryGuardVersion = "0.3.0";

static bool isLoaded = false;

extern "C" {

// The loader calls this on the game's main thread at its entry point, before any game code runs,
// outside the loader lock. The plugin has no Unload, so it loads only at game start. Every failure is fatal.
__declspec(dllexport) DWORD Load(const PluginHost* host) {
  if (isLoaded) {
    fatalError("Load was called twice");
  }
  isLoaded = true;

  setFatalErrorTitle(pluginName);
  const std::string pluginDirectory = host->pluginDirectory;
  openSessionLog(pluginDirectory, pluginName, host->sessionStamp);
  writeLogLine("INFO", "sessionStart version=%s buildCommit=%s mainThreadID=%lu",
    registryGuardVersion, buildCommit, GetCurrentThreadId());

  const Configuration configuration = loadConfiguration(pluginDirectory);
  writeLogLine("INFO", "configurationLoaded virtualKeys=%zu registryFile=%s", configuration.virtualKeys.size(),
    configuration.registryFile.c_str());

  initializeHookRegistry();
  // The game adds and deletes values in this file itself, so an existing one is never reconciled with the default.
  const std::string registryPath = pluginDirectory + "\\" + configuration.registryFile;
  writeDefaultFileIfMissing(registryPath, "registry.cfg");
  std::string launchServerHost;
  if (!configuration.launchServerVariable.empty()) {
    loadServerAddress();
    if (serverPort() != 0) {
      fatalError("The launcher's server address %s names a port; this game takes only a host name", serverAddress().c_str());
    }
    launchServerHost = serverHostName();
    if (!launchServerHost.empty()) {
      writeLogLine("INFO", "launchServer variable=%s host=%s", configuration.launchServerVariable.c_str(), launchServerHost.c_str());
    }
  }
  installRegistryHooks(configuration.virtualKeys, registryPath, configuration.launchServerVariable, launchServerHost);
  writeLogLine("INFO", "loadComplete");
  return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

}
