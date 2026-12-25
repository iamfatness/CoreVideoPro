#pragma once
// QA only (#1572, docs/reference/latency-measurement.md): COREVIDEO_QA_VCAM_SHM_ONLY=1
// makes the Windows camera publisher write its shared-memory slot exactly as it
// does for a show (same file layout, seqlock, history, correlation sidecar and
// publish thread) WITHOUT checking or repairing the camera registration and
// WITHOUT registering an OS camera (MFCreateVirtualCamera). A development core
// cannot register the camera (the machine registration names the installed
// app), and a latency harness on the owner's PC must never add a camera device
// or touch the installed registration. Only allowed with COREVIDEO_VCAM_SHM_DIR
// set, so the slot is a private file and never the production one. Off by
// default; never set for a show.

#include <string>

namespace corevideo::modules {

struct VirtualCameraQaShmOnly {
  bool enabled = false;
  std::string refusal;  // non-empty: refuse to start
};

inline VirtualCameraQaShmOnly virtualCameraQaShmOnly(const char* flag, const char* shmDir) {
  if (!flag || std::string(flag) != "1") return {};
  if (!shmDir || !*shmDir)
    return {false, "COREVIDEO_QA_VCAM_SHM_ONLY needs COREVIDEO_VCAM_SHM_DIR set to a private folder."};
  return {true, {}};
}

}  // namespace corevideo::modules
