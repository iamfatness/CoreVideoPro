// The Zoom feed in the audio engine (#1538 phase 2, docs/reference/zoom-feed.md):
// the return that feeds meeting B never carries B's own sound (the `zoom-feed`
// strip), in either mode; the feed's audio is delayed like Program recording
// audio and stamped with the Program tick clock.

#include "core/MediaCore.h"
#include "modules/Interfaces.h"
#include "modules/ZoomFeedOutbound.h"
#include "rpc/Json.h"

#include "feed-ipc.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

using corevideo::rpc::Json;

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;

class SineGuest final : public corevideo::core::ISource {
 public:
  SineGuest(std::string id, double hz, double dbfs) : id_(std::move(id)), hz_(hz), amplitude_(std::pow(10.0, dbfs / 20.0)) {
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
    frame.channels = 1;
    frame.sampleCount = 960;
    frame.timestampMs = ++tick_ * 20;
    frame.pcm.resize(960);
    for (size_t i = 0; i < 960; ++i, ++cursor_)
      frame.pcm[i] = static_cast<float>(amplitude_ * std::sin(2.0 * kPi * hz_ * static_cast<double>(cursor_) / kRate));
    return {std::move(frame)};
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }

 private:
  std::string id_;
  double hz_;
  double amplitude_;
  corevideo::core::SourceDescriptor descriptor_;
  int64_t tick_ = 0;
  uint64_t cursor_ = 0;
};

Json strip(const std::string& id) {
  return Json::Object{{"participantId", id}, {"inputLevel", 0}, {"muted", false}, {"noiseSuppression", false},
                      {"manualGainDb", 0.0}, {"pan", 0.0}, {"solo", false},
                      {"pluginInserts", Json::Array{}}, {"insertSettings", Json::Object{}}};
}

Json send(const std::string& source, const std::string& bus, double gainDb = 0.0) {
  return Json::Object{{"sourceId", source}, {"busId", bus}, {"gainDb", gainDb}, {"busPluginInserts", Json::Array{}}};
}

Json returnConfig(const std::string& busId, const std::string& mode) {
  return Json::Object{{"busId", busId}, {"mode", mode}, {"exclude", Json::Array{}}, {"levelDb", 0.0}, {"muted", false}};
}

struct Matrix {
  Json::Array sends;
  Json::Array busSends;
  Json::Array returns;
};

// A on strip "guest-a" (1 kHz), meeting B's sound on strip "zoom-feed" (440 Hz),
// both into Program; every return Program-minus with nothing excluded.
Matrix feedMatrix() {
  Matrix matrix;
  for (const char* bus : {"master", "pgm-l", "pgm-r", "stream", "mon"}) {
    matrix.sends.push_back(send("guest-a", bus));
    matrix.sends.push_back(send("zoom-feed", bus));
  }
  matrix.returns.push_back(returnConfig("ret-1", "program-minus"));
  matrix.returns.push_back(returnConfig("ret-2", "program-minus"));
  return matrix;
}

struct Show {
  std::unique_ptr<corevideo::core::MediaCore> core;
  std::mutex coreMutex;
  std::map<std::string, std::vector<float>> captured;

  explicit Show(const Matrix& matrix) {
    core = std::make_unique<corevideo::core::MediaCore>(corevideo::modules::createStubModules());
    core->useZoomSourcesForTest({std::make_shared<SineGuest>("guest-a", 1000.0, -20.0),
                                 std::make_shared<SineGuest>("zoom-feed", 440.0, -20.0)});
    (void)core->applyCommands(Json::Array{
        Json::Object{{"type", "sync-participant-audio-mix"}, {"limiterEnabled", true},
                     {"mastering", Json::Object{{"enabled", false}, {"targetLufs", -16.0}}},
                     {"channels", Json::Array{strip("guest-a"), strip("zoom-feed")}}},
        Json::Object{{"type", "sync-audio-routing-matrix"}, {"sends", matrix.sends}, {"busSends", matrix.busSends},
                     {"monitorBusId", ""}, {"monitorPflSourceId", ""}, {"remoteMonitorBusId", ""},
                     {"remoteMonitorPflSourceId", ""}, {"returns", matrix.returns}}});
  }
  void run(int ticks, int keep, std::initializer_list<const char*> buses) {
    for (int index = 0; index < ticks; ++index) {
      core->renderAudioOutputTick(coreMutex);
      if (index < ticks - keep) continue;
      for (const char* bus : buses) {
        const auto& pcm = core->audioBusTapPcm(bus);
        auto& out = captured[bus];
        out.insert(out.end(), pcm.begin(), pcm.end());
      }
    }
  }
};

