#include "graphics/GraphicsInstanceThumbnails.h"
#include "graphics/GraphicsCompatibility.h"
#include "graphics/GraphicsTemplateRegistry.h"
#include "graphics/GraphicsThumbnail.h"
#include "gtest/gtest.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <cstdio>
#include <random>
#include <vector>
#include <optional>
#include <thread>
#include <string>
#include <utility>

using corevideo::graphics::GraphicsInstanceThumbnails;
using corevideo::graphics::GraphicsResourceBudget;
using corevideo::graphics::GraphicsThumbnailPng;
using corevideo::graphics::graphicsThumbnailSize;
using corevideo::rpc::Json;

namespace {
GraphicsInstanceThumbnails::Job jobFor(const std::string& subject, const std::string& key) {
  GraphicsInstanceThumbnails::Job job;
  job.subjectId = subject; job.key = key; job.name = "Ada"; job.title = "Producer";
  return job;
}
GraphicsThumbnailPng pngOf(size_t bytes) {
  GraphicsThumbnailPng png;
  png.png.assign(bytes, uint8_t(0x5a)); png.width = 160; png.height = 29; png.backend = "test"; png.supported = true;
  return png;
}
// A copy: the snapshot is a temporary. Null when the subject is not published.
std::optional<Json> entryFor(const GraphicsInstanceThumbnails& cache, const std::string& subject) {
  const auto snapshot = cache.snapshot();
  for (const auto& row : snapshot.asArray()) if (row.getString("subjectId") == subject) return row;
  return std::nullopt;
}
// Task 12: pixels come only from fetch(); "" when the key has no ready picture.
std::string pixelsOf(const GraphicsInstanceThumbnails& cache, const std::string& key) {
  const auto fetched = cache.fetch({key});
  return fetched.empty() ? std::string() : fetched.front().pngBase64.asString();
}
}  // namespace

// W5 Task 5.1: the row box is 256x144 (picture tiles on the graphics rail).
TEST(GraphicsInstanceThumbnails, SizeIsBoundedToTheRowBox) {
  EXPECT_EQ(256, GraphicsInstanceThumbnails::kMaxWidth);
  EXPECT_EQ(144, GraphicsInstanceThumbnails::kMaxHeight);
  constexpr int w = GraphicsInstanceThumbnails::kMaxWidth, h = GraphicsInstanceThumbnails::kMaxHeight;
  EXPECT_EQ(std::make_pair(256, 144), graphicsThumbnailSize(1920, 1080, w, h));
  EXPECT_EQ(std::make_pair(256, 46), graphicsThumbnailSize(1076, 192, w, h));
  EXPECT_EQ(std::make_pair(256, 69), graphicsThumbnailSize(260, 70, w, h));
  EXPECT_EQ(std::make_pair(256, 114), graphicsThumbnailSize(376, 168, w, h));
  EXPECT_EQ(std::make_pair(81, 144), graphicsThumbnailSize(1080, 1920, w, h));
  // The first fallback box is the row box itself.
  EXPECT_EQ(std::make_pair(w, h), GraphicsInstanceThumbnails::kFallbackBoxes[0]);
}

TEST(GraphicsInstanceThumbnails, LibraryThumbnailSizeIsUnchanged) {
  EXPECT_EQ(std::make_pair(320, 57), graphicsThumbnailSize(1076, 192, 320, 180));
}

