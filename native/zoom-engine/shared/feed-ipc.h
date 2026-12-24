#pragma once

// The Zoom feed's outbound media (#1538 phase 2, docs/reference/zoom-feed.md):
// two shared-memory regions the CORE creates and writes and the feed ENGINE
// opens read-only. Names derive from the feed engine's own IPC token, so they
// never collide with the main meeting's engine.
//
//   <prefix>feed_out_audio  a 64-slot ring of 20 ms stereo 48 kHz int16 blocks,
//                           one per audio-worker tick, each stamped with the
//                           Program tick clock (100 ns, steady clock).
//   <prefix>feed_out_video  one I420 picture (BT.709 limited, up to 1920x1080)
//                           stamped with the same clock.
//
// Both use the seqlock protocol of ShmFrameHeader: odd while writing, even when
// complete; a reader copies, then re-checks the sequence.

#include "engine-ipc.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

constexpr uint32_t kFeedAudioMagic = 0x31414446u;  // "FDA1"
constexpr uint32_t kFeedVideoMagic = 0x31564446u;  // "FDV1"
constexpr uint32_t kFeedAudioSlots = 64;
constexpr uint32_t kFeedAudioFramesPerSlot = 960;  // 20 ms at 48 kHz
constexpr uint32_t kFeedAudioChannels = 2;
constexpr uint32_t kFeedAudioSampleRate = 48000;
constexpr uint32_t kFeedVideoMaxWidth = 1920;
constexpr uint32_t kFeedVideoMaxHeight = 1080;

#pragma pack(push, 8)
struct FeedAudioRingHeader {
    uint32_t magic;
    uint32_t slot_count;
    uint32_t frames_per_slot;
    uint32_t channels;
    uint32_t sample_rate;
    volatile uint32_t write_counter;  // slots published so far
    uint64_t reserved;
};

struct FeedAudioSlot {
    volatile uint32_t seq;  // 2*n+1 while writing slot n, 2*n+2 when complete
    uint32_t frames;
    int64_t pts100ns;
    int16_t pcm[kFeedAudioFramesPerSlot * kFeedAudioChannels];
};

struct FeedVideoHeader {
    uint32_t magic;
    volatile uint32_t seq;  // odd while writing
    uint32_t width;
    uint32_t height;
    int64_t pts100ns;
    uint64_t frame_counter;  // pictures published so far
};
#pragma pack(pop)

inline size_t feed_audio_region_size() {
    return sizeof(FeedAudioRingHeader) + static_cast<size_t>(kFeedAudioSlots) * sizeof(FeedAudioSlot);
}

inline size_t feed_i420_size(uint32_t width, uint32_t height) {
    const size_t luma = static_cast<size_t>(width) * height;
    return luma + 2 * ((static_cast<size_t>(width) / 2) * (height / 2));
}

inline size_t feed_video_region_size() {
    return sizeof(FeedVideoHeader) + feed_i420_size(kFeedVideoMaxWidth, kFeedVideoMaxHeight);
}

inline std::string feed_audio_region_name(const std::string& token) {
    return ipc_shm_prefix(token) + "feed_out_audio";
}

inline std::string feed_video_region_name(const std::string& token) {
    return ipc_shm_prefix(token) + "feed_out_video";
}

// ── Writer side (the core) ────────────────────────────────────────────────────

inline void feed_audio_ring_init(void* base) {
    auto* header = static_cast<FeedAudioRingHeader*>(base);
    std::memset(base, 0, feed_audio_region_size());
    header->slot_count = kFeedAudioSlots;
    header->frames_per_slot = kFeedAudioFramesPerSlot;
    header->channels = kFeedAudioChannels;
    header->sample_rate = kFeedAudioSampleRate;
    header->write_counter = 0;
    std::atomic_thread_fence(std::memory_order_release);
    header->magic = kFeedAudioMagic;  // last: readers ignore the region until it is laid out
}

// One full 20 ms block (kFeedAudioFramesPerSlot stereo frames).
inline void feed_audio_write(void* base, const int16_t* stereo, int64_t pts100ns) {
    auto* header = static_cast<FeedAudioRingHeader*>(base);
    const uint32_t n = header->write_counter;
    auto* slot = reinterpret_cast<FeedAudioSlot*>(static_cast<char*>(base) + sizeof(FeedAudioRingHeader)) +
                 (n % kFeedAudioSlots);
    slot->seq = 2u * n + 1u;
    std::atomic_thread_fence(std::memory_order_release);
    slot->frames = kFeedAudioFramesPerSlot;
    slot->pts100ns = pts100ns;
    std::memcpy(slot->pcm, stereo, sizeof(slot->pcm));
    std::atomic_thread_fence(std::memory_order_release);
    slot->seq = 2u * n + 2u;
    std::atomic_thread_fence(std::memory_order_release);
    header->write_counter = n + 1u;
}

