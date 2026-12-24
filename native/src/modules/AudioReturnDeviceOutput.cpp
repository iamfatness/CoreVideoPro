#include "modules/AudioReturnDeviceOutput.h"

#include "core/BoundedAsyncLog.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace corevideo::modules {

namespace {
int64_t steadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

AudioReturnDeviceOutput::AudioReturnDeviceOutput(AudioRenderEndpointFactory factory) : factory_(std::move(factory)) {}

AudioReturnDeviceOutput::~AudioReturnDeviceOutput() { stop(); }

size_t AudioReturnDeviceOutput::targetFillFrames(size_t devicePeriodFrames, int deviceSampleRate) {
  const double periodAt48k = deviceSampleRate > 0
                                 ? static_cast<double>(devicePeriodFrames) * kSampleRate / deviceSampleRate
                                 : static_cast<double>(devicePeriodFrames);
  // One 20 ms worker tick + one device period + 10 ms margin; at least 30 ms.
  const double frames = 0.020 * kSampleRate + periodAt48k + 0.010 * kSampleRate;
  return static_cast<size_t>(std::llround(std::max(frames, 0.030 * kSampleRate)));
}

void AudioReturnDeviceOutput::start(const std::string& busId, const std::string& deviceId, const std::string& deviceName) {
  if (run_.load(std::memory_order_acquire) && busId == busId_ && deviceId == deviceId_) return;
  stop();
  busId_ = busId;
  deviceId_ = deviceId;
  deviceName_ = deviceName;
  {
    std::lock_guard lock(statusMutex_);
    status_ = AudioReturnOutputStatus{};
    status_.state = "starting";
    status_.busId = busId;
    status_.deviceId = deviceId;
    status_.deviceName = deviceName;
  }
  overrunBase_ = ring_.overrunFrames();
  run_.store(true, std::memory_order_release);
  thread_ = std::thread([this] { loop(); });
}

void AudioReturnDeviceOutput::stop() {
  accepting_.store(false, std::memory_order_release);
  {
    std::lock_guard lock(wakeMutex_);
    run_.store(false, std::memory_order_release);
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
  std::lock_guard lock(statusMutex_);
  status_.state = "off";
  status_.error.clear();
  status_.latencyMs = 0.0;
}

void AudioReturnDeviceOutput::push(const float* stereo, size_t frames) {
  if (stereo == nullptr || frames == 0 || !accepting_.load(std::memory_order_acquire)) return;
  (void)ring_.write(stereo, frames, steadyNowNs());
}

AudioReturnOutputStatus AudioReturnDeviceOutput::status() const {
  std::lock_guard lock(statusMutex_);
  auto copy = status_;
  copy.overrunFrames += ring_.overrunFrames() - overrunBase_;
  return copy;
}

void AudioReturnDeviceOutput::setState(const std::string& state, const std::string& error) {
  std::string busId;
  std::string deviceName;
  bool changed = false;
  {
    std::lock_guard lock(statusMutex_);
    changed = status_.state != state || status_.error != error;
    status_.state = state;
    status_.error = error;
    busId = status_.busId;
    deviceName = status_.deviceName;
  }
  // State transitions are rare (start, device loss, recovery): one media-core.log line each.
  if (changed) {
    ::corevideo::core::nativeLogf("[audio-return-out] %s -> '%s' %s%s%s\n", busId.c_str(), deviceName.c_str(),
                                  state.c_str(), error.empty() ? "" : ": ", error.c_str());
  }
}

bool AudioReturnDeviceOutput::sleepUnlessStopped(int ms) {
  std::unique_lock lock(wakeMutex_);
  wake_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return !run_.load(std::memory_order_acquire); });
  return run_.load(std::memory_order_acquire);
}

void AudioReturnDeviceOutput::loop() {
  bool firstAttempt = true;
  bool everRan = false;
  int quickRetries = 0;
  while (run_.load(std::memory_order_acquire)) {
    if (!firstAttempt) {
      std::lock_guard lock(statusMutex_);
      ++status_.retries;
    }
    firstAttempt = false;
    std::unique_ptr<IAudioRenderEndpoint> endpoint = factory_ ? factory_() : nullptr;
    AudioRenderFormat format;
    std::string error;
    if (endpoint == nullptr) {
      error = "No audio output device support in this build.";
    } else if (!endpoint->open(deviceId_, format, error)) {
      if (error.empty()) error = "The audio device could not be opened.";
    } else {
      {
        std::lock_guard lock(statusMutex_);
        status_.exclusive = format.exclusive;
        status_.deviceSampleRate = format.sampleRate;
        if (!format.deviceName.empty()) status_.deviceName = format.deviceName;
      }
      error.clear();
      everRan = true;
      const bool stoppedCleanly = runDevice(*endpoint, format);
      endpoint->close();
      if (stoppedCleanly) break;
      std::lock_guard lock(statusMutex_);
      error = status_.error;
    }
    accepting_.store(false, std::memory_order_release);
    // Just started and the device is still held (an output retired from it a moment ago is closing it on another
    // thread): try again shortly before calling it an error.
    if (!everRan && quickRetries < kQuickRetries) {
      ++quickRetries;
      if (!sleepUnlessStopped(kQuickRetryMs)) break;
      continue;
    }
    setState("error", error);
    if (!sleepUnlessStopped(kRetryMs)) break;
  }
  accepting_.store(false, std::memory_order_release);
}

