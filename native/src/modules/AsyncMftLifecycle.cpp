#include "modules/AsyncMftLifecycle.h"

#include <atomic>

namespace corevideo::modules {
namespace {

struct Counters {
  std::atomic<uint64_t> created{0}, retired{0}, shutDown{0}, noShutdownInterface{0}, shutdownFailures{0},
      released{0}, pending{0}, lateEvents{0}, quiesceTimeouts{0}, slowReleases{0}, synchronousFallbacks{0},
      leaked{0}, reaperExceptions{0}, accountingErrors{0}, gateHoldMaxUs{0}, gateWaitMaxUs{0};
};

Counters& counters() {
  // Leaked with the reaper: a release can run during process exit.
  static auto* c = new Counters();
  return *c;
}

}  // namespace

AsyncMftLifecycleCounters asyncMftLifecycleCounters() {
  auto& c = counters();
  AsyncMftLifecycleCounters out;
  out.released = c.released.load();
  out.created = c.created.load();
  out.retired = c.retired.load();
  out.shutDown = c.shutDown.load();
  out.noShutdownInterface = c.noShutdownInterface.load();
  out.shutdownFailures = c.shutdownFailures.load();
  // Never clamped silently: released ahead of created is an accounting bug,
  // counted where it happens (accountingErrors) and reported here as 0 live.
  out.live = out.created >= out.released ? out.created - out.released : 0;
  out.pending = c.pending.load();
  out.lateEvents = c.lateEvents.load();
  out.quiesceTimeouts = c.quiesceTimeouts.load();
  out.slowReleases = c.slowReleases.load();
  out.synchronousFallbacks = c.synchronousFallbacks.load();
  out.leaked = c.leaked.load();
  out.reaperExceptions = c.reaperExceptions.load();
  out.accountingErrors = c.accountingErrors.load();
  out.gateHoldMaxUs = c.gateHoldMaxUs.load();
  out.gateWaitMaxUs = c.gateWaitMaxUs.load();
  return out;
}

}  // namespace corevideo::modules

#if defined(_WIN32)

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <new>
#include <shared_mutex>
#include <thread>

#include <mfapi.h>
#include <mferror.h>
#include <objbase.h>

#include "core/BoundedAsyncLog.h"

#pragma comment(lib, "mfplat")

namespace corevideo::modules {
namespace {

using Clock = std::chrono::steady_clock;
using Microsoft::WRL::ComPtr;

std::atomic<int> retireMode{static_cast<int>(AsyncMftRetireModeForTesting::Ordered)};

// Shared by creations (they may run in parallel: ISO writers open together),
// exclusive for the reaper's Shutdown and final Release. So no creation ever
// overlaps a destruction, and no two destructions overlap.
std::shared_mutex& gate() {
  static auto* g = new std::shared_mutex();  // leaked: a detached thread may hold it at exit
  return *g;
}
thread_local int gateDepth = 0;  // a nested acquisition would be a bug (logged)

long long nowUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}
long long msSince(Clock::time_point t) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}
void raiseMax(std::atomic<uint64_t>& max, uint64_t value) {
  uint64_t seen = max.load();
  while (value > seen && !max.compare_exchange_weak(seen, value)) {}
}

