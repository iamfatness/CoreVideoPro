#pragma once

// What this core was built as, for `corevideo-native --corevideo-print-policy` (argument only: it is
// answered before anything else runs and the process exits), and the same answer in sessionState
// (`buildPolicy`) for Diagnostics and the support bundle. scripts/make-macos-shell-bundle.sh and
// scripts/release-macos.sh require "policy=shipped" from the bundled core before any real-identity
// signature or notarization, so a shipped shell can never be signed around a developer core.

#include <string>

#ifndef COREVIDEO_PRODUCT_VERSION
#define COREVIDEO_PRODUCT_VERSION "0.0.0"
#endif

namespace corevideo::core {

inline const char* buildPolicyName() {
#if defined(COREVIDEO_SHIPPED_BUILD) && COREVIDEO_SHIPPED_BUILD
  return "shipped";
#else
  return "developer";
#endif
}

// The minimum macOS this binary was compiled for ("14.2"), or "n/a" off Apple.
inline std::string buildMinimumOs() {
#if defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__)
  const int value = __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__;  // e.g. 140200
  const int major = value / 10000, minor = (value / 100) % 100, patch = value % 100;
  return std::to_string(major) + "." + std::to_string(minor) + (patch ? "." + std::to_string(patch) : "");
#else
  return "n/a";
#endif
}

inline std::string buildPolicyLine() {
  return std::string("corevideo-native policy=") + buildPolicyName() + " minos=" + buildMinimumOs() +
         " version=" + COREVIDEO_PRODUCT_VERSION;
}

inline constexpr const char* kPrintPolicyArgument = "--corevideo-print-policy";

}  // namespace corevideo::core
