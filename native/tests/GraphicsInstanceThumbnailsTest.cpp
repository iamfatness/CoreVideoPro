#include "graphics/GraphicsInstanceThumbnails.h"
#include "graphics/GraphicsCompatibility.h"
#include "graphics/GraphicsTemplateRegistry.h"
#include "graphics/GraphicsThumbnail.h"
#include "gtest/gtest.h"

#include <chrono>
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
  cache.complete("key-1", pngOf(65537));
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
    EXPECT_EQ(32 * pngSize, budget.counters().cpuBytes);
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
