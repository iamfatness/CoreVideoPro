#pragma once

#include <cstdint>

// ORDERLY LIFECYCLE FOR ASYNCHRONOUS HARDWARE ENCODER MFTs (rehearsal crash
// 2026-12-20; #570 was the same signature on HEVC).
//
// A hardware encoder MFT (NVIDIA nvEncMFT*, and the other vendors' async MFTs)
// runs its own work on a Media Foundation serial work queue (RTWorkQ). Those
// work items post METransformNeedInput / METransformHaveOutput into the MFT's
// event queue. The NVIDIA driver's item holds only a raw pointer to the state
// it posts through; if the MFT is torn down while one is queued or running,
// the item enters a critical section that teardown has just deleted and the
// process dies on an RTWorkQ thread (the rehearsal dump: RtlpWaitOnCriticalSection
// <- nvEncMFTH264x <- RTWorkQ!CSerialWorkQueue, critical section inside a freed
// 0x160-byte heap block). Joining our own event reader does not retire that
// driver work, and an MFT dropped with Release alone is never shut down at all.
//
// Every hardware MFT this core creates (the GPU encoder and the capacity probe)
// therefore goes through this one lifecycle:
//
//   * Media Foundation is started once for the process and never shut down
//     (ensureMediaFoundationForProcess): MFShutdown dropping the platform's
//     count to zero tears RTWorkQ down under any driver item still queued.
//   * Creation and retirement are serialised process-wide (lockAsyncMftLifecycle):
//     the probe's session churn never overlaps the encoder's start or stop.
//   * Retirement (retireAsyncMfts): NOTIFY_END_STREAMING, then wait until the
//     MFT's event queue has been silent for a settle window (the driver's
//     queued items have run), then IMFShutdown::Shutdown and
//     IMFActivate::ShutdownObject, then the final references (the MFT and the
//     D3D device it encodes on) are held for a grace period on ONE reaper
//     thread before they are released. Every hardware MFT in the process is
//     therefore destroyed on that thread, one at a time. The reproduction
//     (AsyncMftLifecycleTest: hub restarts overlapping the probe's session
//     churn) crashed with the rehearsal's exact stack only while the probe
//     thread and the hub worker could each destroy NVIDIA MFTs at the same time.
//     Each step is bounded; anything unexpected (an MFT still posting events at
//     the deadline, a refused Shutdown, a final Release that blocks) is logged
//     and counted, never silent.

namespace corevideo::modules {

struct AsyncMftLifecycleCounters {
  uint64_t created = 0;          // hardware MFTs created through this lifecycle
  uint64_t shutDown = 0;         // retired through IMFShutdown / ShutdownObject
  uint64_t released = 0;         // final references dropped by the reaper
  uint64_t live = 0;             // created - released
  uint64_t lateEvents = 0;       // driver events seen after END_STREAMING (work that was still queued)
  uint64_t quiesceTimeouts = 0;  // MFTs still posting events at the quiesce deadline
  uint64_t shutdownFailures = 0; // Shutdown / ShutdownObject refused
};

[[nodiscard]] AsyncMftLifecycleCounters asyncMftLifecycleCounters();

}  // namespace corevideo::modules

#if defined(_WIN32)

#include <mutex>
#include <vector>

#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

namespace corevideo::modules {

// One MFStartup for the life of the process, never balanced. Returns false
// (and keeps returning false) only if Media Foundation cannot start at all.
[[nodiscard]] bool ensureMediaFoundationForProcess();

// The process-wide gate for creating and retiring hardware MFTs. Held across
// the activate .. BEGIN_STREAMING sequence and across retireAsyncMfts.
// Recursive: a failed creation retires its MFT on the same thread.
[[nodiscard]] std::unique_lock<std::recursive_mutex> lockAsyncMftLifecycle();

// Count one hardware MFT created (it will be retired through retireAsyncMfts).
void noteAsyncMftCreated();

struct AsyncMftToRetire {
  Microsoft::WRL::ComPtr<IMFTransform> transform;
  Microsoft::WRL::ComPtr<IMFActivate> activation;  // optional: an MFTEnumEx activation
  bool streaming = false;                          // BEGIN_STREAMING was sent
  // References the MFT's queued work may still reach (its D3D device manager
  // and device): released only after the MFT itself, on the reaper.
  std::vector<Microsoft::WRL::ComPtr<IUnknown>> keepAlive;
};

struct AsyncMftRetirePolicy {
  int quietMs = 60;        // the event queue must be silent this long ...
  int minSettleMs = 60;    // ... and at least this long after END_STREAMING
  int maxQuiesceMs = 1500; // bounded: a driver still posting by then is logged and shut down anyway
  int releaseGraceMs = 1000;  // Shutdown -> final Release on the reaper
};

// Retire a batch (the probe's sessions, or the one encoder). The caller must
// hold lockAsyncMftLifecycle() and must have stopped calling the MFTs (its own
// event reader joined). `owner` names the caller in the one log line.
void retireAsyncMfts(std::vector<AsyncMftToRetire> mfts, const char* owner,
                     const AsyncMftRetirePolicy& policy = AsyncMftRetirePolicy{});

}  // namespace corevideo::modules

#endif
