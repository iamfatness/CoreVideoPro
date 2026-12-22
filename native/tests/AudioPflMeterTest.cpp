// Remote A1 audio: engine pre-fader listen (monitor output only) and the fast
// per-strip loudness meters channel. docs/reference/audio-pfl-and-meters.md.
//
//   (a) PFL changes only what the monitor output renders: every bus (Program,
//       stream, record, ISO, aux, mon) is byte-identical with PFL on and off.
//   (b) one PFL at a time; (c) clearing PFL restores the monitor selection;
//   (d) LUFS-M/S and true peak against EBU Tech 3341 style references;
//   (e) the meters channel runs at >= 25 Hz on its own lane;
//   plus the CPU cost of metering 16 strips (reported, and bounded).

#include "core/AudioMeterBoard.h"
#include "core/MediaCore.h"
#include "modules/AudioStripMeter.h"
#include "modules/Interfaces.h"
#include "modules/RemoteAudioTap.h"
#include "rpc/Json.h"
#include "rpc/JsonRpcServer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <latch>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using corevideo::modules::AudioStripMeter;
using corevideo::rpc::Json;

constexpr double kPi = 3.14159265358979323846;

// Wall-clock cost budgets mean something only in an optimized, uninstrumented
// build: ThreadSanitizer / AddressSanitizer slow code 5-15x and a Debug build is
// unoptimized. Those builds still run the meters' correctness tests; they skip
// only the timing budget, and say so.
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
constexpr const char* kTimingBudgetSkipReason = "sanitizer build (TSAN/ASAN slow code 5-15x)";
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
constexpr const char* kTimingBudgetSkipReason = "sanitizer build (TSAN/ASAN slow code 5-15x)";
#elif !defined(NDEBUG)
constexpr const char* kTimingBudgetSkipReason = "unoptimized (Debug) build";
#else
constexpr const char* kTimingBudgetSkipReason = nullptr;
#endif
#elif !defined(NDEBUG)
constexpr const char* kTimingBudgetSkipReason = "unoptimized (Debug) build";
#else
constexpr const char* kTimingBudgetSkipReason = nullptr;
#endif

bool skipTimingBudget(const char* test) {
  if (kTimingBudgetSkipReason == nullptr) return false;
  std::printf("[SKIPPED timing budget] %s: %s; the measured cost is still printed\n", test, kTimingBudgetSkipReason);
  return true;
}
constexpr double kRate = 48000.0;

// Interleaved stereo sine, both channels identical, `amplitudeDbfs` sample peak.
std::vector<float> stereoSine(double hz, double amplitudeDbfs, size_t frames, double phase = 0.0,
                              size_t startFrame = 0) {
  const double amplitude = std::pow(10.0, amplitudeDbfs / 20.0);
  std::vector<float> out(frames * 2);
  for (size_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(startFrame + i) / kRate;
    const auto v = static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * t + phase));
    out[i * 2] = v;
    out[i * 2 + 1] = v;
  }
  return out;
}

// Feeds `seconds` of a stereo sine in 20 ms worker-sized blocks.
void feedSine(AudioStripMeter& meter, double hz, double dbfs, double seconds, size_t& frameCursor,
              size_t block = 960, double phase = 0.0) {
  const auto total = static_cast<size_t>(std::llround(seconds * kRate));
  for (size_t done = 0; done < total;) {
    const size_t n = std::min(block, total - done);
    const auto pcm = stereoSine(hz, dbfs, n, phase, frameCursor);
    meter.process(pcm.data(), n, 2);
    frameCursor += n;
    done += n;
  }
}

double dbfs(double linear) { return 20.0 * std::log10(linear); }

}  // namespace

// ---------------------------------------------------------------------------
// (d) Loudness and true peak against reference signals.
// ---------------------------------------------------------------------------

// EBU Tech 3341 case 1: 1 kHz sine at -23 dBFS in both channels reads
// M = S = -23.0 LUFS (+/-0.1 LU).
TEST(AudioStripMeter, Tech3341Case1SineAtMinus23ReadsMinus23Lufs) {
  AudioStripMeter meter(kRate);
  size_t cursor = 0;
  feedSine(meter, 1000.0, -23.0, 3.2, cursor);
  ASSERT_TRUE(meter.momentaryLufs().has_value());
  ASSERT_TRUE(meter.shortTermLufs().has_value());
  EXPECT_NEAR(*meter.momentaryLufs(), -23.0, 0.1);
  EXPECT_NEAR(*meter.shortTermLufs(), -23.0, 0.1);
}

// EBU Tech 3341 case 2: the same at -33 dBFS reads -33.0 LUFS.
TEST(AudioStripMeter, Tech3341Case2SineAtMinus33ReadsMinus33Lufs) {
  AudioStripMeter meter(kRate);
  size_t cursor = 0;
  feedSine(meter, 1000.0, -33.0, 3.2, cursor);
  EXPECT_NEAR(*meter.momentaryLufs(), -33.0, 0.1);
  EXPECT_NEAR(*meter.shortTermLufs(), -33.0, 0.1);
}

// Window lengths: after a step from -23 to -33 dBFS, momentary has fully moved
// 400 ms later while short-term still includes the louder signal; 3 s later
// short-term has moved too.
TEST(AudioStripMeter, MomentaryIs400msAndShortTermIs3s) {
  AudioStripMeter meter(kRate);
  size_t cursor = 0;
  feedSine(meter, 1000.0, -23.0, 3.0, cursor);
  feedSine(meter, 1000.0, -33.0, 0.41, cursor);
  EXPECT_NEAR(*meter.momentaryLufs(), -33.0, 0.1);
  EXPECT_GT(*meter.shortTermLufs(), -27.0) << "short-term must still hold the louder 2.6 s";
  feedSine(meter, 1000.0, -33.0, 2.6, cursor);
  EXPECT_NEAR(*meter.shortTermLufs(), -33.0, 0.1);
}

// Unavailable is null, never invented: no momentary before 400 ms of signal, no
// short-term before 3 s.
TEST(AudioStripMeter, LoudnessIsUnavailableUntilItsWindowIsFull) {
  AudioStripMeter meter(kRate);
  size_t cursor = 0;
  EXPECT_FALSE(meter.momentaryLufs().has_value());
  feedSine(meter, 1000.0, -23.0, 0.39, cursor);
  EXPECT_FALSE(meter.momentaryLufs().has_value());
  feedSine(meter, 1000.0, -23.0, 0.02, cursor);
  EXPECT_TRUE(meter.momentaryLufs().has_value());
  EXPECT_FALSE(meter.shortTermLufs().has_value());
  feedSine(meter, 1000.0, -23.0, 2.6, cursor);
  EXPECT_TRUE(meter.shortTermLufs().has_value());
}

// A mono source is measured as the two identical channels it becomes on a
// stereo bus at centre pan: a mono 1 kHz sine at -23 dBFS reads -23 LUFS, the
// loudness it contributes to the program.
TEST(AudioStripMeter, MonoSourceIsMeasuredAsCentredStereo) {
  AudioStripMeter meter(kRate);
  const double amplitude = std::pow(10.0, -23.0 / 20.0);
  std::vector<float> mono(960);
  for (size_t frame = 0; frame < static_cast<size_t>(kRate * 3.2); frame += mono.size()) {
    for (size_t i = 0; i < mono.size(); ++i)
      mono[i] = static_cast<float>(amplitude * std::sin(2.0 * kPi * 1000.0 * (frame + i) / kRate));
    meter.process(mono.data(), mono.size(), 1);
  }
  EXPECT_NEAR(*meter.momentaryLufs(), -23.0, 0.1);
  EXPECT_NEAR(*meter.shortTermLufs(), -23.0, 0.1);
}