double toneDbfs(const std::vector<float>& stereo, double hz) {
  const size_t frames = stereo.size() / 2;
  if (frames == 0) return -200.0;
  double re = 0.0, im = 0.0;
  for (size_t i = 0; i < frames; ++i) {
    const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(frames - 1));
    const double phase = 2.0 * kPi * hz * static_cast<double>(i) / kRate;
    re += stereo[i * 2] * w * std::cos(phase);
    im += stereo[i * 2] * w * std::sin(phase);
  }
  const double amplitude = 2.0 * std::sqrt(re * re + im * im) / (0.5 * static_cast<double>(frames));
  return amplitude <= 0.0 ? -200.0 : 20.0 * std::log10(amplitude);
}

std::string uniqueToken(const char* name) {
  return std::string(name) + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

}  // namespace

// Spec §6.3: B's sound comes back as the Zoom feed strip and is excluded, by
// the core, from the return that feeds B. The operator excluded nothing.
TEST(ZoomFeedTone, ToneProof_FeedReturnExcludesZoomFeedStrip) {
  Show show(feedMatrix());
  show.core->zoomFeedForTest()->setLiveForTest("ret-1", nullptr);
  show.run(50, 25, {"master", "ret-1", "ret-2"});
  const auto& master = show.captured["master"];
  const auto& ret1 = show.captured["ret-1"];
  ASSERT_EQ(ret1.size(), master.size());
  ASSERT_FALSE(ret1.empty());
  EXPECT_NEAR(toneDbfs(master, 1000.0), -20.0, 0.5) << "Program has A";
  EXPECT_NEAR(toneDbfs(master, 440.0), -20.0, 0.5) << "Program has B's guest (the Zoom feed strip)";
  EXPECT_NEAR(toneDbfs(ret1, 1000.0), toneDbfs(master, 1000.0), 0.1) << "the feed's return carries A at Program's level";
  EXPECT_LE(toneDbfs(ret1, 440.0), -90.0) << "and never B's own sound";
  EXPECT_NEAR(toneDbfs(show.captured["ret-2"], 440.0), -20.0, 0.5) << "other returns still carry the Zoom feed";
}

TEST(ZoomFeedTone, ManualFeedReturnDropsZoomFeedCrosspoint) {
  auto matrix = feedMatrix();
  matrix.returns.clear();
  matrix.returns.push_back(returnConfig("ret-1", "manual"));
  matrix.sends.push_back(send("guest-a", "ret-1"));
  matrix.sends.push_back(send("zoom-feed", "ret-1"));
  Show show(matrix);
  show.core->zoomFeedForTest()->setLiveForTest("ret-1", nullptr);
  show.run(50, 25, {"ret-1"});
  EXPECT_NEAR(toneDbfs(show.captured["ret-1"], 1000.0), -20.0, 0.5);
  EXPECT_LE(toneDbfs(show.captured["ret-1"], 440.0), -90.0) << "an operator crosspoint cannot send B back to B";
}

TEST(ZoomFeedTone, AuxCarryingZoomFeedIsNotMirroredIntoFeedReturn) {
  Matrix matrix;
  matrix.sends.push_back(send("guest-a", "master"));
  matrix.sends.push_back(send("zoom-feed", "aux-1"));
  matrix.busSends.push_back(Json::Object{{"fromBusId", "aux-1"}, {"toBusId", "master"}, {"gainDb", 0.0}});
  matrix.returns.push_back(returnConfig("ret-1", "program-minus"));
  Show show(matrix);
  show.core->zoomFeedForTest()->setLiveForTest("ret-1", nullptr);
  show.run(50, 25, {"master", "ret-1"});
  EXPECT_NEAR(toneDbfs(show.captured["master"], 440.0), -20.0, 0.5);
  EXPECT_LE(toneDbfs(show.captured["ret-1"], 440.0), -90.0);
}

