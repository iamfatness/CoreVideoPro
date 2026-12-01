#pragma once
#include "graphics/GraphicsResourceBudget.h"
#include "graphics/GraphicsThumbnail.h"
#include "rpc/Json.h"
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace corevideo::graphics {
// Row thumbnails (Graphics Operate P2): a passive, thread-safe cache and queue.
// It never renders. The template registry's package worker takes work, renders
// it off every lock and completes it, so a thumbnail never touches the render
// thread, coreMutex or Program pixels. Keys are the Program content hash of the
// row's template + fields + palette + style + image, so one look renders once.
//
// Pixels never ride the core snapshot (Task 12): snapshot() carries per-subject
// metadata and one revision counter; fetch() hands out the cached base64 PNGs of
// ready keys for the lock-free graphics-template-thumbnail-fetch request.
//
// Lock order: the registry mutex may take this mutex, never the reverse.
class GraphicsInstanceThumbnails {
 public:
  struct Job {
    std::string key, subjectId;
    std::shared_ptr<const GraphicsTemplateInput> input;  // null = compatibility look
    compositor::LowerThirdAppearance appearance;
    std::string name, title;
  };
  // One ready picture as fetch() returns it. pngBase64 is the cached string
  // itself (a shared immutable lease), so a fetch copies no pixels.
  struct Fetched {
    std::string key, backend;
    uint64_t revision = 0;
    int width = 0, height = 0;
    rpc::Json pngBase64;
  };
  // The row box (W5 Task 5.1): picture tiles on the graphics rail.
  static constexpr int kMaxWidth = 256, kMaxHeight = 144;
  // kMaxPngBytes (32 KiB, W5) bounds one fetch reply: kMaxFetchKeys x
  // base64(32 KiB) = 699,072 bytes of pixels, under 768 KiB with the envelope
  // (static_assert in JsonRpcServer.cpp). The budget is charged the base64
  // bytes the cache holds.
  static constexpr size_t kMaxPngBytes = 32 * 1024;
  // Subjects are opaque ids: "row-<rowId>" and "person-<rowId>-<12 hex>". 32
  // carries 16 rows and 16 people; the cache (48) always holds an unpublished
  // entry to evict before a published one.
  static constexpr size_t kMaxSubjects = 32, kMaxCached = 48, kMaxPending = 8;
  // At most this many keys per fetch (unchanged; the shell fetches in batches).
  static constexpr size_t kMaxFetchKeys = 16;
  // Boxes tried in order while a PNG is over kMaxPngBytes (PNG is lossless, so a
  // smaller picture is the only smaller encoding). Still too large at the last
  // box: published as unavailable / thumbnail-too-large.
  static constexpr std::pair<int, int> kFallbackBoxes[] = {{kMaxWidth, kMaxHeight}, {160, 90}, {120, 68}};
  static constexpr size_t base64Size(size_t bytes) { return (bytes + 2) / 3 * 4; }
  // Renders through each box until the PNG fits kMaxPngBytes (or the render is
  // unsupported/empty). Package worker only; never under a lock.
  static GraphicsThumbnailPng renderWithinCap(const std::function<GraphicsThumbnailPng(int, int)>& render);

  explicit GraphicsInstanceThumbnails(GraphicsResourceBudget& budget = GraphicsResourceBudget::process());
  GraphicsInstanceThumbnails(const GraphicsInstanceThumbnails&) = delete;
  GraphicsInstanceThumbnails& operator=(const GraphicsInstanceThumbnails&) = delete;

  // "thumbnail-cached" (key in cache), "thumbnail-queued" (new render, or the
  // key is already being rendered) or "thumbnail-queue-full" (nothing changes).
  // An admitted submit replaces the subject's published entry and makes it newest.
  std::string submit(Job job);
  std::optional<Job> takeWork();
  bool hasWork() const;
  // Keeps only these subjects (the rows and people the shell still shows, at
  // most kMaxSubjects): other subjects leave the snapshot, their queued renders are
  // dropped and cached pictures no kept subject shows are released (final review I1).
  void retain(const std::set<std::string>& subjectIds);
  void complete(const std::string& key, const GraphicsThumbnailPng& png);
  // Newest request first, at most kMaxSubjects, metadata only (Task 12):
  // [{subjectId, key, state, reason, width, height, pngBytes, revision}],
  // state = pending | ready | unavailable | unsupported | budget-refused.
  // A ready row's revision is its picture's (shared by every subject showing
  // it); *revision (thumbnailsRevision) moves whenever any row changes.
  rpc::Json snapshot(uint64_t* revision = nullptr) const;
  // The ready pictures among `keys` (each at most once, in order); keys that are
  // pending, failed or unknown are left out. Copies shared leases under this
  // mutex and nothing else; never touches coreMutex.
  std::vector<Fetched> fetch(const std::vector<std::string>& keys) const;

 private:
  struct Entry {
    rpc::Json row;  // {state:"ready", reason, width, height, pngBytes, revision}
    rpc::Json pngBase64;  // the pixels: only fetch() hands them out
    std::string backend;
    uint64_t revision = 0;
    std::shared_ptr<GraphicsResourceBudget::RetainedLease> lease;
    uint64_t lastUse = 0;
  };
  struct Subject { std::string subjectId, key; rpc::Json row; };
  void publishSubjectLocked(const std::string& subjectId, const std::string& key, const rpc::Json& row);
  void evictLocked();
  GraphicsResourceBudget& budget_;
  mutable std::mutex mutex_;
  std::map<std::string, Entry> cache_;
  std::deque<Job> pending_;
  std::set<std::string> inFlight_;
  std::deque<Subject> subjects_;  // newest first
  uint64_t clock_ = 0;
  uint64_t revision_ = 0;  // thumbnailsRevision: bumped on every published change
};
}  // namespace corevideo::graphics