// Digital silence is a measurement (the floor), not "unavailable".
TEST(AudioStripMeter, SilenceMeasuresTheFloor) {
  AudioStripMeter meter(kRate);
  meter.processSilence(static_cast<size_t>(kRate * 3.1));
  ASSERT_TRUE(meter.momentaryLufs().has_value());
  EXPECT_EQ(*meter.momentaryLufs(), corevideo::modules::kAudioDbfsFloor);
  const auto window = meter.takeWindow();
  EXPECT_EQ(window.peakLinear, 0.0);
  EXPECT_GT(window.samples, 0u);
}

// The cheap silence path (review item 8) measures what filtering zeros would:
// the windows drain to the floor on time and the true peak of the decay tail is
// still evaluated, so a muted strip never reads differently from silence.
TEST(AudioStripMeter, SilenceFastPathMatchesFilteringZeros) {
  AudioStripMeter fast(kRate);
  AudioStripMeter slow(kRate);
  size_t a = 0;
  size_t b = 0;
  feedSine(fast, 1000.0, -23.0, 1.0, a);
  feedSine(slow, 1000.0, -23.0, 1.0, b);
  (void)fast.takeWindow();
  (void)slow.takeWindow();
  const std::vector<float> zeros(960 * 2, 0.0f);
  for (int tick = 0; tick < 10; ++tick) {  // 200 ms: half the momentary window
    fast.processSilence(960);
    slow.process(zeros.data(), 960, 2);
  }
  EXPECT_NEAR(*fast.momentaryLufs(), *slow.momentaryLufs(), 0.05);
  const auto fw = fast.takeWindow();
  const auto sw = slow.takeWindow();
  EXPECT_EQ(fw.samples, sw.samples);
  EXPECT_NEAR(fw.truePeakLinear, sw.truePeakLinear, 1e-6) << "the tail's inter-sample peak is still evaluated";
  for (int tick = 0; tick < 15; ++tick) {
    fast.processSilence(960);
    slow.process(zeros.data(), 960, 2);
  }
  EXPECT_EQ(*fast.momentaryLufs(), corevideo::modules::kAudioDbfsFloor);
  EXPECT_LT(*slow.momentaryLufs(), -100.0);
}

// Sample peak and RMS over the window: a -23 dBFS sine peaks at -23 dBFS and
// has an RMS of -26.01 dBFS.
TEST(AudioStripMeter, PeakAndRmsOfASine) {
  AudioStripMeter meter(kRate);
  size_t cursor = 0;
  feedSine(meter, 1000.0, -23.0, 0.04, cursor);
  const auto window = meter.takeWindow();
  EXPECT_NEAR(dbfs(window.peakLinear), -23.0, 0.05);
  EXPECT_NEAR(dbfs(std::sqrt(window.sumSquares / static_cast<double>(window.samples))), -26.01, 0.05);
  EXPECT_EQ(window.samples, 1920u * 2u / 1u);  // 40 ms of stereo
  EXPECT_EQ(meter.takeWindow().samples, 0u) << "a taken window is cleared";
}

// True peak (BS.1770-4 Annex 2 / Tech 3341 true-peak cases): a sine at fs/4
// with a 45 degree phase never lands a sample on its crest, so its samples read
// 3.01 dB under the true peak. Sample peak -9.03 dBFS, true peak -6.02 dBTP
// (Tech 3341 tolerance +0.2/-0.4 dB), however the blocks split the stream.
TEST(AudioStripMeter, TruePeakFindsTheInterSampleCrestOfAQuarterRateSine) {
  for (const size_t block : {size_t{960}, size_t{7}}) {
    AudioStripMeter meter(kRate);
    size_t cursor = 0;
    feedSine(meter, kRate / 4.0, -6.0206, 0.5, cursor, block, kPi / 4.0);
    const auto window = meter.takeWindow();
    EXPECT_NEAR(dbfs(window.peakLinear), -9.03, 0.05) << "block " << block;
    EXPECT_NEAR(dbfs(window.truePeakLinear), -6.02, 0.2) << "block " << block;
    EXPECT_GE(dbfs(window.truePeakLinear), -6.02 - 0.4) << "block " << block;
  }
}

// A 1 kHz sine at -23 dBFS has no inter-sample overshoot worth the name: its
// true peak is its peak.
TEST(AudioStripMeter, TruePeakOfALowSineIsItsPeak) {
  AudioStripMeter meter(kRate);
  size_t cursor = 0;
  feedSine(meter, 1000.0, -23.0, 0.5, cursor);
  const auto window = meter.takeWindow();
  EXPECT_NEAR(dbfs(window.truePeakLinear), -23.0, 0.05);
}

// ---------------------------------------------------------------------------
// Meter board: frames, windows, null discipline.
// ---------------------------------------------------------------------------

TEST(AudioMeterBoard, AFrameCoversExactlyTheTicksSinceTheLastTake) {
  corevideo::core::AudioMeterBoard board;
  EXPECT_FALSE(board.take().has_value()) << "no tick yet: no frame";
  const auto pcm = stereoSine(1000.0, -23.0, 960);
  for (int tick = 0; tick < 2; ++tick) {
    board.observeStrip("guest", pcm.data(), 960, 2, 48000);
    board.endTick(960, {});
  }
  const auto frame = board.take();
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->ticks, 2u);
  EXPECT_EQ(frame->windowFrames, 1920u);
  EXPECT_EQ(frame->seq, 1u);
  ASSERT_EQ(frame->strips.size(), 1u);
  EXPECT_EQ(frame->strips[0].id, "guest");
  EXPECT_NEAR(*frame->strips[0].peakDbfs, -23.0, 0.05);
  EXPECT_NEAR(*frame->strips[0].rmsDbfs, -26.01, 0.05);
  EXPECT_FALSE(frame->strips[0].lufsM.has_value()) << "40 ms is not a momentary window";
  EXPECT_FALSE(board.take().has_value()) << "a stalled worker yields no frame, never a repeat";
}

TEST(AudioMeterBoard, AStripThatGoesQuietIsMeteredAsSilenceThenPruned) {
  corevideo::core::AudioMeterBoard board;
  const auto pcm = stereoSine(1000.0, -23.0, 960);
  board.observeStrip("guest", pcm.data(), 960, 2, 48000);
  board.endTick(960, {});
  (void)board.take();
  board.endTick(960, {});  // guest delivered nothing this tick
  auto frame = board.take();
  ASSERT_TRUE(frame.has_value());
  ASSERT_EQ(frame->strips.size(), 1u);
  EXPECT_EQ(*frame->strips[0].peakDbfs, corevideo::modules::kAudioDbfsFloor);
  for (int tick = 0; tick < 260; ++tick) board.endTick(960, {});
  EXPECT_EQ(board.stripCount(), 0u) << "a strip gone for 5 s is dropped";
}

TEST(AudioMeterBoard, LevelOnlyBusesCarryNullLoudnessAndMasterCarriesAll) {
  corevideo::core::AudioMeterBoard board;
  const auto pcm = stereoSine(1000.0, -23.0, 960);
  for (int tick = 0; tick < 25; ++tick) {  // 500 ms
    board.observeBus("master", pcm.data(), 960, 2, 48000, true, -23.0);
    board.observeBus("aux-1", pcm.data(), 960, 2, 48000, false);
    board.endTick(960, {});
  }
  const auto frame = board.take();
  ASSERT_TRUE(frame.has_value());
  ASSERT_EQ(frame->buses.size(), 2u);
  const auto& aux = frame->buses[0].id == "aux-1" ? frame->buses[0] : frame->buses[1];
  const auto& master = frame->buses[0].id == "master" ? frame->buses[0] : frame->buses[1];
  EXPECT_TRUE(aux.peakDbfs.has_value());
  EXPECT_FALSE(aux.lufsM.has_value());
  EXPECT_FALSE(aux.truePeakDbfs.has_value());
  ASSERT_TRUE(master.lufsM.has_value());
  EXPECT_NEAR(*master.lufsM, -23.0, 0.1);
  EXPECT_FALSE(master.lufsS.has_value()) << "500 ms is not a short-term window";
  EXPECT_NEAR(*master.truePeakDbfs, -23.0, 0.05);
  EXPECT_EQ(*master.lufsI, -23.0);
}