// Runs one opened device until stop (true) or until the device fails (false, error in the status).
bool AudioReturnDeviceOutput::runDevice(IAudioRenderEndpoint& endpoint, const AudioRenderFormat& format) {
  const int deviceRate = format.sampleRate > 0 ? format.sampleRate : kSampleRate;
  const auto target = static_cast<double>(targetFillFrames(format.periodFrames, deviceRate));
  const double nominalRatio = static_cast<double>(kSampleRate) / deviceRate;
  // A device stall (a sleeping USB interface, a debugger) must not turn into seconds of latency: past this fill the
  // backlog is trimmed to the target and counted as overrun.
  const auto latencyCeiling = static_cast<size_t>(target + 0.200 * kSampleRate);
  AudioReturnDriftController controller(kSampleRate, target);
  AdaptiveResampler resampler;
  const AdaptiveResampler::Pull pull = [this](float* stereo, size_t frames) { return ring_.read(stereo, frames); };
  std::vector<float> block;
  bool primed = false;
  int statusTick = 0;
  int silentWaits = 0;

  (void)ring_.discard(ring_.fillFrames());  // a new session never plays an old one's audio
  accepting_.store(true, std::memory_order_release);
  setState("running");
  while (run_.load(std::memory_order_acquire)) {
    const bool signalled = endpoint.waitForPeriod(kPeriodWaitMs);
    size_t writable = 0;
    std::string error;
    if (!signalled) {
      // A pulled interface often just stops signalling: probe it, and give up after kSilentDeviceMs of silence.
      if (!endpoint.writableFrames(writable, error)) {
        setState("error", error.empty() ? "The audio device stopped." : error);
        return false;
      }
      if (++silentWaits * kPeriodWaitMs >= kSilentDeviceMs) {
        setState("error", "The audio device stopped responding.");
        return false;
      }
      continue;
    }
    silentWaits = 0;
    if (!endpoint.writableFrames(writable, error)) {
      setState("error", error.empty() ? "The audio device stopped." : error);
      return false;
    }
    if (writable == 0) continue;
    block.assign(writable * 2, 0.0f);
    if (!primed) {
      // Hold silence until the ring reaches its target: start-up and recovery are not underruns.
      if (static_cast<double>(ring_.fillFrames()) >= target) {
        primed = true;
        controller.reset();
        resampler.reset();
      }
    } else if (ring_.fillFrames() > latencyCeiling) {
      const auto dropped = static_cast<int64_t>(ring_.discard(ring_.fillFrames() - static_cast<size_t>(target)));
      std::lock_guard lock(statusMutex_);
      trimmedFrames_ += dropped;
    }
    if (primed) {
      const double fill = ring_.continuousFillFrames(steadyNowNs(), kSampleRate) +
                          static_cast<double>(resampler.bufferedFrames());
      const double correctionPpm = controller.update(fill, static_cast<double>(writable) * nominalRatio);
      size_t shortFrames = 0;
      (void)resampler.process(block.data(), writable, nominalRatio * (1.0 + correctionPpm * 1e-6), pull, shortFrames);
      if (shortFrames > 0) {
        primed = false;
        resampler.reset();
        std::lock_guard lock(statusMutex_);
        ++status_.underruns;
        status_.underrunFrames += static_cast<int64_t>(shortFrames);
      }
    }
    if (!endpoint.write(block.data(), writable, error)) {
      setState("error", error.empty() ? "The audio device stopped." : error);
      return false;
    }
    if (++statusTick % 8 == 0 || !primed) {
      std::lock_guard lock(statusMutex_);
      status_.state = "running";
      status_.error.clear();
      status_.driftPpm = controller.driftPpm();
      status_.correctionPpm = controller.correctionPpm();
      status_.overrunFrames = trimmedFrames_;
      // Measured only while playing: ring and resampler fill plus what the device still holds.
      status_.latencyMs = primed ? 1000.0 * (controller.smoothedFillFrames() / kSampleRate +
                                             static_cast<double>(endpoint.queuedFrames()) / deviceRate)
                                 : 0.0;
    }
  }
  return true;
}

#if !(defined(_WIN32) && defined(COREVIDEO_WITH_WASAPI_MONITOR) && COREVIDEO_WITH_WASAPI_MONITOR)
// No device output support in this build: start() reports "error" with a reason and retries.
AudioRenderEndpointFactory defaultAudioRenderEndpointFactory() { return {}; }
#endif

}  // namespace corevideo::modules
