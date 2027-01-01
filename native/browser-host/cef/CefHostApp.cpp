#include "cef/CefHostApp.h"

#include "include/cef_command_line.h"

#include <cstdlib>

namespace corevideo::browserhost {

void CefHostApp::OnBeforeCommandLineProcessing(const CefString& processType, CefRefPtr<CefCommandLine> commandLine) {
  if (!processType.empty()) return;
  commandLine->AppendSwitch("disable-component-update");
  commandLine->AppendSwitchWithValue("use-adapter-luid", useAdapterLuidSwitchValue(adapter_));
  commandLine->AppendSwitchWithValue("force-device-scale-factor", "1");
  if (ografHarness_) commandLine->AppendSwitchWithValue("autoplay-policy", "no-user-gesture-required");
  // Test hook (the OGraf MP4 spike, plan Task 7a option c): extra Chromium features.
  if (const char* features = std::getenv("COREVIDEO_BROWSER_TEST_ENABLE_FEATURES"); features && *features) {
    commandLine->AppendSwitchWithValue("enable-features", features);
  }
}

void CefHostApp::OnBeforeChildProcessLaunch(CefRefPtr<CefCommandLine> commandLine) {
  if (onChildLaunch_) onChildLaunch_(commandLine->GetSwitchValue("type").ToString());
}

CefSettings CefHostApp::settings(const std::wstring& profileDir, bool sandboxed) {
  CefSettings settings;
  settings.no_sandbox = sandboxed ? 0 : 1;
  settings.windowless_rendering_enabled = 1;
  // CEF's UI thread is its own; the process main thread runs the host loop.
  settings.multi_threaded_message_loop = 1;
  // Only the switches above reach Chromium: nothing from the host's own
  // command line (the URL rides there) is read as a Chromium switch or a URL
  // to open.
  settings.command_line_args_disabled = 1;
  CefString(&settings.root_cache_path) = profileDir;
  CefString(&settings.cache_path) = profileDir;
  CefString(&settings.log_file) = profileDir + L"\\cef.log";
  settings.log_severity = LOGSEVERITY_WARNING;
  // Owner ruling 2026-12-25: en-US Chromium locales only.
  CefString(&settings.locale) = "en-US";
  settings.background_color = 0;  // transparent: real alpha keys over Program
  return settings;
}

}  // namespace corevideo::browserhost