TEST(GraphicsInstanceThumbnails, SameKeyHitsTheCacheWithoutASecondRender) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  EXPECT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-1")));
  const auto pending = entryFor(cache, "subject-a");
  ASSERT_TRUE(pending.has_value());
  EXPECT_EQ("pending", pending->getString("state"));
  auto work = cache.takeWork();
  ASSERT_TRUE(work.has_value());
  EXPECT_EQ("key-1", work->key);
  EXPECT_FALSE(cache.takeWork().has_value());
  cache.complete("key-1", pngOf(100));
  const auto ready = entryFor(cache, "subject-a");
  ASSERT_TRUE(ready.has_value());
  EXPECT_EQ("ready", ready->getString("state"));
  EXPECT_EQ(160., ready->getNumber("width"));
  EXPECT_EQ(29., ready->getNumber("height"));
  EXPECT_FALSE(pixelsOf(cache, "key-1").empty());
  EXPECT_EQ("thumbnail-cached", cache.submit(jobFor("subject-b", "key-1")));
  EXPECT_FALSE(cache.takeWork().has_value());
  ASSERT_TRUE(entryFor(cache, "subject-b").has_value());
  EXPECT_EQ("ready", entryFor(cache, "subject-b")->getString("state"));
}

TEST(GraphicsInstanceThumbnails, PublishesAtMostThirtyTwoSubjectsNewestFirst) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  for (int i = 1; i <= 33; ++i) {
    const auto key = "key-" + std::to_string(i);
    ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-" + std::to_string(i), key)));
    ASSERT_TRUE(cache.takeWork().has_value());
    cache.complete(key, pngOf(100));
  }
  const auto snapshot = cache.snapshot();
  ASSERT_EQ(32u, snapshot.asArray().size());
  EXPECT_EQ("subject-33", snapshot.asArray().front().getString("subjectId"));
  EXPECT_EQ("subject-2", snapshot.asArray().back().getString("subjectId"));
  EXPECT_FALSE(entryFor(cache, "subject-1").has_value());
}

TEST(GraphicsInstanceThumbnails, QueueRefusesTheNinthPendingRender) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  for (int i = 1; i <= 8; ++i)
    ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-" + std::to_string(i), "key-" + std::to_string(i))));
  EXPECT_EQ("thumbnail-queue-full", cache.submit(jobFor("subject-9", "key-9")));
  EXPECT_FALSE(entryFor(cache, "subject-9").has_value());
  // The same key as a queued render joins it rather than spending a slot.
  EXPECT_EQ("thumbnail-queued", cache.submit(jobFor("subject-10", "key-3")));
  int renders = 0;
  while (cache.takeWork()) ++renders;
  EXPECT_EQ(8, renders);
}

TEST(GraphicsInstanceThumbnails, BudgetRefusalPublishesBudgetRefusedAndCachesNothing) {
  GraphicsResourceBudget budget{64};
  GraphicsInstanceThumbnails cache{budget};
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-1")));
  ASSERT_TRUE(cache.takeWork().has_value());
  cache.complete("key-1", pngOf(100));
  ASSERT_TRUE(entryFor(cache, "subject-a").has_value());
  EXPECT_EQ("budget-refused", entryFor(cache, "subject-a")->getString("state"));
  EXPECT_EQ("", pixelsOf(cache, "key-1"));
  EXPECT_EQ(0u, budget.counters().cpuBytes);
  EXPECT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-1")));
}

TEST(GraphicsInstanceThumbnails, OversizedPngIsUnavailable) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-1")));
  ASSERT_TRUE(cache.takeWork().has_value());
  cache.complete("key-1", pngOf(GraphicsInstanceThumbnails::kMaxPngBytes + 1));
  const auto entry = entryFor(cache, "subject-a");
  ASSERT_TRUE(entry.has_value());
  EXPECT_EQ("unavailable", entry->getString("state"));
  EXPECT_EQ("thumbnail-too-large", entry->getString("reason"));
  EXPECT_EQ("", pixelsOf(cache, "key-1"));
  EXPECT_EQ(0u, budget.counters().cpuBytes);
}

TEST(GraphicsInstanceThumbnails, UnsupportedBackendIsNamed) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-1")));
  ASSERT_TRUE(cache.takeWork().has_value());
  GraphicsThumbnailPng png; png.warning = "Native library thumbnails are not available on this backend.";
  cache.complete("key-1", png);
  EXPECT_EQ("unsupported", entryFor(cache, "subject-a")->getString("state"));
}

