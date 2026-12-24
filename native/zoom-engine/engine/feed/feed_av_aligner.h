#pragma once

// Lip-sync for the Zoom feed (#1538 phase 2). The core stamps the Program
// picture and the return audio with the same Program tick clock (the audio
// already delayed by the Program buffer, exactly as for Program recording).
// Zoom carries no timestamps, so sync is what we hand it when: a picture is
// sent in the same pacer tick as the audio block whose 20 ms span holds the
// picture's timestamp. A picture never goes out ahead of its sound, and at most
// one block (20 ms) after it.
//
// With no audio moving (the mic window shut, the return not yet flowing), a
// picture waits at most 200 ms for audio, then goes out by the wall clock 60 ms
// after it arrived, so the far side still sees Program.

#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

namespace feed {

struct VideoFrame {
    int64_t pts100ns = 0;
    int64_t arrived100ns = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    std::shared_ptr<const std::vector<uint8_t>> i420;
};

struct AlignerStats {
    uint64_t released_with_audio = 0;
    uint64_t released_by_clock = 0;
    uint64_t dropped = 0;  // queue full: the oldest picture was dropped
    int64_t last_offset100ns = 0;  // picture pts - audio block pts at release
};

class AvAligner {
 public:
    static constexpr size_t kMaxQueued = 8;
    static constexpr int64_t kBlock100ns = 200'000;          // 20 ms
    static constexpr int64_t kAudioSilentAfter100ns = 2'000'000;  // 200 ms
    static constexpr int64_t kClockHold100ns = 600'000;       // 60 ms

    void PushVideo(VideoFrame frame) {
        if (queue_.size() >= kMaxQueued) {
            queue_.pop_front();
            ++stats_.dropped;
        }
        queue_.push_back(std::move(frame));
    }

    // The pacer just sent the block stamped blockPts (at wall time now100ns):
    // every queued picture with pts < blockPts + 20 ms goes out now.
    std::vector<VideoFrame> ReleaseForAudio(int64_t blockPts100ns, int64_t now100ns) {
        lastAudioWall100ns_ = now100ns;
        std::vector<VideoFrame> out;
        while (!queue_.empty() && queue_.front().pts100ns < blockPts100ns + kBlock100ns) {
            stats_.last_offset100ns = queue_.front().pts100ns - blockPts100ns;
            ++stats_.released_with_audio;
            out.push_back(std::move(queue_.front()));
            queue_.pop_front();
        }
        return out;
    }

    // Called on the video thread's own cadence: only when no audio block has
    // been sent for 200 ms, pictures older than 60 ms go out by the clock.
    std::vector<VideoFrame> ReleaseByClock(int64_t now100ns) {
        std::vector<VideoFrame> out;
        if (lastAudioWall100ns_ != 0 && now100ns - lastAudioWall100ns_ < kAudioSilentAfter100ns) return out;
        while (!queue_.empty() && now100ns - queue_.front().arrived100ns >= kClockHold100ns) {
            ++stats_.released_by_clock;
            out.push_back(std::move(queue_.front()));
            queue_.pop_front();
        }
        return out;
    }

    [[nodiscard]] size_t Queued() const { return queue_.size(); }
    [[nodiscard]] const AlignerStats& Stats() const { return stats_; }

 private:
    std::deque<VideoFrame> queue_;
    int64_t lastAudioWall100ns_ = 0;
    AlignerStats stats_;
};

}  // namespace feed
