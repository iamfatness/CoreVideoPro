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
//   1  bad arguments or an unexpected start failure (stderr names it)
//   2  a CEF renderer process ended (crash, kill, out of memory)
//   3  the CEF runtime beside the exe is missing, broken or another build
//   4  the frame output (ring textures, control block, doorbell or BGRA SHM)
//      could not be created
//   5  the profile folder override is refused (permanent)
//   7  adapter mismatch: Chromium did not render on the adapter the core
//      composites on, or fell back to software paint (permanent, spec §8.1)
//   8  the host's D3D11 device was removed (driver reset); respawn under a new
//      generation (plan Task 4, Review Focus 5)
// 6 is left unused: the Mac host plan (2026-11-22 phase 4, D12) reserves it.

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
  return "Browser host exited (code " + std::to_string(exitCode) + ").";
}

}  // namespace corevideo::modules