TEST(GraphicsInstanceThumbnails, EvictionReleasesTheBudget) {
  constexpr size_t pngSize = 1000;
  GraphicsResourceBudget budget;
  {
    GraphicsInstanceThumbnails cache{budget};
    for (int i = 1; i <= 49; ++i) {
      const auto key = "key-" + std::to_string(i);
      ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-" + std::to_string(i), key)));
      ASSERT_TRUE(cache.takeWork().has_value());
      cache.complete(key, pngOf(pngSize));
    }
    // Charged the base64 text the snapshot carries, not the PNG bytes (final review I1).
    EXPECT_EQ(48 * GraphicsInstanceThumbnails::base64Size(pngSize), budget.counters().cpuBytes);
    // Every published subject still shows its picture: eviction took an unpublished entry.
    const auto snapshot = cache.snapshot();  // held: the rows outlive the loop
    ASSERT_EQ(32u, snapshot.asArray().size());
    for (const auto& row : snapshot.asArray()) EXPECT_EQ("ready", row.getString("state"));
    EXPECT_EQ("thumbnail-cached", cache.submit(jobFor("subject-x", "key-49")));
  }
  EXPECT_EQ(0u, budget.counters().cpuBytes);
}

TEST(GraphicsInstanceThumbnails, PackageWorkerRendersAQueuedRowOffTheCaller) {
  corevideo::graphics::GraphicsTemplateRegistry registry;
  GraphicsInstanceThumbnails::Job job = jobFor("row-ada", "compat-key");
  job.appearance = corevideo::graphics::defaultAppearance("compact-solid");
  // Admission never needs the registry mutex, so no retry is needed, even back to back.
  ASSERT_EQ("thumbnail-queued", registry.requestInstanceThumbnail(job));
  ASSERT_EQ("thumbnail-queued", registry.requestInstanceThumbnail(job));
  Json row;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto publication = registry.poll();
    const auto& rows = publication->instanceThumbnails.asArray();
    if (!rows.empty() && rows.front().getString("state") != "pending") { row = rows.front(); break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  ASSERT_TRUE(row.isObject()) << "the worker never completed the row thumbnail";
  EXPECT_EQ("row-ada", row.getString("subjectId"));
  EXPECT_EQ("compat-key", row.getString("key"));
  const auto state = row.getString("state");
  if (state == "unsupported") {
    EXPECT_EQ("Native library thumbnails are not available on this backend.", row.getString("reason"));
    return;
  }
  ASSERT_EQ("ready", state) << row.getString("reason");
  EXPECT_LE(row.getNumber("width"), 256.);
  EXPECT_LE(row.getNumber("height"), 144.);
  // Drawn at the largest fallback box whose PNG fits the cap; it fills that box on one axis.
  const bool fillsABox = std::any_of(std::begin(GraphicsInstanceThumbnails::kFallbackBoxes), std::end(GraphicsInstanceThumbnails::kFallbackBoxes),
      [&](const auto& box) { return row.getNumber("width") == double(box.first) || row.getNumber("height") == double(box.second); });
  EXPECT_TRUE(fillsABox) << row.getNumber("width") << "x" << row.getNumber("height");
  EXPECT_EQ(nullptr, row.get("pngBase64")) << "the snapshot carries no pixels (Task 12)";
  const auto fetched = registry.fetchInstanceThumbnails({"compat-key"});
  ASSERT_EQ(1u, fetched.size());
  EXPECT_FALSE(fetched.front().pngBase64.asString().empty());
  EXPECT_LE(fetched.front().pngBase64.asString().size(), (GraphicsInstanceThumbnails::kMaxPngBytes + 2) / 3 * 4);
}

TEST(GraphicsInstanceThumbnails, CapIsThirtyTwoKiBAndTheBudgetIsChargedBase64Bytes) {
  EXPECT_EQ(32u * 1024u, GraphicsInstanceThumbnails::kMaxPngBytes);
  EXPECT_EQ(32u, GraphicsInstanceThumbnails::kMaxSubjects);
  EXPECT_EQ(48u, GraphicsInstanceThumbnails::kMaxCached);
  EXPECT_EQ(8u, GraphicsInstanceThumbnails::kMaxPending);
  EXPECT_EQ(16u, GraphicsInstanceThumbnails::kMaxFetchKeys);
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-1")));
  ASSERT_TRUE(cache.takeWork().has_value());
  cache.complete("key-1", pngOf(GraphicsInstanceThumbnails::kMaxPngBytes));
  EXPECT_EQ("ready", entryFor(cache, "subject-a")->getString("state"));
  EXPECT_EQ(GraphicsInstanceThumbnails::base64Size(GraphicsInstanceThumbnails::kMaxPngBytes), budget.counters().cpuBytes);
  EXPECT_EQ(budget.counters().cpuBytes, pixelsOf(cache, "key-1").size());
}

TEST(GraphicsInstanceThumbnails, OversizedRenderIsRedrawnSmallerUntilItFits) {
  std::vector<std::pair<int, int>> boxes;
  // A PNG of about 3 bytes per pixel: 256x144 = 110.6 KB (over), 160x90 = 43.2 KB (over), 120x68 = 24.5 KB (fits 32 KiB).
  const auto png = GraphicsInstanceThumbnails::renderWithinCap([&](int width, int height) {
    boxes.emplace_back(width, height);
    auto out = pngOf(size_t(width) * size_t(height) * 3); out.width = width; out.height = height;
    return out;
  });
  ASSERT_EQ(3u, boxes.size());
  EXPECT_EQ(std::make_pair(256, 144), boxes[0]);
  EXPECT_EQ(std::make_pair(160, 90), boxes[1]);
  EXPECT_EQ(std::make_pair(120, 68), boxes[2]);
  EXPECT_EQ(120, png.width);
  EXPECT_LE(png.png.size(), GraphicsInstanceThumbnails::kMaxPngBytes);
  // A render that fits the first box is drawn once at 256x144.
  int renders = 0;
  const auto small = GraphicsInstanceThumbnails::renderWithinCap([&](int width, int height) {
    ++renders; auto out = pngOf(4000); out.width = width; out.height = height; return out;
  });
  EXPECT_EQ(1, renders);
  EXPECT_EQ(256, small.width);
  // Still too large at the smallest box: complete() refuses it by name.
  const auto huge = GraphicsInstanceThumbnails::renderWithinCap([&](int, int) { return pngOf(GraphicsInstanceThumbnails::kMaxPngBytes + 1); });
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-1")));
  ASSERT_TRUE(cache.takeWork().has_value());
  cache.complete("key-1", huge);
  EXPECT_EQ("thumbnail-too-large", entryFor(cache, "subject-a")->getString("reason"));
}

TEST(GraphicsInstanceThumbnails, RetainDropsSubjectsTheShellNoLongerShowsAndReleasesTheirPictures) {
  constexpr size_t pngSize = 1000;
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  for (int i = 1; i <= 4; ++i) {
    const auto key = "key-" + std::to_string(i);
    ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("row-" + std::to_string(i), key)));
    ASSERT_TRUE(cache.takeWork().has_value());
    cache.complete(key, pngOf(pngSize));
  }
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("row-5", "key-5")));   // still queued
  ASSERT_EQ("thumbnail-cached", cache.submit(jobFor("row-6", "key-1")));   // shares row-1's picture
  cache.retain({"row-2", "row-6"});
  ASSERT_EQ(2u, cache.snapshot().asArray().size());
  EXPECT_TRUE(entryFor(cache, "row-2").has_value());
  EXPECT_TRUE(entryFor(cache, "row-6").has_value());
  EXPECT_FALSE(entryFor(cache, "row-1").has_value());
  EXPECT_FALSE(entryFor(cache, "row-5").has_value());
  EXPECT_FALSE(cache.takeWork().has_value()) << "a dropped row's queued render is dropped too";
  // key-1 (row-6) and key-2 (row-2) stay cached; key-3 and key-4 return their bytes.
  EXPECT_EQ(2 * GraphicsInstanceThumbnails::base64Size(pngSize), budget.counters().cpuBytes);
  EXPECT_EQ("thumbnail-cached", cache.submit(jobFor("row-1", "key-1")));
  cache.retain({});
  EXPECT_TRUE(cache.snapshot().asArray().empty());
  EXPECT_EQ(0u, budget.counters().cpuBytes);
}

