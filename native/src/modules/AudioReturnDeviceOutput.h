#pragma once

// Audio return device output (#1538 spec §6.2, docs/reference/audio-returns.md "Device output").
//
// One return bus played into one audio device. The audio worker calls push() once per tick with the return's PCM:
// a wait-free ring write, nothing else (never a lock, never device I/O, never a wait). The output's own thread opens
// the endpoint, paces on the device's period, pulls the ring through the adaptive resampler (CVP's clock is master)
// and writes the device. A device that fails to open or disappears turns the output to "error" and is retried every
// kRetryMs; the worker never notices. Counters (underruns, overruns, drift, correction, latency) are a snapshot.
//
// The endpoint is an interface so tests run a fake device clock and never open a real device. The WASAPI endpoint
// lives in WasapiReturnEndpoint.cpp (Windows only).

#include "modules/AudioReturnClocking.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace corevideo::modules {

struct AudioRenderFormat {
  int sampleRate = 48000;
  size_t bufferFrames = 0;  // the endpoint's buffer
  size_t periodFrames = 0;  // one device period (event cadence)
  bool exclusive = false;
  std::string deviceName;
};

// A render endpoint taking interleaved stereo float at its own sample rate (it maps channels and sample format).
class IAudioRenderEndpoint {
 public:
  virtual ~IAudioRenderEndpoint() = default;
  // Opens and starts the device. False with `error` set when it cannot.
  virtual bool open(const std::string& deviceId, AudioRenderFormat& format, std::string& error) = 0;
  // Waits up to timeoutMs for the device to want audio. False on timeout.
  virtual bool waitForPeriod(int timeoutMs) = 0;
  // Frames the device can take now. False (with `error`) when the device is gone.
  virtual bool writableFrames(size_t& frames, std::string& error) = 0;
  // Frames queued in the device not yet played (its share of the output latency).
  virtual size_t queuedFrames() const = 0;
  virtual bool write(const float* stereo, size_t frames, std::string& error) = 0;
  virtual void close() = 0;
};

using AudioRenderEndpointFactory = std::function<std::unique_ptr<IAudioRenderEndpoint>()>;

// The default factory: WASAPI on Windows builds with COREVIDEO_WITH_WASAPI_MONITOR, else none (open fails loudly).
AudioRenderEndpointFactory defaultAudioRenderEndpointFactory();

struct AudioReturnOutputStatus {
  std::string state = "off";  // off | starting | running | error
  std::string busId;
  std::string deviceId;
  std::string deviceName;
  bool exclusive = false;
  int deviceSampleRate = 0;
  double latencyMs = 0.0;      // ring + resampler + device queue, measured
  int64_t underruns = 0;       // events: the ring ran dry while running
  int64_t underrunFrames = 0;  // output frames played as silence because of them
  int64_t overrunFrames = 0;   // input frames dropped: ring full, or trimmed after a device stall
  double driftPpm = 0.0;       // device clock against CVP's (+ = device fast)
  double correctionPpm = 0.0;  // the resampler's current correction
  int64_t retries = 0;         // device open attempts after the first
  std::string error;
};

class AudioReturnDeviceOutput {
 public:
  static constexpr int kRetryMs = 2000;
  static constexpr int kQuickRetries = 5;        // right after start, before the first error
  static constexpr int kQuickRetryMs = 100;
  static constexpr int kPeriodWaitMs = 200;      // one wait for the device's event
  static constexpr int kSilentDeviceMs = 1000;   // no event for this long = the device is gone
  static constexpr int kSampleRate = 48000;  // the return bus rate

  explicit AudioReturnDeviceOutput(AudioRenderEndpointFactory factory);
  ~AudioReturnDeviceOutput();
  AudioReturnDeviceOutput(const AudioReturnDeviceOutput&) = delete;
  AudioReturnDeviceOutput& operator=(const AudioReturnDeviceOutput&) = delete;

  // Command thread. Starts (or restarts on a new bus/device) the output thread.
  void start(const std::string& busId, const std::string& deviceId, const std::string& deviceName);
  // Command thread. Joins the output thread (it takes no app locks) and closes the device.
  void stop();

  // Audio worker, once per tick: the return's interleaved stereo PCM at 48 kHz. Wait-free.
  void push(const float* stereo, size_t frames);

  [[nodiscard]] AudioReturnOutputStatus status() const;
  [[nodiscard]] bool active() const { return run_.load(std::memory_order_acquire); }
  [[nodiscard]] const std::string& busId() const { return busId_; }

  // The ring's target fill: one worker tick plus one device period plus margin, never under 30 ms.
  static size_t targetFillFrames(size_t devicePeriodFrames, int deviceSampleRate);

 private:
  void loop();
  bool runDevice(IAudioRenderEndpoint& endpoint, const AudioRenderFormat& format);
  void setState(const std::string& state, const std::string& error = {});
  bool sleepUnlessStopped(int ms);

  AudioRenderEndpointFactory factory_;
  std::string busId_;
  std::string deviceId_;
  std::string deviceName_;
  AudioReturnRing ring_{kSampleRate};  // 1 s
  std::atomic<bool> run_{false};
  std::atomic<bool> accepting_{false};
  std::thread thread_;
  std::mutex wakeMutex_;
  std::condition_variable wake_;
  mutable std::mutex statusMutex_;
  AudioReturnOutputStatus status_;
  int64_t overrunBase_ = 0;
  int64_t trimmedFrames_ = 0;  // under statusMutex_; cumulative across device sessions
};

}  // namespace corevideo::modules
