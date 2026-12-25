#include "modules/MediaAudioProxyCache.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

// #1577. The audio proxy cache: one conversion per clip, reused across
// sessions, redone when the clip changes, and never on the caller's thread.
namespace {
using corevideo::modules::MediaAudioProxyCache;
using corevideo::modules::MediaAudioProxyConversion;
using corevideo::modules::MediaAudioProxyState;

struct TempFolder {
  std::filesystem::path path;
  TempFolder() {
    path = std::filesystem::temp_directory_path() /
           ("corevideo-audio-proxy-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(path);
  }
  ~TempFolder() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }
};

std::string utf8(const std::filesystem::path& path) {
  const auto text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

void writeFile(const std::filesystem::path& path, const std::string& bytes) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << bytes;
}

// A converter that writes a fake WAV body (the cache only checks for a
// non-trivial file) and counts its calls.
MediaAudioProxyCache::Converter fakeConverter(std::atomic<int>& calls,
                                              MediaAudioProxyConversion::Outcome outcome =
                                                  MediaAudioProxyConversion::Outcome::Converted) {
  return [&calls, outcome](const std::string&, const std::filesystem::path& destination, const std::atomic<bool>&) {
    ++calls;
    MediaAudioProxyConversion result;
    result.outcome = outcome;
    if (outcome == MediaAudioProxyConversion::Outcome::Converted) writeFile(destination, std::string(128, 'w'));
    if (outcome == MediaAudioProxyConversion::Outcome::Failed) result.error = "fake failure";
    return result;
  };
}
}  // namespace

TEST(MediaAudioProxyCache, ConvertsOnceAndReusesTheFinishedWavAcrossSessions) {
  TempFolder folder;
  const auto clip = folder.path / "clip.mp4";
  writeFile(clip, "not really a clip");
  const auto cacheDir = folder.path / "cache";
  std::atomic<int> calls{0};
  std::filesystem::path proxy;
  {
    MediaAudioProxyCache cache(fakeConverter(calls));
    const auto first = cache.request(utf8(clip), cacheDir);
    EXPECT_EQ(first.state, MediaAudioProxyState::Converting) << "a new clip must convert";
    EXPECT_FALSE(first.proxyPath.empty());
    proxy = first.proxyPath;
    EXPECT_TRUE(cache.waitIdle(std::chrono::seconds(5)));
    EXPECT_EQ(cache.status(proxy).state, MediaAudioProxyState::Ready);
    EXPECT_TRUE(std::filesystem::is_regular_file(proxy));
    std::filesystem::path temporary = proxy;
    temporary += ".tmp";
    EXPECT_FALSE(std::filesystem::exists(temporary)) << "the temporary file was not renamed into place";
    // The same session asks again: answered from memory.
    EXPECT_EQ(cache.request(utf8(clip), cacheDir).state, MediaAudioProxyState::Ready);
    EXPECT_EQ(cache.conversionsStarted(), 1u);
  }
  // A new session (a new cache object, the app restarted) finds the file.
  MediaAudioProxyCache next(fakeConverter(calls));
  const auto again = next.request(utf8(clip), cacheDir);
  EXPECT_EQ(again.state, MediaAudioProxyState::Ready) << "a finished proxy was not reused";
  EXPECT_EQ(again.proxyPath, proxy);
  EXPECT_EQ(next.conversionsStarted(), 0u);
  EXPECT_EQ(calls.load(), 1) << "the clip was converted twice";
}

