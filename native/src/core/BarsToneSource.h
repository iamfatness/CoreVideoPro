#pragma once
// Bars & tone (#1429): the built-in line-up source.
//
// Picture: SMPTE RP 219 HD colour bars, generated ONCE per canvas size as a
// static BGRA image. The frame id changes only when the size changes, so the
// compositor's source-texture cache uploads it once and then hits every tick
// (D3D11CompositorAdapter::sourceTextureFor: same frameId + same buffer).
//
// The bars are defined in R'G'B' exactly as RP 219 defines them (75 % bars are
// R'G'B' = 0.75, the ramp is a luma ramp, PLUGE steps are luma percentages).
// An output that converts the full-range R'G'B' canvas to Rec.709 limited range
// then reads the RP 219 8-bit code values within +-1 (`rp219Expected709`). The
// one exception is the -2 % PLUGE step: an R'G'B' canvas cannot go below black,
// so it reads as 0 % black (Y 16), not Y 12. That is recorded in the spec.
//
// Layout: the 1920 x 1080 RP 219 layout (d = 240 side panels, 7 bars across
// c = 1440 / 7, rows 7/12, 1/12, 1/12, 3/12 of the height) with *2 = 75 % white
// and *3 = 0 % black. Other canvas sizes (720p, 4K) scale that layout with
// nearest-neighbour edges, so every patch keeps its exact value.
//
// Tone: 1 kHz sine, stereo, 48 kHz, -20 dBFS by default (-18 dBFS EBU as a
// setting). dBFS here is peak relative to full scale (a full-scale sine is
// 0 dBFS), so -20 dBFS is peak 0.1. 1 kHz at 48 kHz is exactly 48 samples per
// cycle, so the sample counter IS the phase: one 960-frame block per audio
// worker tick (20 ms) is phase-continuous across ticks by construction.
#include "core/SourceBus.h"
#include "modules/CpuVideoArrival.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace corevideo::core {

// A capture-family id, like a browser source: the shell routes it as a
// capture-input layer with captureDeviceId "builtin.bars", and every capture:
// consumer (multiview wall, Tiles local members, ISO, display names) already
// understands the scheme. No capture adapter ever owns it.
inline constexpr const char* kBarsToneCaptureDeviceId = "builtin.bars";
inline constexpr const char* kBarsToneSourceId = "capture:builtin.bars";
inline constexpr const char* kBarsToneSourceKind = "builtin";
inline constexpr const char* kBarsToneDisplayName = "Bars & tone";

// ---------------------------------------------------------------- picture --

struct Rp219Rgb {
  uint8_t r = 0, g = 0, b = 0;
};

// Patch identities (for the test oracle and the docs; the generator only uses
// the R'G'B' values).
enum class Rp219Patch : uint8_t {
  Gray40, White75, Yellow75, Cyan75, Green75, Magenta75, Red75, Blue75,
  Cyan100, Blue100, Yellow100, Red100, Black0, White100, Gray15,
  PlugeMinus2, PlugePlus2, PlugePlus4, Ramp,
};

inline uint8_t rp219Level(double fraction) {
  const double v = std::round(std::clamp(fraction, 0.0, 1.0) * 255.0);
  return static_cast<uint8_t>(v);
}

inline Rp219Rgb rp219PatchRgb(Rp219Patch patch) {
  const uint8_t p75 = rp219Level(0.75);
  const uint8_t p100 = 255;
  switch (patch) {
    case Rp219Patch::Gray40: { const auto g = rp219Level(0.40); return {g, g, g}; }
    case Rp219Patch::White75: return {p75, p75, p75};
    case Rp219Patch::Yellow75: return {p75, p75, 0};
    case Rp219Patch::Cyan75: return {0, p75, p75};
    case Rp219Patch::Green75: return {0, p75, 0};
    case Rp219Patch::Magenta75: return {p75, 0, p75};
    case Rp219Patch::Red75: return {p75, 0, 0};
    case Rp219Patch::Blue75: return {0, 0, p75};
    case Rp219Patch::Cyan100: return {0, p100, p100};
    case Rp219Patch::Blue100: return {0, 0, p100};
    case Rp219Patch::Yellow100: return {p100, p100, 0};
    case Rp219Patch::Red100: return {p100, 0, 0};
    case Rp219Patch::Black0: return {0, 0, 0};
    case Rp219Patch::White100: return {p100, p100, p100};
    case Rp219Patch::Gray15: { const auto g = rp219Level(0.15); return {g, g, g}; }
    case Rp219Patch::PlugeMinus2: return {0, 0, 0};  // below black: unrepresentable in R'G'B'
    case Rp219Patch::PlugePlus2: { const auto g = rp219Level(0.02); return {g, g, g}; }
    case Rp219Patch::PlugePlus4: { const auto g = rp219Level(0.04); return {g, g, g}; }
    case Rp219Patch::Ramp: return {0, 0, 0};  // per-pixel, see rp219ReferencePixel
  }
  return {};
}

