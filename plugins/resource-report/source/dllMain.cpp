#include "direct3D9Report.h"
#include "fatalError.h"
#include "hookRegistry.h"
#include "openGLReport.h"
#include "pluginHost.h"
#include "reportCounters.h"
#include "sessionLog.h"

#include <windows.h>

#ifndef ankhPluginsBuildCommit
#error "ankhPluginsBuildCommit must be defined by the build (see build.ps1)"
#endif

static const char* const pluginName = "resource-report";
static const char* const resourceReportVersion = "0.1.0";

static bool isLoaded = false;

extern "C" {

__declspec(dllexport) DWORD Load(const PluginHost* host) {
  if (isLoaded) {
    fatalError("Load was called twice");
  }
  isLoaded = true;

  setFatalErrorTitle(pluginName);
  openSessionLog(host->pluginDirectory, pluginName, host->sessionStamp);
  writeLogLine("INFO", "sessionStart version=%s buildCommit=%s mainThreadID=%lu", resourceReportVersion, ankhPluginsBuildCommit,
    GetCurrentThreadId());
  initializeHookRegistry();
  installOpenGLReport();
  installDirect3D9Report();
  startSampler();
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
