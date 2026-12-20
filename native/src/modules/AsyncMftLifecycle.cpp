#include "modules/AsyncMftLifecycle.h"

#include <atomic>

namespace corevideo::modules {
namespace {

struct Counters {
  std::atomic<uint64_t> created{0}, retired{0}, shutDown{0}, noShutdownInterface{0}, shutdownFailures{0},
      released{0}, pending{0}, lateEvents{0}, quiesceTimeouts{0}, slowReleases{0}, synchronousFallbacks{0};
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
  out.created = c.created.load();
  out.retired = c.retired.load();
  out.shutDown = c.shutDown.load();
  out.noShutdownInterface = c.noShutdownInterface.load();
  out.shutdownFailures = c.shutdownFailures.load();
  out.released = c.released.load();
  out.live = out.created >= out.released ? out.created - out.released : 0;
  out.pending = c.pending.load();
  out.lateEvents = c.lateEvents.load();
  out.quiesceTimeouts = c.quiesceTimeouts.load();
  out.slowReleases = c.slowReleases.load();
  out.synchronousFallbacks = c.synchronousFallbacks.load();
  return out;
}

}  // namespace corevideo::modules

#if defined(_WIN32)

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <string>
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

std::recursive_mutex& gate() {
  static auto* g = new std::recursive_mutex();  // leaked: a detached thread may hold it at exit
  return *g;
}

long long msSince(Clock::time_point t) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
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

struct Job {
  std::vector<AsyncMftToRetire> mfts;
  ComPtr<IUnknown> plain;  // releaseOnAsyncMftReaper
  std::string owner;
  std::function<void()> onReleased;
  AsyncMftRetirePolicy policy;
};

struct Held {
  Clock::time_point releaseAt;
  std::vector<ComPtr<IUnknown>> refs;  // released front to back: MFTs first, then their devices
  uint64_t mfts = 0;
  std::string owner;
  std::function<void()> onReleased;
};

// Final Release, under the gate (never overlapping a creation), timed.
void releaseHeld(Held& held) {
  const auto began = Clock::now();
  {
    std::lock_guard<std::recursive_mutex> lock(gate());
    for (auto& ref : held.refs) ref.Reset();
  }
  const auto tookMs = msSince(began);
  auto& c = counters();
  c.released.fetch_add(held.mfts);
  c.pending.fetch_sub(held.mfts);
  if (tookMs >= 250) {
    c.slowReleases.fetch_add(1);
    ::corevideo::core::nativeLogf("[mft-lifecycle] SLOW final release: %s took %lld ms\n", held.owner.c_str(), tookMs);
  }
  if (held.onReleased) held.onReleased();
}

// Steps 1-4 of a retirement: drain, END_STREAMING, quiesce, Shutdown. Returns
// what must be held through the grace period and then released.
Held retireNow(Job& job) {
  auto& c = counters();
  auto& mfts = job.mfts;
  const auto& policy = job.policy;
  Held held;
  held.owner = job.owner;
  held.onReleased = std::move(job.onReleased);
  if (job.plain) {
    held.refs.push_back(std::move(job.plain));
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
    std::lock_guard<std::recursive_mutex> lock(gate());
    for (auto& m : mfts) {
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

  held.mfts = mfts.size();
  for (auto& m : mfts) {
    held.refs.emplace_back(std::move(m.transform));
    if (m.activation) held.refs.emplace_back(std::move(m.activation));
  }
  for (auto& m : mfts)
    for (auto& ref : m.keepAlive) held.refs.emplace_back(std::move(ref));
  return held;
}

// One thread retires every batch in order and performs every final Release,
// so no two hardware MFTs are ever destroyed at the same time and no caller
// ever waits for a driver.
class Reaper {
 public:
  static Reaper* instance() noexcept {
    // Deliberately leaked: never destroyed under a pending batch at exit.
    static Reaper* reaper = [] () noexcept -> Reaper* {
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

  // Skip the grace for everything queued or held now: a start that needs a
  // hardware session takes precedence over the extra safety margin.
  void expedite() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      expedite_ = true;
    }
    cv_.notify_all();
  }

 private:
  Reaper() {
    try {
      std::thread([this] { run(); }).detach();
      running_ = true;
    } catch (...) {
      running_ = false;
      ::corevideo::core::nativeLogf(
          "[mft-lifecycle] REAPER UNAVAILABLE: could not start its thread; hardware MFTs are retired on the "
          "caller's thread\n");
    }
  }

  void run() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
      std::unique_lock<std::mutex> lock(mutex_);
      cv_.wait(lock, [&] { return !jobs_.empty() || !held_.empty(); });
      const auto now = Clock::now();
      if (!held_.empty() && (expedite_ || held_.front().releaseAt <= now)) {
        Held due = std::move(held_.front());
        held_.pop_front();
        if (held_.empty() && jobs_.empty()) expedite_ = false;
        lock.unlock();
        releaseHeld(due);
        continue;
      }
      if (!jobs_.empty()) {
        Job job = std::move(jobs_.front());
        jobs_.pop_front();
        lock.unlock();
        const bool plain = job.plain != nullptr;
        Held held = retireNow(job);
        held.releaseAt = Clock::now() + std::chrono::milliseconds(plain ? 0 : job.policy.releaseGraceMs);
        if (expediteRequested()) held.releaseAt = Clock::now();
        lock.lock();
        const auto at = std::upper_bound(held_.begin(), held_.end(), held.releaseAt,
                                         [](Clock::time_point t, const Held& h) { return t < h.releaseAt; });
        held_.insert(at, std::move(held));
        continue;
      }
      cv_.wait_until(lock, held_.front().releaseAt);
    }
    if (SUCCEEDED(com)) CoUninitialize();  // unreachable: the reaper lives as long as the process
  }

  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Job> jobs_;
  std::deque<Held> held_;  // ordered by releaseAt
  bool expedite_ = false;   // mutex_
  bool running_ = false;

  bool expediteRequested() {
    std::lock_guard<std::mutex> lock(mutex_);
    return expedite_;
  }
};

// The seam and the last-resort path: everything on the caller's thread.
void retireOnCallerThread(Job& job, bool ordered) {
  if (ordered) {
    Held held = retireNow(job);
    releaseHeld(held);
    return;
  }
  // Unordered (test seam only): the pre-#1506 behaviour.
  auto& c = counters();
  Held held;
  held.owner = job.owner;
  held.onReleased = std::move(job.onReleased);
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
  job.plain.Reset();
  c.released.fetch_add(job.mfts.size());
  c.pending.fetch_sub(job.mfts.size());
  if (held.onReleased) held.onReleased();
}

bool ensureMediaFoundationStarted();

void submitJob(Job job, uint64_t mfts) {
  // A caller (the recording sink) may MFShutdown right after handing off: the
  // process-lifetime reference keeps the platform up under the pending work.
  (void)ensureMediaFoundationStarted();
  counters().pending.fetch_add(mfts);
  if (static_cast<AsyncMftRetireModeForTesting>(retireMode.load()) == AsyncMftRetireModeForTesting::Unordered) {
    retireOnCallerThread(job, /*ordered=*/false);
    return;
  }
  if (auto* reaper = Reaper::instance()) {
    reaper->submit(std::move(job));
    return;
  }
  counters().synchronousFallbacks.fetch_add(1);
  ::corevideo::core::nativeLogf("[mft-lifecycle] REAPER UNAVAILABLE: %s retired on the caller's thread\n",
                                job.owner.c_str());
  retireOnCallerThread(job, /*ordered=*/true);
}

bool ensureMediaFoundationStarted() { return ensureMediaFoundationForProcess(); }

}  // namespace

