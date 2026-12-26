#pragma once

// CefApp for the browser process of the CEF host (OGraf lane 1, Task 4, #1571):
// the Chromium switches and CefSettings the spike proved (docs/qa/2026-12-cef-osr-spike.md).

#include <string>

#include "include/cef_app.h"

#include "cef/HostOptions.h"

namespace corevideo::browserhost {

class CefHostApp : public CefApp {
 public:
  explicit CefHostApp(const AdapterLuid& adapter) : adapter_(adapter) {}

  // Browser process only (process_type empty):
  //   --disable-component-update  MANDATORY (spike: the component updater blocks
  //       the UI thread 45-90 ms once, 6-8 min in, dropping 4-5 frames on every
  //       browser in the host)
  //   --use-adapter-luid=<high>,<low>  decimal; the host still verifies the
  //       adapter itself (a wrong LUID falls back silently)
  //   --force-device-scale-factor=1  CSS pixels == frame pixels
  // Never --disable-frame-rate-limit: it breaks one paint per begin frame.
  void OnBeforeCommandLineProcessing(const CefString& processType, CefRefPtr<CefCommandLine> commandLine) override;

  // `profileDir` is this host's own root_cache_path (one per host process:
  // Chromium's process singleton refuses a second process on the same one).
  static CefSettings settings(const std::wstring& profileDir, bool sandboxed);

 private:
  AdapterLuid adapter_;
  IMPLEMENT_REFCOUNTING(CefHostApp);
};

}  // namespace corevideo::browserhost
