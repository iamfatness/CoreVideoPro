// Audio return device output in the engine (#1538 spec §6.2): set-audio-return-output plays the return bus into a
// (fake) device and the state publishes its counters. No test opens a real audio device.

#include "core/MediaCore.h"
#include "modules/AudioReturnDeviceOutput.h"
#include "modules/Interfaces.h"
#include "rpc/Json.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using corevideo::rpc::Json;

class ToneGuest final : public corevideo::core::ISource {
 public:
  explicit ToneGuest(std::string id) : id_(std::move(id)) {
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
    frame.pcm.assign(960, 0.25f);
    return {std::move(frame)};
  }
  corevideo::core::SourceIngestCounters counters() const override { return {}; }

 private:
  std::string id_;
  corevideo::core::SourceDescriptor descriptor_;
  int64_t tick_ = 0;
};

struct Device {
  std::mutex mutex;
  int opens = 0;
  double peak = 0.0;
  int64_t written = 0;
};

class FakeEndpoint final : public corevideo::modules::IAudioRenderEndpoint {
 public:
  explicit FakeEndpoint(std::shared_ptr<Device> device) : device_(std::move(device)) {}
  bool open(const std::string&, corevideo::modules::AudioRenderFormat& format, std::string&) override {
    std::lock_guard lock(device_->mutex);
    ++device_->opens;
    format.sampleRate = 48000;
    format.periodFrames = 480;
    format.bufferFrames = 480;
    format.exclusive = true;
    format.deviceName = "Fake interface";
    return true;
  }
  bool waitForPeriod(int) override {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return true;
  }
  bool writableFrames(size_t& frames, std::string&) override {
    frames = 480;
    return true;
  }
  size_t queuedFrames() const override { return 480; }
  bool write(const float* stereo, size_t frames, std::string&) override {
    std::lock_guard lock(device_->mutex);
    for (size_t i = 0; i < frames * 2; ++i) device_->peak = std::max(device_->peak, static_cast<double>(std::fabs(stereo[i])));
    device_->written += static_cast<int64_t>(frames);
    return true;
  }
  void close() override {}

 private:
  std::shared_ptr<Device> device_;
};

Json strip(const std::string& id) {
  return Json::Object{{"participantId", id}, {"inputLevel", 0}, {"muted", false}, {"noiseSuppression", false},
                      {"manualGainDb", 0.0}, {"pan", 0.0}, {"solo", false},
                      {"pluginInserts", Json::Array{}}, {"insertSettings", Json::Object{}}};
}

Json routingWithReturn() {
  Json::Array sends;
  for (const char* bus : {"master", "pgm-l", "pgm-r", "stream", "mon"})
    sends.push_back(Json::Object{{"sourceId", "guest-a"}, {"busId", bus}, {"gainDb", 0.0}, {"busPluginInserts", Json::Array{}}});
  return Json::Object{{"type", "sync-audio-routing-matrix"}, {"sends", sends}, {"busSends", Json::Array{}},
                      {"monitorBusId", ""}, {"monitorPflSourceId", ""}, {"remoteMonitorBusId", ""},
                      {"remoteMonitorPflSourceId", ""},
                      {"returns", Json::Array{Json::Object{{"busId", "ret-1"}, {"mode", "program-minus"},
                                                           {"exclude", Json::Array{}}, {"levelDb", 0.0}, {"muted", false}}}}};
}

const Json* returnOutput(const Json& state, const std::string& busId) {
  const auto* matrix = state.get("audioRoutingMatrix");
  if (matrix == nullptr || matrix->get("returnOutputs") == nullptr) return nullptr;
  for (const auto& output : matrix->get("returnOutputs")->asArray())
    if (output.getString("busId") == busId) return &output;
  return nullptr;
}

}  // namespace

