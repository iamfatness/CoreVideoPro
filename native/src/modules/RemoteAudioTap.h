#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

// Read-only audio taps for the remote video output (CVP Remote,
// docs/reference/remote-video-whip.md): the Program mix and the A1 monitor bus.
//
// The PRODUCER is the core's audio worker, which has a hard real-time budget.
// push() is wait-free: it never locks, never allocates (slots are preallocated)
// and never waits for the consumer; its consumer wake (AudioTapWake::notify)
// is an atomic bump plus a non-blocking platform event signal. When the publisher's media thread has not
// drained the ring (network trouble, a wedged thread), the block is dropped and
// counted, and the audio worker carries on. The CONSUMER is the publisher's
// media thread. One producer and one consumer per ring.
//
// `wanted` is set by the publisher only while a track that needs this bus is
// published, so with no remote viewer the audio worker pays one relaxed load.

namespace corevideo::modules {

// Wakes the publisher's audio thread: a ring push, a session or ownership change, exit.
// notify() is wait-free and is what the real-time audio worker calls: an atomic sequence bump and a LATCHED
// platform event (Windows: SetEvent on an auto-reset event; Apple: dispatch_semaphore_signal; elsewhere a
// C++20 semaphore release). No mutex, no condition variable, never blocks. Because the event latches, a notify
// that lands between the consumer's check and its wait is never lost (the next wait returns at once).
// One consumer. Implemented in RemoteAudioTap.cpp (keeps platform headers out of this header).
class AudioTapWake {
 public:
  AudioTapWake();
  ~AudioTapWake();
  AudioTapWake(const AudioTapWake&) = delete;
  AudioTapWake& operator=(const AudioTapWake&) = delete;

  // Any thread, including the real-time audio worker.
  void notify() noexcept;
  // The consumer: true when notified since the last wait, within timeoutNs (< 0: no timeout, 0: poll).
  bool wait(int64_t timeoutNs);
  [[nodiscard]] uint64_t seq() const noexcept { return seq_.load(std::memory_order_acquire); }

 private:
  std::atomic<uint64_t> seq_{0};
  void* event_ = nullptr;
};

// Raises the calling thread for audio-timed work like the core's other audio threads: MMCSS "Pro Audio" on
// Windows, QOS_CLASS_USER_INTERACTIVE on Apple. Returns a token for restoreAudioThreadPriority (may be null),
// and sets *ok to whether the raise took.
void* raiseAudioThreadPriority(bool* ok) noexcept;
void restoreAudioThreadPriority(void* token) noexcept;

class RemoteAudioRing {
 public:
  static constexpr int kSlots = 32;               // 640 ms of 20 ms blocks
  static constexpr int kMaxFramesPerBlock = 4800;  // 100 ms at 48 kHz
  static constexpr int kChannels = 2;

  struct Block {
    int frames = 0;
    int sampleRate = 0;
    // Steady time of the block's FIRST sample: the audio worker's scheduled
    // tick start (outputScheduled100ns), the same convention the shipping
    // stream sender uses for the shared stream clock (#538).
    int64_t startSteadyNs = 0;
    std::array<float, static_cast<size_t>(kMaxFramesPerBlock) * kChannels> pcm{};
  };

  RemoteAudioRing() : slots_(kSlots) {}

  std::atomic<bool> wanted{false};

  // The consumer's wake, rung after every successful push (set once by RemoteAudioTaps).
  void setWake(AudioTapWake* wake) noexcept { wake_.store(wake, std::memory_order_release); }

