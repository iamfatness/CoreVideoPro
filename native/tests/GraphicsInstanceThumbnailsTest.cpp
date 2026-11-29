#include "graphics/GraphicsInstanceThumbnails.h"
#include "graphics/GraphicsCompatibility.h"
#include "graphics/GraphicsTemplateRegistry.h"
#include "graphics/GraphicsThumbnail.h"
#include "gtest/gtest.h"

#include <chrono>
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
}  // namespace

TEST(GraphicsInstanceThumbnails, SizeIsBoundedTo160By90KeepingAspect) {
  EXPECT_EQ(std::make_pair(160, 90), graphicsThumbnailSize(1920, 1080, 160, 90));
  EXPECT_EQ(std::make_pair(160, 29), graphicsThumbnailSize(1076, 192, 160, 90));
  EXPECT_EQ(std::make_pair(160, 43), graphicsThumbnailSize(260, 70, 160, 90));
  EXPECT_EQ(std::make_pair(160, 71), graphicsThumbnailSize(376, 168, 160, 90));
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
  EXPECT_FALSE(ready->getString("pngBase64").empty());
  EXPECT_EQ("thumbnail-cached", cache.submit(jobFor("subject-b", "key-1")));
  EXPECT_FALSE(cache.takeWork().has_value());
  ASSERT_TRUE(entryFor(cache, "subject-b").has_value());
  EXPECT_EQ("ready", entryFor(cache, "subject-b")->getString("state"));
}

TEST(GraphicsInstanceThumbnails, PublishesAtMostSixteenSubjectsNewestFirst) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  for (int i = 1; i <= 17; ++i) {
    const auto key = "key-" + std::to_string(i);
    ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-" + std::to_string(i), key)));
    ASSERT_TRUE(cache.takeWork().has_value());
    cache.complete(key, pngOf(100));
  }
  const auto snapshot = cache.snapshot();
  ASSERT_EQ(16u, snapshot.asArray().size());
  EXPECT_EQ("subject-17", snapshot.asArray().front().getString("subjectId"));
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
  EXPECT_EQ("", entryFor(cache, "subject-a")->getString("pngBase64"));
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
  EXPECT_EQ("", entry->getString("pngBase64"));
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
    for (int i = 1; i <= 33; ++i) {
      const auto key = "key-" + std::to_string(i);
      ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-" + std::to_string(i), key)));
      ASSERT_TRUE(cache.takeWork().has_value());
      cache.complete(key, pngOf(pngSize));
    }
    // Charged the base64 text the snapshot carries, not the PNG bytes (final review I1).
    EXPECT_EQ(32 * GraphicsInstanceThumbnails::base64Size(pngSize), budget.counters().cpuBytes);
    // Every published subject still shows its picture: eviction took an unpublished entry.
    for (const auto& row : cache.snapshot().asArray()) EXPECT_EQ("ready", row.getString("state"));
    EXPECT_EQ("thumbnail-cached", cache.submit(jobFor("subject-x", "key-33")));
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
  EXPECT_LE(row.getNumber("width"), 160.);
  EXPECT_LE(row.getNumber("height"), 90.);
  EXPECT_TRUE(row.getNumber("width") == 160. || row.getNumber("height") == 90.);
  EXPECT_FALSE(row.getString("pngBase64").empty());
  EXPECT_LE(row.getString("pngBase64").size(), (GraphicsInstanceThumbnails::kMaxPngBytes + 2) / 3 * 4);
}

TEST(GraphicsInstanceThumbnails, CapIsSixteenKiBAndTheBudgetIsChargedBase64) {
  EXPECT_EQ(16u * 1024u, GraphicsInstanceThumbnails::kMaxPngBytes);
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("subject-a", "key-1")));
  ASSERT_TRUE(cache.takeWork().has_value());
  cache.complete("key-1", pngOf(GraphicsInstanceThumbnails::kMaxPngBytes));
  EXPECT_EQ("ready", entryFor(cache, "subject-a")->getString("state"));
  EXPECT_EQ(GraphicsInstanceThumbnails::base64Size(GraphicsInstanceThumbnails::kMaxPngBytes), budget.counters().cpuBytes);
  EXPECT_EQ(budget.counters().cpuBytes, entryFor(cache, "subject-a")->getString("pngBase64").size());
}

