#include "modules/ZoomFeedOutbound.h"

#include "feed-ipc.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace corevideo::modules {

void convertNv12ToI420(const std::uint8_t* nv12, int width, int height, std::uint8_t* i420) {
  const std::size_t luma = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  std::memcpy(i420, nv12, luma);
  const std::size_t chromaW = static_cast<std::size_t>(width) / 2;
  const std::size_t chromaH = static_cast<std::size_t>(height) / 2;
  const std::uint8_t* uv = nv12 + luma;
  std::uint8_t* u = i420 + luma;
  std::uint8_t* v = u + chromaW * chromaH;
  for (std::size_t y = 0; y < chromaH; ++y) {
    const std::uint8_t* row = uv + y * static_cast<std::size_t>(width);
    std::uint8_t* uRow = u + y * chromaW;
    std::uint8_t* vRow = v + y * chromaW;
    for (std::size_t x = 0; x < chromaW; ++x) {
      uRow[x] = row[2 * x];
      vRow[x] = row[2 * x + 1];
    }
  }
}

struct ZoomFeedOutbound::Regions {
  ShmRegion audio;
  ShmRegion video;
  ~Regions() {
    shm_region_destroy(audio);
    shm_region_destroy(video);
  }
};

ZoomFeedOutbound::ZoomFeedOutbound(std::string instanceToken)
    : token_(std::move(instanceToken)), regions_(std::make_unique<Regions>()) {
  if (shm_region_create(regions_->audio, feed_audio_region_name(token_), feed_audio_region_size())) {
    feed_audio_ring_init(regions_->audio.ptr);
    audioBase_ = regions_->audio.ptr;
  }
  if (shm_region_create(regions_->video, feed_video_region_name(token_), feed_video_region_size())) {
    feed_video_init(regions_->video.ptr);
    videoBase_ = regions_->video.ptr;
  }
  pending_.reserve(kFeedAudioFramesPerSlot * kFeedAudioChannels);
  writer_ = std::thread([this] { writerLoop(); });
}

ZoomFeedOutbound::~ZoomFeedOutbound() {
  {
    std::lock_guard<std::mutex> lock(videoMutex_);
    stopping_ = true;
    writerHeld_ = false;
  }
  videoCv_.notify_all();
  if (writer_.joinable()) writer_.join();
}

void ZoomFeedOutbound::pushAudio(const float* stereo, std::size_t frames, std::int64_t pts100ns) {
  if (audioBase_ == nullptr || stereo == nullptr) return;
  constexpr std::size_t kBlockSamples = kFeedAudioFramesPerSlot * kFeedAudioChannels;
  for (std::size_t frame = 0; frame < frames; ++frame) {
    if (pending_.empty()) {
      // The block starts at this frame: its own time on the tick clock.
      pendingPts100ns_ = pts100ns + static_cast<std::int64_t>(frame) * 10'000'000 / kFeedAudioSampleRate;
    }
    for (std::size_t channel = 0; channel < kFeedAudioChannels; ++channel) {
      const float sample = std::clamp(stereo[frame * kFeedAudioChannels + channel], -1.0f, 1.0f);
      pending_.push_back(static_cast<std::int16_t>(std::lrintf(sample * 32767.0f)));
    }
    if (pending_.size() == kBlockSamples) {
      feed_audio_write(audioBase_, pending_.data(), pendingPts100ns_);
      audioBlocks_.fetch_add(1, std::memory_order_relaxed);
      pending_.clear();
    }
  }
}

void ZoomFeedOutbound::offerVideo(std::shared_ptr<const std::vector<std::uint8_t>> nv12, int width, int height,
                                  std::int64_t pts100ns) {
  if (!nv12) return;
  {
    std::lock_guard<std::mutex> lock(videoMutex_);
    offered_ = std::move(nv12);  // latest wins: an unwritten older picture is simply replaced
    offeredWidth_ = width;
    offeredHeight_ = height;
    offeredPts100ns_ = pts100ns;
  }
  videoOffered_.fetch_add(1, std::memory_order_relaxed);
  videoCv_.notify_one();
}

void ZoomFeedOutbound::holdWriterForTest(bool held) {
  {
    std::lock_guard<std::mutex> lock(videoMutex_);
    writerHeld_ = held;
  }
  videoCv_.notify_all();
}

void ZoomFeedOutbound::writerLoop() {
  constexpr std::int64_t kInterval100ns = 10'000'000 / 30;  // 30 fps
  constexpr std::int64_t kJitter100ns = 20'000;             // 2 ms
  for (;;) {
    std::shared_ptr<const std::vector<std::uint8_t>> picture;
    int width = 0, height = 0;
    std::int64_t pts = 0;
    {
      std::unique_lock<std::mutex> lock(videoMutex_);
      videoCv_.wait(lock, [&] { return stopping_ || (offered_ && !writerHeld_); });
      if (stopping_) return;
      picture = std::move(offered_);
      offered_.reset();
      width = offeredWidth_;
      height = offeredHeight_;
      pts = offeredPts100ns_;
    }
    const bool fits = width > 0 && height > 0 && (width % 2) == 0 && (height % 2) == 0 &&
                      width <= static_cast<int>(kFeedVideoMaxWidth) && height <= static_cast<int>(kFeedVideoMaxHeight) &&
                      picture->size() >= static_cast<std::size_t>(width) * height * 3 / 2;
    const bool due = lastWrittenPts100ns_ == 0 || pts >= lastWrittenPts100ns_ + kInterval100ns - kJitter100ns;
    if (!fits || !due || videoBase_ == nullptr) {
      videoSkipped_.fetch_add(1, std::memory_order_relaxed);
      continue;
    }
    i420_.resize(feed_i420_size(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)));
    convertNv12ToI420(picture->data(), width, height, i420_.data());
    if (feed_video_write(videoBase_, i420_.data(), static_cast<std::uint32_t>(width),
                         static_cast<std::uint32_t>(height), pts)) {
      lastWrittenPts100ns_ = pts;
      videoWritten_.fetch_add(1, std::memory_order_relaxed);
    } else {
      videoSkipped_.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

ZoomFeedOutbound::Counters ZoomFeedOutbound::counters() const {
  Counters counters;
  counters.audioBlocks = audioBlocks_.load(std::memory_order_relaxed);
  counters.videoOffered = videoOffered_.load(std::memory_order_relaxed);
  counters.videoWritten = videoWritten_.load(std::memory_order_relaxed);
  counters.videoSkipped = videoSkipped_.load(std::memory_order_relaxed);
  return counters;
}

}  // namespace corevideo::modules
