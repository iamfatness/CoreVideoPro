#pragma once

// PROGRAM NEVER SHOWS AN UNLABELLED EMPTY BOX (owner report 2026-12-24 16:20, #1562).
//
// A Tiles Take reached Program as dark empty boxes with no background while Preview
// showed the scene. Program draws a source only from its own prepared GPU view; the
// isolated Preview owner uploads the CPU frame itself, so the two can disagree. When
// Program has no picture for a source layer, it now draws the slate with the source's
// name and a short status, so the operator, the recording and every output see which
// source is missing. The placeholder IS Program: recordings, the virtual camera,
// streams and the multiview PGM cell carry it exactly. Preview never draws it.
//
// The test-only fault seam below forces Program's preparation of a named source to
// fail, so a test can prove the placeholder, its recovery and Preview parity end to end.
//
// GUARDING (same shape as CompositorFaultInjection.h): no environment variable,
// command, config key or wire field reaches the seam. Only an in-process call to
// setProgramSourcePreparationFaultForTest arms it, and nothing outside native/tests/
// calls that. Disarmed cost: one relaxed atomic load per Program source layer.

#include <atomic>
#include <mutex>
#include <set>
#include <string>
#include <string_view>

namespace corevideo::compositor {

// The status a Program placeholder carries. A status, not an explanation (UI rule 2026-12-21).
inline constexpr std::string_view kProgramNoPictureStatus = "No picture";

// "Name · No picture", or just the status when the source has no name.
inline std::string programPlaceholderLabel(std::string_view displayName) {
  std::string label;
  if (!displayName.empty()) {
    label.assign(displayName);
    label += " \xC2\xB7 ";  // U+00B7 middle dot
  }
  label += kProgramNoPictureStatus;
  return label;
}

namespace detail {
inline std::atomic<bool>& programSourceFaultArmedFlag() noexcept {
  static std::atomic<bool> armed{false};
  return armed;
}
inline std::mutex& programSourceFaultMutex() noexcept {
  static std::mutex mutex;
  return mutex;
}
inline std::set<std::string, std::less<>>& programSourceFaultIds() {
  static std::set<std::string, std::less<>> ids;
  return ids;
}
}  // namespace detail

// Hot-path predicate: one relaxed load; nothing else is touched when it is false.
[[nodiscard]] inline bool programSourcePreparationFaultArmed() noexcept {
  return detail::programSourceFaultArmedFlag().load(std::memory_order_relaxed);
}

// True when Program's preparation of `sourceId` is forced to fail. Call only after
// programSourcePreparationFaultArmed() returned true.
[[nodiscard]] inline bool programSourcePreparationFaultFor(std::string_view sourceId) {
  std::lock_guard<std::mutex> lock(detail::programSourceFaultMutex());
  return detail::programSourceFaultIds().count(sourceId) != 0;
}

// Test-only. Forces (fail = true) or clears (fail = false) Program preparation
// failure for one source id (the frame key, e.g. "zoom:123" or "media:abc").
inline void setProgramSourcePreparationFaultForTest(const std::string& sourceId, bool fail) {
  std::lock_guard<std::mutex> lock(detail::programSourceFaultMutex());
  auto& ids = detail::programSourceFaultIds();
  if (fail) ids.insert(sourceId);
  else ids.erase(sourceId);
  detail::programSourceFaultArmedFlag().store(!ids.empty(), std::memory_order_relaxed);
}

// Test-only. Clears every forced failure.
inline void clearProgramSourcePreparationFaultsForTest() {
  std::lock_guard<std::mutex> lock(detail::programSourceFaultMutex());
  detail::programSourceFaultIds().clear();
  detail::programSourceFaultArmedFlag().store(false, std::memory_order_relaxed);
}

}  // namespace corevideo::compositor
