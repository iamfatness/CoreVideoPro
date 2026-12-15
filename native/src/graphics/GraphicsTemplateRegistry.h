#pragma once
#include "graphics/GraphicsInstanceThumbnails.h"
#include "graphics/GraphicsMotionStyle.h"
#include "graphics/GraphicsTemplate.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace corevideo::graphics {

// The implicit template versions an opted-in catalog summary may leave out (handshake graphicsCatalogDefaultVersion).
// 1 is the original convention; 2 is what the WinUI shell reads since the shipped packs moved to version 2 (#1420
// Task 12), so the summary riding every reply stays under its byte budget (SummarySnapshotBench).
inline constexpr std::array<int, 2> kGraphicsCatalogDefaultVersions{1, 2};
inline bool isGraphicsCatalogDefaultVersion(int version) {
  for (const int known : kGraphicsCatalogDefaultVersions) if (known == version) return true;
  return false;
}
// Single bounded package owner. Parsing, validation, SHA and catalog building
// happen here, never on the control/render owner. Versions are immutable.
class GraphicsTemplateRegistry {
 public:
  GraphicsTemplateRegistry();
  ~GraphicsTemplateRegistry();
  GraphicsTemplateRegistry(const GraphicsTemplateRegistry&) = delete;
  struct Publication {
    rpc::Json catalog, installs;
    // Built-in style packs: [{id, name, genre, version, state, detail?, templates[]}]
    // and the palette the declarative thumbnails render under: {revision, palette}.
    rpc::Json packs, thumbnailPalette;
    // Row thumbnails (P2): GraphicsInstanceThumbnails::snapshot(), newest first, at most 16,
    // metadata only; the revision is the snapshot's thumbnailsRevision (Task 12).
    rpc::Json instanceThumbnails = rpc::Json::Array{};
    uint64_t instanceThumbnailsRevision = 0;
    std::map<std::pair<std::string, int>, std::shared_ptr<const GraphicsTemplate>> definitions;
    // Pack motion styles (#1420), keyed by pack id; a pack with no `motion` block has no entry.
    std::map<std::string, std::shared_ptr<const GraphicsMotionStyle>> motionStyles;
    // Every installed pack id (built-in packs that loaded, and operator-installed packs), with or
    // without a `motion` block. Task 9: a motionStyle naming none of these is refused; a known
    // pack with no style is "no style" (ruling 1).
    std::set<std::string> packIds;
    // Finish task F.0: the catalog by revision. templatesRevision moves whenever
    // a catalog row is added, changed (document, thumbnail, pack, package root)
    // or removed, and only then. catalogSummary is what an opted-in snapshot
    // carries instead of `catalog`: per row {templateId, templateVersion,
    // revision, builtIn?, tileName?}, in catalog order. catalogRows answers
    // graphics-template-catalog-fetch: the full row and the revision at which
    // it last changed. All three are shared immutable leases.
    rpc::Json catalogSummary = rpc::Json::Array{};
    // The summary for a client that reads an omitted templateVersion as N (handshake graphicsCatalogDefaultVersion),
    // keyed by N in kGraphicsCatalogDefaultVersions: rows at version N leave templateVersion out.
    std::map<int, rpc::Json> catalogDefaultVersionSummaries;
    uint64_t templatesRevision = 0;
    struct CatalogRow { rpc::Json row; uint64_t revision = 0; };
    std::shared_ptr<const std::map<std::pair<std::string, int>, CatalogRow>> catalogRows;
    uint64_t encodedAssetBytes = 0;
    uint64_t documentBytes = 0;
  };
  std::string submit(const std::string& client, const std::string& request, const std::string& manifest, const std::string& packageRoot = {});
  // A style pack folder (GraphicsPack.h): the worker lints it, then installs
  // every template it lists with the pack root as package root, all or none,
  // as one queued install. Same admission and replay rules as submit().
  std::string submitPack(const std::string& client, const std::string& request, const std::string& packRoot);
  // Built-in style packs (graphics styles slice 11). Queues one worker job that
  // lints every pack folder under `dir` (graphicsPacksDirectory() in
  // production) and publishes each passing pack's templates as built-in
  // catalog rows carrying `pack` {id, name, genre}. Built-in pack templates
  // never spend the imported library's 16 versions or 256 KiB and cannot be
  // removed. A pack with any problem publishes nothing and is listed in
  // Publication::packs as "invalid" with its first problem. Never blocks.
  bool loadBuiltInPacks(const std::string& dir);
  // A shared immutable lease: a stalled worker cannot stall a frame.
  std::shared_ptr<const Publication> poll() const;
  // How many tile-name plate admission figures were computed (each one once per definition, not per publish).
  uint64_t plateAdmissionComputations() const { std::lock_guard<std::mutex> lock(mutex_); return plateComputations_; }
  // `palette` (token -> #RRGGBBAA, already validated; null/empty = the
  // reference appearance) is what declarative thumbnails render with. A new
  // palette re-renders them (compatibility presets ignore it) and bumps
  // thumbnailPalette.revision; each declarative thumbnail names the revision
  // it was rendered under, so a stale card is never shown as current.
  // Never waits and, once the worker exists, never takes the registry mutex:
  // the palette is posted to a mailbox and the worker applies the newest one
  // (the revision moves when it does, not on return). false
  // ("template-library-busy") only for the very first request, when the worker
  // must be started and another caller holds the mutex.
  bool requestThumbnails(const rpc::Json& palette = {});
  // Row thumbnails (P2): admits one render of a row's resolved template input.
  // Never waits and, once the worker exists, never takes the registry mutex:
  // admission is GraphicsInstanceThumbnails::submit (its own short lock) plus
  // an atomic dirty flag and a notify. "template-library-busy" is possible only
  // for the very first request, when the worker must be started and another
  // caller holds the mutex. Otherwise the submit result; the worker renders
  // queued jobs after any library thumbnails and publishes instanceThumbnails.
  std::string requestInstanceThumbnail(GraphicsInstanceThumbnails::Job job);
  // Keeps only these row-thumbnail subjects (final review I1); never takes the
  // registry mutex. Returns "thumbnail-subjects-retained".
  std::string retainInstanceThumbnails(const std::set<std::string>& subjectIds);
  // The ready row-thumbnail pictures among `keys` (Task 12). Never takes the
  // registry mutex (only the cache's own short lock), so the RPC loop answers
  // graphics-template-thumbnail-fetch without coreMutex.
  std::vector<GraphicsInstanceThumbnails::Fetched> fetchInstanceThumbnails(const std::vector<std::string>& keys) const {
    return instanceThumbnails_.fetch(keys);
  }
  // Finish task F.0: full catalog rows by key, at most kMaxCatalogFetch (8: one
  // page of pack rows serializes in ~0.22 ms on the command thread). Reads
  // only the published lease (an atomic load), never the registry mutex, so the
  // RPC loop answers graphics-template-catalog-fetch without coreMutex and
  // serializes the reply with no lock held.
  static constexpr size_t kMaxCatalogFetch = 8;
  struct CatalogFetch {
    struct Entry { std::string templateId; int templateVersion = 0; uint64_t revision = 0; rpc::Json row; };
    uint64_t revision = 0;
    std::vector<Entry> rows;
    std::vector<std::pair<std::string, int>> missing;
  };
  CatalogFetch fetchCatalog(const std::vector<std::pair<std::string, int>>& keys) const;
  // Frees an unused imported version's slot and document bytes. The caller
  // (the instance owner) decides in-use first; the registry refuses built-ins
  // and unknown versions. Contention is retryable, never waited on.
  std::string remove(const std::string& templateId, int templateVersion);
  static bool builtIn(const std::string& templateId, int templateVersion);
 private:
  struct Job { std::string client, request, manifest, state, reason, packageRoot, packRoot, detail, builtInPacks; };
  void loadPacks(const std::string& dir);
  bool packKey(const std::pair<std::string, int>& key) const { return packKeys_.count(key) != 0; }
  std::string admit(std::shared_ptr<Job> job);
  // Validates one document and its assets against the pool without
  // publishing; staged pool entries and bytes accumulate across a pack.
  std::shared_ptr<const GraphicsTemplate> prepare(const std::string& manifest, const std::string& packageRoot,
      std::map<std::string, std::shared_ptr<const std::vector<uint8_t>>>& newAssets, uint64_t& addedBytes, std::string& error);
  void run();
  void publishLocked();
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<std::shared_ptr<Job>> jobs_, history_;
  std::map<std::pair<std::string, int>, std::shared_ptr<const GraphicsTemplate>> definitions_;
  size_t documentBytes_ = 0;
  // W3 3.2: a tile-name plate's admission bytes, cached by definition hash next to manifestHash; recomputed only when the definition changes.
  std::map<std::pair<std::string, int>, std::pair<std::array<uint8_t, 32>, uint64_t>> plateBytes_;
  uint64_t plateComputations_ = 0;
  std::map<std::string, std::shared_ptr<const std::vector<uint8_t>>> assetPool_;
  std::map<std::pair<std::string, int>, std::string> origins_;
  uint64_t assetBytes_ = 0;
  bool thumbnailsRequested_=false,thumbnailsPending_=false;
  GraphicsInstanceThumbnails instanceThumbnails_;
  // Set without the registry mutex by requestInstanceThumbnail; the worker
  // publishes. workerRunning_ lets thumbnail admission skip the mutex entirely.
  std::atomic<bool> instanceThumbnailsDirty_{false}, workerRunning_{false};
  void startWorkerLocked();
  // Library thumbnail requests (requestThumbnails): the newest palette waits
  // here, set under requestMutex_ only (below mutex_ in lock order); the worker
  // applies it under mutex_ (applyThumbnailRequestLocked), so a request is
  // never refused because the worker is publishing.
  std::mutex requestMutex_;
  rpc::Json requestedPalette_;
  std::atomic<bool> thumbnailRequestDirty_{false};
  void applyThumbnailRequestLocked();
  rpc::Json thumbnailPalette_;
  uint64_t thumbnailPaletteRevision_ = 0;
  // Built-in pack templates (key -> {id, name, genre}) and per-pack status rows.
  std::map<std::pair<std::string, int>, rpc::Json> packKeys_;
  rpc::Json::Array packs_;
  std::map<std::string, std::shared_ptr<const GraphicsMotionStyle>> motionStyles_;
  // Operator-installed pack ids (submitPack), for Publication::packIds. Their `motion` joins
  // motionStyles_ unless a built-in pack owns the id.
  std::set<std::string> operatorPackIds_;
  std::map<std::pair<std::string,int>,rpc::Json> thumbnails_;
  bool stopping_ = false;
  std::thread worker_;
  std::shared_ptr<const Publication> publication_;
  // Rows as last published and the catalog revision (F.0); worker/mutex owned.
  std::shared_ptr<const std::map<std::pair<std::string, int>, Publication::CatalogRow>> catalogRows_;
  uint64_t templatesRevision_ = 0;
};
} // namespace corevideo::graphics
