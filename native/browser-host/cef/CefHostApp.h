#pragma once

// CefApp for the browser process of the CEF host (OGraf lane 1, Task 4, #1571):
// the Chromium switches and CefSettings the spike proved (docs/qa/2026-12-cef-osr-spike.md).

#include <functional>
#include <string>
#include <utility>

#include "include/cef_app.h"
#include "include/cef_browser_process_handler.h"

#include "cef/HostOptions.h"

namespace corevideo::browserhost {

class CefHostApp : public CefApp, public CefBrowserProcessHandler {
 public:
  // `onChildLaunch` gets the --type of every child process Chromium starts
  // (any thread): FrameRingWriter::onChildProcessLaunch.
  using ChildLaunch = std::function<void(const std::string& type)>;
  // `ografHarness`: OGraf targets play media with sound (the harness has no user
  // gesture), so the autoplay policy is lifted (OGraf lane 2 Task 7b).
  CefHostApp(const AdapterLuid& adapter, ChildLaunch onChildLaunch, bool ografHarness = false)
      : adapter_(adapter), onChildLaunch_(std::move(onChildLaunch)), ografHarness_(ografHarness) {}

  // Browser process only (process_type empty):
  //   --disable-component-update  MANDATORY (spike: the component updater blocks
  //       the UI thread 45-90 ms once, 6-8 min in, dropping 4-5 frames on every
  //       browser in the host)
  //   --use-adapter-luid=<high>,<low>  decimal; the host still verifies the
  //       adapter itself (a wrong LUID falls back silently)
  //   --force-device-scale-factor=1  CSS pixels == frame pixels
  // Never --disable-frame-rate-limit: it breaks one paint per begin frame.
  void OnBeforeCommandLineProcessing(const CefString& processType, CefRefPtr<CefCommandLine> commandLine) override;

  CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }
  // Browser process, before each child process starts (#1607, #1608): a second
  // --type=gpu-process means the first GPU process ended and Chromium is
  // relaunching it; CEF has no other signal for that.
  void OnBeforeChildProcessLaunch(CefRefPtr<CefCommandLine> commandLine) override;

  // `profileDir` is this host's own root_cache_path (one per host process:
  // Chromium's process singleton refuses a second process on the same one).
  static CefSettings settings(const std::wstring& profileDir, bool sandboxed);

 private:
  AdapterLuid adapter_;
  ChildLaunch onChildLaunch_;
  bool ografHarness_ = false;
  IMPLEMENT_REFCOUNTING(CefHostApp);
};

}  // namespace corevideo::browserhost
