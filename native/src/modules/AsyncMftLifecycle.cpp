#include "modules/AsyncMftLifecycle.h"

#include <atomic>

namespace corevideo::modules {
namespace {

struct Counters {
  std::atomic<uint64_t> created{0}, shutDown{0}, released{0}, lateEvents{0}, quiesceTimeouts{0},
      shutdownFailures{0};
};

Counters& counters() {
  // Leaked with the reaper below: a reaper release can run during process exit.
  static auto* c = new Counters();
  return *c;
}

}  // namespace

AsyncMftLifecycleCounters asyncMftLifecycleCounters() {
  auto& c = counters();
  AsyncMftLifecycleCounters out;
  out.created = c.created.load();
  out.shutDown = c.shutDown.load();
  out.released = c.released.load();
  out.live = out.created >= out.released ? out.created - out.released : 0;
  out.lateEvents = c.lateEvents.load();
  out.quiesceTimeouts = c.quiesceTimeouts.load();
  out.shutdownFailures = c.shutdownFailures.load();
  return out;
}

}  // namespace corevideo::modules

#if defined(_WIN32)

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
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

// Holds retired MFTs (and the D3D objects their queued work may reach) for a
// grace period after Shutdown, then releases them: an item the driver queued
// before Shutdown runs against live memory, never against a freed MFT.
class Reaper {
 public:
  struct Batch {
    Clock::time_point releaseAt;
    std::vector<ComPtr<IUnknown>> refs;  // released front to back: MFTs first, then their devices
    uint64_t mfts = 0;
  };

  static Reaper& instance() {
    // Deliberately leaked (like EncoderCapacityCache): never destroyed under a
    // pending batch at process exit; the OS reclaims what is still held.
    static auto* reaper = new Reaper();
    return *reaper;
  }

  void hold(Batch batch) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      batches_.push_back(std::move(batch));
      if (!started_) {
        started_ = true;
        std::thread([this] { run(); }).detach();
      }
    }
    cv_.notify_all();
  }

 private:
  void run() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      if (batches_.empty()) {
        cv_.wait(lock);
        continue;
      }
      const auto due = batches_.front().releaseAt;
      if (Clock::now() < due) {
        cv_.wait_until(lock, due);
        continue;
      }
      Batch batch = std::move(batches_.front());
      batches_.pop_front();
      lock.unlock();
      const auto releasing = Clock::now();
      for (auto& ref : batch.refs) ref.Reset();
      counters().released.fetch_add(batch.mfts);
      const auto tookMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - releasing).count();
      // Loud, never silent: a driver whose final Release blocks would hold this
      // thread (and every later batch, and their encoder sessions) hostage.
      if (tookMs >= 250) {
        ::corevideo::core::nativeLogf("[mft-lifecycle] SLOW final release: %llu MFT(s) took %lld ms (%zu still queued)\n",
                                      static_cast<unsigned long long>(batch.mfts), static_cast<long long>(tookMs),
                                      batches_.size());
      }
      lock.lock();
    }
    if (SUCCEEDED(com)) CoUninitialize();  // unreachable: the reaper lives as long as the process
  }

  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Batch> batches_;
  bool started_ = false;
};

}  // namespace

bool ensureMediaFoundationForProcess() {
  // Media Foundation's platform count must never return to zero while a driver
  // item may still be queued on RTWorkQ. Started once; never shut down.
  static const bool started = [] {
    const HRESULT hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) {
      ::corevideo::core::nativeLogf("[mft-lifecycle] MFStartup failed hr=0x%08lX\n", static_cast<unsigned long>(hr));
      return false;
    }
    return true;
  }();
  return started;
}

std::unique_lock<std::recursive_mutex> lockAsyncMftLifecycle() {
  static auto* gate = new std::recursive_mutex();  // leaked: a detached probe may hold it at exit
  return std::unique_lock<std::recursive_mutex>(*gate);
}

void noteAsyncMftCreated() { counters().created.fetch_add(1); }