// Task 12: the snapshot carries metadata and a revision; pixels come from fetch().
TEST(GraphicsInstanceThumbnails, SnapshotCarriesMetadataAndRevisionsButNoPixels) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  uint64_t revision = 0;
  EXPECT_TRUE(cache.snapshot(&revision).asArray().empty());
  const auto empty = revision;
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-1")));
  const auto pending = cache.snapshot(&revision).asArray().front();
  EXPECT_GT(revision, empty) << "a new pending row bumps thumbnailsRevision";
  EXPECT_EQ("pending", pending.getString("state"));
  EXPECT_EQ(nullptr, pending.get("pngBase64"));
  const auto afterSubmit = revision;
  ASSERT_TRUE(cache.takeWork().has_value());
  cache.complete("key-1", pngOf(1000));
  const auto ready = cache.snapshot(&revision).asArray().front();
  EXPECT_GT(revision, afterSubmit) << "a completed render bumps thumbnailsRevision";
  EXPECT_EQ("ready", ready.getString("state"));
  EXPECT_EQ(nullptr, ready.get("pngBase64")) << "no pixels ride the snapshot";
  EXPECT_EQ(1000., ready.getNumber("pngBytes"));
  EXPECT_EQ(160., ready.getNumber("width"));
  EXPECT_EQ(29., ready.getNumber("height"));
  const auto entryRevision = ready.getNumber("revision");
  EXPECT_GT(entryRevision, 0.);
  // A second subject showing the same picture carries the picture's revision; the list changed, so the counter moves.
  const auto afterComplete = revision;
  ASSERT_EQ("thumbnail-cached", cache.submit(jobFor("subject-b", "key-1")));
  const auto shared = entryFor(cache, "subject-b");
  ASSERT_TRUE(shared.has_value());
  EXPECT_EQ(entryRevision, shared->getNumber("revision"));
  cache.snapshot(&revision);
  EXPECT_GT(revision, afterComplete);
  // Pruning a subject is a change too; pruning nothing is not.
  const auto beforeRetain = revision;
  cache.retain({"subject-a", "subject-b"});
  cache.snapshot(&revision);
  EXPECT_EQ(beforeRetain, revision);
  cache.retain({"subject-b"});
  cache.snapshot(&revision);
  EXPECT_GT(revision, beforeRetain);
}