// Drain one MFT's ready output and throw it away (every consumer has already
// detached; this only lets the driver finish the samples it accepted).
int discardOutput(IMFTransform* transform) {
  int discarded = 0;
  for (int guard = 0; guard < 64; ++guard) {
    MFT_OUTPUT_STREAM_INFO info{};
    if (FAILED(transform->GetOutputStreamInfo(0, &info))) return discarded;
    MFT_OUTPUT_DATA_BUFFER out{};
    ComPtr<IMFSample> sample;
    const bool mftAllocates =
        (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    if (!mftAllocates) {
      ComPtr<IMFMediaBuffer> buffer;
      if (FAILED(MFCreateSample(&sample)) ||
          FAILED(MFCreateMemoryBuffer((std::max<DWORD>)(info.cbSize, 1u << 20), &buffer)))
        return discarded;
      sample->AddBuffer(buffer.Get());
      out.pSample = sample.Get();
    }
    DWORD status = 0;
    const HRESULT hr = transform->ProcessOutput(0, 1, &out, &status);
    if (mftAllocates && out.pSample) out.pSample->Release();
    if (out.pEvents) out.pEvents->Release();
    if (FAILED(hr)) return discarded;  // MF_E_TRANSFORM_NEED_MORE_INPUT: nothing left
    ++discarded;
  }
  return discarded;
}

// Every hand-off gets a sequence number; the registry holds the MFT count of
// every hand-off not yet released, so a start can wait only for retirements
// queued BEFORE it (never for its own refused MFT's release).
std::atomic<uint64_t> nextJobSeq{1};
struct Outstanding {
  std::mutex mutex;
  std::map<uint64_t, uint64_t> mftsBySeq;
};
Outstanding& outstanding() {
  static auto* o = new Outstanding();  // leaked with the reaper
  return *o;
}
void registerOutstanding(uint64_t seq, uint64_t mfts) {
  if (mfts == 0) return;
  std::lock_guard<std::mutex> lock(outstanding().mutex);
  outstanding().mftsBySeq[seq] = mfts;
}
void unregisterOutstanding(uint64_t seq) {
  std::lock_guard<std::mutex> lock(outstanding().mutex);
  outstanding().mftsBySeq.erase(seq);
}
uint64_t outstandingBefore(uint64_t ticket) {
  std::lock_guard<std::mutex> lock(outstanding().mutex);
  uint64_t total = 0;
  for (const auto& [seq, mfts] : outstanding().mftsBySeq) {
    if (seq >= ticket) break;
    total += mfts;
  }
  return total;
}

struct Job {
  uint64_t seq = 0;
  std::vector<AsyncMftToRetire> mfts;
  std::vector<ComPtr<IUnknown>> owned;  // retireMftOwnerOnReaper: no event queue to quiesce
  bool ownedCountsAsMft = false;
  std::string owner;
  std::function<void()> onReleased;
  AsyncMftRetirePolicy policy;
  uint64_t count = 0;  // MFTs this job releases (pending/released accounting)

  // Worst case the reaper spends retiring it (drain + quiesce), and from
  // pick-up to its final release (plus the grace), for a waiter's budget.
  int worstBusyMs() const {
    if (!owned.empty()) return 0;
    bool drains = false;
    for (const auto& m : mfts) drains = drains || m.drain;
    return (drains ? policy.drainMs : 0) + policy.maxQuiesceMs;
  }
  int worstCaseMs() const { return worstBusyMs() + policy.releaseGraceMs; }
};

struct Held {
  uint64_t seq = 0;
  Clock::time_point releaseAt;
  std::vector<ComPtr<IUnknown>> refs;  // released front to back: MFTs first, then their devices
  uint64_t mfts = 0;
  std::string owner;
  std::function<void()> onReleased;
};

// Final Release, under the gate (never overlapping a creation), timed.
void releaseHeld(Held& held) {
  const auto began = Clock::now();
  // One short gate hold per reference, so a starting output waits for at
  // most one release, never a whole batch.
  for (auto& ref : held.refs) {
    AsyncMftGate lock("reaper final release", /*exclusive=*/true);
    try {
      ref.Reset();
    } catch (...) {
      // Never release the rest outside the gate: count it and keep going.
      counters().reaperExceptions.fetch_add(1);
      ::corevideo::core::nativeLogf("[mft-lifecycle] EXCEPTION in a final Release (%s); continuing\n",
                                    held.owner.c_str());
      (void)ref.Detach();
    }
  }
  const auto tookMs = msSince(began);
  auto& c = counters();
  const uint64_t released = c.released.fetch_add(held.mfts) + held.mfts;
  c.pending.fetch_sub(held.mfts);
  unregisterOutstanding(held.seq);
  if (released > c.created.load()) {
    c.accountingErrors.fetch_add(1);
    ::corevideo::core::nativeLogf("[mft-lifecycle] ACCOUNTING ERROR: %llu released > %llu created (%s)\n",
                                  static_cast<unsigned long long>(released),
                                  static_cast<unsigned long long>(c.created.load()), held.owner.c_str());
  }
  if (tookMs >= 250) {
    c.slowReleases.fetch_add(1);
    ::corevideo::core::nativeLogf("[mft-lifecycle] SLOW final release: %s took %lld ms\n", held.owner.c_str(), tookMs);
  }
  if (held.onReleased) {
    try {
      held.onReleased();
    } catch (...) {
      counters().reaperExceptions.fetch_add(1);
      ::corevideo::core::nativeLogf("[mft-lifecycle] EXCEPTION in a release callback (%s)\n", held.owner.c_str());
    }
  }
}

// Steps 1-4 of a retirement: drain, END_STREAMING, quiesce, Shutdown. Returns
// what must be held through the grace period and then released.
Held retireNow(Job& job) {
  auto& c = counters();
  auto& mfts = job.mfts;
  const auto& policy = job.policy;
  Held held;
  held.seq = job.seq;
  held.owner = job.owner;
  held.mfts = job.count;  // onReleased stays on the job: the caller keeps it even if this throws
  if (!job.owned.empty()) {
    if (job.ownedCountsAsMft) c.retired.fetch_add(1);
    for (auto& ref : job.owned) held.refs.push_back(std::move(ref));
    return held;
  }
  const auto began = Clock::now();
  struct Watch {
    ComPtr<IMFMediaEventGenerator> events;
    Clock::time_point lastEvent;
    uint64_t late = 0;
  };
  std::vector<Watch> watches(mfts.size());
  for (size_t i = 0; i < mfts.size(); ++i) {
    (void)mfts[i].transform.As(&watches[i].events);
    watches[i].lastEvent = began;
  }

  // 1. Drain: let the driver finish the samples it accepted; discard them.
  int drained = 0, drainIncomplete = 0;
  for (size_t i = 0; i < mfts.size(); ++i) {
    auto& m = mfts[i];
    if (!m.drain || !m.streaming || !watches[i].events) continue;
    m.transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    const HRESULT hr = m.transform->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    bool completed = false;
    const auto deadline = Clock::now() + std::chrono::milliseconds(policy.drainMs);
    while (SUCCEEDED(hr) && Clock::now() < deadline) {
      ComPtr<IMFMediaEvent> event;
      if (SUCCEEDED(watches[i].events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event)) && event) {
        MediaEventType type = MEUnknown;
        event->GetType(&type);
        if (type == METransformDrainComplete) {
          completed = true;
          break;
        }
        if (type == METransformHaveOutput) drained += discardOutput(m.transform.Get());
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    if (!completed) {
      ++drainIncomplete;
      m.transform->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
  }

  // 2. Stop streaming. 3. Quiesce: every queued driver item ends by posting into
  //    the event queue, so a silent queue is the evidence that it has run dry.
  for (auto& m : mfts)
    if (m.streaming) m.transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
  const auto quiesceBegan = Clock::now();
  for (auto& w : watches) w.lastEvent = quiesceBegan;
  const auto quiet = std::chrono::milliseconds(policy.quietMs);
  const auto settle = std::chrono::milliseconds(policy.minSettleMs);
  const auto deadline = quiesceBegan + std::chrono::milliseconds(policy.maxQuiesceMs);
  bool timedOut = false;
  for (;;) {
    const auto now = Clock::now();
    bool allQuiet = now - quiesceBegan >= settle;
    for (auto& w : watches) {
      if (!w.events) continue;
      for (int n = 0; n < 64; ++n) {
        ComPtr<IMFMediaEvent> event;
        if (FAILED(w.events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event)) || !event) break;
        w.lastEvent = Clock::now();
        ++w.late;
      }
      if (Clock::now() - w.lastEvent < quiet) allQuiet = false;
    }
    if (allQuiet) break;
    if (now >= deadline) {
      timedOut = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  uint64_t late = 0, stillBusy = 0;
  for (auto& w : watches) {
    late += w.late;
    if (w.events && Clock::now() - w.lastEvent < quiet) ++stillBusy;
    w.events.Reset();
  }
  c.lateEvents.fetch_add(late);
  if (timedOut) c.quiesceTimeouts.fetch_add(stillBusy ? stillBusy : 1);

  // 4. Shutdown, under the short gate. The activation caches the object and is
  //    shut down too.
  int noInterface = 0, failures = 0;
  HRESULT firstFailure = S_OK;
  {
    for (auto& m : mfts) {
      // One short gate hold per MFT (a nine-session probe batch held it for
      // ~140 ms in one piece), so a starting output waits for one Shutdown.
      AsyncMftGate lock("reaper shutdown", /*exclusive=*/true);
      ComPtr<IMFShutdown> shutdown;
      if (SUCCEEDED(m.transform.As(&shutdown)) && shutdown) {
        const HRESULT hr = shutdown->Shutdown();
        if (SUCCEEDED(hr)) {
          c.shutDown.fetch_add(1);
        } else {
          ++failures;
          if (SUCCEEDED(firstFailure)) firstFailure = hr;
        }
      } else {
        ++noInterface;
      }
      if (m.activation) {
        const HRESULT hr = m.activation->ShutdownObject();
        if (FAILED(hr)) {
          ++failures;
          if (SUCCEEDED(firstFailure)) firstFailure = hr;
        }
      }
    }
  }
  c.noShutdownInterface.fetch_add(static_cast<uint64_t>(noInterface));
  c.shutdownFailures.fetch_add(static_cast<uint64_t>(failures));
  c.retired.fetch_add(mfts.size());
  ::corevideo::core::nativeLogf(
      "[mft-lifecycle] %s retired %zu hardware MFT(s): drained=%d%s late-events=%llu quiet-after=%lldms%s "
      "no-shutdown-interface=%d shutdown-failures=%d first-failure-hr=0x%08lX\n",
      job.owner.c_str(), mfts.size(), drained, drainIncomplete ? " DRAIN-INCOMPLETE(flushed)" : "",
      static_cast<unsigned long long>(late), static_cast<long long>(msSince(began)),
      timedOut ? " QUIESCE-TIMEOUT (driver still posting; shut down anyway)" : "", noInterface, failures,
      static_cast<unsigned long>(firstFailure));

  for (auto& m : mfts) {
    held.refs.emplace_back(std::move(m.transform));
    if (m.activation) held.refs.emplace_back(std::move(m.activation));
  }
  for (auto& m : mfts)
    for (auto& ref : m.keepAlive) held.refs.emplace_back(std::move(ref));
  return held;
}

void noteReaperException(const char* where, const char* what) {
  counters().reaperExceptions.fetch_add(1);
  ::corevideo::core::nativeLogf("[mft-lifecycle] EXCEPTION on the reaper (%s): %s; continuing\n", where,
                                what ? what : "unknown");
}

// One thread retires every batch in order and performs every final Release,
// so no two hardware MFTs are ever destroyed at the same time and no caller
// ever waits for a driver.
class Reaper {
 public:
  static Reaper* instance() noexcept {
    // Deliberately leaked: never destroyed under a pending batch at exit.
    static Reaper* reaper = []() noexcept -> Reaper* {
      try {
        return new Reaper();
      } catch (...) {
        return nullptr;
      }
    }();
    return reaper && reaper->running_ ? reaper : nullptr;
  }

  void submit(Job job) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      jobs_.push_back(std::move(job));
    }
    cv_.notify_all();
  }

  // Milliseconds until the next release, at the latest, of an MFT handed off
  // before `ticket`, from what is held, being retired and queued now; -1 when
  // none of those is with the reaper.
  long long nextReleaseWithinMs(uint64_t ticket) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = Clock::now();
    const auto msUntil = [&](Clock::time_point at) {
      return (std::max)(0LL, static_cast<long long>(
                                 std::chrono::duration_cast<std::chrono::milliseconds>(at - now).count()));
    };
    long long best = -1;
    const auto consider = [&](long long ms) {
      if (best < 0 || ms < best) best = ms;
    };
    for (const auto& h : held_)
      if (h.mfts > 0 && h.seq < ticket) consider(msUntil(h.releaseAt));
    if (inFlightCount_ > 0 && inFlightSeq_ < ticket) consider(msUntil(inFlightWorstEnd_));
    // Queued work starts only when the reaper finishes the batch in progress.
    long long busy = inFlightCount_ > 0 || inFlightBusy_ ? msUntil(inFlightBusyEnd_) : 0;
    for (const auto& j : jobs_) {
      if (j.count > 0 && j.seq < ticket) consider(busy + j.worstCaseMs());
      busy += j.worstBusyMs();
    }
    return best;
  }

 private:
  Reaper() {
    try {
      std::thread([this] { run(); }).detach();
      running_ = true;
    } catch (...) {
      running_ = false;
      ::corevideo::core::nativeLogf(
          "[mft-lifecycle] REAPER UNAVAILABLE: could not start its thread; hardware MFTs are retired on fresh "
          "threads\n");
    }
  }

  void run() noexcept {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
      try {
        step();
      } catch (const std::exception& e) {
        noteReaperException("step", e.what());
      } catch (...) {
        noteReaperException("step", nullptr);
      }
    }
    if (SUCCEEDED(com)) CoUninitialize();  // unreachable: the reaper lives as long as the process
  }

  void step() {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&] { return !jobs_.empty() || !held_.empty(); });
    const auto now = Clock::now();
    if (!held_.empty() && held_.front().releaseAt <= now) {
      Held due = std::move(held_.front());
      held_.pop_front();
      lock.unlock();
      try {
        releaseHeld(due);
      } catch (const std::exception& e) {
        noteReaperException(due.owner.c_str(), e.what());
      } catch (...) {
        noteReaperException(due.owner.c_str(), nullptr);
      }
      return;
    }
    if (!jobs_.empty()) {
      Job job = std::move(jobs_.front());
      jobs_.pop_front();
      inFlightCount_ = job.count;
      inFlightSeq_ = job.seq;
      inFlightBusy_ = true;
      inFlightBusyEnd_ = now + std::chrono::milliseconds(job.worstBusyMs());
      inFlightWorstEnd_ = now + std::chrono::milliseconds(job.worstCaseMs());
      lock.unlock();
      Held held;
      bool ok = false;
      auto onReleased = std::move(job.onReleased);  // kept even if retireNow throws
      try {
        held = retireNow(job);
        ok = true;
      } catch (const std::exception& e) {
        noteReaperException(job.owner.c_str(), e.what());
      } catch (...) {
        noteReaperException(job.owner.c_str(), nullptr);
      }
      if (!ok) {
        // Whatever the job still owns goes through the grace and the ordered
        // release like any other batch (the exception is counted and logged).
        held = Held{};
        held.seq = job.seq;
        held.owner = job.owner;
        held.mfts = job.count;
        for (auto& m : job.mfts) {
          if (m.transform) held.refs.emplace_back(std::move(m.transform));
          if (m.activation) held.refs.emplace_back(std::move(m.activation));
        }
        for (auto& m : job.mfts)
          for (auto& ref : m.keepAlive) held.refs.emplace_back(std::move(ref));
        for (auto& ref : job.owned) held.refs.emplace_back(std::move(ref));
      }
      held.onReleased = std::move(onReleased);
      lock.lock();
      inFlightCount_ = 0;
      inFlightBusy_ = false;
      held.releaseAt = Clock::now() + std::chrono::milliseconds(job.policy.releaseGraceMs);
      const auto at = std::upper_bound(held_.begin(), held_.end(), held.releaseAt,
                                       [](Clock::time_point t, const Held& h) { return t < h.releaseAt; });
      held_.insert(at, std::move(held));
      return;
    }
    cv_.wait_until(lock, held_.front().releaseAt);
  }

  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Job> jobs_;
  std::deque<Held> held_;  // ordered by releaseAt
  uint64_t inFlightCount_ = 0;
  uint64_t inFlightSeq_ = 0;
  bool inFlightBusy_ = false;
  Clock::time_point inFlightBusyEnd_{}, inFlightWorstEnd_{};
  bool running_ = false;
};

