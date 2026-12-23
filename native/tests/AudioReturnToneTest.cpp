// Audio return buses (#1538) in the engine: the spec §7 tone proof and the
// processing order. docs/reference/audio-returns.md.
//
// A 1 kHz tone on strip A and 440 Hz on strip B, B excluded from ret-1:
// ret-1 carries A at Program's level and no B (<= -90 dBFS); Program has both.

#include "core/AudioMeterBoard.h"
#include "core/MediaCore.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

using corevideo::rpc::Json;

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;

// An audio-only guest playing a continuous mono sine, 20 ms per poll.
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

Json strip(const std::string& id, bool muted = false) {
  return Json::Object{{"participantId", id}, {"inputLevel", 0}, {"muted", muted}, {"noiseSuppression", false},
                      {"manualGainDb", 0.0}, {"pan", 0.0}, {"solo", false},
                      {"pluginInserts", Json::Array{}}, {"insertSettings", Json::Object{}}};
}

Json send(const std::string& source, const std::string& bus, double gainDb = 0.0) {
  return Json::Object{{"sourceId", source}, {"busId", bus}, {"gainDb", gainDb}, {"busPluginInserts", Json::Array{}}};
}

Json returnConfig(const std::string& busId, const std::string& mode, std::vector<std::string> exclude,
                  double levelDb = 0.0, bool muted = false) {
  Json::Array ids;
  for (auto& id : exclude) ids.emplace_back(id);
  return Json::Object{{"busId", busId}, {"mode", mode}, {"exclude", ids}, {"levelDb", levelDb}, {"muted", muted}};
}

struct Matrix {
  Json::Array sends;
  Json::Array busSends;
  Json::Array returns;
};

Json routing(const Matrix& matrix) {
  return Json::Object{{"type", "sync-audio-routing-matrix"}, {"sends", matrix.sends},
                      {"busSends", matrix.busSends}, {"monitorBusId", ""}, {"monitorPflSourceId", ""},
                      {"remoteMonitorBusId", ""}, {"remoteMonitorPflSourceId", ""}, {"returns", matrix.returns}};
}

Matrix defaultMatrix() {
  Matrix matrix;
  for (const char* bus : {"master", "pgm-l", "pgm-r", "stream", "mon"}) {
    matrix.sends.push_back(send("guest-a", bus));
    matrix.sends.push_back(send("guest-b", bus));
  }
  return matrix;
}

struct Show {
  std::unique_ptr<corevideo::core::MediaCore> core;
  std::mutex coreMutex;
  std::map<std::string, std::vector<float>> captured;

  explicit Show(const Matrix& matrix, bool mastering = false) {
    auto modules = corevideo::modules::createStubModules();
    core = std::make_unique<corevideo::core::MediaCore>(std::move(modules));
    core->useZoomSourcesForTest({std::make_shared<SineGuest>("guest-a", 1000.0, -20.0),
                                 std::make_shared<SineGuest>("guest-b", 440.0, -20.0)});
    (void)core->applyCommands(Json::Array{
        Json::Object{{"type", "sync-participant-audio-mix"}, {"limiterEnabled", true},
                     {"mastering", Json::Object{{"enabled", mastering}, {"targetLufs", -16.0}}},
                     {"channels", Json::Array{strip("guest-a"), strip("guest-b")}}},
        routing(matrix)});
  }
  void tick() { core->renderAudioOutputTick(coreMutex); }
  // Runs `ticks`, appending each bus's PCM from the last `keep` ticks.
  void run(int ticks, int keep, std::initializer_list<const char*> buses) {
    for (int index = 0; index < ticks; ++index) {
      tick();
      if (index < ticks - keep) continue;
      for (const char* bus : buses) {
        const auto& pcm = core->audioBusTapPcm(bus);
        auto& out = captured[bus];
        out.insert(out.end(), pcm.begin(), pcm.end());
      }
    }
  }
};

// Amplitude (dBFS, sample peak of a pure tone) of `hz` in the left channel.
double toneDbfs(const std::vector<float>& stereo, double hz) {
  const size_t frames = stereo.size() / 2;
  if (frames == 0) return -200.0;
  double re = 0.0, im = 0.0;
  for (size_t i = 0; i < frames; ++i) {
    // Hann window keeps the 440 Hz / 1 kHz leakage far below -90 dB.
    const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(frames - 1));
    const double phase = 2.0 * kPi * hz * static_cast<double>(i) / kRate;
    re += stereo[i * 2] * w * std::cos(phase);
    im += stereo[i * 2] * w * std::sin(phase);
  }
  const double amplitude = 2.0 * std::sqrt(re * re + im * im) / (0.5 * static_cast<double>(frames));
  return amplitude <= 0.0 ? -200.0 : 20.0 * std::log10(amplitude);
}

bool sameBytes(const std::vector<float>& a, const std::vector<float>& b) {
  return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

bool allZero(const std::vector<float>& pcm) {
  return std::all_of(pcm.begin(), pcm.end(), [](float s) { return s == 0.0f; });
}

}  // namespace

