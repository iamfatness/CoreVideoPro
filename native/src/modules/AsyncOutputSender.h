#pragma once

#include "modules/Interfaces.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace corevideo::modules {

// Keeps network/FFmpeg I/O off the media-core thread. Only the freshest pending
// sync is retained; a slow sender drops stale frames instead of blocking render,
// pings, and the operator's stop command.
class AsyncOutputSender final : public IOutputSender {
 public:
  struct Options {
    std::chrono::milliseconds shutdownGrace{2000};
    // #1683: pending distinct video syncs kept, in order, before the OLDEST is
    // superseded (counted in droppedSyncs and logged). 1 = only the newest (the
    // network muxers); NDI keeps a few so a stall is caught up frame-exact.
    std::size_t maxPendingSyncs = 1;
    std::string label;  // names this worker in its log lines
  };

  explicit AsyncOutputSender(std::unique_ptr<IOutputSender> inner);
  AsyncOutputSender(std::unique_ptr<IOutputSender> inner, Options options);
  ~AsyncOutputSender() override;

  OutputSenderSession sync(
      const std::vector<std::string>& destinations,
      const ProgramFrame* frame,
      double elapsedMs,
      const std::vector<OutputDestinationSettings>& destinationSettings = {},
      const std::vector<float>* programAudioPcm = nullptr,
      int audioChannels = 0,
      int audioSampleRate = 0) override;
  void submitAudio(const std::vector<float>& pcm, int channels, int sampleRate) override;
  // #1683: the block's media-clock time travels with it through the queue (and
  // survives merging), so a sender that stamps timecodes places audio sent late
  // behind a stall at its own time.
  void submitAudioAt(const std::vector<float>& pcm, int channels, int sampleRate,
                     int64_t timelineTimestamp100ns) override;
  void submitEncodedAudio(const ProgramAacPacket& packet) override;
  OutputSenderSession fail(const std::string& destination, const std::string& message, double elapsedMs) override;
  OutputSenderSession recover(const std::string& destination, double elapsedMs, const std::string& reason) override;
  OutputSenderSession restartForSupervisor(const std::string& destination, double elapsedMs,
                                           const std::string& reason) override;
  OutputSenderSession session() const override;
  void interrupt(const std::string& destination) override;
  // #1718: straight to the transport's counter, never through the writer thread.
  [[nodiscard]] std::int64_t liveTransportProgressUnits(const std::string& destination) const override;

  [[nodiscard]] uint64_t droppedSyncs() const;
  [[nodiscard]] uint64_t droppedEncodedAudioPackets() const;
  bool drainForTest(std::chrono::milliseconds timeout);
  // #1683: a worker is BEHIND when, over the last full second, it applied fewer
  // than 90% of the syncs submitted to it (at least kBehindMinSyncs submitted),
  // or Program audio has waited longer than kBehindAudioMs in its queue. Its live
  // senders then read status "warning", lastResultCode "output-behind".
  // Never evaluated until the sender has been live for kBehindSettleMs (review of
  // #1688): sender creation at start and after recover() queues audio and leaves a
  // partial rate window, which must not read as "behind".
  static constexpr int kBehindMinSyncs = 10;
  static constexpr int kBehindAudioMs = 200;
  static constexpr int kBehindSettleMs = 1500;

 private:
  enum class Kind { Sync, Fail, Recover, Audio, EncodedAudio };
  struct Item {
    Kind kind = Kind::Sync;
    uint64_t seq = 0;
    std::vector<std::string> destinations;
    std::unique_ptr<ProgramFrame> frame;
    double elapsedMs = 0;
    std::vector<OutputDestinationSettings> destinationSettings;
    std::vector<float> audioPcm;
    ProgramAacPacket encodedAudio;
    int audioChannels = 0;
    int audioSampleRate = 0;
    std::string destination;
    std::string message;
    int64_t audioTimeline100ns = 0;  // #1683: Kind::Audio, first sample's media-clock time
    std::chrono::steady_clock::time_point enqueuedAt{};  // #1683: Kind::Audio, oldest block's arrival
    // #597: a Recover item carries WHICH authority asked, so the inner sender
    // can keep its restart floor for a supervisor restart and drop it for an
    // operator. Meaningless for every other kind.
    bool supervisedRestart = false;
  };

  struct State {
    std::unique_ptr<IOutputSender> inner;
    std::mutex queueMutex;
    std::condition_variable queueCv;
    std::condition_variable appliedCv;
    std::deque<Item> queue;
    uint64_t nextSeq = 1;
    uint64_t appliedSeq = 0;
    bool stop = false;
    bool writerDone = false;
    std::atomic<uint64_t> dropped{0};
    std::size_t maxPendingSyncs = 1;
    std::string label;
    std::chrono::steady_clock::time_point lastSupersedeLog{};
    std::atomic<uint64_t> droppedEncodedAudio{0};
    bool workerBusy = false;
    Kind workerKind = Kind::Sync;
    std::chrono::steady_clock::time_point workerStarted{};
    // #1707 (operator Stop): the destinations the running sync selects, so a
    // Stop arriving while that same Stop is running is not mistaken for a wedge.
    std::vector<std::string> workerDestinations;
    // #1724 review: the running call is itself a Stop (it drops a destination the
    // previous sync selected). A writer running a Stop is never judged wedged:
    // the Stop is bounded by its own deadlines, and a second Stop queued behind
    // it (srt, then rtmp) must still run gracefully.
    bool workerRunningStop = false;
    std::vector<std::string> lastSyncDestinations;
    std::mutex snapshotMutex;
    OutputSenderSession snapshot;
    std::unordered_map<std::string, uint64_t> recoveryBarriers;
    // #1683: syncs submitted / applied in the current and the last full second.
    std::chrono::steady_clock::time_point rateWindowStart{};
    std::chrono::steady_clock::time_point lastWindowStart{};  // start of the last full window
    // Review of #1688: when this worker's sender last became live (0 = not live).
    std::chrono::steady_clock::time_point liveSince{};
    // Review of #1688: Program audio erased by the 5 s backlog cap (100 ns), never silent.
    std::atomic<int64_t> droppedAudio100ns{0};
    std::chrono::steady_clock::time_point lastAudioDropLog{};
    // #1718: the worker call now running, and the last one named as slow, so a
    // call over 1 s is logged once while it runs (with its live stage) and once
    // when it ends (with its duration).
    uint64_t workerSeq = 0;
    uint64_t slowCallLoggedSeq = 0;
    void noteAudioDroppedLocked(size_t erasedInterleaved, int channels, int sampleRate);
    int64_t syncsSubmittedInWindow = 0, syncsAppliedInWindow = 0;
    int64_t syncsSubmittedLastSecond = 0, syncsAppliedLastSecond = 0;
    bool rateMeasured = false;
    void rollRateWindowLocked(std::chrono::steady_clock::time_point now);
  };

  uint64_t enqueue(Item&& item);
  // #1707: release the deselected network destinations a Stop is waiting on,
  // when the worker has been stuck in ANOTHER call (not a Stop) for
  // kWedgedWorkerMs. Caller holds queueMutex. The interrupt is issued under it
  // (#1724 review), so the wedged call cannot finish between the check and the
  // interrupt and leave the next Stop hard; the inner interrupt is non-blocking
  // by contract and never takes this mutex.
  static void interruptWedgedStopsLocked(State& state, const std::vector<std::string>& selected);
  static void writerLoop(std::shared_ptr<State> state);
  static void refreshSessionSummary(OutputSenderSession& session);

  Options options_;
  std::shared_ptr<State> state_;
  std::thread writer_;
};

}  // namespace corevideo::modules