// The unordered seam (tests only): the pre-#1506 behaviour, on the caller.
void retireUnordered(Job& job) {
  auto& c = counters();
  for (auto& m : job.mfts) {
    if (m.streaming) m.transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    ComPtr<IMFShutdown> shutdown;
    if (SUCCEEDED(m.transform.As(&shutdown)) && shutdown && SUCCEEDED(shutdown->Shutdown())) c.shutDown.fetch_add(1);
    if (m.activation) m.activation->ShutdownObject();
    c.retired.fetch_add(1);
  }
  for (auto& m : job.mfts) {
    m.transform.Reset();
    m.activation.Reset();
    m.keepAlive.clear();
  }
  job.owned.clear();
  c.released.fetch_add(job.count);
  c.pending.fetch_sub(job.count);
  unregisterOutstanding(job.seq);
  if (job.onReleased) job.onReleased();
}

// The reaper could not start: never retire on the caller (it may hold the gate,
// and retirement waits). A fresh thread does the same ordered work; if even
// that cannot start, the MFT is deliberately leaked - never released under
// queued driver work.
void retireOnFreshThread(Job jobIn) {
  auto& c = counters();
  c.synchronousFallbacks.fetch_add(1);
  std::shared_ptr<Job> shared;
  try {
    shared = std::make_shared<Job>(std::move(jobIn));
  } catch (...) {
    shared.reset();
  }
  Job& job = shared ? *shared : jobIn;
  try {
    if (!shared) throw std::bad_alloc();
    std::thread([shared] {
      try {
        auto onReleased = std::move(shared->onReleased);
        Held held = retireNow(*shared);
        held.onReleased = std::move(onReleased);
        std::this_thread::sleep_for(std::chrono::milliseconds(shared->policy.releaseGraceMs));
        releaseHeld(held);
      } catch (...) {
        noteReaperException("fallback", nullptr);
      }
    }).detach();
  } catch (...) {
    c.leaked.fetch_add(job.count);
    unregisterOutstanding(job.seq);  // never released: no start may wait for it
    ::corevideo::core::nativeLogf("[mft-lifecycle] LEAKED %llu hardware MFT(s) of %s: no thread could retire them\n",
                                  static_cast<unsigned long long>(job.count), job.owner.c_str());
    for (auto& m : job.mfts) {
      (void)m.transform.Detach();
      (void)m.activation.Detach();
      for (auto& ref : m.keepAlive) (void)ref.Detach();
    }
    for (auto& ref : job.owned) (void)ref.Detach();
  }
}

