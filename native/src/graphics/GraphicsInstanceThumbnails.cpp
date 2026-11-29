#include "graphics/GraphicsInstanceThumbnails.h"
#include "modules/ProgramFramePreview.h"
#include <algorithm>

namespace corevideo::graphics {
using rpc::Json;
namespace {
Json rowOf(const std::string& state, const std::string& reason, const std::string& backend = {}, int width = 0, int height = 0,
           Json pngBase64 = std::string()) {
  return Json::Object{{"state", state}, {"reason", reason}, {"backend", backend}, {"width", width}, {"height", height},
      {"pngBase64", std::move(pngBase64)}};
}
}  // namespace

GraphicsInstanceThumbnails::GraphicsInstanceThumbnails(GraphicsResourceBudget& budget) : budget_(budget) {}

void GraphicsInstanceThumbnails::publishSubjectLocked(const std::string& subjectId, const std::string& key, const Json& row) {
  subjects_.erase(std::remove_if(subjects_.begin(), subjects_.end(), [&](const Subject& s) { return s.subjectId == subjectId; }),
      subjects_.end());
  subjects_.push_front({subjectId, key, row});
  while (subjects_.size() > kMaxSubjects) subjects_.pop_back();
}

std::string GraphicsInstanceThumbnails::submit(Job job) {
  std::lock_guard lock(mutex_);
  if (const auto found = cache_.find(job.key); found != cache_.end()) {
    found->second.lastUse = ++clock_;
    publishSubjectLocked(job.subjectId, job.key, found->second.row);
    return "thumbnail-cached";
  }
  const bool rendering = inFlight_.count(job.key) != 0 ||
      std::any_of(pending_.begin(), pending_.end(), [&](const Job& queued) { return queued.key == job.key; });
  if (!rendering) {
    // At most kMaxPending renders outstanding (queued or on the worker).
    if (pending_.size() + inFlight_.size() >= kMaxPending) return "thumbnail-queue-full";
  }
  publishSubjectLocked(job.subjectId, job.key, rowOf("pending", ""));
  if (!rendering) pending_.push_back(std::move(job));
  return "thumbnail-queued";
}

std::optional<GraphicsInstanceThumbnails::Job> GraphicsInstanceThumbnails::takeWork() {
  std::lock_guard lock(mutex_);
  if (pending_.empty()) return std::nullopt;
  auto job = std::move(pending_.front());
  pending_.pop_front();
  inFlight_.insert(job.key);
  return job;
}

bool GraphicsInstanceThumbnails::hasWork() const {
  std::lock_guard lock(mutex_);
  return !pending_.empty();
}

void GraphicsInstanceThumbnails::complete(const std::string& key, const GraphicsThumbnailPng& png) {
  // Encode outside the lock; the published string is shared, never copied again.
  const bool encodable = png.supported && !png.png.empty() && png.png.size() <= kMaxPngBytes;
  // The budget is charged what the snapshot carries: the base64 text, not the PNG.
  const Json encoded = encodable ? Json(modules::base64Encode(png.png.data(), png.png.size())) : Json(std::string());
  std::lock_guard lock(mutex_);
  inFlight_.erase(key);
  Json row;
  if (!png.supported) row = rowOf("unsupported", png.warning, png.backend);
  else if (png.png.empty()) row = rowOf("unavailable", png.warning, png.backend);
  else if (png.png.size() > kMaxPngBytes) row = rowOf("unavailable", "thumbnail-too-large", png.backend, png.width, png.height);
  else if (auto lease = budget_.tryRetain(encoded.asString().size()); !lease) {
    // The graphics budget said no: publish the refusal, keep nothing.
    row = rowOf("budget-refused", "graphics-resource-budget", png.backend, png.width, png.height);
  } else {
    row = rowOf("ready", png.warning, png.backend, png.width, png.height, encoded);
    cache_[key] = Entry{row, std::move(lease), ++clock_};
    evictLocked();
  }
  for (auto& subject : subjects_) if (subject.key == key) subject.row = row;
}

GraphicsThumbnailPng GraphicsInstanceThumbnails::renderWithinCap(const std::function<GraphicsThumbnailPng(int, int)>& render) {
  GraphicsThumbnailPng png;
  for (const auto& [width, height] : kFallbackBoxes) {
    png = render(width, height);
    if (!png.supported || png.png.empty() || png.png.size() <= kMaxPngBytes) return png;
  }
  return png;  // still over the cap at the smallest box: complete() names it thumbnail-too-large
}

void GraphicsInstanceThumbnails::retain(const std::set<std::string>& subjectIds) {
  std::lock_guard lock(mutex_);
  subjects_.erase(std::remove_if(subjects_.begin(), subjects_.end(), [&](const Subject& s) { return !subjectIds.count(s.subjectId); }),
      subjects_.end());
  const auto shown = [&](const std::string& key) {
    return std::any_of(subjects_.begin(), subjects_.end(), [&](const Subject& s) { return s.key == key; });
  };
  pending_.erase(std::remove_if(pending_.begin(), pending_.end(), [&](const Job& job) { return !shown(job.key); }), pending_.end());
  for (auto it = cache_.begin(); it != cache_.end();) it = shown(it->first) ? std::next(it) : cache_.erase(it);  // leases return their bytes
}

void GraphicsInstanceThumbnails::evictLocked() {
  while (cache_.size() > kMaxCached) {
    // Least recently used, preferring an entry no published subject shows:
    // subjects (16) are fewer than the cache (32), so one always exists.
    auto victim = cache_.end();
    for (auto it = cache_.begin(); it != cache_.end(); ++it) {
      const bool published = std::any_of(subjects_.begin(), subjects_.end(), [&](const Subject& s) { return s.key == it->first; });
      if (published) continue;
      if (victim == cache_.end() || it->second.lastUse < victim->second.lastUse) victim = it;
    }
    if (victim == cache_.end()) victim = std::min_element(cache_.begin(), cache_.end(),
        [](const auto& a, const auto& b) { return a.second.lastUse < b.second.lastUse; });
    cache_.erase(victim);  // the entry's lease returns its bytes to the budget
  }
}

Json GraphicsInstanceThumbnails::snapshot() const {
  std::lock_guard lock(mutex_);
  Json::Array out;
  out.reserve(subjects_.size());
  for (const auto& subject : subjects_) {
    auto row = subject.row.asObject();
    row["subjectId"] = subject.subjectId;
    row["key"] = subject.key;
    out.emplace_back(std::move(row));
  }
  return out;
}
}  // namespace corevideo::graphics
