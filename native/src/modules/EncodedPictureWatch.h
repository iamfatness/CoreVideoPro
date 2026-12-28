#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <string>

// #1612 LOUD FAILURE: an encoder whose output collapses to almost nothing while
// Program is live and moving is sending a picture with no Program in it.
//
// The incident: a 1080p HEVC GPU-direct encoder fed a 4K Program texture whose
// private copy never happened (CopyResource between different sizes is a no-op)
// encoded black for the whole show - 84 bytes a frame at an 8 Mbps target - while
// the destination reported "ok" / "producing" / "healthy".
//
// #1679 (the #1674 drill, 2026-12-27): the first version judged by encoded SIZE
// plus a moving Program tap, and raised "no Program picture" during a graphics
// fade to black: the fade moves the tap while the encode collapses to a few
// bytes, because a black picture IS small. A black Program is a valid picture.
//
// So the verdict is about FLOW, never size: are Program pictures reaching the
// encoder while it encodes? The caller feeds the cumulative count of Program
// pictures taken into the encoder (the GPU encoder's own count of pictures it
// copied in, GpuVideoEncoder::programPicturesTaken; where an encoder cannot
// say, the sender's count of Program textures it submitted). Over one window:
//   - encoded access units kept coming (at least one second's worth), and
//   - Program pictures taken in that window were under kMinFlowShare of them
// is "blank": the encoder is encoding something that is not Program. Pictures
// flowing is "ok" (bytes at or above the floor) or "static" (under it: a slate,
// a held frame, black) - both are real pictures and never flagged. No flow
// evidence at all is never "blank" (it cannot say).
//
// The encoded size and the Program tap's change/picture ratios are still
// measured and reported as evidence (videoPicture.bytesPerFrame,
// programChangingRatio); they no longer decide.
//
// Pure and clock-injected (milliseconds), so it is unit-tested without a GPU.
// One instance per destination run; the sender thread is its only caller.

namespace corevideo::modules {

struct EncodedPictureVerdict {
  // unknown: not enough of the window observed yet (or no flow evidence).
  // ok:      Program pictures reach the encoder; the encode is above the floor.
  // static:  Program pictures reach the encoder; the encode is under the floor
  //          (a slate, a held frame, black). A real picture: never flagged.
  // blank:   the encoder encoded while (almost) no Program pictures reached it.
  std::string state = "unknown";
  double bytesPerFrame = 0;
  double floorBytesPerFrame = 0;
  double programChangingRatio = 0;  // share of Program samples that changed (evidence)
  double programPictureRatio = 0;   // share of Program samples with a picture (evidence)
  double programFlowRatio = -1;     // Program pictures taken / units encoded in the window; -1 = no evidence
};

class EncodedPictureWatch {
 public:
  static constexpr int kGridColumns = 32;
  static constexpr int kGridRows = 18;
  static constexpr int64_t kWindowMs = 3000;
  // The window must hold at least this much encoder output and Program
  // frame flow before any verdict but "unknown".
  static constexpr int64_t kMinEncodedSpanMs = 2000;
  // Floor: 2 % of the per-frame budget, never under 160 bytes and never over
  // 600. Black 1080p and 4K HEVC averages tens of bytes a frame with its IDRs;
  // moving pictures at any shipping bitrate average kilobytes. The cap keeps a
  // high-bitrate stream (50-80 Mbps at 30 fps: a 2 % floor of 4-7 KB) from
  // calling flat, slow content "static". Since #1679 the floor only separates
  // "ok" from "static"; it never raises "blank".
  static constexpr double kFloorShareOfBudget = 0.02;
  static constexpr double kMinFloorBytes = 160.0;
  static constexpr double kMaxFloorBytes = 600.0;
  // A sample "changed" when the sampled luma moved by at least this much on
  // average (code values); a sample "has a picture" when its luma is not flat
  // black (mean above kBlackMean or a spread of at least kPictureRange).
  static constexpr double kChangedMeanAbsDiff = 1.0;
  static constexpr double kBlackMean = 32.0;
  static constexpr int kPictureRange = 24;
  // #1679: under this share of Program pictures per encoded unit, the encoder is
  // not encoding Program. Pictures reaching it at any real rate (even every
  // other frame) are far above it.
  static constexpr double kMinFlowShare = 0.1;

  void reset() {
    program_.clear();
    encoded_.clear();
    flow_.clear();
    haveFingerprint_ = false;
  }

  // #1679: the cumulative count of Program pictures taken into the encoder this
  // run (it resets with the run). Fed every tick, also when it did not move.
  void observeProgramFrameFlow(int64_t nowMs, int64_t picturesTaken) {
    if (!flow_.empty() && picturesTaken < flow_.back().count) flow_.clear();
    flow_.push_back({nowMs, picturesTaken});
    trim(nowMs);
  }