// Review item 7: the master is not measured twice; its loudness and true peak
// are the program meter's, peak and RMS are measured from the same PCM.
TEST(AudioMeterBoard, MasterLoudnessComesFromTheProgramMeter) {
  corevideo::core::AudioMeterBoard board;
  const auto pcm = stereoSine(1000.0, -23.0, 960);
  board.observeBusMeasured("master", pcm.data(), 960, 2, 48000, -22.5, std::nullopt, -23.25, 0.5);
  board.endTick(960, {});
  const auto frame = board.take();
  ASSERT_TRUE(frame.has_value());
  ASSERT_EQ(frame->buses.size(), 1u);
  const auto& master = frame->buses[0];
  EXPECT_EQ(*master.lufsM, -22.5);
  EXPECT_FALSE(master.lufsS.has_value());
  EXPECT_EQ(*master.lufsI, -23.25);
  EXPECT_NEAR(*master.truePeakDbfs, dbfs(0.5), 1e-9);
  EXPECT_NEAR(*master.peakDbfs, -23.0, 0.05);
}

// Verification item 4: level-only buses and pre-fader inputs carry no
// loudness rings; full strip meters come from a pool reserved off the audio
// thread and return to it when a strip is pruned (never freed, never
// re-allocated by the worker).
TEST(AudioMeterBoard, FullMetersArePooledAndOnlyStripsUseThem) {
  corevideo::core::AudioMeterBoard board;
  board.reserveStripMeters(3, 48000);
  const size_t reserved = 3 + corevideo::core::AudioMeterBoard::kStripMeterHeadroom;
  EXPECT_EQ(board.ownedStripMeters(), reserved);
  const auto pcm = stereoSine(1000.0, -23.0, 960);
  const auto observeAll = [&] {
    for (int s = 0; s < 3; ++s) {
      const std::string id = "strip-" + std::to_string(s);
      board.observeStrip(id, pcm.data(), 960, 2, 48000);
      board.observeStripInput(id, pcm.data(), 960, 2);
    }
    for (int b = 0; b < 15; ++b) board.observeBus("bus-" + std::to_string(b), pcm.data(), 960, 2, 48000, false);
    board.observeBusMeasured("master", pcm.data(), 960, 2, 48000, -23.0, std::nullopt, std::nullopt, 0.07);
    board.endTick(960, {});
  };
  observeAll();
  EXPECT_EQ(board.ownedStripMeters(), reserved) << "buses, inputs and the master allocate no loudness meter";
  EXPECT_EQ(board.metersInUse(), 3u);
  EXPECT_EQ(board.workerAllocations(), 0u);
  for (int tick = 0; tick < 260; ++tick) board.endTick(960, {});
  EXPECT_EQ(board.stripCount(), 0u) << "pruned";
  EXPECT_EQ(board.metersInUse(), 0u) << "pruned meters went back to the pool";
  observeAll();  // the strips come back: their meters are reused from the pool
  EXPECT_EQ(board.ownedStripMeters(), reserved);
  EXPECT_EQ(board.workerAllocations(), 0u);
  for (size_t extra = 3; extra < reserved; ++extra)  // the headroom absorbs strips nobody reserved
    board.observeStrip("strip-" + std::to_string(extra), pcm.data(), 960, 2, 48000);
  EXPECT_EQ(board.workerAllocations(), 0u);
  board.observeStrip("strip-beyond", pcm.data(), 960, 2, 48000);  // past the headroom: counted, never hidden
  EXPECT_EQ(board.workerAllocations(), 1u);
}

// Final verification item 3, at the board: strip b leaves and c replaces it within the 5 s prune window. The mix
// sync then declares 2 strips (a, c) while 2 meters are still in use (a, and b awaiting prune). Reserving only for
// the declared strips would leave c to allocate on the audio worker; reserving for the meters in use does not.
TEST(AudioMeterBoard, AStripReplacedWithinThePruneWindowTakesAReservedMeter) {
  corevideo::core::AudioMeterBoard board;
  const auto pcm = stereoSine(1000.0, -23.0, 960);
  board.reserveStripMeters(2, 48000);
  for (int tick = 0; tick < 5; ++tick) {
    board.observeStrip("a", pcm.data(), 960, 2, 48000);
    board.observeStrip("b", pcm.data(), 960, 2, 48000);
    board.endTick(960, {});
  }
  // Use up the headroom with two strips that come and go, so only the in-use count can cover c.
  board.observeStrip("x", pcm.data(), 960, 2, 48000);
  board.observeStrip("y", pcm.data(), 960, 2, 48000);
  board.endTick(960, {});
  EXPECT_EQ(board.metersInUse(), 4u);
  EXPECT_EQ(board.workerAllocations(), 0u);
  board.reserveStripMeters(2, 48000);  // the sync after b, x, y left: 2 strips declared (a, c), 4 meters still held
  board.observeStrip("a", pcm.data(), 960, 2, 48000);
  board.observeStrip("c", pcm.data(), 960, 2, 48000);  // within the prune window of b, x and y
  board.endTick(960, {});
  EXPECT_EQ(board.workerAllocations(), 0u);
}

TEST(AudioMeterBoard, EventJsonWritesNullForUnavailableValues) {
  corevideo::core::AudioMeterFrame frame;
  frame.seq = 7;
  frame.ticks = 2;
  frame.windowFrames = 1920;
  frame.strips.push_back({"guest", -12.0, -15.0, std::nullopt, std::nullopt, std::nullopt, -11.5});
  frame.monitor.source = "pfl:guest";
  frame.monitor.pflSourceId = "guest";
  frame.monitor.pflLive = true;
  const auto json = corevideo::rpc::audioMeterFrameJson(frame);
  EXPECT_EQ(json.getString("type"), "audio-meters");
  EXPECT_EQ(json.getNumber("seq"), 7);
  EXPECT_EQ(json.getNumber("windowMs"), 40);
  const auto& strip = json.get("strips")->asArray().at(0);
  EXPECT_EQ(strip.getString("sourceId"), "guest");
  EXPECT_EQ(strip.getNumber("peakDbfs"), -12);
  EXPECT_TRUE(strip.get("lufsM")->isNull());
  EXPECT_TRUE(strip.get("lufsS")->isNull());
  EXPECT_EQ(strip.getNumber("truePeakDbfs"), -11.5);
  EXPECT_EQ(json.get("remoteMonitor")->getString("busId"), "rmon");
  EXPECT_EQ(json.get("remoteMonitor")->getString("source"), "pfl:guest");
  EXPECT_TRUE(json.get("remoteMonitor")->get("pflLive")->asBool());
  EXPECT_TRUE(strip.get("inputPeakDbfs")->isNull()) << "pre-fader input not measured in this frame";
  const std::string text = json.stringify();
  EXPECT_NE(text.find("\"lufsM\":null"), std::string::npos) << text;
}

// ---------------------------------------------------------------------------
// (a)(b)(c) Pre-fader listen in the engine.
// ---------------------------------------------------------------------------