  // Audio worker. Interleaved stereo; a block longer than the slot is cut to
  // the slot (counted as truncated) rather than allocating.
  bool push(const float* interleaved, int frames, int channels, int sampleRate, int64_t startSteadyNs) noexcept {
    if (!interleaved || frames <= 0 || channels != kChannels) {
      rejected_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    const uint32_t head = head_.load(std::memory_order_relaxed);
    const uint32_t tail = tail_.load(std::memory_order_acquire);
    if (head - tail >= static_cast<uint32_t>(kSlots)) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    Block& slot = slots_[head % kSlots];
    int take = frames;
    if (take > kMaxFramesPerBlock) {
      take = kMaxFramesPerBlock;
      truncated_.fetch_add(1, std::memory_order_relaxed);
    }
    std::memcpy(slot.pcm.data(), interleaved, static_cast<size_t>(take) * kChannels * sizeof(float));
    slot.frames = take;
    slot.sampleRate = sampleRate;
    slot.startSteadyNs = startSteadyNs;
    head_.store(head + 1, std::memory_order_release);
    pushed_.fetch_add(1, std::memory_order_relaxed);
    if (AudioTapWake* wake = wake_.load(std::memory_order_acquire)) wake->notify();
    return true;
  }

  // Media thread (the one consumer). Returns the oldest block or nullptr; call
  // release() after use. A requested drain is executed here, by the consumer,
  // so tail_ only ever has one writer.
  [[nodiscard]] const Block* peek() noexcept {
    if (drainRequested_.exchange(false, std::memory_order_acq_rel)) {
      const uint32_t to = drainTo_.load(std::memory_order_acquire);
      const uint32_t tail = tail_.load(std::memory_order_relaxed);
      if (to - tail <= static_cast<uint32_t>(kSlots)) tail_.store(to, std::memory_order_release);
    }
    const uint32_t tail = tail_.load(std::memory_order_relaxed);
    if (tail == head_.load(std::memory_order_acquire)) return nullptr;
    return &slots_[tail % kSlots];
  }
  void release() noexcept { tail_.store(tail_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

  // Any thread (the publisher's control thread when a track (re)starts):
  // forget the blocks pushed so far. Only a request: the consumer applies it at
  // its next peek(), so the SPSC indices keep one writer each (finding 8).
  void requestDrain() noexcept {
    drainTo_.store(head_.load(std::memory_order_acquire), std::memory_order_release);
    drainRequested_.store(true, std::memory_order_release);
  }

  [[nodiscard]] uint64_t pushed() const { return pushed_.load(std::memory_order_relaxed); }
  [[nodiscard]] uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }
  [[nodiscard]] uint64_t truncated() const { return truncated_.load(std::memory_order_relaxed); }
  [[nodiscard]] uint64_t rejected() const { return rejected_.load(std::memory_order_relaxed); }

 private:
  std::vector<Block> slots_;
  std::atomic<AudioTapWake*> wake_{nullptr};
  std::atomic<uint32_t> head_{0};
  std::atomic<uint32_t> tail_{0};
  std::atomic<uint32_t> drainTo_{0};
  std::atomic<bool> drainRequested_{false};
  std::atomic<uint64_t> pushed_{0};
  std::atomic<uint64_t> dropped_{0};
  std::atomic<uint64_t> truncated_{0};
  std::atomic<uint64_t> rejected_{0};
};

// The bus the remote A1 monitor track carries. Owner ruling 2026-12-19: a
// separate REMOTE monitor bus (`rmon`, PR #1475 on feat/engine-pfl-meters), so
// remote PFL never changes the CVP machine's local headphones (`mon`). The
// tap reads ONLY this bus: never a fallback to `mon`, which would leak the
// local operator's listening to the remote A1. Until #1475 lands the bus is
// absent and the track carries nothing (counted, not faked).
inline constexpr const char* kRemoteMonitorBusId = "rmon";

// The taps outlive every publisher (MediaCore owns them), so the wake a ring rings is always alive.
struct RemoteAudioTaps {
  RemoteAudioTaps() {
    program.setWake(&wake);
    monitor.setWake(&wake);
  }
  RemoteAudioTaps(const RemoteAudioTaps&) = delete;
  RemoteAudioTaps& operator=(const RemoteAudioTaps&) = delete;
  AudioTapWake wake;
  RemoteAudioRing program;  // the Program (master) mix, undelayed: it matches the live multiview
  RemoteAudioRing monitor;  // the remote monitor bus (kRemoteMonitorBusId)
};

}  // namespace corevideo::modules