void submitJob(Job job) {
  // A caller (the recording sink) may MFShutdown right after handing off: the
  // process-lifetime reference keeps the platform up under the pending work.
  (void)ensureMediaFoundationForProcess();
  job.seq = nextJobSeq.fetch_add(1);
  registerOutstanding(job.seq, job.count);
  counters().pending.fetch_add(job.count);
  if (static_cast<AsyncMftRetireModeForTesting>(retireMode.load()) == AsyncMftRetireModeForTesting::Unordered) {
    retireUnordered(job);
    return;
  }
  if (auto* reaper = Reaper::instance()) {
    reaper->submit(std::move(job));
    return;
  }
  ::corevideo::core::nativeLogf("[mft-lifecycle] REAPER UNAVAILABLE: %s retired on a fresh thread\n",
                                job.owner.c_str());
  retireOnFreshThread(std::move(job));
}

}  // namespace

AsyncMftGate::AsyncMftGate(const char* holder, bool exclusive)
    : holder_(holder ? holder : "?"), exclusive_(exclusive) {
  // Never nested: a creator never retires on its own thread (retirement only
  // hands off), so the shared/exclusive gate cannot deadlock on itself.
  if (gateDepth != 0) {
    ::corevideo::core::nativeLogf("[mft-lifecycle] NESTED gate acquisition by %s (a bug)\n", holder_);
  }
  const long long asked = nowUs();
  if (exclusive_) gate().lock(); else gate().lock_shared();
  owns_ = true;
  ++gateDepth;
  acquiredUs_ = nowUs();
  // gateWaitMaxUs: the longest a CREATION (a starting output) waited.
  if (!exclusive_) raiseMax(counters().gateWaitMaxUs, static_cast<uint64_t>(acquiredUs_ - asked));
}