namespace {

// A deterministic audio-only Zoom guest: a constant per channel (mono or
// stereo), 20 ms per poll. Constants make "pre-fader" visible sample by sample.
class ConstantGuest final : public corevideo::core::ISource {
 public:
  ConstantGuest(std::string id, std::vector<float> channelValues)
      : id_(std::move(id)), values_(std::move(channelValues)) {
    descriptor_.sourceId = id_;
    descriptor_.kind = "zoom-slate";
    descriptor_.hasAudio = true;
  }
  const corevideo::core::SourceDescriptor& descriptor() const override { return descriptor_; }
  corevideo::core::SourceTick poll(int64_t) override { return {}; }
  std::vector<corevideo::modules::AudioFrame> pollAudio(int64_t) override {
    corevideo::modules::AudioFrame frame;
    frame.participantId = id_;
    frame.sampleRate = 48000;
    frame.channels = static_cast<int>(values_.size());
    frame.sampleCount = 960;
    frame.timestampMs = ++tick_ * 20;
    frame.pcm.resize(960 * values_.size());
    for (size_t i = 0; i < 960; ++i)
      for (size_t c = 0; c < values_.size(); ++c) frame.pcm[i * values_.size() + c] = values_[c];
    return {std::move(frame)};
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }

 private:
  std::string id_;
  std::vector<float> values_;
  corevideo::core::SourceDescriptor descriptor_;
  int64_t tick_ = 0;
};

// Captures exactly what the monitor output was asked to play.
class CapturingMonitor final : public corevideo::modules::IAudioMonitorOutput {
 public:
  bool start(const std::string&, int, int) override { active_ = true; return true; }
  void stop() override { active_ = false; }
  bool render(const float* interleaved, int frameCount, int channels, double) override {
    if (!active_ || interleaved == nullptr || frameCount <= 0 || channels <= 0) return false;
    last.assign(interleaved, interleaved + static_cast<size_t>(frameCount) * static_cast<size_t>(channels));
    lastChannels = channels;
    ++renders;
    return true;
  }
  bool active() const override { return active_; }
  bool hardwareOutput() const override { return true; }
  std::string deviceName() const override { return "Capturing Monitor"; }
  std::vector<std::string> warnings() const override { return {}; }
  std::vector<float> last;
  int lastChannels = 0;
  int renders = 0;

 private:
  bool active_ = false;
};

Json strip(const std::string& id, bool muted, double gainDb, double pan) {
  return Json::Object{{"participantId", id}, {"inputLevel", 0}, {"muted", muted}, {"noiseSuppression", false},
                      {"manualGainDb", gainDb}, {"pan", pan}, {"solo", false},
                      {"pluginInserts", Json::Array{}}, {"insertSettings", Json::Object{}}};
}

Json send(const std::string& source, const std::string& bus) {
  return Json::Object{{"sourceId", source}, {"busId", bus}, {"gainDb", 0}, {"busPluginInserts", Json::Array{}}};
}

Json routing(const std::string& listenBus, const std::string& pfl, const std::string& remoteBus = "",
             const std::string& remotePfl = "") {
  Json::Array sends;
  for (const char* bus : {"master", "pgm-l", "pgm-r", "stream", "mon", "aux-1", "iso-1"}) sends.push_back(send("guest-a", bus));
  for (const char* bus : {"master", "pgm-l", "pgm-r", "stream", "aux-2", "iso-2"}) sends.push_back(send("guest-b", bus));
  return Json::Object{{"type", "sync-audio-routing-matrix"}, {"sends", std::move(sends)},
                      {"busSends", Json::Array{}}, {"monitorBusId", listenBus}, {"monitorPflSourceId", pfl},
                      {"remoteMonitorBusId", remoteBus}, {"remoteMonitorPflSourceId", remotePfl}};
}

struct Show {
  CapturingMonitor* monitor = nullptr;
  std::unique_ptr<corevideo::core::MediaCore> core;
  std::mutex coreMutex;

  explicit Show(const std::string& pfl, const std::string& listenBus = "", const std::string& remoteBus = "",
                const std::string& remotePfl = "") {
    auto modules = corevideo::modules::createStubModules();
    monitor = new CapturingMonitor();
    modules.monitorOutput.reset(monitor);
    core = std::make_unique<corevideo::core::MediaCore>(std::move(modules));
    // guest-a: stereo 0.30 / 0.10, on air, panned half left.
    // guest-b: mono 0.20, MUTED with its fader at -10 dB (PFL must still hear it at unity).
    core->useZoomSourcesForTest({std::make_shared<ConstantGuest>("guest-a", std::vector<float>{0.30f, 0.10f}),
                                 std::make_shared<ConstantGuest>("guest-b", std::vector<float>{0.20f})});
    (void)core->applyCommands(Json::Array{
        Json::Object{{"type", "sync-audio-monitor"}, {"enabled", true}, {"deviceId", "phones"}, {"volume", 1.0}},
        Json::Object{{"type", "sync-participant-audio-mix"}, {"limiterEnabled", true},
                     {"channels", Json::Array{strip("guest-a", false, 0.0, -0.5), strip("guest-b", true, -10.0, 0.0)}}},
        routing(listenBus, pfl, remoteBus, remotePfl)});
  }
  void tick() { core->renderAudioOutputTick(coreMutex); }
  void select(const std::string& listenBus, const std::string& pfl, const std::string& remoteBus = "",
              const std::string& remotePfl = "") {
    (void)core->applyCommand(routing(listenBus, pfl, remoteBus, remotePfl));
  }
};

const std::array<const char*, 16> kAllBuses = {"master", "pgm-l", "pgm-r", "stream", "mon",   "aux-1",
                                               "aux-2",  "iso-1", "iso-2", "iso-3",  "iso-4", "iso-5",
                                               "iso-6",  "iso-7", "iso-8", "bus-1"};

bool sameBytes(const std::vector<float>& a, const std::vector<float>& b) {
  return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

bool everyFrameIs(const std::vector<float>& stereo, float left, float right) {
  if (stereo.empty()) return false;
  for (size_t i = 0; i + 1 < stereo.size(); i += 2)
    if (stereo[i] != left || stereo[i + 1] != right) return false;
  return true;
}

}  // namespace

// (a) The release gate for this change: PFL on a MUTED source changes what the
// monitor plays and nothing else. Two identical shows run the same ticks; the
// one with PFL renders guest-b at unity in the headphones while every bus
// (Program master and L/R, stream, mon, aux, every ISO) stays byte-identical.
TEST(AudioPfl, PflChangesOnlyTheMonitorOutputEveryBusIsByteIdentical) {
  Show plain("");
  Show pfl("guest-b");
  int compared = 0;
  for (int tick = 0; tick < 30; ++tick) {
    plain.tick();
    pfl.tick();
    for (const char* bus : kAllBuses) {
      ASSERT_TRUE(sameBytes(plain.core->audioBusTapPcm(bus), pfl.core->audioBusTapPcm(bus)))
          << "bus " << bus << " differs with PFL on, tick " << tick;
      if (!plain.core->audioBusTapPcm(bus).empty()) ++compared;
    }
    ASSERT_TRUE(sameBytes(plain.core->programAudioTapPcm(), pfl.core->programAudioTapPcm())) << "tick " << tick;
  }
  EXPECT_GT(compared, 100) << "the comparison must cover live buses, not empty ones";
  // The program carries guest-a only (guest-b is muted) ...
  EXPECT_FALSE(plain.core->programAudioTapPcm().empty());
  // ... the plain monitor plays mon (guest-a, panned) ...
  EXPECT_TRUE(sameBytes(plain.monitor->last, plain.core->audioBusTapPcm("mon")));
  // ... and the PFL monitor plays guest-b pre-fader: unity (not -10 dB), unmuted, mono on both sides.
  EXPECT_EQ(pfl.monitor->lastChannels, 2);
  EXPECT_TRUE(everyFrameIs(pfl.monitor->last, 0.20f, 0.20f)) << "PFL must be pre-fader, pre-mute";
}

// PFL is also pre-pan and pre-solo: guest-a is panned half left on air, PFL
// plays its own two channels untouched.
TEST(AudioPfl, PflIsPrePan) {
  Show show("guest-a");
  for (int tick = 0; tick < 10; ++tick) show.tick();
  EXPECT_TRUE(everyFrameIs(show.monitor->last, 0.30f, 0.10f));
  // On air it is panned: the right channel is attenuated by half.
  const auto& master = show.core->programAudioTapPcm();
  ASSERT_GE(master.size(), 2u);
  EXPECT_NEAR(master[master.size() - 1], 0.05f, 1e-4f);
}

// (b) Exactly one PFL at a time: selecting another source replaces the first,
// it is never a sum.
TEST(AudioPfl, SelectingASecondPflReplacesTheFirst) {
  Show show("guest-a");
  for (int tick = 0; tick < 10; ++tick) show.tick();
  ASSERT_TRUE(everyFrameIs(show.monitor->last, 0.30f, 0.10f));
  show.select("", "guest-b");
  for (int tick = 0; tick < 3; ++tick) show.tick();
  EXPECT_TRUE(everyFrameIs(show.monitor->last, 0.20f, 0.20f)) << "guest-b alone, no guest-a";
}

// (c) Clearing PFL returns the monitor to its selected source: the listened
// bus (aux-1) when one is selected, else mon.
TEST(AudioPfl, ClearingPflRestoresTheMonitorSelection) {
  Show show("guest-b", "aux-1");
  for (int tick = 0; tick < 10; ++tick) show.tick();
  ASSERT_TRUE(everyFrameIs(show.monitor->last, 0.20f, 0.20f));
  show.select("aux-1", "");
  show.tick();
  EXPECT_FALSE(show.core->audioBusTapPcm("aux-1").empty());
  EXPECT_TRUE(sameBytes(show.monitor->last, show.core->audioBusTapPcm("aux-1")));
  show.select("", "");
  show.tick();
  EXPECT_TRUE(sameBytes(show.monitor->last, show.core->audioBusTapPcm("mon")));
}

// A PFL source that delivers nothing is silence in the headphones, never a
// fallback to Program.
TEST(AudioPfl, PflOfAnAbsentSourceIsSilenceNotProgram) {
  Show show("nobody", "", "", "nobody");
  for (int tick = 0; tick < 10; ++tick) show.tick();
  EXPECT_FALSE(show.core->programAudioTapPcm().empty());
  EXPECT_TRUE(everyFrameIs(show.monitor->last, 0.0f, 0.0f));
  EXPECT_TRUE(everyFrameIs(show.core->audioBusTapPcm("rmon"), 0.0f, 0.0f));
  const auto frame = show.core->takeAudioMeterFrame();
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->monitor.source, "pfl:nobody");
  EXPECT_FALSE(frame->monitor.pflLive);
}

