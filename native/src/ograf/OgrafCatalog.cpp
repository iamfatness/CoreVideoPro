#include "ograf/OgrafCatalog.h"

#include "modules/Sha256.h"
#include "ograf/OgrafMediaTranscode.h"
#include "ograf/OgrafSchema.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <thread>
#include <unordered_map>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef COREVIDEO_CEF_VERSION_STRING
#define COREVIDEO_CEF_VERSION_STRING "0"
#endif

namespace corevideo::ograf {
namespace fs = std::filesystem;

namespace {

constexpr const char* kRevisionMetaFile = "_cvp-revision.json";
constexpr uintmax_t kMaxManifestBytes = 1u << 20;

std::string toUtf8(const fs::path& path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

fs::path fromUtf8(const std::string& text) {
  return fs::path(std::u8string(text.begin(), text.end()));
}

fs::path environmentPath(const char* name) {
#ifdef _WIN32
  const std::wstring wide(name, name + std::char_traits<char>::length(name));
  const wchar_t* value = _wgetenv(wide.c_str());
  return value && *value ? fs::path(value) : fs::path{};
#else
  const char* value = std::getenv(name);
  return value && *value ? fromUtf8(value) : fs::path{};
#endif
}

bool isReparsePoint(const fs::path& path) {
#ifdef _WIN32
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
  std::error_code ec;
  return fs::is_symlink(fs::symlink_status(path, ec));
#endif
}

bool endsWithManifestSuffix(const fs::path& path) {
  std::string name = toUtf8(path.filename());
  std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  constexpr std::string_view suffix = ".ograf.json";
  return name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string hex(const std::array<uint8_t, 32>& digest) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (const uint8_t byte : digest) {
    out += digits[byte >> 4];
    out += digits[byte & 15];
  }
  return out;
}

bool readFile(const fs::path& path, std::string& out, uintmax_t limit) {
  std::error_code ec;
  const auto size = fs::file_size(path, ec);
  if (ec || size > limit) return false;
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream buffer;
  buffer << in.rdbuf();
  out = buffer.str();
  return static_cast<bool>(in) || in.eof();
}

bool isRevisionKey(const std::string& revision) {
  return revision.size() == 16 &&
         std::all_of(revision.begin(), revision.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

struct TreeFile {
  std::string relative;  // generic, UTF-8
  fs::path path;
  uintmax_t size = 0;
  fs::file_time_type modified{};
};

// Every regular file under `root`, not entering or serving reparse points. False
// when the walk failed (offline share); `error` carries the OS message.
bool listTree(const fs::path& root, std::vector<TreeFile>& files, std::string& error, size_t fileLimit) {
  std::error_code ec;
  fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
  if (ec) {
    error = ec.message();
    return false;
  }
  for (const fs::recursive_directory_iterator end; it != end; it.increment(ec)) {
    if (ec) {
      error = ec.message();
      return false;
    }
    const auto& entry = *it;
    if (isReparsePoint(entry.path())) {
      if (entry.is_directory(ec)) it.disable_recursion_pending();
      continue;
    }
    if (!entry.is_regular_file(ec)) continue;
    TreeFile file;
    file.path = entry.path();
    file.relative = toUtf8(entry.path().lexically_relative(root).generic_u8string());
    file.size = entry.file_size(ec);
    file.modified = entry.last_write_time(ec);
    files.push_back(std::move(file));
    if (files.size() > fileLimit) return true;  // the caller refuses the package
  }
  if (ec) {
    error = ec.message();
    return false;
  }
  std::sort(files.begin(), files.end(), [](const TreeFile& a, const TreeFile& b) { return a.relative < b.relative; });
  return true;
}

struct HashCacheEntry {
  uintmax_t size = 0;
  fs::file_time_type modified{};
  std::string hash;
};
using HashCache = std::unordered_map<std::string, HashCacheEntry>;

// The revision: sha256 over "<relative>\n<file sha256>\n" for every file, first 16 hex.
// Empty when a file could not be read.
std::string treeRevision(const std::vector<TreeFile>& files, HashCache* cache) {
  std::string combined;
  for (const auto& file : files) {
    std::string hash;
    const std::string key = toUtf8(file.path);
    if (cache) {
      if (const auto it = cache->find(key);
          it != cache->end() && it->second.size == file.size && it->second.modified == file.modified)
        hash = it->second.hash;
    }
    if (hash.empty()) {
      std::string bytes;
      if (!readFile(file.path, bytes, kOgrafMaxPackageBytes)) return {};
      hash = hex(modules::hashing::sha256(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
      if (cache) (*cache)[key] = HashCacheEntry{file.size, file.modified, hash};
    }
    combined += file.relative + "\n" + hash + "\n";
  }
  return hex(modules::hashing::sha256(reinterpret_cast<const uint8_t*>(combined.data()), combined.size())).substr(0, 16);
}

bool isUnder(const fs::path& child, const fs::path& parent) {
  const auto relative = child.lexically_relative(parent);
  return !relative.empty() && *relative.begin() != "..";
}

// "" when `main` is a file inside `folder`, reached without a reparse point.
std::string mainError(const fs::path& folder, const std::string& main) {
  const std::string outside = "main is outside the package folder";
  const fs::path relative = fromUtf8(main);
  if (main.empty() || relative.is_absolute() || relative.has_root_name() || relative.has_root_directory()) return outside;
  const fs::path base = folder.lexically_normal();
  const fs::path target = (base / relative).lexically_normal();
  if (!isUnder(target, base)) return outside;
  fs::path walk = base;
  for (const auto& part : target.lexically_relative(base)) {
    walk /= part;
    if (isReparsePoint(walk)) return outside;
  }
  std::error_code ec;
  const fs::path canonicalBase = fs::weakly_canonical(base, ec);
  const fs::path canonicalTarget = fs::weakly_canonical(target, ec);
  if (!ec && !isUnder(canonicalTarget, canonicalBase)) return outside;
  if (!fs::is_regular_file(target, ec)) return "main not found: " + main;
  return {};
}

void fillFromManifest(Package& package) {
  const auto& manifest = package.manifest;
  if (!manifest.isObject()) return;
  if (const auto id = manifest.getString("id"); !id.empty()) package.graphicId = id;
  package.name = manifest.getString("name");
  package.version = manifest.getString("version");
  package.description = manifest.getString("description");
  if (const auto* steps = manifest.get("stepCount"); steps && steps->isNumber())
    package.stepCount = static_cast<int>(steps->asNumber());
}

Package readPackage(const fs::path& manifestPath, HashCache& cache) {
  Package package;
  package.manifestPath = manifestPath;
  package.folder = manifestPath.parent_path();
  package.graphicId = toUtf8(manifestPath.generic_u8string());
  std::string text;
  if (!readFile(manifestPath, text, kMaxManifestBytes)) {
    package.errors.push_back("manifest could not be read");
    return package;
  }
  std::string parseError;
  auto parsed = rpc::Json::parse(text, &parseError);
  if (!parsed) {
    package.errors.push_back("manifest is not valid JSON: " + parseError);
    return package;
  }
  package.manifest = std::move(*parsed);
  fillFromManifest(package);
  if (auto error = SchemaSet::vendored().validate(package.manifest, kManifestSchemaId)) {
    package.errors.push_back(error->path.empty() ? error->message : error->path + " " + error->message);
  }
  if (const auto* main = package.manifest.get("main"); main && main->isString()) {
    if (auto error = mainError(package.folder, main->asString()); !error.empty()) package.errors.push_back(error);
  }
  if (const auto* schema = package.manifest.get("schema")) {
    if (auto keyword = firstUnsupportedKeyword(*schema)) package.errors.push_back("unsupported schema keyword " + *keyword);
  }
  std::vector<TreeFile> files;
  std::string walkError;
  if (!listTree(package.folder, files, walkError, static_cast<size_t>(kOgrafMaxPackageFiles))) {
    package.errors.push_back("package folder could not be read: " + walkError);
    return package;
  }
  uintmax_t bytes = 0;
  for (const auto& file : files) bytes += file.size;
  if (files.size() > static_cast<size_t>(kOgrafMaxPackageFiles) || bytes > kOgrafMaxPackageBytes) {
    package.errors.insert(package.errors.begin(), "package exceeds 64 MiB / 2048 files");
    return package;
  }
  package.revision = treeRevision(files, &cache);
  if (package.revision.empty()) package.errors.push_back("package files could not be read");
  return package;
}

class FolderSource final : public IOgrafPackageSource {
 public:
  explicit FolderSource(fs::path folder) : folder_(std::move(folder)) {}
  std::string describe() const override { return toUtf8(folder_); }
  bool scan(std::vector<Package>& out, std::string& error) override {
    std::error_code ec;
    if (!fs::is_directory(folder_, ec)) {
      error = ec ? ec.message() : "folder not found";
      return false;
    }
    std::vector<fs::path> manifests;
    fs::recursive_directory_iterator it(folder_, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
      error = ec.message();
      return false;
    }
    for (const fs::recursive_directory_iterator end; it != end; it.increment(ec)) {
      if (ec) break;
      const auto& entry = *it;
      if (isReparsePoint(entry.path())) {
        if (entry.is_directory(ec)) it.disable_recursion_pending();
        continue;
      }
      if (entry.is_regular_file(ec) && endsWithManifestSuffix(entry.path())) manifests.push_back(entry.path());
    }
    if (ec) {
      error = ec.message();
      return false;
    }
    std::sort(manifests.begin(), manifests.end());
    out.clear();
    for (const auto& manifest : manifests) out.push_back(readPackage(manifest, cache_));
    return true;
  }

 private:
  fs::path folder_;
  HashCache cache_;
};

bool meetsNumber(const rpc::Json* constraint, double value) {
  if (!constraint || !constraint->isObject()) return true;
  if (const auto* exact = constraint->get("exact"); exact && exact->isNumber() && std::abs(exact->asNumber() - value) > 0.01)
    return false;
  if (const auto* min = constraint->get("min"); min && min->isNumber() && value < min->asNumber() - 0.01) return false;
  if (const auto* max = constraint->get("max"); max && max->isNumber() && value > max->asNumber() + 0.01) return false;
  return true;
}

int cefMajorVersion() { return std::atoi(COREVIDEO_CEF_VERSION_STRING); }

std::string unmetRequirement(const rpc::Json& requirement, const TargetSpec& target) {
  if (!requirement.isObject()) return {};
  if (const auto* resolution = requirement.get("resolution"); resolution && resolution->isObject()) {
    if (!meetsNumber(resolution->get("width"), target.width)) return "resolution.width";
    if (!meetsNumber(resolution->get("height"), target.height)) return "resolution.height";
  }
  if (!meetsNumber(requirement.get("frameRate"), target.fps)) return "frameRate";
  // Graphics may fetch fonts and data (spec §8.1): the renderer has network access.
  if (const auto* internet = requirement.get("accessToPublicInternet"); internet && internet->isObject()) {
    if (const auto* exact = internet->get("exact"); exact && exact->isBool() && !exact->asBool()) return "accessToPublicInternet";
  }
  if (const auto* engines = requirement.get("engine"); engines && engines->isArray() && !engines->asArray().empty()) {
    bool met = false;
    for (const auto& engine : engines->asArray()) {
      std::string type = engine.getString("type");
      std::transform(type.begin(), type.end(), type.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      const auto* version = engine.get("version");
      const int min = version ? std::atoi(version->getString("min").c_str()) : 0;
      if ((type == "cef" || type == "chromium") && min <= cefMajorVersion()) met = true;
    }
    if (!met) return "engine";
  }
  return {};
}

std::string randomSuffix() {
  std::random_device device;
  std::ostringstream out;
  out << std::hex << device() << device();
  return out.str();
}

}  // namespace

std::string unmetRenderRequirement(const rpc::Json& manifest, const TargetSpec& target) {
  const auto* requirements = manifest.get("renderRequirements");
  if (!requirements || !requirements->isArray() || requirements->asArray().empty()) return {};
  std::string first;
  for (const auto& requirement : requirements->asArray()) {
    auto unmet = unmetRequirement(requirement, target);
    if (unmet.empty()) return {};
    if (first.empty()) first = std::move(unmet);
  }
  return first;
}

fs::path defaultOgrafCacheRoot() {
  if (auto value = environmentPath("COREVIDEO_OGRAF_CACHE_DIR"); !value.empty()) return value;
  if (auto value = environmentPath("COREVIDEO_APP_DATA_DIR"); !value.empty()) return value / "ograf-cache";
  if (auto value = environmentPath("LOCALAPPDATA"); !value.empty()) return value / "CoreVideoPro" / "ograf-cache";
  return fs::temp_directory_path() / "CoreVideoPro-ograf-cache";
}

std::unique_ptr<IOgrafPackageSource> makeFolderSource(const fs::path& folder) {
  return std::make_unique<FolderSource>(folder);
}

// A change notification on the folder tree (Windows). It only sets `dirty`; the
// rescan runs on the supervisor thread. A folder that cannot be opened (offline)
// is retried every 2 s; the 10 s rescan covers the gap.
class FolderWatcher {
 public:
  explicit FolderWatcher(fs::path folder) : folder_(std::move(folder)) {
#ifdef _WIN32
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stop_) thread_ = std::thread([this] { run(); });
#endif
  }
  ~FolderWatcher() {
#ifdef _WIN32
    if (stop_) SetEvent(stop_);
    if (thread_.joinable()) thread_.join();
    if (stop_) CloseHandle(stop_);
#endif
  }
  bool takeDirty() { return dirty_.exchange(false); }

 private:
#ifdef _WIN32
  void run() {
    while (WaitForSingleObject(stop_, 0) == WAIT_TIMEOUT) {
      HANDLE directory = CreateFileW(folder_.c_str(), FILE_LIST_DIRECTORY,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
      if (directory == INVALID_HANDLE_VALUE) {
        if (WaitForSingleObject(stop_, 2000) != WAIT_TIMEOUT) return;
        continue;
      }
      HANDLE changed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      alignas(DWORD) unsigned char buffer[8192];
      for (;;) {
        OVERLAPPED overlapped{};
        overlapped.hEvent = changed;
        ResetEvent(changed);
        if (!ReadDirectoryChangesW(directory, buffer, sizeof(buffer), TRUE,
                                   FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                       FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
                                   nullptr, &overlapped, nullptr))
          break;
        const HANDLE waits[2] = {stop_, changed};
        const DWORD which = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (which != WAIT_OBJECT_0 + 1) {
          CancelIoEx(directory, &overlapped);
          DWORD ignored = 0;
          GetOverlappedResult(directory, &overlapped, &ignored, TRUE);
          CloseHandle(changed);
          CloseHandle(directory);
          return;
        }
        DWORD bytes = 0;
        const bool ok = GetOverlappedResult(directory, &overlapped, &bytes, FALSE);
        dirty_ = true;
        if (!ok) break;
      }
      CloseHandle(changed);
      CloseHandle(directory);
      if (WaitForSingleObject(stop_, 2000) != WAIT_TIMEOUT) return;
    }
  }
  HANDLE stop_ = nullptr;
  std::thread thread_;
#endif
  fs::path folder_;
  std::atomic<bool> dirty_{false};
};

struct OgrafCatalog::Entry {
  Source source;
  std::unique_ptr<IOgrafPackageSource> impl;
  std::unique_ptr<FolderWatcher> watcher;
  int64_t lastScanMs = 0;
  std::mutex scanMutex;  // one scan of this source at a time; never held with mutex_
};

OgrafCatalog::OgrafCatalog(fs::path cacheRoot, bool watchForChanges)
    : cacheRoot_(std::move(cacheRoot)), watch_(watchForChanges) {}

OgrafCatalog::~OgrafCatalog() = default;

std::string OgrafCatalog::addSource(const fs::path& folder, std::string& error) {
  if (folder.empty() || !folder.is_absolute()) {
    error = "folder path must be absolute: " + toUtf8(folder);
    return {};
  }
  std::shared_ptr<Entry> entry = std::make_shared<Entry>();
  {
    std::lock_guard lock(mutex_);
    const fs::path normal = folder.lexically_normal();
    for (const auto& existing : entries_) {
      if (existing->source.path.lexically_normal() == normal) {
        error = "folder already added (" + existing->source.sourceId + ")";
        return {};
      }
    }
    entry->source.sourceId = "ograf-src:" + std::to_string(++nextId_);
    entry->source.path = folder;
    entry->source.state = "scanning";
    entry->impl = makeFolderSource(folder);
    if (watch_) entry->watcher = std::make_unique<FolderWatcher>(folder);
    entries_.push_back(entry);
  }
  scanEntry(*entry, lastNowMs_);
  return entry->source.sourceId;
}

bool OgrafCatalog::removeSource(const std::string& sourceId) {
  std::lock_guard lock(mutex_);
  const auto it = std::find_if(entries_.begin(), entries_.end(),
                               [&](const auto& entry) { return entry->source.sourceId == sourceId; });
  if (it == entries_.end()) return false;
  entries_.erase(it);
  return true;
}

void OgrafCatalog::scanEntry(Entry& entry, int64_t nowMs) {
  std::lock_guard scanLock(entry.scanMutex);
  std::vector<Package> packages;
  std::string error;
  const bool ok = entry.impl->scan(packages, error);  // file I/O (maybe a share): outside mutex_
  std::lock_guard lock(mutex_);
  entry.lastScanMs = nowMs;
  if (ok) {
    entry.source.state = "ok";
    entry.source.error.clear();
    entry.source.packages = std::move(packages);
  } else {
    // Packages stay listed from the last scan; loaded instances run from the cache.
    entry.source.state = "unreachable";
    entry.source.error = error;
  }
}

void OgrafCatalog::rescan(int64_t nowMs) {
  std::vector<std::shared_ptr<Entry>> due;
  {
    std::lock_guard lock(mutex_);
    lastNowMs_ = nowMs;
    for (const auto& entry : entries_) {
      const bool notified = entry->watcher && entry->watcher->takeDirty();
      if (notified || nowMs - entry->lastScanMs >= kOgrafRescanMs) due.push_back(entry);
    }
  }
  for (const auto& entry : due) scanEntry(*entry, nowMs);
}

std::vector<Source> OgrafCatalog::sources() const {
  std::vector<Source> view;
  std::lock_guard lock(mutex_);
  std::map<std::string, fs::path> firstFolder;
  for (const auto& entry : entries_) {
    Source source = entry->source;
    for (auto& package : source.packages) {
      if (!package.manifest.isObject()) continue;
      const auto [it, inserted] = firstFolder.emplace(package.graphicId, package.folder);
      if (!inserted)
        package.errors.insert(package.errors.begin(),
                              "duplicate graphic id " + package.graphicId + " (also in " + toUtf8(it->second) + ")");
    }
    view.push_back(std::move(source));
  }
  return view;
}

std::optional<Package> OgrafCatalog::fromCache(const std::string& graphicId, const std::string& revision) const {
  if (!isRevisionKey(revision)) return std::nullopt;
  const fs::path folder = cacheRoot_ / revision;
  std::string metaText;
  if (!readFile(folder / kRevisionMetaFile, metaText, kMaxManifestBytes)) return std::nullopt;
  const auto meta = rpc::Json::parse(metaText);
  if (!meta || meta->getString("graphicId") != graphicId) return std::nullopt;
  const fs::path manifestPath = folder / fromUtf8(meta->getString("manifest"));
  if (!isUnder(manifestPath.lexically_normal(), folder.lexically_normal())) return std::nullopt;
  std::string text;
  if (!readFile(manifestPath, text, kMaxManifestBytes)) return std::nullopt;
  auto manifest = rpc::Json::parse(text);
  if (!manifest) return std::nullopt;
  Package package;
  package.manifest = std::move(*manifest);
  package.graphicId = graphicId;
  fillFromManifest(package);
  package.revision = revision;
  package.folder = folder;
  package.manifestPath = manifestPath;
  return package;
}

std::optional<Package> OgrafCatalog::mediaGate(std::optional<Package> package, std::string& refusal) {
  if (!package || !transcoder_) return package;
  std::vector<TranscodeJob> jobs;
  std::vector<TreeFile> files;
  std::string walkError;
  listTree(package->folder, files, walkError, static_cast<size_t>(kOgrafMaxPackageFiles));
  bool missing = false;
  for (const auto& file : files) {
    if (!isOgrafMp4Media(file.path)) continue;
    fs::path copy = file.path;
    copy += ".cvp.webm";  // browser-host/cef/OgrafSchemeMap.h kOgrafMediaCopySuffix
    jobs.push_back(TranscodeJob{file.path, copy});
    std::error_code ec;
    missing = missing || !fs::is_regular_file(copy, ec);
  }
  if (!missing) return package;
  std::string state = transcoder_->state(package->revision);
  if (state.empty()) {
    transcoder_->enqueue(package->revision, jobs);
    state = transcoder_->state(package->revision);
  }
  refusal = state == "ready" ? "media copy missing" : state;
  return std::nullopt;
}

std::optional<Package> OgrafCatalog::resolveForLoad(const std::string& graphicId, const std::string& revision,
                                                    const TargetSpec& target, std::string& refusal) {
  refusal.clear();
  const auto checkManifest = [&](const Package& package) {
    if (const auto* realTime = package.manifest.get("supportsRealTime"); !realTime || !realTime->asBool()) {
      refusal = "graphic " + graphicId + " does not support real-time rendering";
      return false;
    }
    if (auto unmet = unmetRenderRequirement(package.manifest, target); !unmet.empty()) {
      refusal = "render requirement not met: " + unmet;
      return false;
    }
    return true;
  };
  std::optional<Package> listed;
  std::string sourceState;
  for (const auto& source : sources()) {
    for (const auto& package : source.packages) {
      if (package.graphicId == graphicId) {
        listed = package;
        sourceState = source.state;
        break;
      }
    }
    if (listed) break;
  }
  if (!listed) {
    if (!revision.empty()) {
      if (auto cached = fromCache(graphicId, revision)) return checkManifest(*cached) ? mediaGate(cached, refusal) : std::nullopt;
    }
    refusal = "unknown graphic " + graphicId;
    return std::nullopt;
  }
  if (!listed->errors.empty()) {
    refusal = "graphic " + graphicId + " failed validation: " + listed->errors.front();
    return std::nullopt;
  }
  const std::string wanted = revision.empty() ? listed->revision : revision;
  if (wanted != listed->revision) {
    auto cached = fromCache(graphicId, wanted);
    if (!cached) {
      refusal = "revision " + wanted + " of " + graphicId + " is not available";
      return std::nullopt;
    }
    return checkManifest(*cached) ? mediaGate(cached, refusal) : std::nullopt;
  }
  if (!checkManifest(*listed)) return std::nullopt;
  if (auto cached = fromCache(graphicId, wanted)) return mediaGate(cached, refusal);
  if (sourceState != "ok") {
    refusal = "source unreachable";
    return std::nullopt;
  }

  // Snapshot the package into the cache: a temp name, verified against the
  // revision, then renamed, so a half-written revision never exists.
  std::error_code ec;
  fs::create_directories(cacheRoot_, ec);
  const fs::path staging = cacheRoot_ / (wanted + ".partial-" + randomSuffix());
  std::vector<TreeFile> files;
  std::string walkError;
  bool copied = listTree(listed->folder, files, walkError, static_cast<size_t>(kOgrafMaxPackageFiles));
  for (size_t i = 0; copied && i < files.size(); ++i) {
    const fs::path destination = staging / fromUtf8(files[i].relative);
    fs::create_directories(destination.parent_path(), ec);
    copied = !ec && fs::copy_file(files[i].path, destination, fs::copy_options::overwrite_existing, ec) && !ec;
  }
  std::vector<TreeFile> stagedFiles;
  if (copied) copied = listTree(staging, stagedFiles, walkError, static_cast<size_t>(kOgrafMaxPackageFiles));
  if (!copied) {
    fs::remove_all(staging, ec);
    refusal = "source unreachable";
    return std::nullopt;
  }
  if (treeRevision(stagedFiles, nullptr) != wanted) {
    fs::remove_all(staging, ec);
    refusal = "graphic " + graphicId + " changed while loading";
    return std::nullopt;
  }
  const std::string manifestRelative =
      toUtf8(listed->manifestPath.lexically_relative(listed->folder).generic_u8string());
  {
    rpc::Json::Object meta;
    meta["graphicId"] = rpc::Json(graphicId);
    meta["manifest"] = rpc::Json(manifestRelative);
    meta["source"] = rpc::Json(toUtf8(listed->folder));
    std::ofstream out(staging / kRevisionMetaFile, std::ios::binary);
    out << rpc::Json(meta).stringify();
  }
  fs::rename(staging, cacheRoot_ / wanted, ec);
  if (ec) fs::remove_all(staging, ec);  // another load renamed the same revision first
  if (auto cached = fromCache(graphicId, wanted)) return mediaGate(cached, refusal);
  refusal = "revision cache could not be written: " + toUtf8(cacheRoot_);
  return std::nullopt;
}

}  // namespace corevideo::ograf
