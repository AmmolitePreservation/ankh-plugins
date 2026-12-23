#include "buildCommit.h"
#include "captureFile.h"
#include "configuration.h"
#include "fatalError.h"
#include "hookRegistry.h"
#include "sessionLog.h"
#include "pluginHost.h"
#include "socketHooks.h"

#include <windows.h>

#include <string>

static const char* const pluginName = "packet-capture";
static const char* const packetCaptureVersion = "0.6.0";

static bool isLoaded = false;
static bool isCaptureFileOpen = false;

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
    packetCaptureVersion, buildCommit, GetCurrentThreadId());

  const Configuration configuration = loadConfiguration(pluginDirectory);
  writeLogLine("INFO", "configurationLoaded logMessages=%s maxHexBytes=%lu logChunks=%s writeCaptureFile=%s "
    "callStacksPerDirection=%lu", configuration.logMessages ? "true" : "false", configuration.maxHexBytes,
    configuration.logChunks ? "true" : "false", configuration.writeCaptureFile ? "true" : "false",
    configuration.callStacksPerDirection);

  if (configuration.writeCaptureFile) {
    const std::string captureFolder = createLogFolder(pluginDirectory, pluginName);
    const std::string capturePath = captureFolder + "\\" + pluginName + "_" + host->sessionStamp + "_pid" +
      std::to_string(GetCurrentProcessId()) + ".pcap";
    openCaptureFile(capturePath);
    isCaptureFileOpen = true;
    writeLogLine("INFO", "captureFileOpened path=%s", capturePath.c_str());
  }

  initializeHookRegistry();
  installSocketHooks(configuration);
  writeLogLine("INFO", "loadComplete");
  return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(instance);
  } else if (reason == DLL_PROCESS_DETACH && isLoaded) {
    writeOpenSockets();
    if (isCaptureFileOpen) {
      writeLogLine("INFO", "captureTotals records=%llu payloadBytes=%llu", capturedRecordCount(), capturedByteCount());
      closeCaptureFile();
    }
  }
  return TRUE;
}

}
