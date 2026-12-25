#pragma once
// Synthetic Zoom cloud for the latency harness (#1572, docs/reference/latency-measurement.md).
//
// COREVIDEO_FAKE_FEED_LOOPBACK=<name> makes the two synthetic engines stand in for
// "CVP Program -> Zoom send -> Zoom cloud -> CVP receive" without a meeting:
//   - the FEED fake (--feed) writes every picture its feed::Runner hands to the
//     camera sink (what the real engine passes to sendVideoFrame) into a named
//     ring, stamped with the steady clock at the send;
//   - the MAIN fake adds participant 190 ("CVP latency loopback") and emits, as
//     that participant's camera, the newest sent picture whose send stamp is at
//     least COREVIDEO_FAKE_FEED_LOOPBACK_DELAY_MS old (0..500, default 0): a
//     known, injected network delay a harness must find again.
// Test-only: neither real engine reads this, and with the variable unset nothing
// here runs. SDK-free and platform-free so the ring logic is unit-tested
// (native/tests/FakeFeedLoopbackTest.cpp).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace fake_loopback {

constexpr uint32_t kMagic = 0x43564C42u;  // "CVLB"
constexpr uint32_t kSlots = 16;           // 16 pictures: >= 500 ms at 30 fps
constexpr uint32_t kMaxWidth = 1920, kMaxHeight = 1080;
constexpr size_t kPayload = size_t(kMaxWidth) * kMaxHeight * 3 / 2;
constexpr uint32_t kParticipantId = 190;
constexpr const char* kParticipantName = "CVP latency loopback";
constexpr int kMaxDelayMs = 500;

struct alignas(8) Header {
    uint32_t magic;
    uint32_t slotCount;
    uint32_t written;   // pictures written; slot = index % kSlots
    uint32_t reserved;
};
struct alignas(8) Slot {
    uint32_t publication;  // 2*index+1 while writing, 2*index+2 complete
    uint32_t width, height, reserved;
    int64_t sent100ns;     // steady clock at the send
};
constexpr size_t kStride = sizeof(Slot) + kPayload;
constexpr size_t kBytes = sizeof(Header) + kSlots * kStride;

inline uint32_t load(const uint32_t& value) {
    return reinterpret_cast<const std::atomic<uint32_t>&>(value).load(std::memory_order_acquire);
}
inline void store(uint32_t& value, uint32_t next) {
    reinterpret_cast<std::atomic<uint32_t>&>(value).store(next, std::memory_order_release);
}
inline Slot* slotAt(void* view, uint32_t index) {
    return reinterpret_cast<Slot*>(static_cast<uint8_t*>(view) + sizeof(Header) + size_t(index % kSlots) * kStride);
}
inline const Slot* slotAt(const void* view, uint32_t index) { return slotAt(const_cast<void*>(view), index); }

// Clamp the injected delay to 0..kMaxDelayMs (the ring holds kSlots pictures).
inline int clampDelayMs(int ms) { return ms < 0 ? 0 : (ms > kMaxDelayMs ? kMaxDelayMs : ms); }

// Writer (the feed fake). Returns false for a picture the ring cannot carry.
inline bool write(void* view, size_t size, const uint8_t* i420, uint32_t width, uint32_t height, int64_t sent100ns) {
    if (!view || size < kBytes || !i420 || !width || !height || (width & 1) || (height & 1) ||
        width > kMaxWidth || height > kMaxHeight) return false;
    auto& header = *static_cast<Header*>(view);
    if (header.magic != kMagic) {
        header.slotCount = kSlots;
        store(header.written, 0);
        for (uint32_t i = 0; i < kSlots; ++i) store(slotAt(view, i)->publication, 0);
        header.magic = kMagic;
    }
    const uint32_t index = load(header.written);
    Slot* slot = slotAt(view, index);
    store(slot->publication, index * 2 + 1);
    slot->width = width;
    slot->height = height;
    slot->sent100ns = sent100ns;
    std::memcpy(reinterpret_cast<uint8_t*>(slot) + sizeof(Slot), i420, size_t(width) * height * 3 / 2);
    store(slot->publication, index * 2 + 2);
    store(header.written, index + 1);
    return true;
}

struct Picture {
    std::vector<uint8_t> i420;
    uint32_t width = 0, height = 0;
    int64_t sent100ns = 0;
};

// Reader (the main fake). Copies the OLDEST picture at or after `next` once it
// is due (sent100ns + delay100ns <= now100ns) and advances `next` past it: in
// order and never skipped, as a receiver's jitter buffer hands them on (a
// latest-wins reader on a 30 Hz tick dropped every other picture once a delay
// put two due in one tick). Only a lapped reader loses pictures. Returns false
// when nothing is due. A slot overwritten during the copy is refused, never
// emitted torn.
inline bool takeDue(const void* view, size_t size, uint32_t& next, int64_t now100ns, int64_t delay100ns,
                    Picture& out) {
    if (!view || size < kBytes) return false;
    const auto& header = *static_cast<const Header*>(view);
    if (header.magic != kMagic) return false;
    const uint32_t written = load(header.written);
    if (written == next) return false;
    const uint32_t oldest = written > kSlots ? written - kSlots : 0;
    if (next < oldest) next = oldest;  // lapped: the overwritten pictures are gone
    {
        const uint32_t index = next;
        const Slot* slot = slotAt(view, index);
        if (load(slot->publication) != index * 2 + 2) return false;  // still being written
        if (slot->sent100ns + delay100ns > now100ns) return false;  // not due yet
        const uint32_t width = slot->width, height = slot->height;
        const int64_t sent = slot->sent100ns;
        if (!width || !height || width > kMaxWidth || height > kMaxHeight) return false;
        out.i420.resize(size_t(width) * height * 3 / 2);
        std::memcpy(out.i420.data(), reinterpret_cast<const uint8_t*>(slot) + sizeof(Slot), out.i420.size());
        if (load(slot->publication) != index * 2 + 2) return false;  // overwritten mid-copy
        out.width = width;
        out.height = height;
        out.sent100ns = sent;
        next = index + 1;
        return true;
    }
}

}  // namespace fake_loopback