  // One Program picture: the luma plane (NV12 Y) of the tap, row stride in bytes.
  void observeProgramLuma(int64_t nowMs, const uint8_t* luma, int width, int height, int stride) {
    if (!luma || width < kGridColumns || height < kGridRows || stride < width) return;
    std::array<uint8_t, kGridColumns * kGridRows> next{};
    int lo = 255, hi = 0;
    double sum = 0;
    for (int row = 0; row < kGridRows; ++row) {
      const int y = (2 * row + 1) * height / (2 * kGridRows);
      for (int column = 0; column < kGridColumns; ++column) {
        const int x = (2 * column + 1) * width / (2 * kGridColumns);
        const uint8_t value = luma[static_cast<size_t>(y) * static_cast<size_t>(stride) + static_cast<size_t>(x)];
        next[static_cast<size_t>(row * kGridColumns + column)] = value;
        lo = (std::min)(lo, static_cast<int>(value));
        hi = (std::max)(hi, static_cast<int>(value));
        sum += value;
      }
    }
    ProgramSample sample;
    sample.atMs = nowMs;
    sample.hasPicture = sum / static_cast<double>(next.size()) > kBlackMean || hi - lo >= kPictureRange;
    if (haveFingerprint_) {
      double diff = 0;
      for (size_t i = 0; i < next.size(); ++i) diff += std::abs(static_cast<int>(next[i]) - static_cast<int>(fingerprint_[i]));
      sample.changed = diff / static_cast<double>(next.size()) >= kChangedMeanAbsDiff;
    }
    fingerprint_ = next;
    haveFingerprint_ = true;
    program_.push_back(sample);
    trim(nowMs);
  }

  // The destination's cumulative encoded video: payload bytes and access units
  // written for this run (both reset with the run).
  void observeEncodedTotals(int64_t nowMs, int64_t payloadBytes, int64_t units) {
    if (!encoded_.empty() && (payloadBytes < encoded_.back().bytes || units < encoded_.back().units)) encoded_.clear();
    encoded_.push_back({nowMs, payloadBytes, units});
    trim(nowMs);
  }

  [[nodiscard]] EncodedPictureVerdict evaluate(int64_t nowMs, double targetMbps, int fps) const {
    EncodedPictureVerdict verdict;
    const double budget = (std::max)(0.0, targetMbps) * 1'000'000.0 / 8.0 / static_cast<double>((std::max)(1, fps));
    verdict.floorBytesPerFrame = (std::min)(kMaxFloorBytes, (std::max)(kMinFloorBytes, budget * kFloorShareOfBudget));
    int samples = 0, changed = 0, pictures = 0;
    for (const auto& sample : program_) {
      if (nowMs - sample.atMs > kWindowMs) continue;
      ++samples;
      changed += sample.changed ? 1 : 0;
      pictures += sample.hasPicture ? 1 : 0;
    }
    if (samples > 0) {
      verdict.programChangingRatio = static_cast<double>(changed) / samples;
      verdict.programPictureRatio = static_cast<double>(pictures) / samples;
    }
    if (encoded_.size() < 2) return verdict;
    const auto& first = encoded_.front();
    const auto& last = encoded_.back();
    const int64_t units = last.units - first.units;
    if (last.atMs - first.atMs < kMinEncodedSpanMs || units < (std::max)(1, fps)) return verdict;
    verdict.bytesPerFrame = static_cast<double>(last.bytes - first.bytes) / static_cast<double>(units);
    const bool aboveFloor = verdict.bytesPerFrame >= verdict.floorBytesPerFrame;
    // Flow over the same window. Without a window's worth of flow totals the
    // watch cannot say whether Program reached the encoder: never "blank".
    if (flow_.size() < 2 || flow_.back().atMs - flow_.front().atMs < kMinEncodedSpanMs) {
      verdict.state = aboveFloor ? "ok" : "unknown";
      return verdict;
    }
    const auto taken = flow_.back().count - flow_.front().count;
    verdict.programFlowRatio = static_cast<double>(taken) / static_cast<double>(units);
    if (verdict.programFlowRatio < kMinFlowShare) {
      verdict.state = "blank";
      return verdict;
    }
    verdict.state = aboveFloor ? "ok" : "static";
    return verdict;
  }

 private:
  struct ProgramSample {
    int64_t atMs = 0;
    bool changed = false;
    bool hasPicture = false;
  };
  struct EncodedTotal {
    int64_t atMs = 0;
    int64_t bytes = 0;
    int64_t units = 0;
  };
  struct FlowTotal {
    int64_t atMs = 0;
    int64_t count = 0;
  };

  void trim(int64_t nowMs) {
    while (!program_.empty() && nowMs - program_.front().atMs > kWindowMs) program_.pop_front();
    // Keep one total at or before the window start so the window's delta spans it.
    while (encoded_.size() > 1 && nowMs - encoded_[1].atMs >= kWindowMs) encoded_.pop_front();
    while (flow_.size() > 1 && nowMs - flow_[1].atMs >= kWindowMs) flow_.pop_front();
    // Bounded whatever the caller's rate.
    while (program_.size() > 1024) program_.pop_front();
    while (encoded_.size() > 1024) encoded_.pop_front();
    while (flow_.size() > 1024) flow_.pop_front();
  }

  std::deque<ProgramSample> program_;
  std::deque<EncodedTotal> encoded_;
  std::deque<FlowTotal> flow_;
  std::array<uint8_t, kGridColumns * kGridRows> fingerprint_{};
  bool haveFingerprint_ = false;
};

}  // namespace corevideo::modules