TEST(GraphicsInstanceThumbnails, OversizedRenderIsRedrawnSmallerUntilItFits) {
  std::vector<std::pair<int, int>> boxes;
  // A PNG of about 3 bytes per pixel: 160x90 = 43.2 KB (over), 120x68 = 24.5 KB (over), 80x45 = 10.8 KB (fits).
  const auto png = GraphicsInstanceThumbnails::renderWithinCap([&](int width, int height) {
    boxes.emplace_back(width, height);
    auto out = pngOf(size_t(width) * size_t(height) * 3); out.width = width; out.height = height;
    return out;
  });
  ASSERT_EQ(3u, boxes.size());
  EXPECT_EQ(std::make_pair(160, 90), boxes[0]);
  EXPECT_EQ(std::make_pair(80, 45), boxes[2]);
  EXPECT_EQ(80, png.width);
  EXPECT_LE(png.png.size(), GraphicsInstanceThumbnails::kMaxPngBytes);
  // A render that fits the first box is drawn once at 160x90.
  int renders = 0;
  const auto small = GraphicsInstanceThumbnails::renderWithinCap([&](int width, int height) {
    ++renders; auto out = pngOf(4000); out.width = width; out.height = height; return out;
  });
  EXPECT_EQ(1, renders);
  EXPECT_EQ(160, small.width);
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

// Final review I1 measurement: the worst-case row-thumbnail payload every core
// snapshot carries (16 ready subjects at the 16 KiB cap, incompressible PNGs).
TEST(GraphicsInstanceThumbnails, WorstCaseSnapshotWithSixteenMaxSizeThumbnailsIsBounded) {
  GraphicsResourceBudget budget;
  GraphicsInstanceThumbnails cache{budget};
  std::mt19937 random(1234);
  for (size_t i = 0; i < GraphicsInstanceThumbnails::kMaxSubjects; ++i) {
    const auto key = std::string(62, char('a' + i % 6)) + (i < 10 ? "0" : "") + std::to_string(i);
    ASSERT_EQ("thumbnail-queued", cache.submit(jobFor("row-" + std::to_string(i), key)));
    ASSERT_TRUE(cache.takeWork().has_value());
    auto png = pngOf(GraphicsInstanceThumbnails::kMaxPngBytes);
    for (auto& byte : png.png) byte = uint8_t(random());
    png.width = 160; png.height = 90;
    cache.complete(key, png);
  }
  const auto rows = cache.snapshot();
  ASSERT_EQ(16u, rows.asArray().size());
  for (const auto& row : rows.asArray()) ASSERT_EQ("ready", row.getString("state"));
  constexpr int runs = 50;
  size_t bytes = 0;
  double snapshotUs = 0, stringifyUs = 0;
  for (int i = 0; i < runs; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    Json wrapped(Json::Object{{"thumbnails", cache.snapshot()}});
    const auto t1 = std::chrono::steady_clock::now();
    bytes = wrapped.stringify().size();
    const auto t2 = std::chrono::steady_clock::now();
    snapshotUs += std::chrono::duration<double, std::micro>(t1 - t0).count();
    stringifyUs += std::chrono::duration<double, std::micro>(t2 - t1).count();
  }
  std::printf("[thumbnail-snapshot-bench] subjects=16 pngBytes=%zu serializedBytes=%zu snapshotUs=%.1f stringifyUs=%.1f (mean of %d)\n",
      GraphicsInstanceThumbnails::kMaxPngBytes, bytes, snapshotUs / runs, stringifyUs / runs, runs);
  // For comparison, the pre-fix worst case (64 KiB PNGs) stringified the same way.
  Json::Array old;
  for (const auto& row : rows.asArray()) {
    auto copy = row.asObject();
    copy["pngBase64"] = std::string(GraphicsInstanceThumbnails::base64Size(64 * 1024), 'A');
    old.emplace_back(std::move(copy));
  }
  const auto o0 = std::chrono::steady_clock::now();
  const auto oldBytes = Json(Json::Object{{"thumbnails", Json(std::move(old))}}).stringify().size();
  const auto oldUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - o0).count();
  std::printf("[thumbnail-snapshot-bench] pre-fix 64 KiB cap: serializedBytes=%zu stringifyUs=%.1f (one run)\n", oldBytes, oldUs);
  // 16 x base64(16 KiB) = 349,568 bytes of pixels plus the row fields.
  EXPECT_LT(bytes, 360u * 1024u);
  EXPECT_GE(bytes, 16u * GraphicsInstanceThumbnails::base64Size(GraphicsInstanceThumbnails::kMaxPngBytes));
}
