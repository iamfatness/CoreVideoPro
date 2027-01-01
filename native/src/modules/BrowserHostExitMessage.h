#pragma once

// #440 / T3.2 — what a browser source says when its host process dies.
//
// The adapter reported "browser host exited (code 3)". The operator saw a
// stalled source and a number.
//
// Same rule as the Zoom join reasons (modules/ZoomJoinFailureMessage.h): an
// exit code is WIRE vocabulary, this is the ONE place it becomes English, and
// an UNKNOWN code passes through with its number rather than being flattened
// into a generic sentence that says nothing.
//
// The Windows host's exit contract (native/browser-host/main.cpp, CEF since
// OGraf lane 1 Task 4, #1571):
//   0  clean exit (stdin EOF / quit)
//   1  bad arguments or a start failure: CefInitialize refusing to start, a
//      ninth concurrent source from one site, D3D11 device creation (stderr
//      names it)
//   2  a CEF renderer process ended (crash, kill, out of memory)
//   3  the CEF runtime beside the exe is missing, broken or another build
//   4  the frame output (ring textures, control block, doorbell or BGRA SHM)
//      could not be created
//   5  the profile folder override is refused (permanent)
//   7  adapter mismatch: Chromium did not render on the adapter the core
//      composites on, or fell back to software paint (permanent, spec §8.1)
//   8  the host's D3D11 device was removed (driver reset); respawn under a new
//      generation (plan Task 4, Review Focus 5)
//   9  CEF stopped painting: no paint 2 s after asking it to repaint
//      (Invalidate), in practice a lost Chromium GPU process (#1607,
//      browser-host/cef/PaintLiveness.h); restart with backoff
//   10 an OGraf target lost its control pipe to the core (OGraf lane 2 Task 4):
//      restart with backoff under a new generation and pipe
// 6 is left unused: the Mac host plan (2026-11-22 phase 4, D12) reserves it.
//   0x80000003 (STATUS_BREAKPOINT, -2147483645 as an int) is not ours: CEF's
//      bootstrap (corevideo-browser-host.exe) ends with a FATAL check when
//      corevideo-browser-host.dll is missing beside it (measured 2026-12-26:
//      "Failed to read file: ...corevideo-browser-host.dll with error: 126"),
//      and any other CEF FATAL check ends the same way. A missing libcef.dll
//      is caught by the host itself: exit 3.

#include <string>

namespace corevideo::modules {

inline constexpr int kBrowserHostExitRuntimeMissing = 3;
// COREVIDEO_APP_DATA_DIR / COREVIDEO_BROWSER_PROFILE_DIR is set but is not an
// absolute folder path: the host will not put its profile anywhere else (never
// the owner's folder). Permanent: restarting cannot fix the environment.
inline constexpr int kBrowserHostExitProfileFolderRefused = 5;
// Permanent: a restart lands on the same adapter (plan Task 5: no restart).
inline constexpr int kBrowserHostExitAdapterMismatch = 7;
// Not permanent: the respawned host builds a new ring on the recovered device.
inline constexpr int kBrowserHostExitDeviceRemoved = 8;
// Not permanent (#1607): CEF stopped painting and did not answer a repaint
// request for 2 s (Chromium's GPU process ended; the relaunched one never
// reattaches CEF's frame capturer). The normal backoff restart heals it.
inline constexpr int kBrowserHostExitGpuLost = 9;
// Not permanent (OGraf lane 2): the OGraf target's control pipe closed or broke.
inline constexpr int kBrowserHostExitControlPipeLost = 10;
// CEF's fatal check (see above). Not permanent: a crash elsewhere can heal; the
// restart policy still gives up after 5.
inline constexpr int kBrowserHostExitCefFatal = static_cast<int>(0x80000003u);

// Task 3's import error (D3DSharedTextureImport.h kAdapterMismatch): the core
// says the same words whichever side detects the mismatch.
inline constexpr const char* kBrowserAdapterMismatchMessage = "browser texture adapter mismatch";

// An exit no restart can fix; the adapter gives up until the source is reloaded.
[[nodiscard]] inline bool isPermanentBrowserHostExit(int exitCode) {
  return exitCode == kBrowserHostExitProfileFolderRefused || exitCode == kBrowserHostExitAdapterMismatch;
}

[[nodiscard]] inline std::string browserHostExitMessage(int exitCode) {
  if (exitCode == kBrowserHostExitRuntimeMissing) {
    return "Browser runtime missing or damaged (libcef.dll beside corevideo-browser-host.exe). "
           "Reinstall CoreVideo Pro, then reload the source.";
  }
  if (exitCode == kBrowserHostExitProfileFolderRefused) {
    return "This browser source could not start: COREVIDEO_APP_DATA_DIR or COREVIDEO_BROWSER_PROFILE_DIR "
           "is set but is not an absolute folder path, so the browser has nowhere safe to keep its "
           "profile. Fix or unset the variable and reload the source.";
  }
  if (exitCode == kBrowserHostExitAdapterMismatch) {
    return kBrowserAdapterMismatchMessage;
  }
  if (exitCode == kBrowserHostExitDeviceRemoved) {
    return "Browser host GPU device removed; restarting.";
  }
  if (exitCode == kBrowserHostExitGpuLost) {
    return "Browser stopped painting: Chromium's GPU process was lost; restarting.";
  }
  if (exitCode == kBrowserHostExitControlPipeLost) {
    return "OGraf renderer lost its control channel";
  }
  if (exitCode == kBrowserHostExitCefFatal) {
    return "Browser host stopped at a CEF fatal check (0x80000003): corevideo-browser-host.dll missing "
           "beside corevideo-browser-host.exe, or a browser fatal error (media-core.log has the line).";
  }
  return "Browser host exited (code " + std::to_string(exitCode) + ").";
}

}  // namespace corevideo::modules
