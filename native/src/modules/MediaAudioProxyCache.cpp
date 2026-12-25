#include "modules/MediaAudioProxyCache.h"

#include "core/BoundedAsyncLog.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <system_error>
#include <vector>

namespace corevideo::modules {

std::filesystem::path utf8MediaPath(const std::string& utf8) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

namespace {

std::string pathForLog(const std::filesystem::path& path) {
  const auto text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

std::uint64_t fnv1a(std::uint64_t hash, const void* data, std::size_t size) {
  const auto* bytes = static_cast<const unsigned char*>(data);
  for (std::size_t i = 0; i < size; ++i) {
    hash ^= bytes[i];
    hash *= 1099511628211ull;
  }
  return hash;
}

}  // namespace

std::string MediaAudioProxyCache::proxyFileName(const std::string& sourceUtf8, std::uintmax_t size,
                                                std::int64_t lastWriteTicks) {
  // Windows paths are case-insensitive: one file, one key, whatever its spelling.
  std::string normalized = sourceUtf8;
  std::replace(normalized.begin(), normalized.end(), '\\', '/');
  std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::uint64_t hash = 14695981039346656037ull;
  hash = fnv1a(hash, normalized.data(), normalized.size());
  const std::uint64_t size64 = size;
  hash = fnv1a(hash, &size64, sizeof(size64));
  hash = fnv1a(hash, &lastWriteTicks, sizeof(lastWriteTicks));
  char name[32]{};
  std::snprintf(name, sizeof(name), "%016llx.wav", static_cast<unsigned long long>(hash));
  return name;
}

MediaAudioProxyCache::MediaAudioProxyCache(Converter converter, std::uintmax_t maxCacheBytes)
    : converter_(std::move(converter)), maxCacheBytes_(maxCacheBytes) {}

MediaAudioProxyCache::~MediaAudioProxyCache() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
    queue_.clear();
  }
  cancelled_.store(true);
  changed_.notify_all();
  if (worker_.joinable()) worker_.join();
}

MediaAudioProxyResult MediaAudioProxyCache::request(const std::string& sourceUtf8,
                                                    const std::filesystem::path& cacheDirectory) {
  MediaAudioProxyResult result;
  if (cacheDirectory.empty()) {
    result.error = "no media cache folder";
    return result;
  }
  const auto source = utf8MediaPath(sourceUtf8);
  std::error_code error;
  const auto size = std::filesystem::file_size(source, error);
  if (error) {
    result.error = "the clip could not be read (" + error.message() + ")";
    return result;
  }
  const auto written = std::filesystem::last_write_time(source, error);
  if (error) {
    result.error = "the clip could not be read (" + error.message() + ")";
    return result;
  }
  const auto ticks = static_cast<std::int64_t>(written.time_since_epoch().count());
  result.proxyPath = cacheDirectory / proxyFileName(sourceUtf8, size, ticks);

  std::unique_lock<std::mutex> lock(mutex_);
  if (const auto found = entries_.find(result.proxyPath);
      found != entries_.end() && found->second.state != MediaAudioProxyState::Failed) {
    return found->second;
  }
  if (std::filesystem::is_regular_file(result.proxyPath, error)) {
    // Finished in this or an earlier session. Touch it: eviction is oldest first.
    std::filesystem::last_write_time(result.proxyPath, std::filesystem::file_time_type::clock::now(), error);
    result.state = MediaAudioProxyState::Ready;
    entries_[result.proxyPath] = result;
    return result;
  }
  if (stopping_) {
    result.error = "the media cache is stopping";
    return result;
  }
  result.state = MediaAudioProxyState::Converting;
  entries_[result.proxyPath] = result;
  queue_.push_back({sourceUtf8, result.proxyPath});
  if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
  lock.unlock();
  changed_.notify_all();
  return result;
}

MediaAudioProxyResult MediaAudioProxyCache::status(const std::filesystem::path& proxyPath) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = entries_.find(proxyPath);
  if (found != entries_.end()) return found->second;
  MediaAudioProxyResult missing;
  missing.proxyPath = proxyPath;
  missing.error = "not requested";
  return missing;
}

bool MediaAudioProxyCache::waitIdle(std::chrono::milliseconds timeout) const {
  std::unique_lock<std::mutex> lock(mutex_);
  return changed_.wait_for(lock, timeout, [this] { return queue_.empty() && !busy_; });
}

