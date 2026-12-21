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
// So every hardware encoder MFT this process creates is retired through ONE
// path:
//
//   * Media Foundation is started for the process and never shut down
//     (ensureMediaFoundationForProcess; a failed start is retried next time).
//   * The owner only HANDS OFF (retireAsyncMfts / retireMftOwnerOnReaper): it
//     never waits for the driver, so nothing that serves live frames blocks on
//     another encoder's retirement.
//   * One reaper thread retires each batch in order: drain and discard pending
//     output, END_STREAMING, wait until the MFT's event queue has been silent
//     (bounded), Shutdown, hold the references for a grace period, then the
//     final Release. Every final Release of a hardware encoder MFT this core
//     created - the GPU encoder's, the capacity probe's, and the recording sink
//     writer's internal one (its writer and a reference to its encoder MFT are
//     handed over after Finalize) - therefore happens on that one thread, one
//     after another, after the grace.
//   * A short process-wide reader/writer gate: MFT CREATION (the encoder's
//     activation, each probe session, a sink writer's BeginWriting) takes it
//     shared, so creations still run in parallel; the reaper's Shutdown and
//     final Release take it exclusive, one MFT at a time. So no creation ever
//     overlaps a destruction and no two destructions overlap. It is never held
//     across a wait; the longest destruction hold and the longest wait a
//     creation saw are measured (counters).
//   * Loud, never silent: one log line per retirement, counters for every
//     outcome (no IMFShutdown interface, Shutdown refused, quiesce timeout,
//     slow release, reaper exception, fallback, accounting error).
//
// What it does NOT cover: a sink writer's Finalize may shut its internal MFT
// down on the writer thread (that thread must not hold the gate across a
// Finalize). The writer logs the encoder MFT's shutdown status after Finalize
// so this is measured, not assumed.

namespace corevideo::modules {

struct AsyncMftLifecycleCounters {
  uint64_t created = 0;             // hardware MFTs created through this lifecycle
  uint64_t retired = 0;             // MFTs that reached the end of retirement (before the grace)
  uint64_t shutDown = 0;            // IMFShutdown::Shutdown called and succeeded
  uint64_t noShutdownInterface = 0; // the MFT has no IMFShutdown (released without it)
  uint64_t shutdownFailures = 0;    // Shutdown or ShutdownObject refused
  uint64_t released = 0;            // final references dropped
  uint64_t live = 0;                // created - released (pending retirements included)
  uint64_t pending = 0;             // handed off, not yet released
  uint64_t lateEvents = 0;          // driver events seen after END_STREAMING
  uint64_t quiesceTimeouts = 0;     // MFTs still posting events at the quiesce deadline
  uint64_t slowReleases = 0;        // a final Release that took >= 250 ms
  uint64_t synchronousFallbacks = 0;// the reaper could not start: retired on a fresh thread
  uint64_t leaked = 0;              // not even a fallback thread: deliberately never released
  uint64_t reaperExceptions = 0;    // an exception on the reaper (caught, logged, the reaper keeps going)
  uint64_t accountingErrors = 0;    // released ran ahead of created (a bug: logged)
  uint64_t gateHoldMaxUs = 0;       // the longest exclusive (destruction) hold: the most a creation waits for
  uint64_t gateWaitMaxUs = 0;       // the longest a CREATION waited for the gate (a starting output)
};

[[nodiscard]] AsyncMftLifecycleCounters asyncMftLifecycleCounters();

}  // namespace corevideo::modules

#if defined(_WIN32)

#include <functional>
#include <shared_mutex>
#include <string>
#include <vector>

#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

namespace corevideo::modules {

// One MFStartup for the life of the process, never balanced. Success is cached;
// a failure is logged and retried on the next call.
[[nodiscard]] bool ensureMediaFoundationForProcess();

// The short process-wide gate. Never nested (retirement only hands off). Its
// hold and wait times are measured.
class AsyncMftGate {
 public:
  AsyncMftGate(const char* holder, bool exclusive);
  ~AsyncMftGate();
  AsyncMftGate(AsyncMftGate&& other) noexcept;
  AsyncMftGate& operator=(AsyncMftGate&&) = delete;
  AsyncMftGate(const AsyncMftGate&) = delete;
  AsyncMftGate& operator=(const AsyncMftGate&) = delete;

 private:
  const char* holder_ = "?";
  bool exclusive_ = false;
  bool owns_ = false;
  long long acquiredUs_ = 0;
};
// For CREATING a hardware MFT: shared (creations may run in parallel), never
// overlapping the reaper's exclusive Shutdown and final Release. `holder` names
// the hold in the log line written for any hold >= 100 ms.
[[nodiscard]] AsyncMftGate lockAsyncMftLifecycle(const char* holder = "?");

// Count one hardware MFT created (it must later be handed off for retirement).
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

// An object that owns a hardware encoder MFT internally (the recording sink
// writer after Finalize, plus the writer's encoder MFT reference): held for the
// grace period on the reaper, then released under the gate, in order with every
// other MFT destruction. `countsAsMft`: the owner's creation was counted with
// noteAsyncMftCreated. Returns at once.
void retireMftOwnerOnReaper(std::vector<Microsoft::WRL::ComPtr<IUnknown>> objects, const char* owner,
                            bool countsAsMft, int graceMs = AsyncMftRetirePolicy{}.releaseGraceMs);

// A start the driver refused for lack of a hardware session while retirements
// are pending (a shut-down MFT keeps its session until its final Release,
// measured on an RTX 4090): take a ticket BEFORE the attempt, then wait -
// grace intact - only for an MFT handed off before that ticket to be released.
// The refused attempt's own MFT (handed off after the ticket) never satisfies
// the wait: its release frees no session for this start. Returns false at
// once, with `why`, when nothing was pending before the ticket. Otherwise waits
// at most min(maxWaitMs, the reaper's worst-case estimate + 500 ms) and returns
// false with `why` when no earlier MFT was released in that time.
[[nodiscard]] uint64_t asyncMftRetirementTicket();
bool waitForAnAsyncMftRelease(uint64_t ticket, int maxWaitMs, std::string* why);

// Test seam. Unordered: retire on the CALLER's thread, immediately, without the
// gate, quiesce or grace (the behaviour before #1506), so a test can show that
// its detector catches concurrent destruction.
enum class AsyncMftRetireModeForTesting { Ordered, Unordered };
void setAsyncMftRetireModeForTesting(AsyncMftRetireModeForTesting mode);

}  // namespace corevideo::modules

#endif
