#pragma once

// Browser frame ring (OGraf lane 1, #1571; spec 2026-12-24-ograf-cef-design.md §8.2).
//
// The CEF browser host (writer) and the core's browser adapter (reader) share,
// per host generation:
//   - 3 named keyed-mutex BGRA textures   Local\CoreVideoPro.browser.<pid>.<n>.<gen>.tex<k>
//   - this 64-byte control block (mapping) Local\CoreVideoPro.browser.<pid>.<n>.<gen>.ctl
//   - a begin-frame doorbell (event)       Local\CoreVideoPro.browser.<pid>.<n>.<gen>.bell
// <pid> is the core's pid, <n> the source ordinal, <gen> the host generation. A
// respawn or a resize gets a new generation, so the core never opens a stale ring
// or samples an old-size frame. CEF's OnAcceleratedPaint texture has no keyed mutex
// and is valid only inside the callback, so the host copies each paint into the
// next of its own 3 ring textures and then publishes the outcome here.
//
// Each Program tick the core writes requestedSlot/requestedTime100ns and signals
// the doorbell; the host answers every begin frame with exactly one outcome
// (Painted k, or NoChange) under the seqlock below. At tick N+1 the core shows the
// outcome for slot N (selectForTick): a one-frame cushion.
//
// Control block byte layout (little-endian, x64; the protocol between processes):
//   [0]  u32 magic 'CVBR'          [4]  u32 version
//   [8]  u32 width                 [12] u32 height
//   [16] u64 generation
//   [24] atomic u64 requestedSlot  (core writes, host reads after the doorbell)
//   [32] atomic i64 requestedTime100ns
//   [40] atomic u32 seq            (seqlock over `latest`: odd = writer mid-update)
//   [44] atomic u32 hostFlags     (host writes: kHostSteady, Task 4)
//   [48] Entry latest { u64 beginSlot; u32 outcome; u32 ringIndex; }
//   size 64
//
// Header-only and portable (no Win32 includes): the names are Windows kernel
// object names and only the Windows build uses them; the Mac host keeps the BGRA
// SHM (BrowserSourceShm.h). Nothing here blocks or allocates except the *Name()
// helpers, which run when a ring is opened, never on the render tick.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>

