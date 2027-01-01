// OGraf lane 2 Task 4: the OGraf host's package scheme
// (https://ograf.corevideo.invalid/r/<revision>/<path>) maps a request only
// into that revision's cached copy. Pure path mapping, no CEF.

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "cef/OgrafSchemeMap.h"

#include <filesystem>
#include <fstream>
#include <random>

namespace {
namespace fs = std::filesystem;

struct SchemeCache {
  fs::path root;
  SchemeCache() {
    std::random_device device;
    root = fs::temp_directory_path() / ("cvp-ograf-scheme-" + std::to_string(device()));
    fs::create_directories(root / "0123456789abcdef" / "a");
    std::ofstream(root / "0123456789abcdef" / "a" / "b.mjs") << "export default class {}";
    std::ofstream(root / "0123456789abcdef" / "graphic.mjs") << "x";
    std::ofstream(root / "secret.txt") << "outside";
  }
  ~SchemeCache() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};
}  // namespace

TEST(OgrafScheme, RefusesPathsOutsideTheRevision) {
  SchemeCache cache;
  namespace bh = corevideo::browserhost;
  const auto mapped = bh::mapSchemeRequest(cache.root, "/r/0123456789abcdef/a/b.mjs");
  ASSERT_TRUE(mapped.has_value());
  EXPECT_EQ(fs::weakly_canonical(*mapped), fs::weakly_canonical(cache.root / "0123456789abcdef" / "a" / "b.mjs"));
  EXPECT_TRUE(bh::mapSchemeRequest(cache.root, "/r/0123456789abcdef/graphic.mjs?v=2#x").has_value());
  for (const char* path : {
           "/r/0123456789abcdef/../secret.txt",
           "/r/0123456789abcdef/%2e%2e/secret.txt",
           "/r/0123456789abcdef/%2E%2E/secret.txt",
           "/r/0123456789abcdef/a%2Fb.mjs",
           "/r/0123456789abcdef/a/..%5c..%5csecret.txt",
           "/r/0123456789abcdef\\..\\secret.txt",
           "/r/0123456789abcdef/C:/Windows/win.ini",
           "/r/0123456789abcdef//etc/passwd",
           "/r/0123456789abcdef/./graphic.mjs",
           "/r/0123456789abcdef/graphic.mjs%00.txt",
           "/r/0123456789abcdef/%zz",
           "/r/../secret.txt",
           "/secret.txt",
           "/r/0123456789abcdef/",
           "",
       }) {
    EXPECT_FALSE(bh::mapSchemeRequest(cache.root, path).has_value()) << path;
  }
}

TEST(OgrafScheme, UnknownRevisionIs404) {
  SchemeCache cache;
  namespace bh = corevideo::browserhost;
  EXPECT_FALSE(bh::mapSchemeRequest(cache.root, "/r/fedcba9876543210/graphic.mjs").has_value());
  EXPECT_FALSE(bh::mapSchemeRequest(cache.root, "/r/0123456789ABCDEF/graphic.mjs").has_value());
  EXPECT_FALSE(bh::mapSchemeRequest(cache.root, "/r/0123/graphic.mjs").has_value());
  EXPECT_FALSE(bh::mapSchemeRequest(cache.root, "/r/0123456789abcdef/missing.mjs").has_value());
}

TEST(OgrafScheme, MimeTypesForModulesAndMedia) {
  namespace bh = corevideo::browserhost;
  EXPECT_EQ(bh::schemeMimeType("x/graphic.mjs"), std::string("text/javascript"));
  EXPECT_EQ(bh::schemeMimeType("x/a.JS"), std::string("text/javascript"));
  EXPECT_EQ(bh::schemeMimeType("x/a.json"), std::string("application/json"));
  EXPECT_EQ(bh::schemeMimeType("x/a.webm"), std::string("video/webm"));
  EXPECT_EQ(bh::schemeMimeType("x/a.woff2"), std::string("font/woff2"));
  EXPECT_EQ(bh::schemeMimeType("x/a.unknownext"), std::string("application/octet-stream"));
}

// OGraf lane 2 Task 7b: an MP4 in a package plays from its cached WebM copy.
TEST(OgrafScheme, ServesTheWebmCopyForTheMp4PathWithItsType) {
  SchemeCache cache;
  namespace bh = corevideo::browserhost;
  const auto revision = cache.root / "0123456789abcdef";
  std::ofstream(revision / "clip.mp4") << "mp4";
  // No copy yet: the original is served (and will not play; the catalog holds the load back meanwhile).
  auto mapped = bh::mapSchemeRequest(cache.root, "/r/0123456789abcdef/clip.mp4");
  ASSERT_TRUE(mapped.has_value());
  EXPECT_EQ(mapped->filename().string(), std::string("clip.mp4"));
  std::ofstream(revision / ("clip.mp4" + std::string(bh::kOgrafMediaCopySuffix))) << "webm";
  mapped = bh::mapSchemeRequest(cache.root, "/r/0123456789abcdef/clip.mp4");
  ASSERT_TRUE(mapped.has_value());
  EXPECT_EQ(mapped->filename().string(), std::string("clip.mp4") + bh::kOgrafMediaCopySuffix);
  EXPECT_EQ(bh::schemeMimeType(mapped->generic_string()), std::string("video/webm"));
}