// ---------------------------------------------------------------------------
// The remote monitor bus "rmon" (owner ruling 2026-12-19): remote selections
// drive rmon only; the local monitor (mon, local listen, the local monitor
// output) is never changed by a remote action.
// ---------------------------------------------------------------------------

// The release gate for the remote path: a remote PFL on a MUTED source changes
// rmon and nothing else. Every program bus AND mon AND what the local monitor
// output plays stay byte-identical against a show with no remote selection.
TEST(AudioRemoteMonitor, RemotePflChangesOnlyRmonMonAndTheLocalMonitorAreUntouched) {
  Show plain("");
  Show remote("", "", "", "guest-b");
  int compared = 0;
  for (int tick = 0; tick < 30; ++tick) {
    plain.tick();
    remote.tick();
    for (const char* bus : kAllBuses) {
      ASSERT_TRUE(sameBytes(plain.core->audioBusTapPcm(bus), remote.core->audioBusTapPcm(bus)))
          << "bus " << bus << " differs with a remote PFL, tick " << tick;
      if (!plain.core->audioBusTapPcm(bus).empty()) ++compared;
    }
    ASSERT_TRUE(sameBytes(plain.core->programAudioTapPcm(), remote.core->programAudioTapPcm())) << "tick " << tick;
    ASSERT_TRUE(sameBytes(plain.monitor->last, remote.monitor->last)) << "local monitor output changed, tick " << tick;
  }
  EXPECT_GT(compared, 100);
  EXPECT_FALSE(remote.core->audioBusTapPcm("mon").empty());
  // rmon carries guest-b pre-fader (unity, unmuted, mono on both sides) ...
  EXPECT_TRUE(everyFrameIs(remote.core->audioBusTapPcm("rmon"), 0.20f, 0.20f));
  // ... while with no remote selection (and no WHIP monitor track) there is no rmon at all.
  EXPECT_TRUE(plain.core->audioBusTapPcm("rmon").empty());
}

// A remote bus selection: rmon is that bus; clearing it returns rmon to
// Program; the local monitor keeps playing mon throughout.
TEST(AudioRemoteMonitor, RemoteBusSelectionDrivesRmonOnly) {
  Show show("", "", "aux-1", "");
  for (int tick = 0; tick < 10; ++tick) show.tick();
  EXPECT_FALSE(show.core->audioBusTapPcm("aux-1").empty());
  EXPECT_TRUE(sameBytes(show.core->audioBusTapPcm("rmon"), show.core->audioBusTapPcm("aux-1")));
  EXPECT_TRUE(sameBytes(show.monitor->last, show.core->audioBusTapPcm("mon")));
  show.select("", "", "", "guest-a");
  show.tick();
  EXPECT_TRUE(everyFrameIs(show.core->audioBusTapPcm("rmon"), 0.30f, 0.10f)) << "remote PFL is pre-pan";
  EXPECT_TRUE(sameBytes(show.monitor->last, show.core->audioBusTapPcm("mon")));
  show.select("", "", "", "");
  show.tick();
  EXPECT_TRUE(show.core->audioBusTapPcm("rmon").empty()) << "no remote selection: rmon is not built";
  show.core->remoteAudioTapsForTest()->monitor.wanted.store(true);  // the WHIP monitor track listens
  show.tick();
  EXPECT_TRUE(sameBytes(show.core->audioBusTapPcm("rmon"), show.core->programAudioTapPcm())) << "pgm = Program";
}

// Review item 3: a sync the hold-last guard ignores (a transient empty matrix)
// still carries the monitor selections; they must never be dropped.
TEST(AudioRemoteMonitor, MonitorSelectionsSurviveTheHoldLastEmptySync) {
  Show show("");
  for (int tick = 0; tick < 5; ++tick) show.tick();
  (void)show.core->applyCommand(Json::Object{{"type", "sync-audio-routing-matrix"},
                                             {"sends", Json::Array{}},
                                             {"busSends", Json::Array{}},
                                             {"monitorBusId", ""},
                                             {"remoteMonitorPflSourceId", "guest-b"}});
  show.tick();
  EXPECT_FALSE(show.core->programAudioTapPcm().empty()) << "the routing itself was held";
  EXPECT_TRUE(everyFrameIs(show.core->audioBusTapPcm("rmon"), 0.20f, 0.20f)) << "the remote PFL was applied";
}

