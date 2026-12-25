#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

// #1577 (and #1407). Media Foundation plays most clips' audio, but refuses some
// it can parse: float PCM in MP4 (OBS recordings), and any codec without an MF
// decoder. The video still plays (MF or the FFmpeg video fallback), so the clip
// went on air SILENT and the operator saw only a flat meter.
//
// The fix keeps the one audio path. The clip's first audio track is converted
// ONCE, off the media worker, into a 48 kHz float WAV (its own channel layout), and the Media
// Foundation reader plays that file: priming (#1322), loops, pause, resume and
// seek all stay the code they were. The WAV is cached across sessions, keyed by
// the clip's path, size and last-write time, so a changed file is converted
// again and an unchanged one never is.
//
// This class is the cache and its one background worker. It is portable (the
// converter is injected: FFmpeg on Windows, a fake in tests) and does no I/O on
// the caller's thread beyond a stat of the source and an exists() of the WAV.
namespace corevideo::modules {

enum class MediaAudioProxyState { Converting, Ready, NoAudio, Failed };

struct MediaAudioProxyResult {
  MediaAudioProxyState state = MediaAudioProxyState::Failed;
  // The WAV this source converts to. Set whenever the source could be stat'ed;
  // it is the handle the caller polls with status().
  std::filesystem::path proxyPath;
  std::string error;  // Failed only
};

struct MediaAudioProxyConversion {
  enum class Outcome { Converted, NoAudio, Failed };
  Outcome outcome = Outcome::Failed;
  std::string error;
};

class MediaAudioProxyCache {
 public:
  // Writes `source`'s first audio track as a WAV to `destination` (a temporary
  // name; the cache renames it into place). Runs on the cache's worker thread.
  // Should return early once `cancelled` is set.
  using Converter = std::function<MediaAudioProxyConversion(
      const std::string& sourceUtf8, const std::filesystem::path& destination, const std::atomic<bool>& cancelled)>;

  explicit MediaAudioProxyCache(Converter converter, std::uintmax_t maxCacheBytes = kDefaultMaxCacheBytes);
  ~MediaAudioProxyCache();
  MediaAudioProxyCache(const MediaAudioProxyCache&) = delete;
  MediaAudioProxyCache& operator=(const MediaAudioProxyCache&) = delete;

  // The WAV for this source as it is NOW, in `cacheDirectory`. Ready when a
  // finished WAV is on disk (from this session or an earlier one); otherwise
  // queues one conversion and says Converting. A source whose last conversion
  // failed is tried again. Never blocks on a conversion.
  MediaAudioProxyResult request(const std::string& sourceUtf8, const std::filesystem::path& cacheDirectory);
  // The current state of a request()ed proxy. A lookup, no I/O.
  MediaAudioProxyResult status(const std::filesystem::path& proxyPath) const;

  // The cache file name for a source of this size and last-write time.
  static std::string proxyFileName(const std::string& sourceUtf8, std::uintmax_t size, std::int64_t lastWriteTicks);

  // Test seams.
  std::uint64_t conversionsStarted() const { return conversionsStarted_.load(); }
  bool waitIdle(std::chrono::milliseconds timeout) const;

  static constexpr std::uintmax_t kDefaultMaxCacheBytes = 4ull * 1024 * 1024 * 1024;

 private:
  struct Job {
    std::string source;
    std::filesystem::path proxy;
  };
  void run();
  void evict(const std::filesystem::path& directory, const std::filesystem::path& keep);

  Converter converter_;
  std::uintmax_t maxCacheBytes_;
  mutable std::mutex mutex_;
  mutable std::condition_variable changed_;
  std::map<std::filesystem::path, MediaAudioProxyResult> entries_;
  std::deque<Job> queue_;
  bool busy_ = false;
  bool stopping_ = false;
  std::atomic<bool> cancelled_{false};
  std::atomic<std::uint64_t> conversionsStarted_{0};
  std::thread worker_;
};

// Where proxies live: COREVIDEO_MEDIA_CACHE_DIR/audio, else
// COREVIDEO_APP_DATA_DIR/media-cache/audio, else
// %LOCALAPPDATA%/CoreVideoPro/media-cache/audio. Empty when none resolves.
std::filesystem::path mediaAudioProxyDirectory();

std::filesystem::path utf8MediaPath(const std::string& utf8);

}  // namespace corevideo::modules