TEST(AudioReturnOutputCore, TheDevicePlaysTheReturnAndStatePublishesCounters) {
  auto device = std::make_shared<Device>();
  auto modules = corevideo::modules::createStubModules();
  corevideo::core::MediaCore core(std::move(modules));
  core.setAudioReturnEndpointFactoryForTest([device] { return std::make_unique<FakeEndpoint>(device); });
  core.useZoomSourcesForTest({std::make_shared<ToneGuest>("guest-a")});
  (void)core.applyCommands(Json::Array{
      Json::Object{{"type", "sync-participant-audio-mix"}, {"limiterEnabled", true},
                   {"channels", Json::Array{strip("guest-a")}}},
      routingWithReturn(),
      Json::Object{{"type", "set-audio-return-output"}, {"busId", "ret-1"}, {"deviceId", "fake-id"},
                   {"deviceName", "Fake interface"}, {"enabled", true}}});
  std::mutex coreMutex;
  // Tick like the worker until the output reports itself playing (a sanitizer build is slow: up to 10 s).
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  for (int tick = 0; std::chrono::steady_clock::now() < deadline; ++tick) {
    core.renderAudioOutputTick(coreMutex);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (tick < 50) continue;
    const auto polled = core.sessionState();
    const auto* playing = returnOutput(polled, "ret-1");
    if (playing != nullptr && playing->getString("state") == "running" && playing->get("latencyMs")->asNumber() > 20.0) break;
  }
  {
    std::lock_guard lock(device->mutex);
    EXPECT_EQ(device->opens, 1);
    EXPECT_GT(device->written, 0);
    EXPECT_NEAR(device->peak, 0.25, 0.01) << "the device plays ret-1 (guest-a at unity)";
  }
  const auto state = core.sessionState();
  const auto* output = returnOutput(state, "ret-1");
  ASSERT_NE(output, nullptr);
  EXPECT_EQ(output->getString("state"), "running");
  EXPECT_EQ(output->getString("deviceName"), "Fake interface");
  EXPECT_TRUE(output->get("exclusive")->asBool());
  // The latency itself is proven against a real-time feeder (AudioReturnDeviceOutput.RunningOutputReportsLatency...):
  // here the ticks run slower than real time in a sanitizer build, so the ring may be re-priming at the snapshot.
  EXPECT_GE(output->get("latencyMs")->asNumber(), 0.0);
  ASSERT_NE(output->get("underruns"), nullptr);
  ASSERT_NE(output->get("overrunFrames"), nullptr);
  ASSERT_NE(output->get("driftPpm"), nullptr);
  ASSERT_NE(output->get("correctionPpm"), nullptr);

  (void)core.applyCommand(Json::Object{{"type", "set-audio-return-output"}, {"busId", "ret-1"}, {"deviceId", "fake-id"},
                                       {"deviceName", "Fake interface"}, {"enabled", false}});
  const auto afterOff = core.sessionState();
  EXPECT_EQ(returnOutput(afterOff, "ret-1"), nullptr) << "off: the output is gone";
}

TEST(AudioReturnOutputCore, OnlyReturnBusesHaveDeviceOutputsAndOneDeviceServesOneReturn) {
  auto device = std::make_shared<Device>();
  auto modules = corevideo::modules::createStubModules();
  corevideo::core::MediaCore core(std::move(modules));
  core.setAudioReturnEndpointFactoryForTest([device] { return std::make_unique<FakeEndpoint>(device); });
  (void)core.applyCommands(Json::Array{
      Json::Object{{"type", "set-audio-return-output"}, {"busId", "master"}, {"deviceId", "fake-id"}, {"enabled", true}},
      Json::Object{{"type", "set-audio-return-output"}, {"busId", "ret-1"}, {"deviceId", "fake-id"}, {"enabled", true}},
      Json::Object{{"type", "set-audio-return-output"}, {"busId", "ret-2"}, {"deviceId", "fake-id"}, {"enabled", true}}});
  const auto state = core.sessionState();
  EXPECT_EQ(returnOutput(state, "master"), nullptr);
  EXPECT_EQ(returnOutput(state, "ret-1"), nullptr) << "the device moved to ret-2";
  EXPECT_NE(returnOutput(state, "ret-2"), nullptr);
}
