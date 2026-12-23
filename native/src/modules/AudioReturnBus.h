#pragma once

// Audio return buses (#1538, docs/reference/audio-returns.md): ret-1..ret-4.
//
// A return is Program minus the strips the operator excludes (the default,
// "program-minus"), or a bus whose crosspoints the operator sets by hand
// ("manual"). A Program-minus return mirrors each strip's live master send, so
// it is summed by mixRoutedBuses from the same post-strip PCM as master, in the
// same tick. A return never sends into another bus and never receives from one.
//
// Pure helpers only; MediaCore owns the per-return state and the order.

#include "modules/AudioDsp.h"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace corevideo::modules {

inline constexpr std::array<std::string_view, 4> kAudioReturnBusIds = {"ret-1", "ret-2", "ret-3", "ret-4"};

inline bool isAudioReturnBusId(std::string_view busId) {
  for (const auto id : kAudioReturnBusIds)
    if (id == busId) return true;
  return false;
}

// Index 0..3 of a return bus id, or -1.
inline int audioReturnIndex(std::string_view busId) {
  for (size_t index = 0; index < kAudioReturnBusIds.size(); ++index)
    if (kAudioReturnBusIds[index] == busId) return static_cast<int>(index);
  return -1;
}

enum class AudioReturnMode { ProgramMinus, Manual };

inline std::string_view audioReturnModeName(AudioReturnMode mode) {
  return mode == AudioReturnMode::Manual ? "manual" : "program-minus";
}

inline std::optional<AudioReturnMode> parseAudioReturnMode(std::string_view name) {
  if (name == "program-minus") return AudioReturnMode::ProgramMinus;
  if (name == "manual") return AudioReturnMode::Manual;
  return std::nullopt;
}

struct AudioReturnConfig {
  std::string busId;
  AudioReturnMode mode = AudioReturnMode::ProgramMinus;
  std::vector<std::string> excludeStripIds;
  double levelDb = 0.0;
  bool muted = false;
};

// The strip a routed source id is mixed through (exact strip, else its alias,
// e.g. a media clip -> "media"); the source id itself when it has no strip.
using AudioReturnStripOf = std::function<std::string(const std::string& sourceId)>;

inline bool audioReturnExcludes(const AudioReturnConfig& ret, const std::string& stripId) {
  for (const auto& excluded : ret.excludeStripIds)
    if (excluded == stripId) return true;
  return false;
}

// One crosspoint into ret.busId per crosspoint into "master" whose strip is
// not excluded, at the master send's gain. Fader, pan, mute and solo are
// already in the strip's post-strip PCM, so mirroring the send mirrors them.
inline std::vector<RoutedAudioCrosspoint> programMinusCrosspoints(const std::vector<RoutedAudioCrosspoint>& crosspoints,
                                                                  const AudioReturnConfig& ret,
                                                                  const AudioReturnStripOf& stripOf) {
  std::vector<RoutedAudioCrosspoint> out;
  for (const auto& crosspoint : crosspoints) {
    if (crosspoint.busId != "master") continue;
    if (audioReturnExcludes(ret, stripOf ? stripOf(crosspoint.sourceId) : crosspoint.sourceId)) continue;
    out.push_back({crosspoint.sourceId, ret.busId, crosspoint.gainLinear});
  }
  return out;
}

// True when `busId` (an aux feeding master) carries a strip this return
// excludes: mirroring that aux into the return would leak the excluded strip.
inline bool busCarriesExcludedStrip(const std::vector<RoutedAudioCrosspoint>& crosspoints, const std::string& busId,
                                    const AudioReturnConfig& ret, const AudioReturnStripOf& stripOf) {
  for (const auto& crosspoint : crosspoints) {
    if (crosspoint.busId != busId) continue;
    if (audioReturnExcludes(ret, stripOf ? stripOf(crosspoint.sourceId) : crosspoint.sourceId)) return true;
  }
  return false;
}

// The return's level and mute, ramped across the block from the gain applied
// last block (no zipper on a level move). appliedLinear < 0 = first block:
// start at the target. Interleaved stereo.
inline void applyReturnLevel(float* stereo, size_t frames, double targetLinear, double& appliedLinear) {
  if (appliedLinear < 0.0) appliedLinear = targetLinear;
  if (stereo == nullptr || frames == 0) {
    appliedLinear = targetLinear;
    return;
  }
  const double start = appliedLinear;
  const double step = frames > 1 ? (targetLinear - start) / static_cast<double>(frames - 1) : 0.0;
  for (size_t index = 0; index < frames; ++index) {
    const double gain = frames > 1 ? start + step * static_cast<double>(index) : targetLinear;
    stereo[index * 2] = static_cast<float>(stereo[index * 2] * gain);
    stereo[index * 2 + 1] = static_cast<float>(stereo[index * 2 + 1] * gain);
  }
  appliedLinear = targetLinear;
}

}  // namespace corevideo::modules
