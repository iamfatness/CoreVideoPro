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

namespace corevideo::graphics {
// Row thumbnails (Graphics Operate P2): a passive, thread-safe cache and queue.
// It never renders. The template registry's package worker takes work, renders
// it off every lock and completes it, so a thumbnail never touches the render
// thread, coreMutex or Program pixels. Keys are the Program content hash of the
// row's template + fields + palette + style + image, so one look renders once.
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
  static constexpr int kMaxWidth = 160, kMaxHeight = 90;
  // kMaxPngBytes (16 KiB, final review I1) bounds what every core snapshot can
  // carry: 16 subjects x base64(16 KiB) is about 350 KB at worst. The budget is
  // charged the base64 bytes the snapshot actually holds.
  static constexpr size_t kMaxSubjects = 16, kMaxCached = 32, kMaxPending = 8, kMaxPngBytes = 16 * 1024;
  // Boxes tried in order while a PNG is over kMaxPngBytes (PNG is lossless, so a
  // smaller picture is the only smaller encoding). Still too large at the last
  // box: published as unavailable / thumbnail-too-large.
  static constexpr std::pair<int, int> kFallbackBoxes[] = {{160, 90}, {120, 68}, {80, 45}};
  static size_t base64Size(size_t bytes) { return (bytes + 2) / 3 * 4; }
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
  // Keeps only these subjects (the rows the shell still shows, at most
  // kMaxSubjects): other subjects leave the snapshot, their queued renders are
  // dropped and cached pictures no kept subject shows are released (final review I1).
  void retain(const std::set<std::string>& subjectIds);
  void complete(const std::string& key, const GraphicsThumbnailPng& png);
  // Newest request first, at most kMaxSubjects:
  // [{subjectId, key, state, reason, backend, width, height, pngBase64}],
  // state = pending | ready | unavailable | unsupported | budget-refused.
  rpc::Json snapshot() const;

 private:
  struct Entry {
    rpc::Json row;  // {state:"ready", reason, backend, width, height, pngBase64}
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
};
}  // namespace corevideo::graphics
