#pragma once
// Lossless cold cut (owner ruling 2026-12-11): a REAL MediaClipDecoder over
// fixture readers whose picture and sound can each be held Pending, so a
// MediaCore test can open a clip whose first picture is ready while its first
// audio is not (or the reverse). Shared by ProgramPixelContinuityTest,
// MediaCoreCommandTest and AudioBedDrawsNothingTest.
//
// Picture: a flat, fully opaque 0x10 BGRA 64x36 frame every 1/30 s (luma 16,
// far from every slate; see ProgramPixelContinuityTest's ColdStartClipDecoder).
// A path ending ".wav" has no video track (an audio bed).
// Sound: 48 kHz stereo, timecoded like MediaPlaybackTimelineTest's readers:
// every sample of media millisecond `ms` is (ms + 1) / 4096, so a window's first
// sample names the media time it carries (mediaMsOf).

#include "core/MediaCore.h"
#include "core/MediaTransports.h"
#include "modules/MediaClipDecoder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace corevideo::testing {

struct ColdClipGate {
  std::atomic<bool> videoPending{false};  // the video reader says Pending
  std::atomic<bool> audioPending{false};  // the audio reader says Pending
  std::atomic<bool> noAudioTrack{false};  // openAudio: nullptr with no error (the file has no audio)
  std::atomic<bool> audioOpenFails{false};  // openAudio: nullptr WITH an error (a missing or unreadable file)
  // Frame 0 is brighter (0x40, luma 64) than every later frame (0x10, luma 16),
  // so a test can tell the clip's first frame from any other on Program.
  std::atomic<bool> markFrameZero{false};
};

constexpr double kColdClipFrameZeroLuma = 64.0;

constexpr int64_t kColdClipMs = 10'000;
constexpr int64_t kColdClipFrame100ns = 333'333;

