#include "buildCommit.h"
#include "configuration.h"
#include "fatalError.h"
#include "hookRegistry.h"
#include "pluginHost.h"
#include "sessionLog.h"
#include "textureHooks.h"

#include <windows.h>

static const char* const pluginName = "asset-share";
static const char* const assetShareVersion = "0.1.0";

static bool isLoaded = false;

extern "C" {

// The loader calls this on the game's main thread at its entry point, before any game code runs, outside the loader lock.
// The plugin has no Unload, so it loads only at game start. Every failure is fatal.
__declspec(dllexport) DWORD Load(const PluginHost* host) {
  if (isLoaded) {
    fatalError("Load was called twice");
  }
  isLoaded = true;

  setFatalErrorTitle(pluginName);
  openSessionLog(host->pluginDirectory, pluginName, host->sessionStamp);
  writeLogLine("INFO", "sessionStart version=%s buildCommit=%s mainThreadID=%lu", assetShareVersion, buildCommit, GetCurrentThreadId());
  const Configuration configuration = loadConfiguration(host->pluginDirectory);
  writeLogLine("INFO", "configurationLoaded shareSystemMemory=%d shareGraphicsMemory=%d", configuration.shareSystemMemory,
    configuration.shareGraphicsMemory);
  initializeHookRegistry();
  installTextureHooks(configuration);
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
