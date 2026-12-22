#pragma once

// Where a POSIX core looks for the operator's NDI runtime, and what it says
// when there is none (Task 8, mac-n1).
//
// The runtime is NEVER bundled (owner decision OD-1 = No for this phase; the
// Windows build does not bundle it either): bundling libndi is redistribution
// under the NDI SDK licence (docs/reference/ndi-licensing.md; OD-2, the
// attribution, is met in both shells). So the core dlopens the operator's own NDI
// install, and this search order plus the missing-runtime sentence are the
// whole user-visible contract.
//
// Pure and header-only so the order is testable on any build, NDI gate or not.
// The Windows candidate list stays in NdiOutputSenderAdapter.cpp, unchanged.
//
// The missing-runtime sentence is shared by every platform (below, before the
// POSIX-only candidate list): it names what to install and links ndi.video,
// which the NDI licence asks for wherever NDI is used
// (docs/reference/ndi-licensing.md). The probe detail ("missing:libNDI
// runtime" and every candidate tried) stays in the sender row's runtimeDetail
// and runtimeCandidates for logs and support bundles.

#include <string>

namespace corevideo::modules {

// The warning a sender publishes when no candidate loaded. On Apple it names
// NDI Tools (the Mac install) and refuses an install other software can change;
// on Windows it names NDI Tools or the NDI Runtime installer.
inline std::string ndiRuntimeMissingWarning(const std::string& runtimeDetail, const std::string& untrustedInstall = {}) {
  (void)runtimeDetail;
#if defined(__APPLE__)
  if (!untrustedInstall.empty()) {
    return "NDI is installed where other software can change it (" + untrustedInstall +
           "); CoreVideo Pro will not load it. Reinstall NDI Tools.";
  }
  return "NDI output needs the NDI runtime. Install NDI Tools from ndi.video, then restart CoreVideo Pro.";
#else
  (void)untrustedInstall;
  return "NDI output needs the NDI runtime. Install NDI Tools or the NDI Runtime from ndi.video, then restart CoreVideo Pro.";
#endif
}

}  // namespace corevideo::modules

#if !defined(_WIN32)

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <unistd.h>

#include "modules/ShippedBuildPolicy.h"

namespace corevideo::modules {

// `getenv` is injected so a test never inherits the machine's real
// NDI_RUNTIME_DIR*; production passes std::getenv.
//
// A SHIPPED core (ShippedBuildPolicy.h; `shipped` defaults to the build flag) ignores NDI_RUNTIME_DIR*,
// never tries the bare leaf name, and keeps an install location only when `trusted` accepts it
// (root-owned, nobody else can write it or any folder above it). None trusted: no candidate, so the
// sender reports runtime-missing with the sentence below.
inline std::vector<std::string> ndiLibraryCandidates(
    const std::function<const char*(const char*)>& getenv, bool shippedBuild = shipped::kShippedBuild,
    const std::function<std::optional<std::string>(const std::string&)>& trusted = [](const std::string& path) {
      return shipped::trustedSystemLibraryPath(path);
    }) {
  std::vector<std::string> candidates;
#if defined(__APPLE__)
  if (shippedBuild) {
    for (const char* path : {"/usr/local/lib/libndi.dylib", "/Library/NDI SDK for Apple/lib/macOS/libndi.dylib"}) {
      // The RESOLVED path that passed the ownership check is what gets dlopened.
      if (const auto real = trusted(path)) candidates.push_back(*real);
    }
    return candidates;
  }
  const auto addRuntimeDir = [&](const char* variable) {
    const char* dir = getenv ? getenv(variable) : nullptr;
    if (dir == nullptr || dir[0] == '\0') {
      return;  // an unset or empty variable adds nothing (never a bare "/libndi.dylib")
    }
    std::string path(dir);
    if (path.back() != '/') {
      path.push_back('/');
    }
    candidates.push_back(path + "libndi.dylib");
  };
  // Operator overrides first, newest runtime first (the NDI SDK's own names).
  addRuntimeDir("NDI_RUNTIME_DIR_V6");
  addRuntimeDir("NDI_RUNTIME_DIR_V5");
  addRuntimeDir("NDI_RUNTIME_DIR");
  // The install locations. UNVERIFIED on a real install (Task 0 row N-1: this
  // Mac has no NDI install); taken from the plan: NDI Tools' runtime and the
  // NDI SDK for Apple. Re-check with `mdfind -name libndi` on owner hardware.
  candidates.push_back("/usr/local/lib/libndi.dylib");
  candidates.push_back("/Library/NDI SDK for Apple/lib/macOS/libndi.dylib");
  // Last: the bare leaf name (dyld's default search). Note the hardened-runtime
  // core has no allow-dyld-environment-variables entitlement, so DYLD_* is
  // ignored in a signed build; NDI_RUNTIME_DIR* above is the supported override
  // (and a Finder-launched app inherits no shell variables either).
  candidates.push_back("libndi.dylib");
#else
  (void)getenv;
  (void)shippedBuild;
  (void)trusted;
  candidates = {"libndi.so.5", "libndi.so.4", "libndi.so", "libndi.dylib"};
#endif
  return candidates;
}

// A shipped core: the first install location that EXISTS but failed the ownership rule, so the warning
// can say the install is present but not trusted ("" when none, or not a shipped/Apple build).
inline std::string ndiUntrustedInstall(bool shippedBuild = shipped::kShippedBuild,
                                       const std::function<bool(const std::string&)>& exists =
                                           [](const std::string& path) { return ::access(path.c_str(), F_OK) == 0; },
                                       const std::function<std::optional<std::string>(const std::string&)>& trusted =
                                           [](const std::string& path) { return shipped::trustedSystemLibraryPath(path); }) {
#if defined(__APPLE__)
  if (!shippedBuild) return {};
  for (const char* path : {"/usr/local/lib/libndi.dylib", "/Library/NDI SDK for Apple/lib/macOS/libndi.dylib"}) {
    if (exists(path) && !trusted(path)) return path;
  }
#else
  (void)shippedBuild; (void)exists; (void)trusted;
#endif
  return {};
}

}  // namespace corevideo::modules

#endif  // !_WIN32