class ColdClipVideoReader final : public modules::IClipVideoReader {
 public:
  ColdClipVideoReader(std::shared_ptr<ColdClipGate> gate, bool bed) : gate_(std::move(gate)), bed_(bed) {}
  modules::ClipReadStatus take(modules::ClipVideoSample& out, std::string&) override {
    if (bed_) return modules::ClipReadStatus::NoVideoTrack;
    if (gate_->videoPending.load()) return modules::ClipReadStatus::Pending;
    if (next_ * kColdClipFrame100ns >= kColdClipMs * 10'000) return modules::ClipReadStatus::EndOfStream;
    out.width = 64; out.height = 36;
    const uint8_t level = next_ == 0 && gate_->markFrameZero.load() ? uint8_t{0x40} : uint8_t{0x10};
    auto pixels = std::make_shared<std::vector<uint8_t>>(64u * 36u * 4u, level);
    for (size_t i = 3; i < pixels->size(); i += 4) (*pixels)[i] = 0xff;
    out.bgra = std::move(pixels);
    out.pts100ns = next_ * kColdClipFrame100ns; out.duration100ns = kColdClipFrame100ns;
    ++next_;
    return modules::ClipReadStatus::Ready;
  }
  int64_t duration100ns() const override { return bed_ ? -1 : kColdClipMs * 10'000; }
 private:
  std::shared_ptr<ColdClipGate> gate_;
  bool bed_;
  int64_t next_ = 0;
};

class ColdClipAudioReader final : public modules::IClipAudioReader {
 public:
  ColdClipAudioReader(int64_t start100ns, std::shared_ptr<ColdClipGate> gate)
      : frame_(start100ns * 48000 / 10'000'000), gate_(std::move(gate)) {}
  modules::ClipReadStatus take(modules::ClipAudioSample& out, std::string&) override {
    if (gate_->audioPending.load()) return modules::ClipReadStatus::Pending;
    const int64_t total = kColdClipMs * 48;
    if (frame_ >= total) return modules::ClipReadStatus::EndOfStream;
    const int64_t count = (std::min)(int64_t{480}, total - frame_);
    out.pcm.resize(static_cast<size_t>(count) * 2u);
    for (int64_t i = 0; i < count; ++i) {
      const float value = static_cast<float>((frame_ + i) / 48 + 1) / 4096.f;
      out.pcm[static_cast<size_t>(i) * 2u] = value;
      out.pcm[static_cast<size_t>(i) * 2u + 1u] = value;
    }
    out.pts100ns = frame_ * 10'000'000 / 48000;
    frame_ += count;
    return modules::ClipReadStatus::Ready;
  }
  int64_t duration100ns() const override { return kColdClipMs * 10'000; }
 private:
  int64_t frame_ = 0;
  std::shared_ptr<ColdClipGate> gate_;
};

class ColdClipReaders final : public modules::IClipReaderFactory {
 public:
  explicit ColdClipReaders(std::shared_ptr<ColdClipGate> gate) : gate_(std::move(gate)) {}
  std::unique_ptr<modules::IClipVideoReader> openVideo(const std::string& path, std::function<void()>,
                                                       std::string& error) override {
    error.clear();
    const bool bed = path.size() >= 4 && path.compare(path.size() - 4, 4, ".wav") == 0;
    return std::make_unique<ColdClipVideoReader>(gate_, bed);
  }
  std::unique_ptr<modules::IClipAudioReader> openAudio(const std::string&, int64_t start100ns,
                                                       std::function<void()>, std::string& error) override {
    error.clear();
    if (gate_->audioOpenFails.load()) { error = "fixture: the audio cannot be opened"; return nullptr; }
    if (gate_->noAudioTrack.load()) return nullptr;
    return std::make_unique<ColdClipAudioReader>(start100ns, gate_);
  }
  bool decodeStill(const std::string&, modules::VideoFrame&, std::string&) override { return false; }
 private:
  std::shared_ptr<ColdClipGate> gate_;
};

// The module set's decoder factory: every transport entry gets its own real
// MediaClipDecoder over the shared gate.
inline std::function<std::unique_ptr<modules::IMediaDecoder>()> coldClipDecoderFactory(
    std::shared_ptr<ColdClipGate> gate) {
  return [gate] {
    return std::unique_ptr<modules::IMediaDecoder>(
        new modules::MediaClipDecoder(std::make_shared<ColdClipReaders>(gate)));
  };
}

// The media millisecond a fixture window carries, from its first sample.
inline int mediaMsOf(float sample) { return static_cast<int>(std::lround(sample * 4096.f)) - 1; }

// The production audio pacer's shape (rpc/JsonRpcServer.cpp): one popAudio per
// 20 ms slot on a fixed grid, on the slot's SCHEDULED time, missed slots run
// back to back, so a late test thread never skips a window the product would
// have heard. Records the first media millisecond heard from `sourceId`.
class ColdCutAudioPacer {
 public:
  ColdCutAudioPacer(core::MediaCore& core, std::string sourceId)
      : core_(core), sourceId_(std::move(sourceId)), nextMs_(steadyMs()) {}
  void pump() {
    auto* transports = core_.mediaTransportsForTest();
    if (transports == nullptr) return;
    const auto now = steadyMs();
    for (; nextMs_ <= now; nextMs_ += 20) {
      for (const auto& frame : transports->popAudio(nextMs_)) {
        if (frame.participantId != sourceId_ || firstHeardMs_ >= 0) continue;
        for (const float sample : frame.pcm) {
          if (sample != 0.f) { firstHeardMs_ = mediaMsOf(sample); break; }
        }
      }
    }
  }
  [[nodiscard]] int firstHeardMs() const { return firstHeardMs_; }
  static int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
  }
 private:
  core::MediaCore& core_;
  std::string sourceId_;
  int64_t nextMs_;
  int firstHeardMs_ = -1;
};

}  // namespace corevideo::testing