TEST(GraphicsInstanceThumbnails, FetchReturnsPixelsForReadyKeysOnly) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-ready")));
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-b", "key-pending")));
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-c", "key-big")));
  ASSERT_TRUE(cache.takeWork().has_value());
  cache.complete("key-ready", pngOf(300));
  ASSERT_TRUE(cache.takeWork().has_value());
  ASSERT_TRUE(cache.takeWork().has_value());
  cache.complete("key-big", pngOf(GraphicsInstanceThumbnails::kMaxPngBytes + 1));
  const auto fetched = cache.fetch({"key-ready", "key-pending", "key-big", "key-unknown", "key-ready"});
  ASSERT_EQ(1u, fetched.size()) << "only a ready key has pixels; a repeated key is answered once";
  const auto& entry = fetched.front();
  EXPECT_EQ("key-ready", entry.key);
  EXPECT_EQ(160, entry.width);
  EXPECT_EQ(29, entry.height);
  EXPECT_EQ("test", entry.backend);
  EXPECT_EQ(entryFor(cache, "subject-a")->getNumber("revision"), double(entry.revision));
  EXPECT_EQ(GraphicsInstanceThumbnails::base64Size(300), entry.pngBase64.asString().size());
  // The fetched string is the cached one (shared, not copied), so a fetch costs no pixel copy under the lock.
  EXPECT_EQ(&cache.fetch({"key-ready"}).front().pngBase64.asString(), &entry.pngBase64.asString());
}

