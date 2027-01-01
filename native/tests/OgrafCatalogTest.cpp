// OGraf lane 2 Task 2: the package catalog (folder sources, revisions and the
// revision cache). Fixtures are written to a fresh temp folder per test.

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "ograf/OgrafCatalog.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;
namespace ograf = corevideo::ograf;

struct TempDir {
  fs::path root;
  TempDir() {
    std::random_device device;
    root = fs::temp_directory_path() / ("cvp-ograf-catalog-" + std::to_string(device()) + std::to_string(device()));
    fs::create_directories(root);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

void writeFile(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out << text;
}

std::string manifest(const std::string& id, const std::string& extra = "", const std::string& main = "graphic.mjs",
                     bool realTime = true) {
  return std::string(R"({"$schema":"https://ograf.ebu.io/v1/specification/json-schemas/graphics/schema.json",)") +
         "\"id\":\"" + id + "\",\"name\":\"" + id + " name\",\"version\":\"1\",\"main\":\"" + main +
         "\",\"supportsRealTime\":" + (realTime ? "true" : "false") + ",\"supportsNonRealTime\":false" + extra + "}";
}

void writePackage(const fs::path& folder, const std::string& id, const std::string& extra = "",
                  const std::string& main = "graphic.mjs", bool realTime = true) {
  writeFile(folder / (id + ".ograf.json"), manifest(id, extra, main, realTime));
  writeFile(folder / "graphic.mjs", "export default class extends HTMLElement {}\n");
}

const ograf::TargetSpec k1080{1920, 1080, 60.0};

const ograf::Package* findPackage(const std::vector<ograf::Source>& sources, const std::string& id) {
  for (const auto& source : sources)
    for (const auto& package : source.packages)
      if (package.graphicId == id) return &package;
  return nullptr;
}

std::map<std::string, fs::file_time_type> snapshotTree(const fs::path& root) {
  std::map<std::string, fs::file_time_type> files;
  for (const auto& entry : fs::recursive_directory_iterator(root))
    files[entry.path().lexically_relative(root).generic_string()] = fs::last_write_time(entry.path());
  return files;
}

}  // namespace

TEST(OgrafCatalog, ScansFolderRecursivelyForManifests) {
  TempDir temp;
  writePackage(temp.root / "src" / "a", "io.test.a");
  writePackage(temp.root / "src" / "deep" / "b", "io.test.b");
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error;
  const auto id = catalog.addSource(temp.root / "src", error);
  ASSERT_EQ(id, std::string("ograf-src:1")) << error;
  const auto sources = catalog.sources();
  ASSERT_EQ(sources.size(), 1u);
  EXPECT_EQ(sources[0].state, std::string("ok"));
  ASSERT_EQ(sources[0].packages.size(), 2u);
  const auto* a = findPackage(sources, "io.test.a");
  const auto* b = findPackage(sources, "io.test.b");
  ASSERT_TRUE(a && b);
  EXPECT_EQ(a->name, std::string("io.test.a name"));
  EXPECT_EQ(a->version, std::string("1"));
  EXPECT_EQ(a->revision.size(), 16u);
  EXPECT_TRUE(a->errors.empty());
  EXPECT_EQ(a->stepCount, 1);
  EXPECT_NE(a->revision, b->revision);
}

TEST(OgrafCatalog, InvalidManifestIsListedWithErrorAndNotLoadable) {
  TempDir temp;
  writeFile(temp.root / "src" / "bad" / "bad.ograf.json",
            R"({"$schema":"https://ograf.ebu.io/v1/specification/json-schemas/graphics/schema.json","id":"io.test.bad","name":"Bad","supportsRealTime":true,"supportsNonRealTime":false})");
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error;
  catalog.addSource(temp.root / "src", error);
  const auto sources = catalog.sources();
  const auto* bad = findPackage(sources, "io.test.bad");
  ASSERT_TRUE(bad != nullptr);
  ASSERT_FALSE(bad->errors.empty());
  std::string refusal;
  EXPECT_FALSE(catalog.resolveForLoad("io.test.bad", "", k1080, refusal).has_value());
  EXPECT_EQ(refusal, std::string("graphic io.test.bad failed validation: /main required"));
}

TEST(OgrafCatalog, RealTimeFalseIsRefused) {
  TempDir temp;
  writePackage(temp.root / "src" / "nrt", "io.test.nrt", "", "graphic.mjs", false);
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error, refusal;
  catalog.addSource(temp.root / "src", error);
  EXPECT_FALSE(catalog.resolveForLoad("io.test.nrt", "", k1080, refusal).has_value());
  EXPECT_EQ(refusal, std::string("graphic io.test.nrt does not support real-time rendering"));
}

TEST(OgrafCatalog, RenderRequirementFailureNamesIt) {
  TempDir temp;
  writePackage(temp.root / "src" / "4k", "io.test.4k", R"(,"renderRequirements":[{"resolution":{"width":{"min":3840}}}])");
  writePackage(temp.root / "src" / "60", "io.test.60", R"(,"renderRequirements":[{"frameRate":{"exact":60}}])");
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error, refusal;
  catalog.addSource(temp.root / "src", error);
  EXPECT_FALSE(catalog.resolveForLoad("io.test.4k", "", k1080, refusal).has_value());
  EXPECT_EQ(refusal, std::string("render requirement not met: resolution.width"));
  EXPECT_TRUE(catalog.resolveForLoad("io.test.4k", "", ograf::TargetSpec{3840, 2160, 60.0}, refusal).has_value()) << refusal;
  EXPECT_TRUE(catalog.resolveForLoad("io.test.60", "", k1080, refusal).has_value()) << refusal;
  EXPECT_FALSE(catalog.resolveForLoad("io.test.60", "", ograf::TargetSpec{1920, 1080, 50.0}, refusal).has_value());
  EXPECT_EQ(refusal, std::string("render requirement not met: frameRate"));
}

TEST(OgrafCatalog, MainOutsidePackageFolderIsRefused) {
  TempDir temp;
  writeFile(temp.root / "outside" / "x.mjs", "export default class {}\n");
  writePackage(temp.root / "src" / "up", "io.test.up", "", "../x.mjs");
  const std::string absolute = (temp.root / "outside" / "x.mjs").generic_string();
  writePackage(temp.root / "src" / "abs", "io.test.abs", "", absolute);
  bool junction = false;
#ifdef _WIN32
  fs::create_directories(temp.root / "src" / "jn");
  writeFile(temp.root / "src" / "jn" / "io.test.jn.ograf.json", manifest("io.test.jn", "", "lib/x.mjs"));
  const std::string command = "cmd /c mklink /J \"" + (temp.root / "src" / "jn" / "lib").string() + "\" \"" +
                              (temp.root / "outside").string() + "\" >nul 2>nul";
  junction = std::system(command.c_str()) == 0 && fs::exists(temp.root / "src" / "jn" / "lib" / "x.mjs");
#endif
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error, refusal;
  catalog.addSource(temp.root / "src", error);
  const auto sources = catalog.sources();
  std::vector<std::string> ids = {"io.test.up", "io.test.abs"};
  if (junction) ids.push_back("io.test.jn");
  for (const auto& id : ids) {
    const auto* package = findPackage(sources, id);
    ASSERT_TRUE(package != nullptr) << id;
    ASSERT_FALSE(package->errors.empty()) << id;
    EXPECT_EQ(package->errors.front(), std::string("main is outside the package folder")) << id;
    EXPECT_FALSE(catalog.resolveForLoad(id, "", k1080, refusal).has_value()) << id;
  }
#ifdef _WIN32
  EXPECT_TRUE(junction) << "mklink /J did not create the fixture junction";
#endif
}

TEST(OgrafCatalog, DuplicateIdIsNotLoadable) {
  TempDir temp;
  writePackage(temp.root / "one" / "p", "io.test.dup");
  writePackage(temp.root / "two" / "p", "io.test.dup", R"(,"description":"second")");
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error, refusal;
  catalog.addSource(temp.root / "one", error);
  catalog.addSource(temp.root / "two", error);
  const auto sources = catalog.sources();
  ASSERT_EQ(sources.size(), 2u);
  ASSERT_EQ(sources[0].packages.size(), 1u);
  ASSERT_EQ(sources[1].packages.size(), 1u);
  EXPECT_TRUE(sources[0].packages[0].errors.empty());
  ASSERT_FALSE(sources[1].packages[0].errors.empty());
  EXPECT_EQ(sources[1].packages[0].errors.front().rfind("duplicate graphic id io.test.dup (also in ", 0), 0u);
  const auto loaded = catalog.resolveForLoad("io.test.dup", "", k1080, refusal);
  ASSERT_TRUE(loaded.has_value()) << refusal;
  EXPECT_EQ(loaded->description, std::string(""));
}

TEST(OgrafCatalog, ChangedPackageGetsNewRevisionOldStaysLoadable) {
  TempDir temp;
  writePackage(temp.root / "src" / "p", "io.test.rev");
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error, refusal;
  catalog.addSource(temp.root / "src", error);
  const auto first = catalog.resolveForLoad("io.test.rev", "", k1080, refusal);
  ASSERT_TRUE(first.has_value()) << refusal;
  const std::string revA = first->revision;
  EXPECT_TRUE(fs::exists(temp.root / "cache" / revA / "graphic.mjs"));
  EXPECT_EQ(first->folder, temp.root / "cache" / revA);
  writeFile(temp.root / "src" / "p" / "graphic.mjs", "export default class extends HTMLElement { /* v2 */ }\n");
  catalog.rescan(1'000'000);
  const auto afterEdit = catalog.sources();
  const auto* current = findPackage(afterEdit, "io.test.rev");
  ASSERT_TRUE(current != nullptr);
  EXPECT_NE(current->revision, revA);
  const auto old = catalog.resolveForLoad("io.test.rev", revA, k1080, refusal);
  ASSERT_TRUE(old.has_value()) << refusal;
  EXPECT_EQ(old->revision, revA);
  const auto latest = catalog.resolveForLoad("io.test.rev", "", k1080, refusal);
  ASSERT_TRUE(latest.has_value()) << refusal;
  EXPECT_EQ(latest->revision, current->revision);
}

TEST(OgrafCatalog, UnreachableFolderKeepsLoadedRevisionsAndRecovers) {
  TempDir temp;
  writePackage(temp.root / "src" / "cached", "io.test.cached");
  writePackage(temp.root / "src" / "never", "io.test.never");
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error, refusal;
  catalog.addSource(temp.root / "src", error);
  const int64_t start = 5'000'000;
  catalog.rescan(start);
  ASSERT_TRUE(catalog.resolveForLoad("io.test.cached", "", k1080, refusal).has_value()) << refusal;
  fs::rename(temp.root / "src", temp.root / "away");
  catalog.rescan(start + ograf::kOgrafRescanMs);
  auto sources = catalog.sources();
  ASSERT_EQ(sources.size(), 1u);
  EXPECT_EQ(sources[0].state, std::string("unreachable"));
  EXPECT_FALSE(sources[0].error.empty());
  EXPECT_EQ(sources[0].packages.size(), 2u);
  EXPECT_TRUE(catalog.resolveForLoad("io.test.cached", "", k1080, refusal).has_value()) << refusal;
  EXPECT_FALSE(catalog.resolveForLoad("io.test.never", "", k1080, refusal).has_value());
  EXPECT_EQ(refusal, std::string("source unreachable"));
  fs::rename(temp.root / "away", temp.root / "src");
  catalog.rescan(start + 2 * ograf::kOgrafRescanMs);
  sources = catalog.sources();
  EXPECT_EQ(sources[0].state, std::string("ok"));
  EXPECT_TRUE(sources[0].error.empty());
  EXPECT_TRUE(catalog.resolveForLoad("io.test.never", "", k1080, refusal).has_value()) << refusal;
}

TEST(OgrafCatalog, RescanWaitsForItsIntervalWithoutANotification) {
  TempDir temp;
  writePackage(temp.root / "src" / "p", "io.test.wait");
  ograf::OgrafCatalog catalog(temp.root / "cache", /*watchForChanges=*/false);
  std::string error;
  catalog.addSource(temp.root / "src", error);
  catalog.rescan(1'000'000);
  writePackage(temp.root / "src" / "q", "io.test.late");
  catalog.rescan(1'000'000 + ograf::kOgrafRescanMs - 1);
  EXPECT_EQ(findPackage(catalog.sources(), "io.test.late"), nullptr);
  catalog.rescan(1'000'000 + ograf::kOgrafRescanMs);
  EXPECT_NE(findPackage(catalog.sources(), "io.test.late"), nullptr);
}

#ifdef _WIN32
TEST(OgrafCatalog, ChangeNotificationRescansBeforeTheInterval) {
  TempDir temp;
  writePackage(temp.root / "src" / "p", "io.test.notify");
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error;
  catalog.addSource(temp.root / "src", error);
  catalog.rescan(1'000'000);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));  // the watch is armed
  writePackage(temp.root / "src" / "q", "io.test.notified");
  bool seen = false;
  for (int i = 1; i <= 50 && !seen; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    catalog.rescan(1'000'000 + i);  // well inside the 10 s interval
    seen = findPackage(catalog.sources(), "io.test.notified") != nullptr;
  }
  EXPECT_TRUE(seen);
}
#endif

TEST(OgrafCatalog, OversizedPackageIsRefused) {
  TempDir temp;
  writePackage(temp.root / "src" / "many", "io.test.many");
  for (int i = 0; i < ograf::kOgrafMaxPackageFiles; ++i)
    writeFile(temp.root / "src" / "many" / "f" / (std::to_string(i) + ".txt"), "x");
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error, refusal;
  catalog.addSource(temp.root / "src", error);
  const auto listed = catalog.sources();
  const auto* many = findPackage(listed, "io.test.many");
  ASSERT_TRUE(many != nullptr);
  ASSERT_FALSE(many->errors.empty());
  EXPECT_EQ(many->errors.front(), std::string("package exceeds 64 MiB / 2048 files"));
  EXPECT_FALSE(catalog.resolveForLoad("io.test.many", "", k1080, refusal).has_value());
}

TEST(OgrafCatalog, NeverWritesTheSourceFolder) {
  TempDir temp;
  writePackage(temp.root / "src" / "p", "io.test.ro");
  const auto before = snapshotTree(temp.root / "src");
  {
    ograf::OgrafCatalog catalog(temp.root / "cache");
    std::string error, refusal;
    catalog.addSource(temp.root / "src", error);
    catalog.rescan(1'000'000);
    ASSERT_TRUE(catalog.resolveForLoad("io.test.ro", "", k1080, refusal).has_value()) << refusal;
    catalog.rescan(1'000'000 + ograf::kOgrafRescanMs);
  }
  EXPECT_TRUE(snapshotTree(temp.root / "src") == before);
}

TEST(OgrafCatalog, UnsupportedDataSchemaKeywordIsListed) {
  TempDir temp;
  writePackage(temp.root / "src" / "p", "io.test.fmt",
               R"(,"schema":{"type":"object","properties":{"mail":{"type":"string","format":"email"}}})");
  ograf::OgrafCatalog catalog(temp.root / "cache");
  std::string error;
  catalog.addSource(temp.root / "src", error);
  const auto listed = catalog.sources();
  const auto* package = findPackage(listed, "io.test.fmt");
  ASSERT_TRUE(package != nullptr);
  ASSERT_FALSE(package->errors.empty());
  EXPECT_EQ(package->errors.front(), std::string("unsupported schema keyword format"));
}

TEST(OgrafCatalog, DefaultCacheRootHonoursTheOverride) {
#ifdef _WIN32
  // Restores both variables: the test run itself isolates through them.
  const auto saved = [](const char* name) { const char* v = std::getenv(name); return std::string(v ? v : ""); };
  const std::string cache = saved("COREVIDEO_OGRAF_CACHE_DIR"), app = saved("COREVIDEO_APP_DATA_DIR");
  _putenv_s("COREVIDEO_OGRAF_CACHE_DIR", "C:/cvp-ograf-override-test");
  EXPECT_EQ(ograf::defaultOgrafCacheRoot(), fs::path("C:/cvp-ograf-override-test"));
  _putenv_s("COREVIDEO_OGRAF_CACHE_DIR", "");
  _putenv_s("COREVIDEO_APP_DATA_DIR", "C:/cvp-app-override-test");
  EXPECT_EQ(ograf::defaultOgrafCacheRoot(), fs::path("C:/cvp-app-override-test") / "ograf-cache");
  _putenv_s("COREVIDEO_OGRAF_CACHE_DIR", cache.c_str());
  _putenv_s("COREVIDEO_APP_DATA_DIR", app.c_str());
#endif
}

// OGraf lane 2 Task 7b: a revision holding MP4 media loads once its WebM copies exist.
#include "ograf/OgrafMediaTranscode.h"
#include <atomic>

TEST(OgrafCatalog, PreparingRevisionIsRefusedWithProgress) {
  TempDir temp;
  writePackage(temp.root / "src" / "m", "io.test.media");
  writeFile(temp.root / "src" / "m" / "clip.mp4", "mp4");
  std::atomic<bool> release{false};
  ograf::OgrafMediaTranscode transcode("ffmpeg.exe", [&](const fs::path&, const std::vector<std::string>& args) {
    while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::ofstream(args.back()) << "webm";
    return 0;
  });
  ograf::OgrafCatalog catalog(temp.root / "cache", false);
  catalog.setMediaTranscoder(&transcode);
  std::string error, refusal;
  catalog.addSource(temp.root / "src", error);
  EXPECT_FALSE(catalog.resolveForLoad("io.test.media", "", k1080, refusal).has_value());
  EXPECT_EQ(refusal, std::string("preparing media 0/1"));
  release = true;
  bool loaded = false;
  for (int i = 0; i < 300 && !loaded; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    loaded = catalog.resolveForLoad("io.test.media", "", k1080, refusal).has_value();
  }
  EXPECT_TRUE(loaded) << refusal;
  const auto package = catalog.resolveForLoad("io.test.media", "", k1080, refusal);
  ASSERT_TRUE(package.has_value());
  EXPECT_TRUE(fs::exists(package->folder / "clip.mp4.cvp.webm"));
  EXPECT_TRUE(fs::exists(package->folder / "clip.mp4"));
  EXPECT_FALSE(fs::exists(temp.root / "src" / "m" / "clip.mp4.cvp.webm"));  // never the source folder
}