TEST(ZoomFeedTone, WithoutAFeedTheReturnCarriesTheStrip) {
  Show show(feedMatrix());
  show.run(50, 25, {"ret-1"});
  EXPECT_NEAR(toneDbfs(show.captured["ret-1"], 440.0), -20.0, 0.5) << "no feed, no automatic exclusion";
}

// The feed's audio is the return delayed by the Program buffer (as Program
// recording audio is), one 960-frame block per tick, stamped with the tick.
TEST(ZoomFeedTone, FeedAudioIsTheReturnStampedWithTheTick) {
  const auto token = uniqueToken("feed-tone");
  auto outbound = std::make_shared<corevideo::modules::ZoomFeedOutbound>(token);
  ASSERT_TRUE(outbound->ok());
  ShmRegion region;
  ASSERT_TRUE(shm_region_open_read(region, feed_audio_region_name(token), feed_audio_region_size()));
  Show show(feedMatrix());
  show.core->zoomFeedForTest()->setLiveForTest("ret-1", outbound);
  const auto before = std::chrono::steady_clock::now().time_since_epoch().count() / 100;
  show.run(50, 25, {"ret-1"});
  const auto after = std::chrono::steady_clock::now().time_since_epoch().count() / 100;
  EXPECT_EQ(outbound->counters().audioBlocks, 50u);
  uint32_t next = 0;
  uint64_t lost = 0;
  FeedAudioBlock block;
  std::vector<float> fed;
  int64_t lastPts = 0;
  while (feed_audio_read(region.ptr, next, block, lost)) {
    EXPECT_GE(block.pts100ns, before);
    EXPECT_LE(block.pts100ns, after);
    EXPECT_GT(block.pts100ns, lastPts) << "monotonic tick stamps";
    lastPts = block.pts100ns;
    if (next > 25)
      for (auto sample : block.pcm) fed.push_back(static_cast<float>(sample) / 32767.0f);
  }
  EXPECT_EQ(lost, 0u);
  EXPECT_NEAR(toneDbfs(fed, 1000.0), -20.0, 0.5) << "the feed carries A";
  EXPECT_LE(toneDbfs(fed, 440.0), -80.0) << "and not B (16-bit floor)";
  shm_region_destroy(region);
}

#if !defined(__APPLE__)
namespace {

// Records whether each render plan armed the Program NV12 tap.
class TapSpyCompositor final : public corevideo::modules::ICompositor {
 public:
  TapSpyCompositor(std::unique_ptr<ICompositor> inner, std::vector<bool>& taps) : inner_(std::move(inner)), taps_(taps) {}
  std::string rendererName() const override { return inner_->rendererName(); }
  corevideo::modules::ProgramFrame render(const corevideo::modules::CompositorRenderPlan& plan,
                                          const std::vector<corevideo::modules::VideoFrame>& frames) override {
    taps_.push_back(plan.fullProgramReadback);
    return inner_->render(plan, frames);
  }

 private:
  std::unique_ptr<ICompositor> inner_;
  std::vector<bool>& taps_;
};

}  // namespace

// The feed's picture is the Program NV12 tap, so a live feed arms it even when
// no recording, stream or virtual camera does.
TEST(ZoomFeedTone, LiveFeedArmsTheProgramTap) {
  std::vector<bool> taps;
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = std::make_unique<TapSpyCompositor>(std::move(modules.compositor), taps);
  corevideo::core::MediaCore core(std::move(modules));
  core.renderDisplayTick();
  ASSERT_FALSE(taps.empty());
  EXPECT_FALSE(taps.back()) << "nothing wants Program: no tap";
  core.zoomFeedForTest()->setLiveForTest("ret-1", nullptr);
  core.renderDisplayTick();
  EXPECT_TRUE(taps.back()) << "the live feed arms the tap";
}
#endif
