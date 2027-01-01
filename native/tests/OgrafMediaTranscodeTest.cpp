// OGraf lane 2 Task 7b: WebM copies of a package's MP4 media (a fake FFmpeg runner).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "ograf/OgrafMediaTranscode.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>

namespace {
namespace fs = std::filesystem;
namespace ograf = corevideo::ograf;

struct Dir {
  fs::path root;
  Dir() {
    std::random_device device;
    root = fs::temp_directory_path() / ("cvp-ograf-tx-" + std::to_string(device()) + std::to_string(device()));
    fs::create_directories(root);
  }
  ~Dir() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

std::string read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

// The output is the argument after the last "-f webm".
fs::path outputOf(const std::vector<std::string>& args) { return fs::path(args.back()); }

bool waitFor(const std::function<bool()>& predicate) {
  for (int i = 0; i < 500; ++i) {
    if (predicate()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return predicate();
}
}  // namespace

TEST(OgrafMediaTranscode, CopiesEachMp4AndLeavesTheOriginal) {
  Dir dir;
  std::ofstream(dir.root / "a.mp4") << "mp4-a";
  std::ofstream(dir.root / "b.m4a") << "m4a-b";
  EXPECT_TRUE(ograf::isOgrafMp4Media("x/a.MP4"));
  EXPECT_TRUE(ograf::isOgrafMp4Media("b.m4a"));
  EXPECT_FALSE(ograf::isOgrafMp4Media("c.webm"));
  std::atomic<int> runs{0};
  ograf::OgrafMediaTranscode transcode("ffmpeg.exe", [&](const fs::path&, const std::vector<std::string>& args) {
    ++runs;
    std::ofstream(outputOf(args)) << "webm";
    return 0;
  });
  transcode.enqueue("0123456789abcdef", {{dir.root / "a.mp4", dir.root / "a.mp4.cvp.webm"},
                                         {dir.root / "b.m4a", dir.root / "b.m4a.cvp.webm"}});
  ASSERT_TRUE(waitFor([&] { return transcode.state("0123456789abcdef") == "ready"; }))
      << transcode.state("0123456789abcdef");
  EXPECT_EQ(runs.load(), 2);
  EXPECT_EQ(read(dir.root / "a.mp4"), std::string("mp4-a"));
  EXPECT_EQ(read(dir.root / "a.mp4.cvp.webm"), std::string("webm"));
  EXPECT_FALSE(fs::exists(dir.root / "a.mp4.cvp.webm.partial"));
  EXPECT_EQ(transcode.state("fedcba9876543210"), std::string());
}

TEST(OgrafMediaTranscode, FallsBackThroughEncoders) {
  Dir dir;
  std::ofstream(dir.root / "a.mp4") << "mp4";
  std::vector<std::string> tried;
  std::mutex mutex;
  ograf::OgrafMediaTranscode transcode("ffmpeg.exe", [&](const fs::path&, const std::vector<std::string>& args) {
    std::lock_guard lock(mutex);
    for (size_t i = 0; i + 1 < args.size(); ++i)
      if (args[i] == "-c:v") tried.push_back(args[i + 1]);
    if (tried.size() == 1) return 1;  // the first encoder exits at once
    std::ofstream(outputOf(args)) << "webm";
    return 0;
  });
  transcode.enqueue("0123456789abcdef", {{dir.root / "a.mp4", dir.root / "a.mp4.cvp.webm"}});
  ASSERT_TRUE(waitFor([&] { return transcode.state("0123456789abcdef") == "ready"; }));
  std::lock_guard lock(mutex);
  ASSERT_EQ(tried.size(), 2u);
  EXPECT_EQ(tried[0], std::string("av1_nvenc"));
  EXPECT_NE(tried[1], tried[0]);
}

TEST(OgrafMediaTranscode, EveryEncoderFailingIsMediaFailedAndProgressIsReported) {
  Dir dir;
  std::ofstream(dir.root / "a.mp4") << "mp4";
  std::atomic<bool> release{false};
  ograf::OgrafMediaTranscode transcode("ffmpeg.exe", [&](const fs::path&, const std::vector<std::string>&) {
    while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return 1;
  });
  transcode.enqueue("0123456789abcdef", {{dir.root / "a.mp4", dir.root / "a.mp4.cvp.webm"}});
  EXPECT_EQ(transcode.state("0123456789abcdef"), std::string("preparing media 0/1"));
  release = true;
  ASSERT_TRUE(waitFor([&] { return transcode.state("0123456789abcdef").rfind("media failed: ", 0) == 0; }))
      << transcode.state("0123456789abcdef");
  EXPECT_FALSE(fs::exists(dir.root / "a.mp4.cvp.webm"));
}