void MediaAudioProxyCache::run() {
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      changed_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
      if (stopping_) return;
      job = std::move(queue_.front());
      queue_.pop_front();
      busy_ = true;
    }
    MediaAudioProxyResult outcome;
    outcome.proxyPath = job.proxy;
    std::error_code error;
    std::filesystem::create_directories(job.proxy.parent_path(), error);
    auto temporary = job.proxy;
    temporary += ".tmp";
    std::filesystem::remove(temporary, error);
    conversionsStarted_.fetch_add(1);
    const auto started = std::chrono::steady_clock::now();
    ::corevideo::core::nativeLogf("[media-audio] converting audio of %s -> %s\n", job.source.c_str(),
                                  pathForLog(job.proxy).c_str());
    const auto conversion = converter_ ? converter_(job.source, temporary, cancelled_)
                                       : MediaAudioProxyConversion{MediaAudioProxyConversion::Outcome::Failed,
                                                                   "no converter"};
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    if (conversion.outcome == MediaAudioProxyConversion::Outcome::Converted) {
      const auto bytes = std::filesystem::file_size(temporary, error);
      if (!error && bytes > 44) {
        std::filesystem::rename(temporary, job.proxy, error);  // replaces: atomic on one volume
      }
      if (!error && bytes > 44) {
        outcome.state = MediaAudioProxyState::Ready;
        ::corevideo::core::nativeLogf("[media-audio] converted %s in %lld ms (%llu bytes)\n", job.source.c_str(),
                                      static_cast<long long>(elapsedMs), static_cast<unsigned long long>(bytes));
      } else {
        outcome.state = MediaAudioProxyState::Failed;
        outcome.error = error ? "the converted audio could not be stored (" + error.message() + ")"
                              : "the converter wrote no audio";
      }
    } else if (conversion.outcome == MediaAudioProxyConversion::Outcome::NoAudio) {
      outcome.state = MediaAudioProxyState::NoAudio;
      ::corevideo::core::nativeLogf("[media-audio] %s has no audio track\n", job.source.c_str());
    } else {
      outcome.state = MediaAudioProxyState::Failed;
      outcome.error = conversion.error.empty() ? "conversion failed" : conversion.error;
    }
    if (outcome.state != MediaAudioProxyState::Ready) std::filesystem::remove(temporary, error);
    if (outcome.state == MediaAudioProxyState::Failed) {
      ::corevideo::core::nativeLogf("[media-audio] AUDIO UNAVAILABLE for %s after %lld ms: %s\n", job.source.c_str(),
                                    static_cast<long long>(elapsedMs), outcome.error.c_str());
    }
    if (outcome.state == MediaAudioProxyState::Ready) evict(job.proxy.parent_path(), job.proxy);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      entries_[job.proxy] = outcome;
      busy_ = false;
    }
    changed_.notify_all();
  }
}

// Bounded: oldest proxies (by last use) go first once the folder passes the
// limit. A proxy open in a reader cannot be deleted on Windows and is skipped.
void MediaAudioProxyCache::evict(const std::filesystem::path& directory, const std::filesystem::path& keep) {
  struct File {
    std::filesystem::path path;
    std::uintmax_t size;
    std::filesystem::file_time_type written;
  };
  std::vector<File> files;
  std::uintmax_t total = 0;
  std::error_code error;
  for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
    if (it->path().extension() != ".wav") continue;
    std::error_code itemError;
    const auto size = it->file_size(itemError);
    if (itemError) continue;
    const auto written = it->last_write_time(itemError);
    if (itemError) continue;
    files.push_back({it->path(), size, written});
    total += size;
  }
  if (total <= maxCacheBytes_) return;
  std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.written < b.written; });
  for (const auto& file : files) {
    if (total <= maxCacheBytes_) break;
    if (file.path == keep) continue;
    std::error_code removeError;
    if (std::filesystem::remove(file.path, removeError)) {
      total -= file.size;
      std::lock_guard<std::mutex> lock(mutex_);
      entries_.erase(file.path);
    }
  }
}

namespace {
// The wide environment on Windows: a profile folder with a non-ASCII user name
// is not representable in the narrow (ANSI) environment.
std::filesystem::path environmentPath(const char* name) {
#ifdef _WIN32
  const std::wstring wide(name, name + std::char_traits<char>::length(name));
  const wchar_t* value = _wgetenv(wide.c_str());
  return value && *value ? std::filesystem::path(value) : std::filesystem::path{};
#else
  const char* value = std::getenv(name);
  return value && *value ? utf8MediaPath(value) : std::filesystem::path{};
#endif
}
}  // namespace

std::filesystem::path mediaAudioProxyDirectory() {
  if (auto value = environmentPath("COREVIDEO_MEDIA_CACHE_DIR"); !value.empty()) return value / "audio";
  if (auto value = environmentPath("COREVIDEO_APP_DATA_DIR"); !value.empty()) return value / "media-cache" / "audio";
  if (auto value = environmentPath("LOCALAPPDATA"); !value.empty()) {
    return value / "CoreVideoPro" / "media-cache" / "audio";
  }
  return {};
}

}  // namespace corevideo::modules