// Review item 4: with no console synced, Program is the mixer's default mix,
// and rmon's pgm must carry it, never silence while Program has audio.
TEST(AudioRemoteMonitor, RmonProgramFollowsTheProgramSourceWithoutAConsole) {
  auto modules = corevideo::modules::createStubModules();
  corevideo::core::MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({std::make_shared<ConstantGuest>("guest-a", std::vector<float>{0.30f, 0.10f})});
  core.remoteAudioTapsForTest()->monitor.wanted.store(true);  // someone listens to rmon (pgm)
  std::mutex coreMutex;
  for (int tick = 0; tick < 10; ++tick) core.renderAudioOutputTick(coreMutex);
  EXPECT_TRUE(core.programAudioTapPcm().empty()) << "no console: no routed master";
  const auto& rmon = core.audioBusTapPcm("rmon");
  ASSERT_FALSE(rmon.empty());
  float peak = 0.0f;
  for (const float sample : rmon) peak = std::max(peak, std::fabs(sample));
  EXPECT_GT(peak, 0.05f) << "rmon pgm is the mixer's program mix, not silence";
}

// Review item 2: a media clip with its own send but no strip of its own is
// mixed through the "media" strip (addRoutedSource's alias), so it meters as
// "media" and pfl:media plays it.
TEST(AudioRemoteMonitor, AliasedClipMetersAndListensAsItsStrip) {
  auto modules = corevideo::modules::createStubModules();
  auto* monitor = new CapturingMonitor();
  modules.monitorOutput.reset(monitor);
  corevideo::core::MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({std::make_shared<ConstantGuest>("media:clip-x", std::vector<float>{0.25f, 0.15f})});
  (void)core.applyCommands(Json::Array{
      Json::Object{{"type", "sync-participant-audio-mix"}, {"limiterEnabled", true},
                   {"channels", Json::Array{strip("media", false, -6.0, 0.0)}}},
      Json::Object{{"type", "sync-audio-routing-matrix"},
                   {"sends", Json::Array{send("media:clip-x", "master")}},
                   {"busSends", Json::Array{}},
                   {"remoteMonitorPflSourceId", "media"}}});
  std::mutex coreMutex;
  for (int tick = 0; tick < 10; ++tick) core.renderAudioOutputTick(coreMutex);
  EXPECT_FALSE(core.programAudioTapPcm().empty()) << "the clip is on air through the media strip";
  EXPECT_TRUE(everyFrameIs(core.audioBusTapPcm("rmon"), 0.25f, 0.15f)) << "pfl:media plays the aliased clip";
  const auto frame = core.takeAudioMeterFrame();
  ASSERT_TRUE(frame.has_value());
  const corevideo::core::AudioMeterReading* media = nullptr;
  for (const auto& reading : frame->strips) {
    if (reading.id == "media") media = &reading;
    EXPECT_NE(reading.id, "media:clip-x") << "metered under its strip, not its source id";
  }
  ASSERT_NE(media, nullptr);
  EXPECT_NEAR(*media->inputPeakDbfs, dbfs(0.25), 0.01);
  EXPECT_NEAR(*media->peakDbfs, dbfs(0.25 * std::pow(10.0, -6.0 / 20.0)), 0.01) << "post-fader at -6 dB";
}

// Verification item 4 at the engine: the mixer's channel sync reserves one
// full meter per strip on the command thread; the audio worker allocates none.
TEST(AudioRemoteMonitor, TheAudioWorkerAllocatesNoStripMeters) {
  Show show("", "", "", "guest-b");
  for (int tick = 0; tick < 30; ++tick) show.tick();
  EXPECT_GE(show.core->audioMeterOwnedStripMetersForTest(), 2u);
  EXPECT_EQ(show.core->audioMeterWorkerAllocationsForTest(), 0u);
}

// Verification item 5: when every strip is muted the program is digital
// silence, and the master meters the floor (LUFS M included), exactly as a
// muted strip does; never null, never the last loud value.
TEST(AudioRemoteMonitor, AnAllMutedConsoleMetersTheMasterAtTheFloor) {
  Show show("");
  for (int tick = 0; tick < 30; ++tick) show.tick();
  (void)show.core->takeAudioMeterFrame();
  (void)show.core->applyCommand(Json::Object{
      {"type", "sync-participant-audio-mix"}, {"limiterEnabled", true},
      {"channels", Json::Array{strip("guest-a", true, 0.0, -0.5), strip("guest-b", true, -10.0, 0.0)}}});
  for (int tick = 0; tick < 30; ++tick) show.tick();  // 600 ms: past the momentary window
  const auto frame = show.core->takeAudioMeterFrame();
  ASSERT_TRUE(frame.has_value());
  const corevideo::core::AudioMeterReading* master = nullptr;
  for (const auto& bus : frame->buses) if (bus.id == "master") master = &bus;
  ASSERT_NE(master, nullptr) << "the master is listed while silent";
  EXPECT_EQ(*master->peakDbfs, corevideo::modules::kAudioDbfsFloor);
  ASSERT_TRUE(master->lufsM.has_value());
  EXPECT_EQ(*master->lufsM, corevideo::modules::kAudioDbfsFloor);
}

// #1476 integration: the WHIP publisher's monitor-audio track reads the remote
// monitor bus by its own constant; it must name the same bus, and with the track
// wanted, a remote PFL reaches its ring exactly as rmon carries it (48 kHz
// interleaved stereo), never the local mon.
TEST(AudioRemoteMonitor, TheWhipMonitorTrackReadsRmon) {
  EXPECT_TRUE(std::string_view(corevideo::modules::kRemoteMonitorBusId) == corevideo::core::kRemoteMonitorBusId);
  Show show("", "", "", "guest-b");
  auto taps = show.core->remoteAudioTapsForTest();
  ASSERT_NE(taps, nullptr);
  for (int tick = 0; tick < 10; ++tick) show.tick();  // past the Zoom feed's priming
  taps->monitor.wanted.store(true);
  for (int tick = 0; tick < 10; ++tick) show.tick();
  int blocks = 0;
  bool allGuestB = true;
  while (const auto* block = taps->monitor.peek()) {
    ++blocks;
    EXPECT_EQ(block->sampleRate, 48000);
    for (int i = 0; i < block->frames * 2; ++i) allGuestB &= block->pcm[static_cast<size_t>(i)] == 0.20f;
    taps->monitor.release();
  }
  EXPECT_GT(blocks, 0) << "the WHIP monitor ring received rmon";
  EXPECT_TRUE(allGuestB) << "it carries the remote PFL (guest-b pre-fader), not mon (guest-a)";
}

// Verification item 5: rmon is a monitor feed, not a routed bus. It is built
// only while used, and even then it never appears among the routed buses or
// the snapshot's bus taps (the "no routed PCM" diagnostics).
TEST(AudioRemoteMonitor, RmonIsBuiltOnlyWhileUsedAndNeverCountsAsARoutedBus) {
  Show idle("");
  for (int tick = 0; tick < 10; ++tick) idle.tick();
  EXPECT_TRUE(idle.core->audioBusTapPcm("rmon").empty());
  Show used("", "", "", "guest-b");
  for (int tick = 0; tick < 10; ++tick) used.tick();
  EXPECT_FALSE(used.core->audioBusTapPcm("rmon").empty());
  const auto ids = used.core->routedAudioBusIds();
  EXPECT_TRUE(std::find(ids.begin(), ids.end(), "rmon") == ids.end());
  EXPECT_TRUE(std::find(ids.begin(), ids.end(), "master") != ids.end());
  const auto state = used.core->sessionState();
  for (const auto& tap : state.get("audioRoutingMatrix")->get("busTaps")->asArray())
    EXPECT_NE(tap.getString("busId"), "rmon");
}