// x boundary in the 1920 reference: 240 + m * (1440 / 42), m in sixths of a bar.
inline int rp219Boundary(int sixths) {
  return 240 + static_cast<int>(std::lround(static_cast<double>(sixths) * 1440.0 / 42.0));
}

inline constexpr int kRp219RefWidth = 1920;
inline constexpr int kRp219RefHeight = 1080;
inline constexpr int kRp219Row1End = 630;  // 7/12
inline constexpr int kRp219Row2End = 720;  // +1/12
inline constexpr int kRp219Row3End = 810;  // +1/12, then 3/12 to 1080

// Which patch a pixel of the 1920 x 1080 reference belongs to.
inline Rp219Patch rp219ReferencePatch(int x, int y) {
  const int right = rp219Boundary(42);  // 1680
  if (y < kRp219Row1End) {
    if (x < 240 || x >= right) return Rp219Patch::Gray40;
    static constexpr Rp219Patch bars[7] = {
        Rp219Patch::White75, Rp219Patch::Yellow75, Rp219Patch::Cyan75, Rp219Patch::Green75,
        Rp219Patch::Magenta75, Rp219Patch::Red75, Rp219Patch::Blue75};
    for (int i = 0; i < 7; ++i) {
      if (x < rp219Boundary((i + 1) * 6)) return bars[i];
    }
    return Rp219Patch::Blue75;
  }
  if (y < kRp219Row2End) {
    if (x < 240) return Rp219Patch::Cyan100;
    if (x >= right) return Rp219Patch::Blue100;
    return Rp219Patch::White75;  // *2 = 75 % white, then 75 % white
  }
  if (y < kRp219Row3End) {
    if (x < 240) return Rp219Patch::Yellow100;
    if (x >= right) return Rp219Patch::Red100;
    if (x < rp219Boundary(6)) return Rp219Patch::Black0;  // *3 = 0 % black
    return Rp219Patch::Ramp;
  }
  if (x < 240 || x >= right) return Rp219Patch::Gray15;
  if (x < rp219Boundary(9)) return Rp219Patch::Black0;
  if (x < rp219Boundary(21)) return Rp219Patch::White100;
  if (x < rp219Boundary(26)) return Rp219Patch::Black0;
  if (x < rp219Boundary(28)) return Rp219Patch::PlugeMinus2;
  if (x < rp219Boundary(30)) return Rp219Patch::Black0;
  if (x < rp219Boundary(32)) return Rp219Patch::PlugePlus2;
  if (x < rp219Boundary(34)) return Rp219Patch::Black0;
  if (x < rp219Boundary(36)) return Rp219Patch::PlugePlus4;
  return Rp219Patch::Black0;
}

inline Rp219Rgb rp219ReferencePixel(int x, int y) {
  const auto patch = rp219ReferencePatch(x, y);
  if (patch != Rp219Patch::Ramp) return rp219PatchRgb(patch);
  // Luma ramp 0 % -> 100 % across the ramp span (R' = G' = B').
  const int x0 = rp219Boundary(6);
  const int x1 = rp219Boundary(42) - 1;
  const double t = static_cast<double>(x - x0) / static_cast<double>(x1 - x0);
  const auto g = rp219Level(t);
  return {g, g, g};
}

// The whole picture, BGRA, for any canvas size (nearest-neighbour from the
// 1920 x 1080 reference). Called once per size change, never per tick.
inline std::shared_ptr<const std::vector<uint8_t>> makeRp219BarsBgra(int width, int height) {
  width = std::max(1, width);
  height = std::max(1, height);
  auto pixels = std::make_shared<std::vector<uint8_t>>(
      static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
  std::vector<int> refX(static_cast<size_t>(width));
  for (int x = 0; x < width; ++x) {
    refX[static_cast<size_t>(x)] = static_cast<int>(static_cast<int64_t>(x) * kRp219RefWidth / width);
  }
  std::vector<uint8_t> row(static_cast<size_t>(width) * 4);
  int lastRefY = -1;
  for (int y = 0; y < height; ++y) {
    const int refY = static_cast<int>(static_cast<int64_t>(y) * kRp219RefHeight / height);
    if (refY != lastRefY) {
      for (int x = 0; x < width; ++x) {
        const auto rgb = rp219ReferencePixel(refX[static_cast<size_t>(x)], refY);
        auto* px = row.data() + static_cast<size_t>(x) * 4;
        px[0] = rgb.b;
        px[1] = rgb.g;
        px[2] = rgb.r;
        px[3] = 255;
      }
      lastRefY = refY;
    }
    std::copy(row.begin(), row.end(),
              pixels->begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(y) * row.size()));
  }
  return pixels;
}

