// The latency harness's synthetic Zoom cloud (#1572): the ring the --feed fake
// writes its sent pictures into and the main fake reads back after an injected
// delay (native/zoom-engine/fake/fake-feed-loopback.h).

#include "../zoom-engine/fake/fake-feed-loopback.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {

constexpr int64_t kMs = 10'000;  // 100 ns units per millisecond

std::vector<uint8_t> picture(uint32_t width, uint32_t height, uint8_t luma) {
    std::vector<uint8_t> i420(size_t(width) * height * 3 / 2, 128);
    std::fill(i420.begin(), i420.begin() + size_t(width) * height, luma);
    return i420;
}

struct Ring {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(fake_loopback::kBytes + 64);
    void* view() { return reinterpret_cast<void*>((reinterpret_cast<uintptr_t>(bytes.data()) + 7) & ~uintptr_t(7)); }
};

}  // namespace

TEST(FakeFeedLoopback, EmitsAPictureOnlyOnceItsDelayHasPassed) {
    Ring ring;
    const auto sent = picture(64, 36, 200);
    ASSERT_TRUE(fake_loopback::write(ring.view(), fake_loopback::kBytes, sent.data(), 64, 36, 1000 * kMs));
    uint32_t next = 0;
    fake_loopback::Picture out;
    EXPECT_FALSE(fake_loopback::takeDue(ring.view(), fake_loopback::kBytes, next, 1099 * kMs, 100 * kMs, out));
    EXPECT_EQ(next, 0u);
    ASSERT_TRUE(fake_loopback::takeDue(ring.view(), fake_loopback::kBytes, next, 1100 * kMs, 100 * kMs, out));
    EXPECT_EQ(out.width, 64u);
    EXPECT_EQ(out.height, 36u);
    EXPECT_EQ(out.sent100ns, 1000 * kMs);
    EXPECT_EQ(out.i420, sent);
    EXPECT_EQ(next, 1u);
    // Never emitted twice.
    EXPECT_FALSE(fake_loopback::takeDue(ring.view(), fake_loopback::kBytes, next, 2000 * kMs, 100 * kMs, out));
}

TEST(FakeFeedLoopback, EmitsEveryPictureInOrderNeverSkipping) {
    Ring ring;
    for (uint32_t i = 0; i < 4; ++i) {
        const auto sent = picture(64, 36, static_cast<uint8_t>(10 + i));
        ASSERT_TRUE(fake_loopback::write(ring.view(), fake_loopback::kBytes, sent.data(), 64, 36, (1000 + 33 * i) * kMs));
    }
    uint32_t next = 0;
    fake_loopback::Picture out;
    // At 1070 ms with a 0 delay pictures 0..2 are due: they come out one per call, oldest first.
    for (uint8_t expected : {10, 11, 12}) {
        ASSERT_TRUE(fake_loopback::takeDue(ring.view(), fake_loopback::kBytes, next, 1070 * kMs, 0, out));
        EXPECT_EQ(out.i420[0], expected);
    }
    EXPECT_FALSE(fake_loopback::takeDue(ring.view(), fake_loopback::kBytes, next, 1070 * kMs, 0, out));  // 3 not due
    ASSERT_TRUE(fake_loopback::takeDue(ring.view(), fake_loopback::kBytes, next, 1100 * kMs, 0, out));
    EXPECT_EQ(out.i420[0], 13);
    EXPECT_EQ(next, 4u);
}

TEST(FakeFeedLoopback, ALappedReaderSkipsTheOverwrittenPictures) {
    Ring ring;
    for (uint32_t i = 0; i < fake_loopback::kSlots + 3; ++i) {
        const auto sent = picture(16, 8, static_cast<uint8_t>(i));
        ASSERT_TRUE(fake_loopback::write(ring.view(), fake_loopback::kBytes, sent.data(), 16, 8, (1000 + i) * kMs));
    }
    uint32_t next = 0;
    fake_loopback::Picture out;
    // Pictures 0..2 were overwritten: the reader resumes at the oldest still held (3).
    ASSERT_TRUE(fake_loopback::takeDue(ring.view(), fake_loopback::kBytes, next, 5000 * kMs, 0, out));
    EXPECT_EQ(out.i420[0], 3);
    EXPECT_EQ(next, 4u);
}

TEST(FakeFeedLoopback, RefusesPicturesTheRingCannotCarry) {
    Ring ring;
    const auto big = picture(1922, 1080, 1);
    EXPECT_FALSE(fake_loopback::write(ring.view(), fake_loopback::kBytes, big.data(), 1922, 1080, 0));
    const auto odd = picture(63, 36, 1);
    EXPECT_FALSE(fake_loopback::write(ring.view(), fake_loopback::kBytes, odd.data(), 63, 36, 0));
    const auto fits = picture(64, 36, 1);
    EXPECT_FALSE(fake_loopback::write(ring.view(), fake_loopback::kBytes - 1, fits.data(), 64, 36, 0));
    uint32_t next = 0;
    fake_loopback::Picture out;
    EXPECT_FALSE(fake_loopback::takeDue(ring.view(), fake_loopback::kBytes, next, 1, 0, out));  // never written
}

TEST(FakeFeedLoopback, DelayIsClampedToWhatTheRingHolds) {
    EXPECT_EQ(fake_loopback::clampDelayMs(-5), 0);
    EXPECT_EQ(fake_loopback::clampDelayMs(120), 120);
    EXPECT_EQ(fake_loopback::clampDelayMs(5000), fake_loopback::kMaxDelayMs);
    // 16 slots at 30 fps cover the maximum delay.
    EXPECT_GE(fake_loopback::kSlots * 1000 / 30, static_cast<uint32_t>(fake_loopback::kMaxDelayMs));
}