bool ensureMediaFoundationForProcess() {
  // Never MFShutdown: the platform count returning to zero tears RTWorkQ down
  // under any driver item still queued. Success is cached; a failure is retried.
  static std::mutex mutex;
  static bool started = false;
  std::lock_guard<std::mutex> lock(mutex);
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

std::unique_lock<std::recursive_mutex> lockAsyncMftLifecycle() {
  return std::unique_lock<std::recursive_mutex>(gate());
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
  const uint64_t count = mfts.size();
  job.mfts = std::move(mfts);
  job.owner = owner ? owner : "?";
  job.onReleased = std::move(onReleased);
  job.policy = policy;
  submitJob(std::move(job), count);
}

void releaseOnAsyncMftReaper(ComPtr<IUnknown> object, const char* owner) {
  if (!object) return;
  Job job;
  job.plain = std::move(object);
  job.owner = owner ? owner : "?";
  submitJob(std::move(job), 0);
}

bool expediteAsyncMftRetirements(int timeoutMs) {
  if (counters().pending.load() == 0) return true;
  if (auto* reaper = Reaper::instance()) reaper->expedite();
  const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
  while (counters().pending.load() > 0) {
    if (Clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

void setAsyncMftRetireModeForTesting(AsyncMftRetireModeForTesting mode) { retireMode.store(static_cast<int>(mode)); }

}  // namespace corevideo::modules

#endif