// Test/QA oracle: RP 219 8-bit Y'CbCr targets (Rec.709, limited range), the
// 10-bit table values / 4 rounded half up.
struct Rp219YCbCr {
  int y = 0, cb = 128, cr = 128;
};

inline Rp219YCbCr rp219Expected709(Rp219Patch patch) {
  switch (patch) {
    case Rp219Patch::Gray40: return {104, 128, 128};
    case Rp219Patch::White75: return {180, 128, 128};
    case Rp219Patch::Yellow75: return {168, 44, 136};
    case Rp219Patch::Cyan75: return {145, 147, 44};
    case Rp219Patch::Green75: return {134, 63, 52};
    case Rp219Patch::Magenta75: return {63, 193, 204};
    case Rp219Patch::Red75: return {51, 109, 212};
    case Rp219Patch::Blue75: return {28, 212, 120};
    case Rp219Patch::Cyan100: return {188, 154, 16};
    case Rp219Patch::Blue100: return {32, 240, 118};
    case Rp219Patch::Yellow100: return {219, 16, 138};
    case Rp219Patch::Red100: return {63, 102, 240};
    case Rp219Patch::Black0: return {16, 128, 128};
    case Rp219Patch::White100: return {235, 128, 128};
    case Rp219Patch::Gray15: return {49, 128, 128};
    case Rp219Patch::PlugeMinus2: return {12, 128, 128};
    case Rp219Patch::PlugePlus2: return {20, 128, 128};
    case Rp219Patch::PlugePlus4: return {25, 128, 128};
    case Rp219Patch::Ramp: return {};
  }
  return {};
}

// Full-range 8-bit R'G'B' -> Rec.709 limited-range 8-bit Y'CbCr, the
// conversion a correct HD output applies. Rounded to nearest.
inline Rp219YCbCr rec709LimitedFromRgb(uint8_t r8, uint8_t g8, uint8_t b8) {
  const double r = r8 / 255.0, g = g8 / 255.0, b = b8 / 255.0;
  const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
  const double cb = (b - y) / 1.8556;
  const double cr = (r - y) / 1.5748;
  return {static_cast<int>(std::lround(16.0 + 219.0 * y)),
          static_cast<int>(std::lround(128.0 + 224.0 * cb)),
          static_cast<int>(std::lround(128.0 + 224.0 * cr))};
}

// ------------------------------------------------------------------- tone --

class ToneGenerator {
 public:
  static constexpr int kSampleRate = 48000;
  static constexpr int kChannels = 2;
  static constexpr int kFrequencyHz = 1000;
  static constexpr int kSamplesPerCycle = kSampleRate / kFrequencyHz;  // 48, exact
  static constexpr int kTickFrames = kSampleRate / 50;                  // 960 = 20 ms

  explicit ToneGenerator(double levelDbfs = -20.0) { setLevelDbfs(levelDbfs); }

  // Only -20 (default) and -18 (EBU) are offered; anything else is refused and
  // keeps the current level.
  bool setLevelDbfs(double dbfs) {
    if (dbfs != -20.0 && dbfs != -18.0) return false;
    levelDbfs_ = dbfs;
    const double peak = std::pow(10.0, dbfs / 20.0);
    const double twoPi = 6.283185307179586476925286766559;
    for (int i = 0; i < kSamplesPerCycle; ++i) {
      cycle_[static_cast<size_t>(i)] =
          static_cast<float>(peak * std::sin(twoPi * static_cast<double>(i) / kSamplesPerCycle));
    }
    return true;
  }
  double levelDbfs() const { return levelDbfs_; }
  uint64_t framesGenerated() const { return frame_; }

  // Appends `frames` stereo frames continuing exactly where the last call
  // stopped (the phase is the running frame counter mod 48).
  void generate(int frames, std::vector<float>& interleaved) {
    if (frames <= 0) return;
    const size_t base = interleaved.size();
    interleaved.resize(base + static_cast<size_t>(frames) * kChannels);
    float* out = interleaved.data() + base;
    for (int i = 0; i < frames; ++i) {
      const float s = cycle_[static_cast<size_t>(frame_ % kSamplesPerCycle)];
      out[0] = s;
      out[1] = s;
      out += kChannels;
      ++frame_;
    }
  }

 private:
  std::array<float, kSamplesPerCycle> cycle_{};
  double levelDbfs_ = -20.0;
  uint64_t frame_ = 0;
};

// ----------------------------------------------------------------- source --

