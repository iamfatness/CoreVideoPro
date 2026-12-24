#include "feed_pacer.h"

#include <algorithm>
#include <chrono>

namespace feed {
namespace {
constexpr int64_t kSpinWindowNs = 1'500'000;  // 1.5 ms, as in comms/tx_pacer.cpp
const int16_t kSilence[kFeedAudioFramesPerSlot * kFeedAudioChannels] = {};
}  // namespace

int64_t SteadyClock::NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void SteadyClock::SleepUntilNs(int64_t targetNs) {
    const int64_t coarseUntil = targetNs - kSpinWindowNs;
    int64_t now = NowNs();
    if (now < coarseUntil) std::this_thread::sleep_for(std::chrono::nanoseconds(coarseUntil - now));
    while (NowNs() < targetNs) std::this_thread::yield();
}

Pacer::Pacer(AudioSource& source, AudioSink& sink, Clock& clock, SentFn sent)
    : source_(source), sink_(sink), clock_(clock), sent_(std::move(sent)) {}

Pacer::~Pacer() { Stop(); }

void Pacer::Start() {
    if (running_.exchange(true, std::memory_order_acq_rel)) return;
    startNs_ = -1;  // a restart starts a new grid, never a catch-up burst
    tick_ = 0;
    primed_ = false;
    dry_ = false;
    thread_ = std::thread([this] { Run(); });
}

void Pacer::Stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) return;
    if (thread_.joinable()) thread_.join();
}

void Pacer::Run() {
    while (running_.load(std::memory_order_acquire)) Tick();
}

void Pacer::RunTicksForTest(int ticks) {
    for (int i = 0; i < ticks; ++i) Tick();
}

void Pacer::Tick() {
    if (startNs_ < 0) startNs_ = clock_.NowNs();
    // Absolute grid. Never "now + period".
    const int64_t targetNs = startNs_ + static_cast<int64_t>(++tick_) * kBlockNs;
    clock_.SleepUntilNs(targetNs);
    const double lateMs = static_cast<double>(clock_.NowNs() - targetNs) / 1e6;

    uint64_t dropped = 0;
    if (source_.Backlog() > kBacklogTrimAbove) {
        while (source_.Backlog() > kBacklogTrimTo && source_.Pop(block_)) ++dropped;
    }
    if (!primed_ && source_.Backlog() >= kPrimeBlocks) {
        primed_ = true;
        dry_ = false;
    }
    const bool haveBlock = primed_ && source_.Pop(block_);
    bool newUnderrun = false;
    if (primed_ && !haveBlock) {
        newUnderrun = !dry_;
        dry_ = true;
        primed_ = false;  // prime again before playing
    }
    const bool canSend = sink_.CanSend();
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        ++stats_.ticks;
        stats_.dropped += dropped;
        stats_.max_late_ms = (std::max)(stats_.max_late_ms, lateMs);
        if (newUnderrun) ++stats_.underruns;
        if (!haveBlock) {
            if (dry_) ++stats_.underrun_ticks;
            else ++stats_.priming_ticks;
        }
        if (!canSend) ++stats_.gated_ticks;
    }
    // The audio clock this tick carries: the block's own stamp, else the last
    // one advanced by a block (silence stands in for that span).
    const int64_t pts = haveBlock ? block_.pts100ns : (lastPts100ns_ != 0 ? lastPts100ns_ + kBlock100ns : 0);
    if (pts != 0) lastPts100ns_ = pts;
    if (!canSend) return;  // the window is shut: counted, dropped

    const bool ok = sink_.Send(haveBlock ? block_.pcm : kSilence, static_cast<int>(kFeedAudioFramesPerSlot));
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        if (ok) ++stats_.sends;
        else ++stats_.send_errors;
    }
    if (ok && sent_) sent_(pts, !haveBlock);
}

PacerStats Pacer::Stats() const {
    std::lock_guard<std::mutex> lock(statsMutex_);
    return stats_;
}

}  // namespace feed