// Spec §7 phase 1, the tone proof.
TEST(AudioReturnTone, ToneProof_ExcludedStripIsAbsentAndProgramHasBoth) {
  auto matrix = defaultMatrix();
  matrix.returns.push_back(returnConfig("ret-1", "program-minus", {"guest-b"}));
  Show show(matrix);
  show.run(50, 25, {"master", "ret-1"});
  const auto& master = show.captured["master"];
  const auto& ret = show.captured["ret-1"];
  ASSERT_EQ(ret.size(), master.size());
  ASSERT_FALSE(ret.empty());
  const double masterA = toneDbfs(master, 1000.0);
  const double masterB = toneDbfs(master, 440.0);
  const double retA = toneDbfs(ret, 1000.0);
  const double retB = toneDbfs(ret, 440.0);
  EXPECT_NEAR(masterA, -20.0, 0.5) << "Program has A";
  EXPECT_NEAR(masterB, -20.0, 0.5) << "Program has B";
  EXPECT_NEAR(retA, masterA, 0.1) << "ret-1 carries A at Program's level";
  EXPECT_LE(retB, -90.0) << "ret-1 has no B";
}

// The return's chain is a copy of Program's: same settings, its own state. With
// nothing excluded the return is Program, byte for byte, every tick.
TEST(AudioReturnTone, MasteringCopyMatchesProgramWhenNothingExcluded) {
  auto matrix = defaultMatrix();
  matrix.returns.push_back(returnConfig("ret-1", "program-minus", {}));
  Show show(matrix, true);
  for (int tick = 0; tick < 60; ++tick) {
    show.tick();
    ASSERT_TRUE(sameBytes(show.core->audioBusTapPcm("ret-1"), show.core->audioBusTapPcm("master"))) << "tick " << tick;
  }
}

// An explicit ret-N send while the return is Program-minus must not double A.
TEST(AudioReturnTone, ProgramMinusIgnoresExplicitSends) {
  auto matrix = defaultMatrix();
  matrix.sends.push_back(send("guest-a", "ret-1"));
  matrix.returns.push_back(returnConfig("ret-1", "program-minus", {"guest-b"}));
  Show show(matrix);
  show.run(50, 25, {"master", "ret-1"});
  EXPECT_NEAR(toneDbfs(show.captured["ret-1"], 1000.0), toneDbfs(show.captured["master"], 1000.0), 0.1);
}

TEST(AudioReturnTone, ManualModeUsesItsOwnCrosspoints) {
  auto matrix = defaultMatrix();
  matrix.sends.push_back(send("guest-b", "ret-2", -6.0));
  matrix.returns.push_back(returnConfig("ret-2", "manual", {"guest-b"}));
  Show show(matrix);
  show.run(50, 25, {"ret-2"});
  EXPECT_LE(toneDbfs(show.captured["ret-2"], 1000.0), -90.0) << "A has no crosspoint into ret-2";
  EXPECT_NEAR(toneDbfs(show.captured["ret-2"], 440.0), -26.0, 0.5) << "B at its -6 dB crosspoint; exclude is Program-minus only";
}

TEST(AudioReturnTone, AuxCarryingExcludedStripIsNotMirrored) {
  Matrix matrix;
  matrix.sends.push_back(send("guest-a", "master"));
  matrix.sends.push_back(send("guest-b", "aux-1"));
  matrix.busSends.push_back(Json::Object{{"fromBusId", "aux-1"}, {"toBusId", "master"}, {"gainDb", 0.0}});
  matrix.returns.push_back(returnConfig("ret-1", "program-minus", {"guest-b"}));
  Show show(matrix);
  show.run(50, 25, {"master", "ret-1"});
  EXPECT_NEAR(toneDbfs(show.captured["master"], 440.0), -20.0, 0.5) << "B reaches Program through aux-1";
  EXPECT_LE(toneDbfs(show.captured["ret-1"], 440.0), -90.0) << "and never the return";
}

TEST(AudioReturnTone, CleanAuxIsMirrored) {
  Matrix matrix;
  matrix.sends.push_back(send("guest-a", "master"));
  matrix.sends.push_back(send("guest-b", "aux-1"));
  matrix.busSends.push_back(Json::Object{{"fromBusId", "aux-1"}, {"toBusId", "master"}, {"gainDb", 0.0}});
  matrix.returns.push_back(returnConfig("ret-1", "program-minus", {"guest-a"}));
  Show show(matrix);
  show.run(50, 25, {"master", "ret-1"});
  EXPECT_NEAR(toneDbfs(show.captured["ret-1"], 440.0), toneDbfs(show.captured["master"], 440.0), 0.1);
  EXPECT_LE(toneDbfs(show.captured["ret-1"], 1000.0), -90.0);
}