TEST(MediaAudioProxyCache, AChangedClipIsConvertedAgain) {
  TempFolder folder;
  const auto clip = folder.path / "clip.mp4";
  writeFile(clip, "version one");
  const auto cacheDir = folder.path / "cache";
  std::atomic<int> calls{0};
  MediaAudioProxyCache cache(fakeConverter(calls));
  const auto first = cache.request(utf8(clip), cacheDir);
  EXPECT_TRUE(cache.waitIdle(std::chrono::seconds(5)));
  // Same size, new last-write time: a new key.
  writeFile(clip, "version two");
  std::filesystem::last_write_time(clip, std::filesystem::last_write_time(clip) + std::chrono::seconds(5));
  const auto second = cache.request(utf8(clip), cacheDir);
  EXPECT_NE(second.proxyPath, first.proxyPath) << "the key ignored the last-write time";
  EXPECT_EQ(second.state, MediaAudioProxyState::Converting);
  EXPECT_TRUE(cache.waitIdle(std::chrono::seconds(5)));
  // New size: a new key too.
  writeFile(clip, "version three, longer");
  const auto third = cache.request(utf8(clip), cacheDir);
  EXPECT_NE(third.proxyPath, second.proxyPath) << "the key ignored the size";
  EXPECT_TRUE(cache.waitIdle(std::chrono::seconds(5)));
  EXPECT_EQ(calls.load(), 3);
  EXPECT_EQ(MediaAudioProxyCache::proxyFileName("C:\\Media\\A.mp4", 10, 20),
            MediaAudioProxyCache::proxyFileName("c:/media/a.mp4", 10, 20))
      << "two spellings of one file gave two keys";
}

TEST(MediaAudioProxyCache, NoAudioFailureAndAMissingClipAreReportedNotRetriedInAPoll) {
  TempFolder folder;
  const auto clip = folder.path / "clip.mov";
  writeFile(clip, "x");
  std::atomic<int> calls{0};
  {
    MediaAudioProxyCache cache(fakeConverter(calls, MediaAudioProxyConversion::Outcome::NoAudio));
    const auto proxy = cache.request(utf8(clip), folder.path / "a").proxyPath;
    EXPECT_TRUE(cache.waitIdle(std::chrono::seconds(5)));
    EXPECT_EQ(cache.status(proxy).state, MediaAudioProxyState::NoAudio);
    EXPECT_FALSE(std::filesystem::exists(proxy));
  }
  {
    MediaAudioProxyCache cache(fakeConverter(calls, MediaAudioProxyConversion::Outcome::Failed));
    const auto proxy = cache.request(utf8(clip), folder.path / "b").proxyPath;
    EXPECT_TRUE(cache.waitIdle(std::chrono::seconds(5)));
    const auto failed = cache.status(proxy);
    EXPECT_EQ(failed.state, MediaAudioProxyState::Failed);
    EXPECT_EQ(failed.error, "fake failure");
    // Polling status never converts; a new request (a new cue) tries again.
    for (int i = 0; i < 5; ++i) (void)cache.status(proxy);
    EXPECT_EQ(cache.conversionsStarted(), 1u);
    (void)cache.request(utf8(clip), folder.path / "b");
    EXPECT_TRUE(cache.waitIdle(std::chrono::seconds(5)));
    EXPECT_EQ(cache.conversionsStarted(), 2u);
  }
  MediaAudioProxyCache cache(fakeConverter(calls));
  const auto missing = cache.request(utf8(folder.path / "gone.mp4"), folder.path / "c");
  EXPECT_EQ(missing.state, MediaAudioProxyState::Failed);
  EXPECT_TRUE(missing.proxyPath.empty());
  EXPECT_FALSE(missing.error.empty());
  EXPECT_EQ(cache.conversionsStarted(), 0u) << "a missing clip must not start a conversion";
}

TEST(MediaAudioProxyCache, TheCacheFolderIsBounded) {
  TempFolder folder;
  const auto cacheDir = folder.path / "cache";
  std::atomic<int> calls{0};
  // Each fake proxy is 128 bytes; allow two.
  MediaAudioProxyCache cache(fakeConverter(calls), 300);
  std::filesystem::path firstProxy;
  for (int i = 0; i < 4; ++i) {
    const auto clip = folder.path / ("clip" + std::to_string(i) + ".mp4");
    writeFile(clip, "clip " + std::to_string(i));
    const auto proxy = cache.request(utf8(clip), cacheDir).proxyPath;
    if (i == 0) firstProxy = proxy;
    EXPECT_TRUE(cache.waitIdle(std::chrono::seconds(5)));
    // Distinct last-write order for the eviction sort.
    std::filesystem::last_write_time(proxy, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(i));
  }
  std::uintmax_t total = 0;
  for (const auto& entry : std::filesystem::directory_iterator(cacheDir)) total += entry.file_size();
  EXPECT_LE(total, 300u) << "the cache grew past its limit";
  EXPECT_FALSE(std::filesystem::exists(firstProxy)) << "the oldest proxy was not the one evicted";
}