// Verification item 3: a strip replaced within the 5 s prune window (the old
// one still holds its meter) costs the audio worker no allocation: the mix
// sync reserves for every meter in use plus headroom.
TEST(AudioRemoteMonitor, AStripReplacedWithinThePruneWindowAllocatesNothingOnTheWorker) {
  auto modules = corevideo::modules::createStubModules();
  corevideo::core::MediaCore core(std::move(modules));
  core.useZoomSourcesForTest({std::make_shared<ConstantGuest>("guest-a", std::vector<float>{0.3f, 0.1f}),
                              std::make_shared<ConstantGuest>("guest-b", std::vector<float>{0.2f}),
                              std::make_shared<ConstantGuest>("guest-c", std::vector<float>{0.1f})});
  const auto mix = [&](const char* second) {
    (void)core.applyCommand(Json::Object{{"type", "sync-participant-audio-mix"}, {"limiterEnabled", true},
                                         {"channels", Json::Array{strip("guest-a", false, 0.0, 0.0), strip(second, false, 0.0, 0.0)}}});
  };
  mix("guest-b");
  (void)core.applyCommand(routing("", "", "", ""));
  std::mutex coreMutex;
  for (int tick = 0; tick < 20; ++tick) core.renderAudioOutputTick(coreMutex);
  // Replace b with c. The mix sync is repeated past the core's hold-last (25 syncs), so b really leaves the
  // channel list while its meter still waits out the 5 s prune; c needs a second meter right then.
  for (int sync = 0; sync < 30; ++sync) mix("guest-c");
  for (int tick = 0; tick < 20; ++tick) core.renderAudioOutputTick(coreMutex);
  const auto frame = core.takeAudioMeterFrame();
  ASSERT_TRUE(frame.has_value());
  bool sawC = false;
  for (const auto& reading : frame->strips) sawC |= reading.id == "guest-c";
  EXPECT_TRUE(sawC) << "the replacement strip is metered";
  EXPECT_EQ(core.audioMeterWorkerAllocationsForTest(), 0u) << "its meter came from the reserve, not the audio worker";
}

// rmon is monitor-only: no routing send can target it.
TEST(AudioRemoteMonitor, NoSendCanTargetRmon) {
  Show show("");
  (void)show.core->applyCommand(Json::Object{
      {"type", "sync-audio-routing-matrix"},
      {"sends", Json::Array{send("guest-a", "master"), send("guest-b", "rmon")}},
      {"busSends", Json::Array{}}});
  show.core->remoteAudioTapsForTest()->monitor.wanted.store(true);
  for (int tick = 0; tick < 10; ++tick) show.tick();
  EXPECT_TRUE(sameBytes(show.core->audioBusTapPcm("rmon"), show.core->programAudioTapPcm()))
      << "a send naming rmon is refused: rmon stays Program";
}

// The fast meters see every strip pre-fader (a muted strip still meters) and
// say what the monitor rendered.
TEST(AudioPfl, MeterFrameCarriesPostFaderStripsInputLevelsBusesAndTheRemoteMonitor) {
  Show show("", "", "", "guest-b");
  for (int tick = 0; tick < 30; ++tick) show.tick();  // 600 ms
  const auto frame = show.core->takeAudioMeterFrame();
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->monitor.source, "pfl:guest-b");
  EXPECT_TRUE(frame->monitor.pflLive);
  const auto stripFor = [&](const std::string& id) -> const corevideo::core::AudioMeterReading* {
    for (const auto& reading : frame->strips) if (reading.id == id) return &reading;
    return nullptr;
  };
  // Post-fader (owner ruling): muted guest-b contributes silence ...
  const auto* b = stripFor("guest-b");
  ASSERT_NE(b, nullptr) << "a muted strip still meters";
  EXPECT_EQ(*b->peakDbfs, corevideo::modules::kAudioDbfsFloor);
  EXPECT_TRUE(b->lufsM.has_value());
  EXPECT_FALSE(b->lufsS.has_value());
  // ... while its pre-fader input, the signal PFL plays, is the input* fields.
  ASSERT_TRUE(b->inputPeakDbfs.has_value());
  EXPECT_NEAR(*b->inputPeakDbfs, dbfs(0.20), 0.01);
  EXPECT_NEAR(*b->inputRmsDbfs, dbfs(0.20), 0.01);
  // guest-a on air at unity, panned half left: L 0.30, R 0.10 * 0.5.
  const auto* a = stripFor("guest-a");
  ASSERT_NE(a, nullptr);
  EXPECT_NEAR(*a->peakDbfs, dbfs(0.30), 0.01);
  EXPECT_NEAR(*a->rmsDbfs, dbfs(std::sqrt((0.30 * 0.30 + 0.05 * 0.05) / 2.0)), 0.01);
  bool sawRmon = false;
  for (const auto& bus : frame->buses) sawRmon |= bus.id == "rmon";
  EXPECT_TRUE(sawRmon) << "rmon is metered like any bus";
  bool sawMaster = false;
  for (const auto& bus : frame->buses) {
    if (bus.id != "master") continue;
    sawMaster = true;
    EXPECT_TRUE(bus.peakDbfs.has_value());
    EXPECT_TRUE(bus.truePeakDbfs.has_value());
  }
  EXPECT_TRUE(sawMaster);
  EXPECT_FALSE(show.core->takeAudioMeterFrame().has_value()) << "taken: the next frame waits for a tick";
}

// ---------------------------------------------------------------------------
// (e) Cadence: the core writes `audio-meters` at >= 25 Hz on its own lane.
// ---------------------------------------------------------------------------

namespace {

// stdin that stays open until released (the server stops when input closes).
struct HeldInput : std::streambuf {
  std::latch release{1};
  int underflow() override {
    release.wait();
    return traits_type::eof();
  }
};

struct MeterObserver : std::stringbuf {
  std::mutex mutex;
  std::vector<std::chrono::steady_clock::time_point> arrivals;
  std::string pending;
  std::streamsize xsputn(const char* data, std::streamsize count) override {
    {
      std::lock_guard lock(mutex);
      pending.append(data, static_cast<size_t>(count));
      size_t newline;
      while ((newline = pending.find('\n')) != std::string::npos) {
        if (pending.substr(0, newline).find("\"type\":\"audio-meters\"") != std::string::npos)
          arrivals.push_back(std::chrono::steady_clock::now());
        pending.erase(0, newline + 1);
      }
    }
    return count;
  }
  int overflow(int ch) override {
    if (ch != traits_type::eof()) {
      const char c = static_cast<char>(ch);
      xsputn(&c, 1);
    }
    return ch;
  }
};

}  // namespace

// The cadence as LOGIC (CI-stable): the pump's absolute-deadline schedule over
// 10 simulated seconds, with every wake late by a jittered 0-30 ms, still
// issues >= 25 takes per second, and never bursts after a stall.
TEST(AudioMeterChannel, ThePumpScheduleRunsAtAtLeast25HzOnASimulatedClock) {
  using Clock = std::chrono::steady_clock;
  const Clock::time_point start{};
  Clock::time_point deadline = start;
  Clock::time_point now = start;
  int takes = 0;
  unsigned jitter = 12345;
  while (now - start < std::chrono::seconds(10)) {
    deadline = corevideo::core::nextAudioMeterDeadline(deadline, now);
    ++takes;
    jitter = jitter * 1103515245u + 12345u;
    now = std::max(now, deadline) + std::chrono::milliseconds((jitter >> 16) % 31);  // a late wake
  }
  const double hz = takes / 10.0;
  std::printf("[audio-meters schedule] %d takes in 10 simulated s = %.2f Hz\n", takes, hz);
  EXPECT_GE(hz, 25.0);
  EXPECT_LE(hz, 1000.0 / corevideo::core::kAudioMeterFrameInterval.count() + 0.2) << "never faster than the interval";
  // A 2 s stall resumes from now: no burst of 50 catch-up frames.
  const auto stalled = corevideo::core::nextAudioMeterDeadline(deadline, deadline + std::chrono::seconds(2));
  EXPECT_TRUE(stalled == deadline + std::chrono::seconds(2));
}

