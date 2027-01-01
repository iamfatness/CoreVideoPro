#pragma once

// OGraf lane 2 Task 2: the package catalog (spec §8.3). A source is a folder, on
// local disk or a network share (owner 2027-01-01), that the operator adds. CVP
// scans it for *.ograf.json, validates each manifest against the pinned v1
// schema, and never writes to it. A graphic loads from a snapshot of its package
// in the revision cache, so instances keep the revision they loaded while the
// folder changes or goes offline.

#include "rpc/Json.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace corevideo::ograf {

struct TargetSpec {
  int width = 0;
  int height = 0;
  double fps = 0;
};

struct Package {                    // one *.ograf.json
  std::string graphicId;            // the manifest id (the manifest's path when it has none)
  std::string name, version, description;
  std::string revision;             // sha256 hex (first 16) of every file under the package folder
  std::filesystem::path folder;     // the manifest's directory (the cached copy once resolved for a load)
  std::filesystem::path manifestPath;
  rpc::Json manifest;
  std::vector<std::string> errors;  // non-empty = listed, not loadable
  int stepCount = 1;                // manifest default 1; -1 dynamic
};

struct Source {
  std::string sourceId;
  std::filesystem::path path;
  std::string state;  // "ok" | "scanning" | "unreachable"
  std::string error;
  std::vector<Package> packages;
};

// Spec §8.3: the package source is an interface with one implementation (a folder).
class IOgrafPackageSource {
 public:
  virtual ~IOgrafPackageSource() = default;
  virtual std::string describe() const = 0;  // the folder path
  virtual bool scan(std::vector<Package>& out, std::string& error) = 0;
};
std::unique_ptr<IOgrafPackageSource> makeFolderSource(const std::filesystem::path& folder);

inline constexpr int64_t kOgrafRescanMs = 10000;
inline constexpr uint64_t kOgrafMaxPackageBytes = 64ull << 20;
inline constexpr int kOgrafMaxPackageFiles = 2048;

// COREVIDEO_OGRAF_CACHE_DIR, else COREVIDEO_APP_DATA_DIR\ograf-cache, else
// %LOCALAPPDATA%\CoreVideoPro\ograf-cache.
std::filesystem::path defaultOgrafCacheRoot();

class OgrafCatalog {
 public:
  // `watchForChanges` starts a change notification per source (Windows); the
  // 10 s rescan runs regardless, so a share that never notifies is still seen.
  explicit OgrafCatalog(std::filesystem::path cacheRoot, bool watchForChanges = true);
  ~OgrafCatalog();
  OgrafCatalog(const OgrafCatalog&) = delete;
  OgrafCatalog& operator=(const OgrafCatalog&) = delete;

  // "ograf-src:<n>". Scans at once. A folder that is offline is still added
  // (state "unreachable"); an empty or relative path, or one already added, is refused.
  std::string addSource(const std::filesystem::path& folder, std::string& error);
  bool removeSource(const std::string& sourceId);
  // Supervisor thread: scans each source whose change notification fired, or
  // whose last scan is kOgrafRescanMs old.
  void rescan(int64_t nowMs);
  std::vector<Source> sources() const;
  // Resolves a graphic for loading; snapshots its files into <cacheRoot>\<revision>\ once.
  // `revision` empty = current. Refusal reasons are exact strings (tests).
  std::optional<Package> resolveForLoad(const std::string& graphicId, const std::string& revision,
                                        const TargetSpec& target, std::string& refusal);
  const std::filesystem::path& cacheRoot() const { return cacheRoot_; }
  // Task 7b: a revision holding MP4-family media loads only once each file has
  // its WebM copy; until then resolveForLoad refuses with the transcoder's state
  // ("preparing media <n>/<m>", "media failed: <reason>"). Not owned.
  void setMediaTranscoder(class OgrafMediaTranscode* transcoder) { transcoder_ = transcoder; }

 private:
  struct Entry;
  void scanEntry(Entry& entry, int64_t nowMs);
  std::optional<Package> fromCache(const std::string& graphicId, const std::string& revision) const;
  std::optional<Package> mediaGate(std::optional<Package> package, std::string& refusal);
  class OgrafMediaTranscode* transcoder_ = nullptr;

  std::filesystem::path cacheRoot_;
  bool watch_ = true;
  mutable std::mutex mutex_;
  std::vector<std::shared_ptr<Entry>> entries_;
  int nextId_ = 0;
  int64_t lastNowMs_ = 0;
};

// Pure: whether a manifest's renderRequirements accept the target. At least one
// requirement must be met; the refusal names the first failing field of the first
// requirement ("resolution.width", "frameRate", ...). Empty string = met.
std::string unmetRenderRequirement(const rpc::Json& manifest, const TargetSpec& target);

}  // namespace corevideo::ograf
