#pragma once

#include <cstdint>

// ORDERLY LIFECYCLE FOR ASYNCHRONOUS HARDWARE ENCODER MFTs (rehearsal crash
// 2026-12-20, #1506; #570 was the same signature on HEVC).
//
// A hardware encoder MFT (NVIDIA nvEncMFT*, and the other vendors' async MFTs)
// runs its own work on a Media Foundation serial work queue (RTWorkQ). The
// NVIDIA driver's queued item holds only a raw pointer to the state it posts
// through. The rehearsal dump: an item entered a critical section inside a
// freed 0x160-byte block (RtlpWaitOnCriticalSection <- nvEncMFTH264x <-
// RTWorkQ!CSerialWorkQueue). The reproduction (AsyncMftLifecycleTest: hub
// restarts while the capacity probe churns sessions on its own thread) hit the
// identical stack while two threads could destroy NVIDIA MFTs at the same time.
//
// So every hardware MFT this process owns is retired through ONE path:
//
//   * Media Foundation is started for the process and never shut down
//     (ensureMediaFoundationForProcess; a failed start is retried next time).
//   * The caller only HANDS OFF (retireAsyncMfts): it never waits for the
//     driver. Nothing that serves live frames ever blocks on another encoder's
//     retirement.
//   * One reaper thread, started when the lifecycle is first used, retires
//     each batch in order: drain and discard pending output, END_STREAMING,
//     wait until the MFT's event queue has been silent (bounded), Shutdown,
//     hold the references for a grace period, then the final Release. Every
//     retired MFT in the process is therefore destroyed on that one thread,
//     one after another (the recording sink writer's final Release too:
//     releaseOnAsyncMftReaper).
//   * A short process-wide gate (lockAsyncMftLifecycle) is held around MFT
//     CREATION and around the reaper's Shutdown and final Release calls, so a
//     creation never overlaps a destruction. It is never held across a wait.
//   * Loud, never silent: one log line per retirement, counters for every
//     outcome (no IMFShutdown interface, Shutdown refused, quiesce timeout,
//     slow release, reaper unavailable).

namespace corevideo::modules {

struct AsyncMftLifecycleCounters {
  uint64_t created = 0;             // hardware MFTs created through this lifecycle
  uint64_t retired = 0;             // batches' MFTs that reached the end of retirement
  uint64_t shutDown = 0;            // IMFShutdown::Shutdown called and succeeded
  uint64_t noShutdownInterface = 0; // the MFT has no IMFShutdown (released without it)
  uint64_t shutdownFailures = 0;    // Shutdown or ShutdownObject refused
  uint64_t released = 0;            // final references dropped
  uint64_t live = 0;                // created - released (pending retirements included)
  uint64_t pending = 0;             // handed to the reaper, not yet released
  uint64_t lateEvents = 0;          // driver events seen after END_STREAMING
  uint64_t quiesceTimeouts = 0;     // MFTs still posting events at the quiesce deadline
  uint64_t slowReleases = 0;        // a final Release that took >= 250 ms
  uint64_t synchronousFallbacks = 0;// retired on the caller's thread: the reaper could not start
};

[[nodiscard]] AsyncMftLifecycleCounters asyncMftLifecycleCounters();

}  // namespace corevideo::modules

#if defined(_WIN32)

#include <functional>
#include <mutex>
#include <vector>

#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

namespace corevideo::modules {

// One MFStartup for the life of the process, never balanced. Success is cached;
// a failure is logged and retried on the next call.
[[nodiscard]] bool ensureMediaFoundationForProcess();

// The short process-wide gate: held around creating a hardware MFT (activate
// .. BEGIN_STREAMING) and, by the reaper, around Shutdown and the final
// Release. Never held across a wait. Recursive: a failed creation hands its
// MFT to the reaper while still holding it.
[[nodiscard]] std::unique_lock<std::recursive_mutex> lockAsyncMftLifecycle();

// Count one hardware MFT created (it must later be handed to retireAsyncMfts).
void noteAsyncMftCreated();

struct AsyncMftToRetire {
  Microsoft::WRL::ComPtr<IMFTransform> transform;
  Microsoft::WRL::ComPtr<IMFActivate> activation;  // optional: an MFTEnumEx activation
  bool streaming = false;                          // BEGIN_STREAMING was sent
  bool drain = false;                              // drain and discard pending output first
  // References the MFT's queued work may still reach (its D3D device manager
  // and device): released after the MFT itself.
  std::vector<Microsoft::WRL::ComPtr<IUnknown>> keepAlive;
};

struct AsyncMftRetirePolicy {
  int drainMs = 1500;         // bounded drain (METransformDrainComplete) when drain is set
  int quietMs = 60;           // the event queue must be silent this long ...
  int minSettleMs = 60;       // ... and at least this long after END_STREAMING
  int maxQuiesceMs = 1500;    // bounded: a driver still posting by then is logged and shut down anyway
  int releaseGraceMs = 1000;  // Shutdown -> final Release
};

// Hand a batch to the reaper and return at once. The caller must already have
// stopped calling the MFTs (its own event reader joined). `onReleased` runs on
// the reaper after the final Release (e.g. to end an encoder-capacity lease).
void retireAsyncMfts(std::vector<AsyncMftToRetire> mfts, const char* owner,
                     std::function<void()> onReleased = {},
                     const AsyncMftRetirePolicy& policy = AsyncMftRetirePolicy{});

// The final Release of an object that owns hardware MFTs internally (the
// recording sink writer, after Finalize) happens on the reaper, in order with
// every other MFT destruction. Returns at once.
void releaseOnAsyncMftReaper(Microsoft::WRL::ComPtr<IUnknown> object, const char* owner);

// A start the driver refused while retirements are pending (a shut-down MFT
// still holds its encoder session until its final Release): skip their grace,
// wait (bounded) until every pending MFT is released. True when none is left.
bool expediteAsyncMftRetirements(int timeoutMs);

// Test seam. Unordered: retire on the CALLER's thread, immediately, without the
// gate, quiesce or grace (the behaviour before #1506), so a test can show that
// its detector catches concurrent destruction.
enum class AsyncMftRetireModeForTesting { Ordered, Unordered };
void setAsyncMftRetireModeForTesting(AsyncMftRetireModeForTesting mode);

}  // namespace corevideo::modules

#endif
