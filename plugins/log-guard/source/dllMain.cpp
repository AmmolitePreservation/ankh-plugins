#include "buildCommit.h"
#include "configuration.h"
#include "fatalError.h"
#include "gameFileHooks.h"
#include "hookRegistry.h"
#include "sessionLog.h"
#include "pluginHost.h"

#include <windows.h>

#include <string>

static const char* const pluginName = "log-guard";
static const char* const logGuardVersion = "0.3.0";
static const char* const gameFileFolderName = "game";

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
    logGuardVersion, buildCommit, GetCurrentThreadId());

  const Configuration configuration = loadConfiguration(pluginDirectory);
  writeLogLine("INFO", "configurationLoaded gameFiles=%zu", configuration.gameFiles.size());

  initializeHookRegistry();
  installGameFileHooks(configuration.gameFiles, createLogFolder(pluginDirectory, gameFileFolderName));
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