// The board side of the cadence: the worker ticks at 50 Hz and the pump takes
// every 38 ms; every take after the first tick yields exactly one frame, and
// no worker tick is lost or counted twice (frames carry every tick).
TEST(AudioMeterChannel, EveryPumpTakeAfterAWorkerTickYieldsOneFrameWithEveryTick) {
  corevideo::core::AudioMeterBoard board;
  const auto pcm = stereoSine(1000.0, -23.0, 960);
  int frames = 0;
  std::uint64_t ticksInFrames = 0;
  int workerTicks = 0;
  const int simulatedMs = 10000;
  const int interval = static_cast<int>(corevideo::core::kAudioMeterFrameInterval.count());
  for (int ms = 0, nextTick = 0, nextTake = interval; ms <= simulatedMs; ++ms) {
    if (ms == nextTick) {
      board.observeStrip("guest", pcm.data(), 960, 2, 48000);
      board.endTick(960, {});
      ++workerTicks;
      nextTick += 20;
    }
    if (ms == nextTake) {
      if (auto frame = board.take()) {
        ++frames;
        ticksInFrames += frame->ticks;
      }
      nextTake += interval;
    }
  }
  std::printf("[audio-meters board] %d frames, %d worker ticks in %d simulated ms\n", frames, workerTicks, simulatedMs);
  EXPECT_EQ(frames, simulatedMs / interval);
  EXPECT_GE(frames * 1000.0 / simulatedMs, 25.0);
  EXPECT_LE(ticksInFrames, static_cast<std::uint64_t>(workerTicks));
  EXPECT_GE(ticksInFrames + 2, static_cast<std::uint64_t>(workerTicks)) << "at most the ticks after the last take are pending";
}

// REALTIME (wall clock, a real JsonRpcServer's stdout; COREVIDEO_REALTIME_TEST_FILTER
// on Apple, skipped in sanitizer / Debug builds): the end-to-end rate. The
// schedule and the board are proven on a simulated clock above.
TEST(AudioMeterChannel, CoreWritesAudioMetersAtAtLeast25Hz) {
  if (skipTimingBudget("AudioMeterChannel.CoreWritesAudioMetersAtAtLeast25Hz")) return;
  corevideo::core::MediaCore core(corevideo::modules::createStubModules());
  core.useZoomSourcesForTest({std::make_shared<ConstantGuest>("guest-a", std::vector<float>{0.3f, 0.1f})});
  corevideo::rpc::JsonRpcServer server(core);
  HeldInput held;
  std::istream input(&held);
  MeterObserver observer;
  std::ostream output(&observer);
  auto run = std::async(std::launch::async, [&] { server.run(input, output); });
  std::this_thread::sleep_for(std::chrono::milliseconds(3000));
  held.release.count_down();
  run.get();
  std::vector<std::chrono::steady_clock::time_point> arrivals;
  {
    std::lock_guard lock(observer.mutex);
    arrivals = observer.arrivals;
  }
  ASSERT_GE(arrivals.size(), 20u) << "the meters channel never ran";
  // Steady state: skip the first half second of start-up.
  const auto start = arrivals.front() + std::chrono::milliseconds(500);
  std::vector<std::chrono::steady_clock::time_point> steady;
  for (const auto& at : arrivals) if (at >= start) steady.push_back(at);
  ASSERT_GE(steady.size(), 2u);
  const double seconds = std::chrono::duration<double>(steady.back() - steady.front()).count();
  const double hz = static_cast<double>(steady.size() - 1) / seconds;
  std::printf("[audio-meters] %zu frames in %.3f s = %.2f Hz\n", steady.size() - 1, seconds, hz);
  EXPECT_GE(hz, 25.0);
}

// ---------------------------------------------------------------------------
// CPU: the added per-tick cost of metering 16 stereo strips plus the program
// bus (BS.1770 M/S + 4x true peak each) and 15 level-only buses.
// ---------------------------------------------------------------------------

// REALTIME cost budgets (COREVIDEO_REALTIME_TEST_FILTER on Apple; the budget is
// skipped in sanitizer / Debug builds, the cost is still measured and printed).
TEST(AudioMeterCost, SixteenStripsFitComfortablyInTheAudioTick) {
  corevideo::core::AudioMeterBoard board;
  std::vector<std::vector<float>> strips;
  for (int s = 0; s < 16; ++s) strips.push_back(stereoSine(200.0 + 50.0 * s, -20.0, 960, 0.1 * s));
  const auto bus = stereoSine(1000.0, -18.0, 960);
  const std::array<const char*, 15> buses = {"pgm-l", "pgm-r", "stream", "mon", "aux-1", "aux-2", "iso-1", "iso-2",
                                             "iso-3", "iso-4", "iso-5", "iso-6", "iso-7", "iso-8", "bus-1"};
  constexpr int kTicks = 500;  // 10 s of audio
  const auto t0 = std::chrono::steady_clock::now();
  for (int tick = 0; tick < kTicks; ++tick) {
    for (int s = 0; s < 16; ++s) board.observeStrip("strip-" + std::to_string(s), strips[s].data(), 960, 2, 48000);
    board.observeBus("master", bus.data(), 960, 2, 48000, true, -23.0);
    for (const char* id : buses) board.observeBus(id, bus.data(), 960, 2, 48000, false);
    board.endTick(960, {});
    if (tick % 2 == 1) {
      const auto frame = board.take();
      if (frame) (void)corevideo::rpc::audioMeterFrameJson(*frame).stringify();
    }
  }
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const double usPerTick = seconds * 1e6 / kTicks;
  const double corePercent = usPerTick / 20000.0 * 100.0;
  std::printf("[audio-meter-cost] 16 strips + master + 15 buses: %.1f us per 20 ms tick = %.2f%% of one core\n",
              usPerTick, corePercent);
  if (skipTimingBudget("AudioMeterCost.SixteenStripsFitComfortablyInTheAudioTick")) return;
  EXPECT_LT(usPerTick, 4000.0) << "metering must stay well inside the 20 ms audio tick";
}

// Review item 8: a muted strip's silence takes the cheap path.
TEST(AudioMeterCost, SixteenMutedStripsAreCheap) {
  corevideo::core::AudioMeterBoard board;
  const auto input = stereoSine(300.0, -20.0, 960);
  constexpr int kTicks = 500;
  const auto t0 = std::chrono::steady_clock::now();
  for (int tick = 0; tick < kTicks; ++tick) {
    for (int s = 0; s < 16; ++s) {
      const std::string id = "strip-" + std::to_string(s);
      board.observeStripSilence(id, 960, 48000);
      board.observeStripInput(id, input.data(), 960, 2);
    }
    board.endTick(960, {});
    if (tick % 2 == 1) (void)board.take();
  }
  const double usPerTick =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() * 1e6 / kTicks;
  std::printf("[audio-meter-cost] 16 muted strips: %.1f us per 20 ms tick\n", usPerTick);
  if (skipTimingBudget("AudioMeterCost.SixteenMutedStripsAreCheap")) return;
  EXPECT_LT(usPerTick, 1000.0) << "the silence path must stay far below a live strip's cost";
}