namespace {
// A realistic thumbnail key: 64 lowercase hex characters (Program's contentHash).
std::string keyOf(size_t i) {
  char tail[8]; std::snprintf(tail, sizeof tail, "%02zx", i);
  return std::string(62, "0123456789abcdef"[i % 16]) + tail;
}
// A ready max-size picture of incompressible bytes at the row box.
GraphicsThumbnailPng maxSizePng(std::mt19937& random) {
  auto png = pngOf(GraphicsInstanceThumbnails::kMaxPngBytes);
  for (auto& byte : png.png) byte = uint8_t(random());
  png.width = GraphicsInstanceThumbnails::kMaxWidth; png.height = GraphicsInstanceThumbnails::kMaxHeight;
  return png;
}
// The graphics-template-thumbnail-fetch success body, shaped exactly as
// JsonRpcServer::handleThumbnailFetchWithoutCore builds it (success() adds id and ok).
Json fetchReplyOf(const std::vector<GraphicsInstanceThumbnails::Fetched>& fetched, Json::Array missing = {}) {
  Json::Array thumbnails;
  for (const auto& entry : fetched)
    thumbnails.emplace_back(Json::Object{{"key", entry.key}, {"revision", double(entry.revision)}, {"width", entry.width},
        {"height", entry.height}, {"backend", entry.backend}, {"pngBase64", entry.pngBase64}});
  Json::Object payload{{"type", "graphics-template-thumbnail-fetch"}, {"thumbnails", std::move(thumbnails)}, {"missing", std::move(missing)}};
  payload.emplace("id", Json(4294967295.));
  payload.emplace("ok", true);
  return payload;
}
}  // namespace