AsyncMftGate::~AsyncMftGate() {
  if (!owns_) return;
  const auto heldUs = static_cast<uint64_t>(nowUs() - acquiredUs_);
  // gateHoldMaxUs: the longest EXCLUSIVE (destruction) hold - the most a
  // starting output's creation can wait for.
  if (exclusive_) raiseMax(counters().gateHoldMaxUs, heldUs);
  if (heldUs >= 100'000)
    ::corevideo::core::nativeLogf("[mft-lifecycle] gate held %.1f ms (%s) by %s\n", heldUs / 1000.0,
                                  exclusive_ ? "exclusive" : "shared", holder_);
  --gateDepth;
  if (exclusive_) gate().unlock(); else gate().unlock_shared();
}

AsyncMftGate::AsyncMftGate(AsyncMftGate&& other) noexcept
    : holder_(other.holder_), exclusive_(other.exclusive_), owns_(other.owns_), acquiredUs_(other.acquiredUs_) {
  other.owns_ = false;
}

AsyncMftGate lockAsyncMftLifecycle(const char* holder) { return AsyncMftGate(holder, /*exclusive=*/false); }

bool ensureMediaFoundationForProcess() {
  // Never MFShutdown: the platform count returning to zero tears RTWorkQ down
  // under any driver item still queued. Success is cached; a failure is retried.
  static auto* mutex = new std::mutex();  // leaked: the detached reaper may call this at exit
  static bool started = false;
  std::lock_guard<std::mutex> lock(*mutex);
  if (started) return true;
  const HRESULT hr = MFStartup(MF_VERSION);
  if (FAILED(hr)) {
    ::corevideo::core::nativeLogf("[mft-lifecycle] MFStartup failed hr=0x%08lX (retried on the next start)\n",
                                  static_cast<unsigned long>(hr));
    return false;
  }
  started = true;
  (void)Reaper::instance();  // start the reaper before any MFT exists
  return true;
}

void noteAsyncMftCreated() {
  (void)Reaper::instance();
  counters().created.fetch_add(1);
}

void retireAsyncMfts(std::vector<AsyncMftToRetire> mfts, const char* owner, std::function<void()> onReleased,
                     const AsyncMftRetirePolicy& policy) {
  mfts.erase(std::remove_if(mfts.begin(), mfts.end(), [](const AsyncMftToRetire& m) { return !m.transform; }),
             mfts.end());
  if (mfts.empty()) {
    if (onReleased) onReleased();
    return;
  }
  Job job;
  job.count = mfts.size();
  job.mfts = std::move(mfts);
  job.owner = owner ? owner : "?";
  job.onReleased = std::move(onReleased);
  job.policy = policy;
  submitJob(std::move(job));
}

void retireMftOwnerOnReaper(std::vector<ComPtr<IUnknown>> objects, const char* owner, bool countsAsMft,
                            int graceMs) {
  objects.erase(std::remove_if(objects.begin(), objects.end(), [](const ComPtr<IUnknown>& o) { return !o; }),
                objects.end());
  if (objects.empty()) return;
  Job job;
  job.owned = std::move(objects);
  job.ownedCountsAsMft = countsAsMft;
  job.count = countsAsMft ? 1 : 0;
  job.owner = owner ? owner : "?";
  job.policy.releaseGraceMs = graceMs;
  submitJob(std::move(job));
}

uint64_t asyncMftRetirementTicket() { return nextJobSeq.load(); }

bool waitForAnAsyncMftRelease(uint64_t ticket, int maxWaitMs, std::string* why) {
  const uint64_t before = outstandingBefore(ticket);
  if (before == 0) {
    // Only retirements queued after the ticket (e.g. the refused start's own
    // MFT) are pending: their release frees no session for this start.
    if (why) *why = "no hardware MFT retirement was pending before this start";
    return false;
  }
  // The estimate is a worst case (a batch in flight counts its full drain and
  // quiesce bounds), so it only SIZES the wait, capped at the budget: refusing
  // up front on it refused starts whose earlier MFT was released ~1.1 s later
  // (measured at the RTX 4090's 12-session cap).
  long long expectedMs = -1;
  if (auto* reaper = Reaper::instance()) expectedMs = reaper->nextReleaseWithinMs(ticket);
  const long long budget = expectedMs < 0 ? maxWaitMs : (std::min)(static_cast<long long>(maxWaitMs), expectedMs + 500);
  const auto deadline = Clock::now() + std::chrono::milliseconds(budget);
  while (outstandingBefore(ticket) >= before) {
    if (Clock::now() >= deadline) {
      if (why)
        *why = "no earlier hardware MFT was released within " + std::to_string(budget) + " ms (worst case expected " +
               std::to_string(expectedMs) + " ms)";
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

void setAsyncMftRetireModeForTesting(AsyncMftRetireModeForTesting mode) { retireMode.store(static_cast<int>(mode)); }

}  // namespace corevideo::modules

#endif