TEST(AudioReturnTone, EmptyReturnIsATickOfSilence) {
  auto matrix = defaultMatrix();
  matrix.returns.push_back(returnConfig("ret-3", "program-minus", {"guest-a", "guest-b"}));
  Show show(matrix);
  for (int tick = 0; tick < 10; ++tick) show.tick();
  const auto& ret = show.core->audioBusTapPcm("ret-3");
  ASSERT_EQ(ret.size(), show.core->audioBusTapPcm("master").size());
  EXPECT_TRUE(allZero(ret));
}

TEST(AudioReturnTone, MutedReturnIsSilenceAndLevelApplies) {
  auto matrix = defaultMatrix();
  matrix.returns.push_back(returnConfig("ret-1", "program-minus", {"guest-b"}, 0.0, true));
  matrix.returns.push_back(returnConfig("ret-2", "program-minus", {"guest-b"}, -6.0, false));
  Show show(matrix);
  show.run(50, 25, {"ret-1", "ret-2"});
  EXPECT_TRUE(allZero(show.captured["ret-1"]));
  EXPECT_NEAR(toneDbfs(show.captured["ret-2"], 1000.0), -26.0, 0.5);
}

TEST(AudioReturnTone, ReturnBusSendsAreRejected) {
  auto matrix = defaultMatrix();
  matrix.returns.push_back(returnConfig("ret-1", "program-minus", {}));
  matrix.busSends.push_back(Json::Object{{"fromBusId", "ret-1"}, {"toBusId", "master"}, {"gainDb", 0.0}});
  matrix.busSends.push_back(Json::Object{{"fromBusId", "aux-1"}, {"toBusId", "ret-1"}, {"gainDb", 0.0}});
  Show show(matrix);
  const auto state = show.core->sessionState();
  int rejected = 0;
  for (const auto& warning : state.get("audioRoutingMatrix")->get("warnings")->asArray())
    if (warning.asString().find("ret-1") != std::string::npos) ++rejected;
  EXPECT_EQ(rejected, 2);
}

TEST(AudioReturnTone, StateListsReturns) {
  auto matrix = defaultMatrix();
  matrix.returns.push_back(returnConfig("ret-1", "program-minus", {"guest-b"}, -3.0, false));
  matrix.returns.push_back(returnConfig("ret-9", "program-minus", {}));
  Show show(matrix);
  for (int tick = 0; tick < 5; ++tick) show.tick();
  const auto state = show.core->sessionState();
  const auto* returns = state.get("audioRoutingMatrix")->get("returns");
  ASSERT_NE(returns, nullptr);
  ASSERT_EQ(returns->asArray().size(), 1u) << "unknown return ids are skipped";
  const auto& ret = returns->asArray().front();
  EXPECT_EQ(ret.getString("busId"), "ret-1");
  EXPECT_EQ(ret.getString("mode"), "program-minus");
  EXPECT_NEAR(ret.get("levelDb")->asNumber(), -3.0, 1e-9);
  EXPECT_FALSE(ret.get("muted")->asBool());
  ASSERT_EQ(ret.get("exclude")->asArray().size(), 1u);
  EXPECT_EQ(ret.get("exclude")->asArray().front().asString(), "guest-b");
  EXPECT_EQ(ret.get("sourceCount")->asNumber(), 1);
}

TEST(AudioReturnTone, ReturnsAreMeteredWithLoudness) {
  auto matrix = defaultMatrix();
  matrix.returns.push_back(returnConfig("ret-1", "program-minus", {"guest-b"}));
  Show show(matrix);
  for (int tick = 0; tick < 30; ++tick) show.tick();
  const auto frame = show.core->takeAudioMeterFrame();
  ASSERT_TRUE(frame.has_value());
  const corevideo::core::AudioMeterReading* ret = nullptr;
  for (const auto& bus : frame->buses) if (bus.id == "ret-1") ret = &bus;
  ASSERT_NE(ret, nullptr);
  ASSERT_TRUE(ret->lufsM.has_value());
  ASSERT_TRUE(ret->truePeakDbfs.has_value());
  ASSERT_TRUE(ret->lufsI.has_value());
  EXPECT_NEAR(*ret->truePeakDbfs, -20.0, 0.5);
  EXPECT_EQ(show.core->audioMeterWorkerAllocationsForTest(), 0u) << "return meters are reserved off the worker";
}

TEST(AudioReturnTone, ExistingBusesUnchangedByReturns) {
  auto plainMatrix = defaultMatrix();
  auto withReturns = defaultMatrix();
  withReturns.returns.push_back(returnConfig("ret-1", "program-minus", {"guest-b"}));
  withReturns.returns.push_back(returnConfig("ret-2", "manual", {}));
  Show plain(plainMatrix, true);
  Show returns(withReturns, true);
  for (int tick = 0; tick < 40; ++tick) {
    plain.tick();
    returns.tick();
    for (const char* bus : {"master", "pgm-l", "pgm-r", "stream", "mon"})
      ASSERT_TRUE(sameBytes(plain.core->audioBusTapPcm(bus), returns.core->audioBusTapPcm(bus))) << bus << " tick " << tick;
  }
}