// Final review I1 / Task 12 measurement, resized for W5 (Task 5.1): what every
// core snapshot carries for 32 ready max-size thumbnails (metadata only; half
// rows, half people), and the cost of the separate fetch that carries pixels.
TEST(GraphicsInstanceThumbnails, WorstCaseSnapshotWithSixteenMaxSizeThumbnailsIsBounded) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  std::mt19937 random(1234);
  std::vector<std::string> keys;
  for (size_t i = 0; i < GraphicsInstanceThumbnails::kMaxSubjects; ++i) {
    const auto key = keyOf(i);
    // Realistic subject ids: "row-" + a 32-hex-digit row id, or "person-<rowId>-<12 hex>".
    const auto rowId = std::string(30, char('0' + i % 10)) + (i < 10 ? "0" : "") + std::to_string(i);
    const auto subject = i % 2 == 0 ? "row-" + rowId : "person-" + rowId + "-" + std::string(12, 'f');
    ASSERT_EQ("thumbnail-queued", cache.submit(jobFor(subject, key)));
    ASSERT_TRUE(cache.takeWork().has_value());
    cache.complete(key, maxSizePng(random));
    keys.push_back(key);
  }
  const auto rows = cache.snapshot();
  ASSERT_EQ(32u, rows.asArray().size());
  for (const auto& row : rows.asArray()) {
    ASSERT_EQ("ready", row.getString("state"));
    ASSERT_EQ(256., row.getNumber("width"));
    ASSERT_EQ(144., row.getNumber("height"));
  }
  constexpr int runs = 50;
  size_t bytes = 0, emptyBytes = Json(Json::Object{{"thumbnails", Json::Array{}}, {"thumbnailsRevision", 0}}).stringify().size();
  double snapshotUs = 0, stringifyUs = 0;
  for (int i = 0; i < runs; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    uint64_t revision = 0;
    auto list = cache.snapshot(&revision);
    Json wrapped(Json::Object{{"thumbnails", std::move(list)}, {"thumbnailsRevision", double(revision)}});
    const auto t1 = std::chrono::steady_clock::now();
    bytes = wrapped.stringify().size();
    const auto t2 = std::chrono::steady_clock::now();
    snapshotUs += std::chrono::duration<double, std::micro>(t1 - t0).count();
    stringifyUs += std::chrono::duration<double, std::micro>(t2 - t1).count();
  }
  std::printf("[thumbnail-snapshot-bench] subjects=32 pngBytes=%zu serializedBytes=%zu growthBytes=%zu snapshotUs=%.1f stringifyUs=%.1f (mean of %d)\n",
      GraphicsInstanceThumbnails::kMaxPngBytes, bytes, bytes - emptyBytes, snapshotUs / runs, stringifyUs / runs, runs);
  // The pixels ride only a fetch: at most kMaxFetchKeys (16) at once, shaped as the RPC reply carries them.
  size_t fetchBytes = 0;
  double fetchUs = 0, fetchStringifyUs = 0;
  for (int i = 0; i < runs; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    const auto reply = fetchReplyOf(cache.fetch(keys));
    const auto t1 = std::chrono::steady_clock::now();
    fetchBytes = reply.stringify().size();
    const auto t2 = std::chrono::steady_clock::now();
    fetchUs += std::chrono::duration<double, std::micro>(t1 - t0).count();
    fetchStringifyUs += std::chrono::duration<double, std::micro>(t2 - t1).count();
  }
  std::printf("[thumbnail-fetch-bench] keys=16 serializedBytes=%zu fetchUs=%.1f stringifyUs=%.1f (mean of %d)\n",
      fetchBytes, fetchUs / runs, fetchStringifyUs / runs, runs);
  // 32 metadata rows grow the snapshot by under 8 KB (16 rows were under 4 KB in Task 12).
  EXPECT_LT(bytes - emptyBytes, 8192u);
  EXPECT_GE(fetchBytes, 16u * GraphicsInstanceThumbnails::base64Size(GraphicsInstanceThumbnails::kMaxPngBytes));
}

// W5 Task 5.1: 16 x base64(32 KiB) = 699,072 B of pixels; the whole reply stays under 768 KiB.
TEST(GraphicsInstanceThumbnails, FetchReplyOfSixteenMaxSizePicturesStaysUnder768KiB) {
  EXPECT_EQ(699072u, GraphicsInstanceThumbnails::kMaxFetchKeys * GraphicsInstanceThumbnails::base64Size(GraphicsInstanceThumbnails::kMaxPngBytes));
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  std::mt19937 random(5678);
  std::vector<std::string> keys;
  for (size_t i = 0; i < GraphicsInstanceThumbnails::kMaxFetchKeys; ++i) {
    // The longest key the fetch admits (128 token characters).
    const auto key = keyOf(i) + keyOf(i + 100);
    ASSERT_EQ(128u, key.size());
    ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("person-" + std::string(32, 'a') + "-" + keyOf(i).substr(52), key)));
    ASSERT_TRUE(cache.takeWork().has_value());
    auto png = maxSizePng(random);
    png.backend = "d3d11-hardware-graphics-renderer";
    cache.complete(key, png);
    keys.push_back(key);
  }
  const auto fetched = cache.fetch(keys);
  ASSERT_EQ(16u, fetched.size());
  size_t pixels = 0;
  for (const auto& entry : fetched) pixels += entry.pngBase64.asString().size();
  EXPECT_EQ(699072u, pixels);
  const auto size = fetchReplyOf(fetched).stringify().size();
  std::printf("[thumbnail-fetch-reply] keys=16 pixelBytes=%zu serializedBytes=%zu bound=786432\n", pixels, size);
  EXPECT_LT(size, 786432u);
}