class BarsToneSource final : public ISource {
 public:
  // `preparation` is the core's shared CPU-source preparation owner (Windows
  // D3D11 production). With it, the picture is offered for GPU preparation
  // ONCE per size, exactly as a still image is, and Program resolves that
  // prepared view; without it (stub, tests) the CPU pixels are used directly.
  explicit BarsToneSource(int width = 1920, int height = 1080,
                          std::shared_ptr<modules::CpuSourcePreparation> preparation = {})
      : preparation_(std::move(preparation)) {
    descriptor_.sourceId = kBarsToneSourceId;
    descriptor_.kind = kBarsToneSourceKind;
    descriptor_.pixelFormat = "bgra";
    descriptor_.hasVideo = true;
    descriptor_.hasAudio = true;
    setCanvasSize(width, height);
  }

  const SourceDescriptor& descriptor() const override { return descriptor_; }

  // Regenerates the picture only when the size actually changes. Cheap to call
  // with an unchanged size (two int compares).
  void setCanvasSize(int width, int height) {
    width = std::clamp(width, 16, 7680);
    height = std::clamp(height, 16, 4320);
    if (frame_.pixels && width == descriptor_.width && height == descriptor_.height) return;
    descriptor_.width = width;
    descriptor_.height = height;
    ++frameId_;
    ++generations_;
    frame_ = {};
    frame_.participantId = descriptor_.sourceId;
    frame_.width = frame_.pixelWidth = frame_.naturalWidth = width;
    frame_.height = frame_.pixelHeight = frame_.naturalHeight = height;
    frame_.pixelStride = width * 4;
    frame_.pixels = makeRp219BarsBgra(width, height);
    frame_.frameId = frameId_;  // constant per size: uploaded / prepared once
    if (preparation_) {
      if (!arrival_) arrival_ = std::make_shared<modules::CpuVideoArrival>(descriptor_.sourceId, preparation_);
      arrival_->prepare(frame_);
    }
  }
  uint64_t pictureGenerations() const { return generations_; }

  bool setToneLevelDbfs(double dbfs) { return tone_.setLevelDbfs(dbfs); }
  // The tone reaches the mix only while the source is on Program (the core
  // decides from the routes, as it does for a media clip's Cued/Live audio);
  // the mixer strip's mute and sends then apply as for any source.
  void setToneLive(bool live) { toneLive_ = live; }
  bool toneLive() const { return toneLive_; }
  double toneLevelDbfs() const { return tone_.levelDbfs(); }

  SourceTick poll(int64_t programTime100ns) override {
    // A static picture has no further arrivals: after the GPU owner's idle
    // retirement stops the token, re-offer the SAME descriptor (identity, CPU
    // bytes and observation time unchanged), as the still cache does. Two
    // atomic loads per tick otherwise; no upload or allocation here.
    if (arrival_) arrival_->refreshStopped(frame_);
    modules::VideoFrame frame = frame_;  // shared_ptr payloads: no pixel copy
    frame.timestampMs = programTime100ns / 10000;
    counters_.framesIngested = static_cast<uint64_t>(frameId_);
    counters_.lastFrameId = frameId_;
    SourceTick tick;
    tick.video.push_back(std::move(frame));
    tick.health = SourceHealth::Producing;
    return tick;
  }

  // One 20 ms block per audio-worker gather: exactly the tick the steady feed
  // emits, so the mixer never sees a partial block from this source.
  std::vector<modules::AudioFrame> pollAudio(int64_t programTime100ns) override {
    if (!toneLive_) return {};
    modules::AudioFrame frame;
    frame.participantId = descriptor_.sourceId;
    frame.sampleRate = ToneGenerator::kSampleRate;
    frame.channels = ToneGenerator::kChannels;
    frame.sampleCount = ToneGenerator::kTickFrames;
    frame.timestampMs = programTime100ns / 10000;
    frame.pcm.reserve(static_cast<size_t>(ToneGenerator::kTickFrames) * ToneGenerator::kChannels);
    tone_.generate(ToneGenerator::kTickFrames, frame.pcm);
    const double peak = std::pow(10.0, tone_.levelDbfs() / 20.0);
    frame.peakLevel = peak;
    frame.rmsLevel = peak / std::sqrt(2.0);
    std::vector<modules::AudioFrame> out;
    out.push_back(std::move(frame));
    return out;
  }

  SourceIngestCounters counters() const override { return counters_; }

 private:
  SourceDescriptor descriptor_;
  std::shared_ptr<modules::CpuSourcePreparation> preparation_;
  std::shared_ptr<modules::CpuVideoArrival> arrival_;
  modules::VideoFrame frame_;
  int64_t frameId_ = 0;
  uint64_t generations_ = 0;
  ToneGenerator tone_;
  bool toneLive_ = true;
  SourceIngestCounters counters_;
};

}  // namespace corevideo::core