inline void feed_video_init(void* base) {
    auto* header = static_cast<FeedVideoHeader*>(base);
    std::memset(base, 0, sizeof(FeedVideoHeader));
    std::atomic_thread_fence(std::memory_order_release);
    header->magic = kFeedVideoMagic;
}

inline bool feed_video_write(void* base, const uint8_t* i420, uint32_t width, uint32_t height, int64_t pts100ns) {
    if (width == 0 || height == 0 || width > kFeedVideoMaxWidth || height > kFeedVideoMaxHeight || (width & 1u) ||
        (height & 1u))
        return false;
    auto* header = static_cast<FeedVideoHeader*>(base);
    const uint32_t seq = header->seq;
    header->seq = seq + 1u;  // odd
    std::atomic_thread_fence(std::memory_order_release);
    header->width = width;
    header->height = height;
    header->pts100ns = pts100ns;
    std::memcpy(static_cast<char*>(base) + sizeof(FeedVideoHeader), i420, feed_i420_size(width, height));
    header->frame_counter = header->frame_counter + 1u;
    std::atomic_thread_fence(std::memory_order_release);
    header->seq = seq + 2u;  // even
    return true;
}

// ── Reader side (the feed engine) ─────────────────────────────────────────────

struct FeedAudioBlock {
    int64_t pts100ns = 0;
    int16_t pcm[kFeedAudioFramesPerSlot * kFeedAudioChannels] = {};
};

inline bool feed_audio_ring_ready(const void* base) {
    const auto* header = static_cast<const FeedAudioRingHeader*>(base);
    return base != nullptr && header->magic == kFeedAudioMagic && header->slot_count == kFeedAudioSlots &&
           header->frames_per_slot == kFeedAudioFramesPerSlot && header->channels == kFeedAudioChannels;
}

// Slots published and not yet read (capped at the ring).
inline uint32_t feed_audio_backlog(const void* base, uint32_t next) {
    if (!feed_audio_ring_ready(base)) return 0;
    const uint32_t available = static_cast<const FeedAudioRingHeader*>(base)->write_counter - next;
    if (static_cast<int32_t>(available) < 0) return 0;
    return available > kFeedAudioSlots ? kFeedAudioSlots : available;
}

// Reads the slot `next` points at. Returns false when nothing new is
// published. Slots the writer lapped are skipped and added to `lost`; a torn
// slot (the writer came back to it mid-copy) is retried once, then counted lost.
inline bool feed_audio_read(const void* base, uint32_t& next, FeedAudioBlock& out, uint64_t& lost) {
    if (!feed_audio_ring_ready(base)) return false;
    const auto* header = static_cast<const FeedAudioRingHeader*>(base);
    for (int attempt = 0; attempt < 4; ++attempt) {
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t written = header->write_counter;
        if (written == next) return false;
        if (static_cast<int32_t>(written - next) < 0) {  // the core re-created the ring
            next = written;
            return false;
        }
        if (written - next > kFeedAudioSlots) {
            lost += written - next - kFeedAudioSlots;
            next = written - kFeedAudioSlots;
        }
        const auto* slot = reinterpret_cast<const FeedAudioSlot*>(static_cast<const char*>(base) +
                                                                  sizeof(FeedAudioRingHeader)) +
                           (next % kFeedAudioSlots);
        const uint32_t before = slot->seq;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (before != 2u * next + 2u) {
            // Overwritten by a newer lap (or mid-write): skip it.
            ++lost;
            ++next;
            continue;
        }
        out.pts100ns = slot->pts100ns;
        std::memcpy(out.pcm, slot->pcm, sizeof(out.pcm));
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot->seq != before) {
            ++lost;
            ++next;
            continue;
        }
        ++next;
        return true;
    }
    return false;
}

struct FeedVideoPicture {
    uint32_t width = 0;
    uint32_t height = 0;
    int64_t pts100ns = 0;
    uint64_t frameCounter = 0;
    std::vector<uint8_t> i420;
};

// Copies the picture when its frame_counter moved past `lastCounter`.
inline bool feed_video_read(const void* base, uint64_t lastCounter, FeedVideoPicture& out) {
    const auto* header = static_cast<const FeedVideoHeader*>(base);
    if (base == nullptr || header->magic != kFeedVideoMagic) return false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const uint32_t before = header->seq;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (before & 1u) continue;
        const uint64_t counter = header->frame_counter;
        if (counter == lastCounter) return false;
        const uint32_t width = header->width;
        const uint32_t height = header->height;
        if (width == 0 || height == 0 || width > kFeedVideoMaxWidth || height > kFeedVideoMaxHeight) return false;
        out.i420.resize(feed_i420_size(width, height));
        std::memcpy(out.i420.data(), static_cast<const char*>(base) + sizeof(FeedVideoHeader), out.i420.size());
        out.width = width;
        out.height = height;
        out.pts100ns = header->pts100ns;
        out.frameCounter = counter;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (header->seq == before) return true;
    }
    return false;
}
