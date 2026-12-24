#pragma once

// The Zoom feed's outbound media (#1538 phase 2, docs/reference/zoom-feed.md):
// the core side of the two regions in zoom-engine/shared/feed-ipc.h. The core
// creates and writes them; the feed engine (its own process) reads them.
//
//   pushAudio  the audio worker, once per tick: the feeding return bus, already
//              delayed by the Program buffer, stamped with the tick's
//              outputTimestamp100ns. A ring write, never a wait.
//   offerVideo the 60 Hz video output tick: the Program NV12 tap and its
//              timelineTimestamp100ns, handed off latest-wins. The writer
//              thread keeps 30 fps by timestamp, converts NV12 to I420 and
//              writes the slot: never the render thread, never coreMutex.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace corevideo::modules {

// NV12 (Y plane, then interleaved UV) to tightly packed I420. Exposed for tests.
void convertNv12ToI420(const std::uint8_t* nv12, int width, int height, std::uint8_t* i420);

class ZoomFeedOutbound {
 public:
  struct Counters {
    std::uint64_t audioBlocks = 0;
    std::uint64_t videoOffered = 0;
    std::uint64_t videoWritten = 0;
    std::uint64_t videoSkipped = 0;  // above 30 fps, or a size the slot cannot hold
  };

  // Creates both regions named from the feed engine's IPC token.
  explicit ZoomFeedOutbound(std::string instanceToken);
  ~ZoomFeedOutbound();
  ZoomFeedOutbound(const ZoomFeedOutbound&) = delete;
  ZoomFeedOutbound& operator=(const ZoomFeedOutbound&) = delete;

  [[nodiscard]] bool ok() const { return audioBase_ != nullptr && videoBase_ != nullptr; }
  [[nodiscard]] const std::string& instanceToken() const { return token_; }

  // Interleaved stereo float [-1, 1]; `pts100ns` stamps the first frame. Full
  // 960-frame blocks are published; a remainder waits for the next push. One
  // caller (the audio worker).
  void pushAudio(const float* stereo, std::size_t frames, std::int64_t pts100ns);

  void offerVideo(std::shared_ptr<const std::vector<std::uint8_t>> nv12, int width, int height,
                  std::int64_t pts100ns);

  [[nodiscard]] Counters counters() const;

  // TEST SEAM: blocks the writer thread while `held` (to prove offerVideo
  // never waits on it).
  void holdWriterForTest(bool held);

 private:
  void writerLoop();

  std::string token_;
  struct Regions;
  std::unique_ptr<Regions> regions_;
  void* audioBase_ = nullptr;
  void* videoBase_ = nullptr;

  // Audio worker only.
  std::vector<std::int16_t> pending_;
  std::int64_t pendingPts100ns_ = 0;
  std::atomic<std::uint64_t> audioBlocks_{0};

  // Video hand-off.
  mutable std::mutex videoMutex_;
  std::condition_variable videoCv_;
  std::shared_ptr<const std::vector<std::uint8_t>> offered_;
  int offeredWidth_ = 0, offeredHeight_ = 0;
  std::int64_t offeredPts100ns_ = 0;
  bool stopping_ = false;
  bool writerHeld_ = false;
  std::atomic<std::uint64_t> videoOffered_{0}, videoWritten_{0}, videoSkipped_{0};
  std::int64_t lastWrittenPts100ns_ = 0;
  std::vector<std::uint8_t> i420_;
  std::thread writer_;
};

}  // namespace corevideo::modules