namespace corevideo::modules::browserring {

constexpr int kRingDepth = 3;
// Keyed mutex key on BOTH sides, used as plain mutual exclusion (Task 3,
// D3DSharedTextureImport.h): freshness comes from `latest`, never from the key.
constexpr uint64_t kKeyedMutexKey = 0;
constexpr uint32_t kMagic = 0x52425643u;  // "CVBR" in memory order
constexpr uint32_t kVersion = 1;

enum class Outcome : uint32_t { None = 0, Painted = 1, NoChange = 2 };

// One answer to one begin frame. ringIndex is meaningful only for Painted.
struct Entry {
  uint64_t beginSlot;
  Outcome outcome;
  uint32_t ringIndex;
};

struct ControlBlock {
  uint32_t magic;
  uint32_t version;
  uint32_t width;
  uint32_t height;
  uint64_t generation;
  std::atomic<uint64_t> requestedSlot;
  std::atomic<int64_t> requestedTime100ns;
  std::atomic<uint32_t> seq;
  std::atomic<uint32_t> hostFlags;
  Entry latest;
};

constexpr std::size_t kControlBlockBytes = 64;

// The layout is shared by two processes: pin every offset, and require the
// atomics to be address-free (lock-free) so they work across mappings.
static_assert(std::atomic<uint64_t>::is_always_lock_free, "cross-process atomics must be lock-free");
static_assert(std::atomic<int64_t>::is_always_lock_free, "cross-process atomics must be lock-free");
static_assert(std::atomic<uint32_t>::is_always_lock_free, "cross-process atomics must be lock-free");
static_assert(sizeof(std::atomic<uint64_t>) == 8 && alignof(std::atomic<uint64_t>) == 8);
static_assert(sizeof(std::atomic<int64_t>) == 8 && alignof(std::atomic<int64_t>) == 8);
static_assert(sizeof(std::atomic<uint32_t>) == 4 && alignof(std::atomic<uint32_t>) == 4);
static_assert(std::is_standard_layout_v<Entry> && std::is_trivially_copyable_v<Entry>);
static_assert(sizeof(Entry) == 16 && alignof(Entry) == 8);
static_assert(offsetof(Entry, beginSlot) == 0);
static_assert(offsetof(Entry, outcome) == 8);
static_assert(offsetof(Entry, ringIndex) == 12);
static_assert(std::is_standard_layout_v<ControlBlock>);
static_assert(sizeof(ControlBlock) == kControlBlockBytes && alignof(ControlBlock) == 8);
static_assert(offsetof(ControlBlock, magic) == 0);
static_assert(offsetof(ControlBlock, version) == 4);
static_assert(offsetof(ControlBlock, width) == 8);
static_assert(offsetof(ControlBlock, height) == 12);
static_assert(offsetof(ControlBlock, generation) == 16);
static_assert(offsetof(ControlBlock, requestedSlot) == 24);
static_assert(offsetof(ControlBlock, requestedTime100ns) == 32);
static_assert(offsetof(ControlBlock, seq) == 40);
static_assert(offsetof(ControlBlock, hostFlags) == 44);
static_assert(offsetof(ControlBlock, latest) == 48);

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------

inline std::string ringBaseName(uint32_t corePid, uint32_t ordinal, uint64_t generation) {
  return "Local\\CoreVideoPro.browser." + std::to_string(corePid) + "." + std::to_string(ordinal) +
         "." + std::to_string(generation);
}

inline std::string textureName(uint32_t corePid, uint32_t ordinal, uint64_t generation, int ringIndex) {
  return ringBaseName(corePid, ordinal, generation) + ".tex" + std::to_string(ringIndex);
}

inline std::string controlName(uint32_t corePid, uint32_t ordinal, uint64_t generation) {
  return ringBaseName(corePid, ordinal, generation) + ".ctl";
}

inline std::string doorbellName(uint32_t corePid, uint32_t ordinal, uint64_t generation) {
  return ringBaseName(corePid, ordinal, generation) + ".bell";
}

// ---------------------------------------------------------------------------
// Control block lifecycle
// ---------------------------------------------------------------------------

// Host side, once, on a freshly created (zeroed) mapping before any reader opens it.
inline void initialize(ControlBlock& cb, uint32_t width, uint32_t height, uint64_t generation) noexcept {
  cb.width = width;
  cb.height = height;
  cb.generation = generation;
  cb.hostFlags.store(0, std::memory_order_relaxed);
  cb.latest = Entry{0, Outcome::None, 0};
  cb.requestedSlot.store(0, std::memory_order_relaxed);
  cb.requestedTime100ns.store(0, std::memory_order_relaxed);
  cb.seq.store(0, std::memory_order_relaxed);
  cb.version = kVersion;
  std::atomic_thread_fence(std::memory_order_release);
  cb.magic = kMagic;
}

// Core side, after mapping: the block belongs to this generation and size.
// The host initializes the block before it publishes the mapping or rings the doorbell;
// the acquire fence pairs with initialize()'s release fence so the fields read after the
// magic check are the ones written before it (matters on ARM64, free on x64).
inline bool isCompatible(const ControlBlock& cb, uint64_t generation, uint32_t width,
                         uint32_t height) noexcept {
  if (cb.magic != kMagic) return false;
  std::atomic_thread_fence(std::memory_order_acquire);
  return cb.version == kVersion && cb.generation == generation && cb.width == width && cb.height == height;
}

// ---------------------------------------------------------------------------
// Host flags (host writes, core reads; never waits)
// ---------------------------------------------------------------------------

// The host is steady: the settle after browser creation has passed (7 s, and
// 3 s with no late paint or unanswered begin frame, capped at 15 s:
// FrameRingWriter::kSettleMs, #1608) and it has painted. Before that, CEF's
// start-up work misses a paint deadline (spike 2026-12-25 and rig acceptance:
// one frame always skipped about 4-5 s in), so the core keeps the source
// "starting" and counts neither Late nor Held frames until this is set, unless
// Program already shows the source and this generation has painted (#1609: a
// repeat that reaches Program is counted). The host never clears it.
constexpr uint32_t kHostSteady = 1u;

inline void setHostFlags(ControlBlock& cb, uint32_t flags) noexcept {
  cb.hostFlags.fetch_or(flags, std::memory_order_release);
}

inline uint32_t hostFlags(const ControlBlock& cb) noexcept {
  return cb.hostFlags.load(std::memory_order_acquire);
}

// ---------------------------------------------------------------------------
// Seqlock over `latest` (single writer: the host). Same discipline as
// BrowserSourceShm.h (odd while writing, even when stable), with explicit
// acquire/release ordering. Neither side ever waits.
// ---------------------------------------------------------------------------

// The fields are written and read through std::atomic_ref with relaxed ordering:
// race-free by the standard (TSan-clean), still single plain instructions on x64,
// and the seq fences above and below provide all the ordering.
namespace detail {
static_assert(std::atomic_ref<uint64_t>::required_alignment <= alignof(uint64_t));
static_assert(std::atomic_ref<uint32_t>::required_alignment <= alignof(uint32_t));
static_assert(std::atomic_ref<Outcome>::required_alignment <= alignof(Outcome));
static_assert(std::atomic_ref<uint64_t>::is_always_lock_free && std::atomic_ref<uint32_t>::is_always_lock_free &&
              std::atomic_ref<Outcome>::is_always_lock_free);
inline void storeEntry(Entry& dst, const Entry& src) noexcept {
  std::atomic_ref<uint64_t>(dst.beginSlot).store(src.beginSlot, std::memory_order_relaxed);
  std::atomic_ref<Outcome>(dst.outcome).store(src.outcome, std::memory_order_relaxed);
  std::atomic_ref<uint32_t>(dst.ringIndex).store(src.ringIndex, std::memory_order_relaxed);
}
inline Entry loadEntry(const Entry& src) noexcept {
  // atomic_ref<const T> is C++26; the loads never write.
  auto& s = const_cast<Entry&>(src);
  return Entry{std::atomic_ref<uint64_t>(s.beginSlot).load(std::memory_order_relaxed),
               std::atomic_ref<Outcome>(s.outcome).load(std::memory_order_relaxed),
               std::atomic_ref<uint32_t>(s.ringIndex).load(std::memory_order_relaxed)};
}
}  // namespace detail

// Host side. A seq left odd by a writer that died mid-update is closed out.
inline void publish(ControlBlock& cb, const Entry& entry) noexcept {
  const uint32_t writing = cb.seq.load(std::memory_order_relaxed) | 1u;
  cb.seq.store(writing, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);  // odd seq visible before the fields
  detail::storeEntry(cb.latest, entry);
  cb.seq.store(writing + 1, std::memory_order_release);  // fields visible before even seq
}

// Core side. False when the writer is mid-update or published while we copied;
// the caller treats that tick as Late and keeps the texture it shows.
inline bool readLatest(const ControlBlock& cb, Entry& out) noexcept {
  const uint32_t s1 = cb.seq.load(std::memory_order_acquire);
  if ((s1 & 1u) != 0) {
    return false;
  }
  const Entry copy = detail::loadEntry(cb.latest);
  std::atomic_thread_fence(std::memory_order_acquire);  // field loads complete before re-reading seq
  const uint32_t s2 = cb.seq.load(std::memory_order_relaxed);
  if (s1 != s2) {
    return false;
  }
  out = copy;
  return true;
}

// ---------------------------------------------------------------------------
// Program-slot sampling rule
// ---------------------------------------------------------------------------

enum class SampleKind { Fresh, Held, Late };

// ringIndex is the texture to show: the new one for Fresh, else the one already
// shown (-1 when nothing has been shown yet).
struct Sample {
  SampleKind kind;
  int ringIndex;
};

// tickSlot is the Program slot being rendered now; the frame wanted is the
// outcome for tickSlot - 1. Exactly that slot is used:
//   Painted k (k in range) -> Fresh, show k
//   NoChange               -> Held, keep showing the last texture (a static page)
//   None, an older slot, a newer slot (never shown early), a bad index -> Late
// The block holds only the NEWEST outcome, so the core must sample for tick N
// BEFORE it writes requestedSlot = N and rings the doorbell for that tick; ringing
// first lets a fast host overwrite slot N-1's outcome with N's and the tick reads
// Late (Task 5 ordering rule).
inline Sample selectForTick(const Entry& latest, uint64_t tickSlot, int lastShownRingIndex) noexcept {
  const Sample keep{SampleKind::Late, lastShownRingIndex};
  if (tickSlot == 0 || latest.beginSlot != tickSlot - 1) {
    return keep;
  }
  switch (latest.outcome) {
    case Outcome::Painted:
      if (latest.ringIndex < static_cast<uint32_t>(kRingDepth)) {
        return Sample{SampleKind::Fresh, static_cast<int>(latest.ringIndex)};
      }
      return keep;
    case Outcome::NoChange:
      return Sample{SampleKind::Held, lastShownRingIndex};
    case Outcome::None:
    default:
      return keep;
  }
}

}  // namespace corevideo::modules::browserring