void retireAsyncMfts(std::vector<AsyncMftToRetire> mfts, const char* owner, const AsyncMftRetirePolicy& policy) {
  mfts.erase(std::remove_if(mfts.begin(), mfts.end(), [](const AsyncMftToRetire& m) { return !m.transform; }),
             mfts.end());
  if (mfts.empty()) return;
  auto& c = counters();
  const auto began = Clock::now();

  // 1. Stop streaming. The driver may still have items queued that will post
  //    METransformNeedInput (post-drain input requests, BEGIN_STREAMING's first
  //    requests for a probe session that never saw a frame).
  for (auto& m : mfts) {
    if (m.streaming) m.transform->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
  }

  // 2. Quiesce: every queued item ends by posting into the event queue, so the
  //    queue staying silent for `quietMs` (and at least `minSettleMs` since
  //    END_STREAMING) is the evidence that the driver's queue has run dry.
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
  const auto quiet = std::chrono::milliseconds(policy.quietMs);
  const auto settle = std::chrono::milliseconds(policy.minSettleMs);
  const auto deadline = began + std::chrono::milliseconds(policy.maxQuiesceMs);
  bool timedOut = false;
  for (;;) {
    const auto now = Clock::now();
    bool allQuiet = now - began >= settle;
    for (auto& w : watches) {
      if (!w.events) continue;
      for (int drained = 0; drained < 64; ++drained) {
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
  uint64_t late = 0;
  uint64_t stillBusy = 0;
  for (auto& w : watches) {
    late += w.late;
    if (w.events && Clock::now() - w.lastEvent < quiet) ++stillBusy;
  }
  c.lateEvents.fetch_add(late);
  if (timedOut) c.quiesceTimeouts.fetch_add(stillBusy ? stillBusy : 1);
  const auto quietAfterMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count();

  // 3. Shut down: the MFT retires its event queue and the driver's callbacks.
  //    The activation (MFTEnumEx) caches the object and must be shut down too.
  int failures = 0;
  HRESULT firstFailure = S_OK;
  for (auto& m : mfts) {
    ComPtr<IMFShutdown> shutdown;
    if (SUCCEEDED(m.transform.As(&shutdown)) && shutdown) {
      const HRESULT hr = shutdown->Shutdown();
      if (FAILED(hr) && hr != MF_E_SHUTDOWN) {
        ++failures;
        if (SUCCEEDED(firstFailure)) firstFailure = hr;
      }
    }
    if (m.activation) {
      const HRESULT hr = m.activation->ShutdownObject();
      if (FAILED(hr)) {
        ++failures;
        if (SUCCEEDED(firstFailure)) firstFailure = hr;
      }
    }
    c.shutDown.fetch_add(1);
  }
  c.shutdownFailures.fetch_add(static_cast<uint64_t>(failures));

  ::corevideo::core::nativeLogf(
      "[mft-lifecycle] %s retired %zu hardware MFT(s): late-events=%llu quiet-after=%lldms%s shutdown-failures=%d "
      "first-failure-hr=0x%08lX\n",
      owner ? owner : "?", mfts.size(), static_cast<unsigned long long>(late), static_cast<long long>(quietAfterMs),
      timedOut ? " QUIESCE-TIMEOUT (driver still posting; shut down anyway)" : "", failures,
      static_cast<unsigned long>(firstFailure));

  // 4. Final release after a grace period, MFTs before the devices they used.
  Reaper::Batch batch;
  batch.releaseAt = Clock::now() + std::chrono::milliseconds(policy.releaseGraceMs);
  batch.mfts = mfts.size();
  for (auto& m : mfts) {
    batch.refs.emplace_back(std::move(m.transform));
    if (m.activation) batch.refs.emplace_back(std::move(m.activation));
  }
  for (auto& w : watches) w.events.Reset();
  for (auto& m : mfts)
    for (auto& ref : m.keepAlive) batch.refs.emplace_back(std::move(ref));
  Reaper::instance().hold(std::move(batch));
}

}  // namespace corevideo::modules

#endif
