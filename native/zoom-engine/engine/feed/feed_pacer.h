#pragma once

// The Zoom feed's mic pacer (#1538 phase 2). Copied from the talkback pacer
// pattern (comms/tx_pacer.h), not shared with it: the comms files stay
// byte-identical with CoreVideo Edge. Same three laws, for 48 kHz stereo:
//
//   The clock is fixed at 20 ms and absolute: tick n is due at start + n*20 ms,
//   never "now + 20 ms", so scheduling overshoot never accumulates into drift.
//
//   Underrun is counted, never a stall: no block at the tick sends silence.
//   Like the return device output, the pacer primes: it plays silence until
//   two blocks (40 ms) are queued, and a queue that runs dry while playing
//   counts one underrun (and each silent tick) and primes again.
//
//   Sends happen only inside onMicStartSend..onMicStopSend; outside it the
//   tick still happens and is counted, and the block is dropped (realtime).
//
// Added for the feed: a backlog above 120 ms (a worker stall delivering a
// burst) drops the oldest blocks down to 40 ms, so the far side never hears
// audio that is late for long. Every send reports the timestamp of the audio
// it carried, which the A/V aligner uses to release video in step.

#include "feed-ipc.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

namespace feed {

constexpr int64_t kBlockNs = 20'000'000;
constexpr int64_t kBlock100ns = 200'000;
constexpr uint32_t kBacklogTrimAbove = 6;  // 120 ms
constexpr uint32_t kBacklogTrimTo = 2;     // 40 ms
constexpr uint32_t kPrimeBlocks = 2;       // 40 ms cushion against worker jitter

class AudioSource {
 public:
    virtual ~AudioSource() = default;
    virtual bool Pop(FeedAudioBlock& out) = 0;
    [[nodiscard]] virtual uint32_t Backlog() const = 0;
};

class AudioSink {
 public:
    virtual ~AudioSink() = default;
    virtual bool CanSend() = 0;  // inside onMicStartSend..onMicStopSend
    virtual bool Send(const int16_t* stereo, int frames) = 0;
};

class Clock {
 public:
    virtual ~Clock() = default;
    virtual int64_t NowNs() = 0;
    virtual void SleepUntilNs(int64_t targetNs) = 0;
};

// The steady clock, with a short spin before each tick (see tx_pacer.cpp).
class SteadyClock final : public Clock {
 public:
    int64_t NowNs() override;
    void SleepUntilNs(int64_t targetNs) override;
};

struct PacerStats {
    uint64_t ticks = 0;
    uint64_t sends = 0;
    uint64_t underruns = 0;       // times the queue ran dry while playing
    uint64_t underrun_ticks = 0;  // silent ticks after running dry (priming excluded)
    uint64_t priming_ticks = 0;   // silent ticks while priming
    uint64_t gated_ticks = 0;  // tick outside the send window
    uint64_t dropped = 0;      // blocks trimmed from a backlog above 120 ms
    uint64_t send_errors = 0;
    double max_late_ms = 0.0;
};

class Pacer {
 public:
    // `sent(pts100ns, silence)`: after every successful send, the timestamp of
    // the audio carried (for silence, the last real timestamp advanced by one
    // block per tick; 0 before any real block).
    using SentFn = std::function<void(int64_t pts100ns, bool silence)>;

    Pacer(AudioSource& source, AudioSink& sink, Clock& clock, SentFn sent = {});
    ~Pacer();
    Pacer(const Pacer&) = delete;
    Pacer& operator=(const Pacer&) = delete;

    void Start();  // own thread
    void Stop();

    // Runs `ticks` ticks on the caller's thread (tests; the manual clock).
    void RunTicksForTest(int ticks);

    [[nodiscard]] PacerStats Stats() const;

 private:
    void Run();
    void Tick();

    AudioSource& source_;
    AudioSink& sink_;
    Clock& clock_;
    SentFn sent_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    int64_t startNs_ = -1;
    uint64_t tick_ = 0;
    int64_t lastPts100ns_ = 0;
    bool primed_ = false;
    bool dry_ = false;  // ran dry after priming; waiting to prime again
    mutable std::mutex statsMutex_;
    PacerStats stats_;
    FeedAudioBlock block_;
};

}  // namespace feed
