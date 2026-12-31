#include "graphics/GraphicsInstances.h"
#include "contracts/Lifecycle.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <limits>
#include <random>
#include <sstream>
#include <set>
#include <chrono>
#include "modules/Sha256.h"
#include "graphics/GraphicsResourceBudget.h"
#include "graphics/GraphicsTemplate.h"
#include "graphics/GraphicsTemplateDraft.h"
#include "graphics/GraphicsCompatibility.h"
#include "core/BoundedAsyncLog.h"

namespace corevideo::graphics {
using rpc::Json;

namespace {
bool socialReviewId(std::string_view id) { return id.starts_with("social-review-"); }

// Round 2 (owner defect 2026-12-02): the font size of the first text layer bound to the `name` field, searching groups'
// children; 0 when there is none. Read once per compact revision.
double tileNameTextPx(const Json& document) {
  double found = 0;
  const auto walk = [&](const auto& self, const Json* layers) -> void {
    if (!layers || !layers->isArray() || found > 0) return;
    for (const auto& layer : layers->asArray()) {
      if (found > 0) return;
      if (layer.getString("type") == "text") {
        if (const auto* text = layer.get("text"); text && text->isObject() && text->getString("field") == "name") {
          const double size = layer.getNumber("fontSize", 0);
          if (std::isfinite(size) && size > 0) { found = size; return; }
        }
      }
      self(self, layer.get("children"));
    }
  };
  walk(walk, document.get("layers"));
  return found;
}

bool resourceMatches(const std::shared_ptr<const GraphicsPreparedResource>& resource,
                     const std::array<uint8_t, 32>& contentHash) {
  if (!resource || !resource->native) return false;
  if (resource->backend == GraphicsPreparedResource::Backend::Test) return true;
  return resource->deviceIdentity && resource->width > 0 && resource->height > 0 &&
      resource->hasContentHash && resource->contentHash == contentHash;
}
bool sameDefinition(const std::shared_ptr<const GraphicsTemplate>& a,const std::shared_ptr<const GraphicsTemplate>& b) {
  if(a==b) return true;
  if(!a || !b || a->hash()!=b->hash() || a->assets().size()!=b->assets().size()) return false;
  for(const auto& entry:a->assets()) {const auto found=b->assets().find(entry.first);if(found==b->assets().end() || found->second->sha256!=entry.second->sha256) return false;}
  return true;
}
// `speed` appears only when it is not 1, so every pre-speed observation is unchanged.
template <class Revision> Json animationsState(const Revision& revision) {
  Json::Object out{{"in", revision.entrance.json()}, {"out", revision.exit.json()}, {"layers", revision.layerMotion}};
  if (revision.speed != 1) out["speed"] = revision.speed;
  return out;
}
Json styleState(const compositor::LowerThirdAppearance& a) {
  return Json::Object{{"version", 1}, {"preset", a.preset}, {"anchor", a.anchor}, {"fontFamily", a.fontFamily},
      {"nameColor", a.nameColor}, {"titleColor", a.titleColor}, {"backgroundColor", a.backgroundColor},
      {"accentColor", a.accentColor}, {"nameSize", a.nameSize}, {"titleSize", a.titleSize},
      {"backgroundOpacity", a.backgroundOpacity}, {"padding", a.padding}, {"width", a.width},
      {"cornerRadius", a.cornerRadius}, {"safeOffsetX", a.safeOffsetX}, {"safeOffsetY", a.safeOffsetY},
      {"logoScale", a.logoScale}, {"showLogo", a.showLogo}};
}
Json resourceState(const std::shared_ptr<const GraphicsPreparedResource>& resource) {
  if (!resource) return {};
  std::string contentKey = std::to_string(resource->signature);
  if (resource->hasContentHash) {
    static constexpr char hex[] = "0123456789abcdef";
    contentKey.clear(); contentKey.reserve(64);
    for (auto byte : resource->contentHash) { contentKey += hex[byte >> 4]; contentKey += hex[byte & 15]; }
  }
  return Json::Object{{"backend", resource->backend == GraphicsPreparedResource::Backend::D3D11 ? "d3d11" :
      resource->backend == GraphicsPreparedResource::Backend::Metal ? "metal" : "test"},
      {"width", resource->width}, {"height", resource->height}, {"contentKey", contentKey}};
}
}


GraphicsInstances::GraphicsInstances(std::string epoch, std::function<double()> monotonicMs)
    : monotonicMs_(monotonicMs ? std::move(monotonicMs) : [] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
      }), epoch_(std::move(epoch)), styleResolver_(std::make_unique<GraphicsMotionStyleResolver>()) {
  if (epoch_.empty()) {
    std::random_device random;
    std::ostringstream value;
    value << "graphics-" << std::hex << random() << '-' << random() << '-' << random() << '-' << random();
    epoch_ = value.str();
  }
  sources_.emplace(epoch_);
  updateTemplates();
  publish();
}

void GraphicsInstances::setTemplateCatalogByFetch(bool byFetch, int defaultVersion) {
  if (!isGraphicsCatalogDefaultVersion(defaultVersion)) defaultVersion = 0;
  if (byFetch == templateCatalogByFetch_ && defaultVersion == catalogDefaultVersion_) return;
  templateCatalogByFetch_ = byFetch;
  catalogDefaultVersion_ = defaultVersion;
  publish();
}

bool GraphicsInstances::updateTemplates() {
  auto publication = templates_.poll();
  if (publication == templatesPublication_) return false;
  templatesPublication_ = std::move(publication); return true;
}

bool GraphicsInstances::templateInUse(const std::string& templateId, int templateVersion) const {
  const auto uses = [&](const std::shared_ptr<const Revision>& revision) {
    if (!revision) return false;
    if (revision->definition && revision->definition->id() == templateId && revision->definition->version() == templateVersion) return true;
    const auto& image = revision->imageReference;
    return image.isObject() && image.getString("templateId") == templateId && image.getNumber("templateVersion", 0) == templateVersion;
  };
  for (const auto& [_, instance] : instances_)
    for (const auto* revision : {&instance.draft, &instance.cue, &instance.pendingCue, &instance.program, &instance.clockProgramPending})
      if (uses(*revision) || (*revision && uses((*revision)->compact))) return true;
  return false;
}

bool GraphicsInstances::validId(const std::string& value) {
  if (value.empty() || value.size() > 64 || value[0] < 'a' || value[0] > 'z') return false;
  return std::all_of(value.begin(), value.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
  });
}

std::optional<modules::CompositorOverlayContent> GraphicsInstances::authoringPreview(const Json& draft, bool* busy) {
  if (busy) *busy = false;
  updateTemplates();
  absorbMotionStyles();
  if (!draft.isObject() || draft.asObject().size() > 12) return {};
  for (const auto& [key, _] : draft.asObject())
    if (key != "templateId" && key != "templateVersion" && key != "fields" && key != "style" && key != "animations" && key != "placement" && key != "scratch" && key != "image" && key != "play" && key != "palette" && key != "fitCheck" && key != "motionStyle") return {};
  if (const auto* style = draft.get("motionStyle"); style && !motionStyleRefusal(*style).empty()) return {};
  if (const auto* play = draft.get("play"); play && !play->isNull()) {
    if (!play->isObject() || play->asObject().size() != 2) return {};
    const auto mode = play->getString("mode");
    const auto token = play->getNumber("token", -1);
    if ((mode != "in" && mode != "out" && mode != "cycle" && mode != "loop") ||
        !std::isfinite(token) || token < 0 || token > 2147483647 || token != std::floor(token)) return {};
  }
  const auto templateId = draft.getString("templateId");
  const auto version = draft.getNumber("templateVersion", 0);
  if (!std::isfinite(version) || std::floor(version) != version || version < 1 || version > 2147483647.) return {};
  const bool compatibility = templateId == "compact-solid" || templateId == "minimal-accent" || templateId == "broadcast";
  auto found = templatesPublication_->definitions.find({templateId, int(version)});
  if ((!compatibility && found == templatesPublication_->definitions.end()) || (compatibility && version != 1)) return {};
  Revision revision; revision.appearance=defaultAppearance(templateId);
  if (!compatibility) {
    revision.definition = found->second; revision.templateFields = revision.definition->defaultFields(); revision.placement = revision.definition->defaultPlacement(); revision.placement = revision.definition->defaultPlacement();
    revision.appearance.backgroundOpacity = 1;
    if (const auto* animations = revision.definition->document().get("animations"))
      if (!readAnimations(*animations, revision)) return {};
  }
  if (!readRevision(draft, revision) || !revision.fieldsReady) return {};
  const auto* scratch=draft.get("scratch");
  // Pack motion style (#1420 Task 9): an installed template is styled here, like an instance
  // (cached); a scratch revision is styled by the private compiler, off this lock.
  // A miss (review T9-I2) is also styled by the compiler, and queued so the next admission hits.
  std::shared_ptr<const GraphicsMotionStyle> scratchStyle;
  const auto compilerStyle = [&] {
    if (revision.definition && revision.layerMotion == "own" && !revision.motionStyle.empty())
      if (const auto found = templatesPublication_->motionStyles.find(revision.motionStyle); found != templatesPublication_->motionStyles.end())
        scratchStyle = found->second;
  };
  if (scratch && !scratch->isNull()) compilerStyle();
  else {
    applyMotionStyle(revision);
    if (revision.stylePending) { revision.stylePending = false; revision.styledKey.clear(); compilerStyle(); }
  }
  hashRevision(templateId, revision);
  if(revision.definition) {
    std::string manifest,expected,packageRoot;
    const auto& parent = drawnDefinition(revision);
    if(scratch && !scratch->isNull()) {
      if(!scratch->isObject() || scratch->asObject().size()<2 || scratch->asObject().size()>3 || !scratch->get("manifest") || !scratch->get("manifest")->isString() || !scratch->get("hash") || !scratch->get("hash")->isString()) return {};
      for (const auto& [key, value] : scratch->asObject())
        if ((key != "manifest" && key != "hash" && key != "packageRoot") || !value.isString()) return {};
      packageRoot = scratch->getString("packageRoot");
      if (packageRoot.size() > 2048 || packageRoot.find('\0') != std::string::npos) return {};
      manifest=scratch->getString("manifest");expected=scratch->getString("hash");
    } else {
      manifest=parent->document().stringify(); static constexpr char hex[]="0123456789abcdef";
      for(auto byte:parent->hash()) {expected+=hex[byte>>4];expected+=hex[byte&15];}
    }
    if(!authoringCompiler_) authoringCompiler_=std::make_shared<GraphicsTemplateDraft>();
    std::string key;
    const auto* fitCheck = draft.get("fitCheck");
    if(!authoringCompiler_->submit(std::move(manifest),expected,parent,key,revision.templateFields,revision.templateInput->brand,std::move(packageRoot),busy, fitCheck ? *fitCheck : Json{},revision.placement,scratchStyle)) return {};
    authoringKey_=key;
    Json::Object echo{{"templateId",templateId},{"templateVersion",int(version)},{"manifestHash",expected},{"fields",revision.templateFields},
      {"style",draft.get("style") ? *draft.get("style") : Json{Json::Object{}}}};
    if (!revision.motionStyle.empty()) echo["motionStyle"] = revision.motionStyle;
    authoringInput_=std::move(echo);
    auto input=std::make_shared<GraphicsTemplateInput>(); input->definition=parent; input->logo=revision.image;
    input->fields=revision.templateInput->fields; input->brand=revision.templateInput->brand; input->placement=revision.placement;
    input->wholeGraphicMotion = revision.templateInput->wholeGraphicMotion;
    input->draft=authoringCompiler_; input->draftKey=key; revision.templateInput=std::move(input);
    if((scratch && !scratch->isNull()) || scratchStyle) {
      auto identity=std::string(reinterpret_cast<const char*>(revision.contentHash.data()),revision.contentHash.size())+key;
      revision.contentHash=modules::hashing::sha256(reinterpret_cast<const uint8_t*>(identity.data()),identity.size());
    }
  }
  Instance placeholder; placeholder.id = "authoring";
  auto result = layer(placeholder, revision, 1920, 1080);
  result.overlay.graphicsAuthoringRect = result.rect;
  result.overlay.graphicsMotion = GraphicsMotionState{GraphicsMotionPhase::Settled, 0, revision.entrance, revision.exit};
  return result.overlay;
}

std::string GraphicsInstances::seedRevision(const std::string& templateId, double version, Revision& revision) const {
  // One seed for graphics-instance-create and graphics-template-thumbnail (P2):
  // a row thumbnail's key must equal the content hash Program gives that row.
  if (version < 1 || version > std::numeric_limits<int>::max()) return "template-version-not-installed";
  const bool compatibility = templateId == "compact-solid" || templateId == "minimal-accent" || templateId == "broadcast";
  const auto definition = templatesPublication_->definitions.find({templateId, int(version)});
  if (!compatibility && definition == templatesPublication_->definitions.end()) return "template-version-not-installed";
  if (compatibility && version != 1) return "template-version-not-installed";
  revision.appearance = defaultAppearance(templateId);
  if (!compatibility) {
    revision.definition = definition->second; revision.templateFields = revision.definition->defaultFields();
    revision.placement = revision.definition->defaultPlacement(); revision.appearance.backgroundOpacity = 1;
    if (const auto* animations = revision.definition->document().get("animations"))
      for (const auto& [phase, value] : animations->asObject())
        GraphicsTransition::read(value, phase == "in" ? revision.entrance : revision.exit);
  }
  return {};
}

std::string GraphicsInstances::buildCompactRevision(const Revision& full, const GraphicsTileBinding& tile, Revision& out) const {
  // Tile plates (P4): a declarative lower third from the catalog; the
  // compatibility looks have no compact form.
  const auto found = templatesPublication_->definitions.find({tile.compactTemplateId, tile.compactTemplateVersion});
  if (found == templatesPublication_->definitions.end()) return "template-not-found";
  if (found->second->document().getString("family") != "lower-third") return "template-family";
  Revision compact;
  if (!seedRevision(tile.compactTemplateId, tile.compactTemplateVersion, compact).empty() || !compact.definition) return "template-not-found";
  // Only the field ids the compact template declares; the rest keep its defaults.
  auto values = compact.templateFields.isObject() ? compact.templateFields.asObject() : Json::Object{};
  if (const auto* declared = compact.definition->document().get("fields"); declared && declared->isArray())
    for (const auto& field : declared->asArray()) {
      const auto id = field.getString("id");
      if (full.definition) { if (const auto* value = full.templateFields.get(id)) values[id] = *value; }
      else if (id == "name") values[id] = full.name;
      else if (id == "title") values[id] = full.title;
    }
  Json merged{std::move(values)};
  std::string error;
  if (!compact.definition->validateFields(merged, false, error)) return "invalid-fields-or-style";
  compact.templateFields = std::move(merged);
  compact.name = compact.templateFields.getString("name"); compact.title = compact.templateFields.getString("title");
  compact.fieldsReady = compact.definition->validateFields(compact.templateFields, true, error);
  compact.palette = full.palette;
  // The row's Size (placement scale) is a style override: the compact plate scales with the full one
  // (Tile names look editor, 2026-11-30). placePlate takes only its size from the compact rect; the
  // anchor and insets come from the full revision's placement.
  compact.placement = full.placement;
  compact.binding = full.binding; compact.sourceId = full.sourceId;
  compact.speed = full.speed; compact.layerMotion = full.layerMotion;
  // Pack motion style (#1420 Task 9): the compact copy starts from the full plate's authored in/out
  // and is styled with the same pack (its own tile-name family).
  compact.entrance = full.styled ? full.authoredEntrance : full.entrance;
  compact.exit = full.styled ? full.authoredExit : full.exit;
  compact.motionStyle = full.motionStyle;
  applyMotionStyle(compact);
  compact.number = full.number;
  hashRevision(tile.compactTemplateId, compact);
  // Round 2 (owner defect 2026-12-02): the name text layer's font size, the floor a scaled plate is judged by.
  compact.nameTextPx = tileNameTextPx(compact.definition->document());
  out = std::move(compact);
  return {};
}

bool GraphicsInstances::readAnimations(const Json& animations, Revision& revision) {
  if (!animations.isObject() || animations.asObject().size() > 4) return false;
  for (const auto& [key, value] : animations.asObject()) {
    if (key == "in") { if (!GraphicsTransition::read(value, revision.entrance)) return false; }
    else if (key == "out") { if (!GraphicsTransition::read(value, revision.exit)) return false; }
    else if (key == "speed") {
      if (!value.isNumber() || !std::isfinite(value.asNumber()) ||
          value.asNumber() < kGraphicsMotionSpeedMin || value.asNumber() > kGraphicsMotionSpeedMax) return false;
      revision.speed = value.asNumber();
    }
    else if (key == "layers") {
      const auto& mode = value.asString();
      if (mode != "own" && mode != "whole") return false;
      revision.layerMotion = mode;
    } else return false;
  }
  return true;
}

bool GraphicsInstances::layered(const Revision& revision) {
  return revision.layerMotion == "own" && drawnDefinition(revision) && drawnDefinition(revision)->motionSummary().layered;
}

void GraphicsInstances::unstyle(Revision& revision) {
  // A waiting revision still carries the in/out it was sent with.
  if (revision.stylePending) { revision.stylePending = false; revision.styledKey.clear(); }
  if (!revision.styled) return;
  revision.entrance = revision.authoredEntrance;
  revision.exit = revision.authoredExit;
  revision.styled.reset();
  revision.styledKey.clear();
}

std::string GraphicsInstances::motionStyleRefusal(const Json& value) const {
  if (value.isNull()) return {};
  if (!value.isString()) return "invalid-motion-style";
  // Ruling 1: any installed pack is accepted, with or without a `motion` block.
  return templatesPublication_->packIds.count(value.asString()) ? std::string{} : "graphics-motion-style-unknown";
}

namespace {
std::string styledCacheKey(const GraphicsTemplate& base, const GraphicsMotionStyle& style) {
  static constexpr char hex[] = "0123456789abcdef";
  std::string key;
  key.reserve(64 + 2 + style.packId.size() + style.packVersion.size());
  for (const auto byte : base.hash()) { key += hex[byte >> 4]; key += hex[byte & 15]; }
  key += '|'; key += style.packId; key += '@'; key += style.packVersion;
  return key;
}
}  // namespace

std::shared_ptr<const GraphicsTemplate> GraphicsInstances::styledLookup(const std::shared_ptr<const GraphicsTemplate>& base,
                                                                        const std::shared_ptr<const GraphicsMotionStyle>& style) const {
  const auto key = styledCacheKey(*base, *style);
  for (auto it = styledCache_.begin(); it != styledCache_.end(); ++it) {
    if (it->key != key) continue;
    if (it->base == base && it->style == style) {
      styledCache_.splice(styledCache_.begin(), styledCache_, it);
      return styledCache_.front().styled;
    }
    styledCache_.erase(it);  // a reinstalled template or reloaded pack: resolve again
    break;
  }
  return nullptr;
}

void GraphicsInstances::requestStyle(const std::shared_ptr<const GraphicsTemplate>& base,
                                     const std::shared_ptr<const GraphicsMotionStyle>& style) const {
  styleResolver_->request(base, style);
}

bool GraphicsInstances::absorbMotionStyles() {
  auto results = styleResolver_->take();
  if (results.empty()) return false;
  for (auto& result : results) {
    auto key = styledCacheKey(*result.base, *result.style);
    styledCache_.remove_if([&](const StyledEntry& entry) { return entry.key == key; });
    styledCache_.push_front(StyledEntry{std::move(key), std::move(result.base), std::move(result.styled), std::move(result.style)});
    if (styledCache_.size() > kStyledCacheEntries) styledCache_.pop_back();
  }
  // Re-run on every waiting revision, not only the draft (re-review: a pending Cue split from
  // the draft by an update or a clock tick waits on its own copy). Same number, new hash; the
  // waiting copy was never offered for preparation, so no resource is dropped.
  const auto finish = [&](const std::string& templateId, const std::shared_ptr<const Revision>& waiting) -> std::shared_ptr<const Revision> {
    auto next = std::make_shared<Revision>(*waiting);
    if (next->compact && next->compact->stylePending) {
      auto compact = std::make_shared<Revision>(*next->compact);
      applyMotionStyle(*compact);
      if (!compact->stylePending) hashRevision(compact->definition->id(), *compact);
      next->compact = std::move(compact);
    }
    if (next->stylePending) applyMotionStyle(*next);
    if (stylePendingOf(*next)) return nullptr;  // another pair is still resolving
    hashRevision(templateId, *next);
    return next;
  };
  bool changed = false;
  for (auto& [_, instance] : instances_) {
    const auto previousDraft = instance.draft;
    if (stylePendingOf(*instance.draft))
      if (auto next = finish(instance.templateId, instance.draft)) { instance.draft = std::move(next); changed = true; }
    if (instance.pendingCue && stylePendingOf(*instance.pendingCue)) {
      if (instance.pendingCue == previousDraft && instance.draft != previousDraft) instance.pendingCue = instance.draft;
      else if (auto next = finish(instance.templateId, instance.pendingCue)) instance.pendingCue = std::move(next);
      else continue;
      instance.pendingCueResource.reset(); instance.pendingCueCompactResource.reset();
      changed = true;
    }
  }
  return changed;
}

bool GraphicsInstances::checkMotionStyleWaits() {
  // Never silent: a revision that has waited on its style longer than the bound is logged once
  // and reported on the snapshot (motionStyleWarning) until it is finished.
  const double now = monotonicMs_();
  bool changed = false;
  for (auto& [id, instance] : instances_) {
    double since = -1;
    for (const auto* revision : {&instance.draft, &instance.pendingCue})
      if (*revision && stylePendingOf(**revision)) {
        const double started = (*revision)->stylePending ? (*revision)->stylePendingSinceMs
                                                         : (*revision)->compact->stylePendingSinceMs;
        since = since < 0 ? started : std::min(since, started);
      }
    std::string warning;
    if (since >= 0 && now - since > kMotionStyleWaitWarnMs) {
      warning = "motion-style-slow";
      if (instance.motionStyleWarning.empty())
        core::nativeLogf("[graphics-motion-style] %s: waiting %.0f ms for %s (bound %.0f ms)\n", id.c_str(), now - since,
                         instance.draft->motionStyle.c_str(), kMotionStyleWaitWarnMs);
    }
    if (warning != instance.motionStyleWarning) { instance.motionStyleWarning = warning; changed = true; }
  }
  return changed;
}

void GraphicsInstances::applyMotionStyle(Revision& revision) const {
  // A revision reaching here is unstyled (fresh, waiting, or unstyle()d before its edits were read).
  revision.styled.reset();
  revision.styledKey.clear();
  revision.stylePending = false;
  if (revision.motionStyle.empty() || !revision.definition || revision.layerMotion != "own") return;
  const auto found = templatesPublication_->motionStyles.find(revision.motionStyle);
  if (found == templatesPublication_->motionStyles.end()) return;  // ruling 1: a pack with no `motion` block, no style
  auto styled = styledLookup(revision.definition, found->second);
  if (!styled) {
    // Review T9-I2: a miss never resolves here. The worker builds it; the revision waits.
    requestStyle(revision.definition, found->second);
    revision.stylePending = true;
    revision.stylePendingSinceMs = monotonicMs_();
    revision.styledKey = found->second->packId + "@" + found->second->packVersion;
    return;
  }
  if (styled == revision.definition) return;  // ruling 2: nothing to style, today's revision
  revision.styled = std::move(styled);
  revision.styledKey = found->second->packId + "@" + found->second->packVersion;
  revision.authoredEntrance = revision.entrance;
  revision.authoredExit = revision.exit;
  // Spec 8.1.7: the choreography alone carries the graphic.
  revision.entrance = GraphicsTransition{};
  revision.exit = GraphicsTransition{};
}

bool GraphicsInstances::readRevision(const Json& request, Revision& revision) {
  // The resolved show palette (row override -> show palette) replaces the whole
  // map; null clears it. Compatibility looks keep drawing from their appearance.
  if (const auto* palette = request.get("palette")) {
    if (!graphicsPaletteValid(*palette)) return false;
    revision.palette = revision.definition && palette->isObject() && !palette->asObject().empty() ? *palette : Json{};
  }
  if(const auto* image=request.get("image")) {
    if(image->isNull()) {revision.image.reset();revision.imageReference=Json{};}
    else {
      if(!image->isObject() || image->asObject().size()!=3 ||
          (revision.definition && !revision.definition->assets().count("logo"))) return false;
      const auto version=image->getNumber("templateVersion");
      if(version<1 || version>std::numeric_limits<int>::max() || std::floor(version)!=version) return false;
      const auto package=templatesPublication_->definitions.find({image->getString("templateId"),int(version)});
      if(package==templatesPublication_->definitions.end()) return false;
      const auto asset=package->second->assets().find(image->getString("assetId"));
      if(asset==package->second->assets().end()) return false;
      revision.image=asset->second;revision.imageReference=*image;
    }
  }
  if (const auto* placement = request.get("placement")) {
    if (!GraphicsPlacement::read(*placement,revision.placement)) return false;
  }
  if (const auto* animations = request.get("animations"); animations && !readAnimations(*animations, revision)) return false;
  // Pack motion style (#1420 Task 9): a pack id, or null for none; absent keeps the current one.
  // apply() refuses a bad one by name first (motionStyleRefusal); applyMotionStyle resolves it.
  if (const auto* style = request.get("motionStyle")) {
    if (!motionStyleRefusal(*style).empty()) return false;
    revision.motionStyle = style->isString() ? style->asString() : std::string{};
  }
  if (const auto* fields = request.get("fields")) {
    if (!fields->isObject()) return false;
    if (revision.definition) {
      auto values = revision.templateFields.asObject(); for (const auto& [key, value] : fields->asObject()) values[key] = value;
      std::string error; Json merged{std::move(values)};
      if (!revision.definition->validateFields(merged, false, error)) return false;
      revision.templateFields = std::move(merged);
      revision.name = revision.templateFields.getString("name"); revision.title = revision.templateFields.getString("title");
    } else for (const auto& [key, value] : fields->asObject()) {
      if (!value.isString()) return false;
      if (key == "name" && value.asString().size() <= 256) revision.name = value.asString();
      else if (key == "title" && value.asString().size() <= 512) revision.title = value.asString();
      else return false;
    }
  }
  if (const auto* style = request.get("style")) {
    if (!style->isObject()) return false;
    if (revision.definition) for (const auto& [key, _] : style->asObject()) {
      static const std::set<std::string> supported{"version", "anchor", "fontFamily", "nameColor", "titleColor", "backgroundColor", "accentColor", "backgroundOpacity", "safeOffsetX", "safeOffsetY"};
      if (!supported.count(key)) return false;
    }
    auto& a = revision.appearance;
    const std::map<std::string, std::string*> strings{
        {"preset", &a.preset}, {"anchor", &a.anchor}, {"fontFamily", &a.fontFamily},
        {"nameColor", &a.nameColor}, {"titleColor", &a.titleColor},
        {"backgroundColor", &a.backgroundColor}, {"accentColor", &a.accentColor}};
    const std::map<std::string, double*> numbers{
        {"nameSize", &a.nameSize}, {"titleSize", &a.titleSize}, {"backgroundOpacity", &a.backgroundOpacity},
        {"padding", &a.padding}, {"width", &a.width}, {"cornerRadius", &a.cornerRadius},
        {"safeOffsetX", &a.safeOffsetX}, {"safeOffsetY", &a.safeOffsetY}, {"logoScale", &a.logoScale}};
    for (const auto& [key, value] : style->asObject()) {
      if (const auto found = strings.find(key); found != strings.end()) {
        if (!value.isString()) return false;
        *found->second = value.asString();
      } else if (const auto found = numbers.find(key); found != numbers.end()) {
        if (!value.isNumber()) return false;
        *found->second = value.asNumber();
      } else if (key == "showLogo") {
        if (!value.isBool()) return false;
        a.showLogo = value.asBool();
      } else if (key != "version" || !value.isNumber() || value.asNumber() != 1) return false;
    }
    if (!a.valid()) return false;
  }
  if (const auto* source = request.get("sourceId")) {
    if (!source->isString() || source->asString().size() > 256) return false;
    revision.sourceId = source->asString();
    if (revision.sourceId.empty()) revision.binding.reset();
  }
  if (const auto* binding = request.get("binding")) {
    if (binding->isNull()) {
      if (!request.getString("sourceId").empty()) return false;
      revision.binding.reset(); revision.sourceId.clear();
    } else {
      const auto identity = GraphicsSourceCatalog::read(*binding);
      if (!identity || (request.get("sourceId") && request.getString("sourceId") != identity->sourceId)) return false;
      revision.binding = *identity; revision.sourceId = identity->sourceId;
    }
  }
  std::string error;
  if(revision.definition && !revision.definition->validateFields(revision.templateFields,false,error)) return false;
  revision.fieldsReady = revision.definition ? revision.definition->validateFields(revision.templateFields, true, error) : !revision.name.empty();
  return revision.sourceId.empty() || (revision.binding && revision.binding->sourceId == revision.sourceId);
}

void GraphicsInstances::hashRevision(const std::string& templateId, Revision& revision) {
  std::string definitionHash;
  Json::Array availableAssets;
  if (revision.definition) {
    static constexpr char hex[] = "0123456789abcdef";
    for (const auto byte : revision.definition->hash()) { definitionHash += hex[byte >> 4]; definitionHash += hex[byte & 15]; }
    for (const auto& asset : revision.definition->assets()) availableAssets.emplace_back(asset.first + ":" + asset.second->sha256);
  }
  const bool wholeGraphicMotion = revision.definition && revision.definition->motionSummary().layered && revision.layerMotion == "whole";
  Json::Object content{{"templateId", templateId}, {"templateVersion", revision.definition ? revision.definition->version() : 1},
      {"name", revision.name}, {"title", revision.title}, {"style", styleState(revision.appearance)},
      {"binding", revision.binding ? contracts::toJson(*revision.binding) : Json{}},
      {"definitionHash", definitionHash},
      {"availableAssets", std::move(availableAssets)},{"imageHash",revision.image?revision.image->sha256:""},
      {"templateFields", revision.templateFields}};
  // Whole-graphic opacity must fade a flattened raster. Its lease cannot adopt an atlas.
  if (wholeGraphicMotion) content["wholeGraphicMotion"] = true;
  // Pack motion style (#1420 Task 9): only when the style applied, so every unstyled identity
  // (no style, layers "whole", a pack without `motion`, a legacy template) is unchanged.
  if (revision.styled) content["motionStyle"] = revision.styledKey;
  // A waiting revision (review T9-I2) is never prepared: its identity matches nothing.
  else if (revision.stylePending) content["motionStylePending"] = revision.styledKey;
  // Absent for a revision without a palette, so pre-palette identities are unchanged.
  if (!revision.palette.isNull()) content["palette"] = revision.palette;
  // Tile plates (P4): the compact copy is part of the plate's content. Absent
  // for every other graphic, so their identities are unchanged.
  if (revision.compact) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string compactHash;
    for (const auto byte : revision.compact->contentHash) { compactHash += hex[byte >> 4]; compactHash += hex[byte & 15]; }
    content["compact"] = std::move(compactHash);
  }
  const auto serialized = Json(std::move(content)).stringify();
  revision.contentHash = modules::hashing::sha256(reinterpret_cast<const uint8_t*>(serialized.data()), serialized.size());
  if (revision.definition) {
    const auto& a = revision.appearance;
    const auto alpha = unsigned(std::lround(a.backgroundOpacity * 255)); static constexpr char hex[] = "0123456789ABCDEF";
    const auto background = a.backgroundColor + hex[alpha >> 4] + hex[alpha & 15];
    auto input = std::make_shared<GraphicsTemplateInput>(); input->definition = drawnDefinition(revision); input->logo = revision.image; input->fields = revision.templateFields; input->placement=revision.placement;
    input->brand = graphicsBrand(a, background, revision.definition->assets().count("logo") != 0, revision.palette);
    input->wholeGraphicMotion = wholeGraphicMotion;
    revision.templateInput = std::move(input);
  }
}

bool GraphicsInstances::revisionCapacity(const std::string& id,const Revision& candidate) const {
  // A tile plate's compact copy is a resident revision of its own (P4).
  std::set<std::array<uint8_t,32>> keys;
  const auto add=[&](const Revision& revision) {keys.insert(revision.contentHash);if(revision.compact) keys.insert(revision.compact->contentHash);};
  add(candidate);
  for(const auto& [instanceId,instance]:instances_) {
    if(instanceId!=id) add(*instance.draft);
    for(const auto& revision:{instance.cue,instance.pendingCue,instance.program,instance.clockProgramPending}) if(revision) add(*revision);
  }
  return keys.size()<=kMaxRevisionKeys;
}

bool GraphicsInstances::nodeCapacity(const std::string& id,const Revision& candidate) const {
  const auto nodes=[](const Revision& revision) -> size_t {
    if(!revision.definition) return 8; // conservative legacy primitive bound
    size_t total=0;
    const auto visit=[&](const auto& self,const Json& layers)->void {
      for(const auto& layer:layers.asArray()) {++total;if(const auto* children=layer.get("children")) self(self,*children);}
    };
    visit(visit,*revision.definition->document().get("layers"));return total;
  };
  // A tile plate carries its compact copy's nodes too (P4).
  const auto count=[&](const Revision& revision) -> size_t {return nodes(revision)+(revision.compact?nodes(*revision.compact):0);};
  size_t total=0;bool found=false;
  for(const auto& [instanceId,instance]:instances_) {
    size_t maximum=count(*instance.draft);
    for(const auto& revision:{instance.cue,instance.pendingCue,instance.program}) if(revision) maximum=std::max(maximum,count(*revision));
    if(instanceId==id) {maximum=std::max(maximum,count(candidate));found=true;}
    total+=maximum;
  }
  if(!found) total+=count(candidate);
  return total<=kMaxTemplateNodes;
}

bool GraphicsInstances::finish(const std::string& id, bool accepted, const std::string& reason) {
  lastResult_ = Json::Object{{"clientId",pendingClient_},{"requestId", id}, {"accepted", accepted}, {"reason", reason}};
  if (const auto found = instances_.find(pendingInstance_); found != instances_.end()) {
    auto result = lastResult_.asObject(); result["instanceId"] = found->first;
    result["currentRevision"] = double(found->second.draft->number);
    lastResult_ = std::move(result);
  }
  if (!pendingThumbnailKey_.empty()) { auto result = lastResult_.asObject(); result["thumbnailKey"] = pendingThumbnailKey_; lastResult_ = std::move(result); }
  if (!lastReplaced_.empty() || !lastSuspended_.empty()) {
    auto result = lastResult_.asObject();
    const auto list = [](const std::vector<std::string>& ids) { Json::Array out; for (const auto& id : ids) out.emplace_back(id); return out; };
    if (!lastReplaced_.empty()) result["replacedInstanceIds"] = list(lastReplaced_);
    if (!lastSuspended_.empty()) result["suspendedInstanceIds"] = list(lastSuspended_);
    lastResult_ = std::move(result);
  }
  if (lastGroupResult_.isObject()) {
    // graphics-group-trigger (P4): the per-member lists on the result and the operation record.
    auto result = lastResult_.asObject();
    for (const auto& [key, value] : lastGroupResult_.asObject()) result[key] = value;
    lastResult_ = std::move(result);
  }
  if (!pendingFingerprint_.empty()) {
    operations_.push_back({pendingClient_, id, std::move(pendingFingerprint_), lastResult_,monotonicMs_()});
    if (operations_.size() > 256) operations_.pop_front();
  }
  publish();
  return accepted;
}

bool GraphicsInstances::apply(const Json& command) {
  updateTemplates();
  absorbMotionStyles();
  updateClocks();
  advanceAnimations();
  pendingFingerprint_.clear(); pendingClient_.clear(); pendingInstance_.clear(); pendingThumbnailKey_.clear();
  lastReplaced_.clear(); lastSuspended_.clear(); lastGroupResult_ = Json{};
  const auto type = command.getString("type");
  const auto* body = command.get("graphics");
  if (!body || !body->isObject()) return finish("", false, "missing-graphics-request");
  const auto requestId = body->getString("requestId");
  if (!contracts::validateGraphicsOperationIdentity(*body) || !validId(requestId) || body->getNumber("schemaVersion", 0) != 1)
    return finish(requestId.substr(0, 64), false, "invalid-graphics-request");
  if (body->getString("coreEpoch") != epoch_) return finish(requestId, false, "core-epoch-conflict");
  pendingClient_ = body->getString("clientId");
  pendingInstance_ = body->getString("instanceId");
  if (!validId(pendingClient_)) return finish(requestId, false, "invalid-client-id");
  // Bound before serializing a dedup fingerprint, and refuse unsupported knobs.
  static const std::set<std::string> common{"schemaVersion", "requestId", "clientId", "coreEpoch", "instanceId", "expectedRevision"};
  static const std::map<std::string, std::set<std::string>> actionKeys{
      {"graphics-instance-create", {"templateId", "templateVersion", "scope", "sceneId", "sceneIds", "exceptSceneIds", "followScene", "tieOrder", "sourceId", "fields", "style", "palette", "motionStyle", "animations", "binding", "placement", "image", "slot", "stack", "slotGroup", "tile"}},
      {"graphics-instance-update", {"label", "rackOrder", "templateVersion", "sourceId", "fields", "style", "palette", "motionStyle", "target", "animations", "binding", "placement", "image", "slot", "stack", "slotGroup", "scope", "sceneId", "sceneIds", "exceptSceneIds", "followScene", "tieOrder", "tile", "whileUndrawn"}},
      {"graphics-instance-cue", {"rideTake", "cueOwner"}}, {"graphics-instance-trigger", {"action", "target", "cueOwner"}},
      {"graphics-clock-control", {"action","configuration","expectedClockRevision"}},
      {"graphics-instance-remove", {}}, {"graphics-program-clear", {"channel"}},
      {"graphics-automation-configure", {"configuration", "expectedAutomationRevision"}}, {"graphics-automation-control", {"action", "mode", "expectedAutomationRevision", "expectedActivationRevision"}},
      {"graphics-authority-set", {"family", "authority"}},
      {"graphics-template-install", {"manifest", "packageRoot", "packRoot"}}, {"graphics-template-list", {"includeThumbnails", "palette"}},
      {"graphics-template-remove", {"templateId", "templateVersion"}},
      {"graphics-template-thumbnail", {"subjectId", "templateId", "templateVersion", "fields", "style", "palette", "motionStyle", "image", "retainSubjects"}},
      {"graphics-slots-configure", {"replaceTiming", "lowerThirdSuspendsTileNames"}},
      {"graphics-cut-ties", {"sceneId", "suppressEntries"}},
      {"graphics-group-trigger", {"slotGroup", "action", "excludeIds"}}};
  const auto allowed = actionKeys.find(type);
  if (allowed == actionKeys.end()) return finish(requestId, false, "unsupported-graphics-command");
  for (const auto& [key, value] : body->asObject()) {
    if (!common.count(key) && !allowed->second.count(key)) return finish(requestId, false, "unsupported-request-field");
    if(key=="subjectId") {if(!value.isString() || !validId(value.asString())) return finish(requestId,false,"invalid-thumbnail-subject");}
    else if(key=="retainSubjects") {
      if(!value.isArray() || value.asArray().size()>GraphicsInstanceThumbnails::kMaxSubjects) return finish(requestId,false,"invalid-thumbnail-retain");
      for(const auto& item:value.asArray()) if(!item.isString() || !validId(item.asString())) return finish(requestId,false,"invalid-thumbnail-retain");
    }
    else if(key=="includeThumbnails") {if(!value.isBool()) return finish(requestId,false,"invalid-thumbnail-demand");}
    else if(key=="rideTake") {if(!value.isBool()) return finish(requestId,false,"invalid-ride-take");}
    else if(key=="stack") {if(!value.isBool()) return finish(requestId,false,"invalid-slot");}
    else if(key=="slot") {if(!value.isString() || !parseGraphicsSlot(value.asString())) return finish(requestId,false,"invalid-slot");}
    // Group Show leaves these members alone (P4 N3): at most kMaxGraphicsInstances valid, distinct ids.
    else if(key=="excludeIds") {
      if(type!="graphics-group-trigger" || !value.isArray() || value.asArray().size()>kMaxGraphicsInstances) return finish(requestId,false,"invalid-group-trigger");
      std::set<std::string> seen;
      for(const auto& item:value.asArray()) if(!item.isString() || !validId(item.asString()) || !seen.insert(item.asString()).second) return finish(requestId,false,"invalid-group-trigger");
    }
    else if(key=="slotGroup") {if(!value.isString() || !validId(value.asString())) return finish(requestId,false,type=="graphics-group-trigger"?"invalid-group-trigger":"invalid-slot-group");}
    // Tile plates (P4): the shape here, the rest in readGraphicsTileBinding.
    else if(key=="tile") {if(!value.isNull() && !value.isObject()) return finish(requestId,false,"invalid-tile-binding");}
    else if(key=="whileUndrawn") {if(!value.isBool()) return finish(requestId,false,"invalid-tile-binding");}
    else if(key=="replaceTiming") {if(!value.isString() || (value.asString()!="overlap" && value.asString()!="wait")) return finish(requestId,false,"invalid-slot-settings");}
    // Scene ties (P3): lists are arrays and followScene a bool; contents are
    // checked by readGraphicsSceneTies.
    else if(key=="sceneIds" || key=="exceptSceneIds") {if(!value.isArray()) return finish(requestId,false,"invalid-scope");}
    else if(key=="followScene") {if(!value.isBool()) return finish(requestId,false,"invalid-scope");}
    else if(key=="tieOrder") {if(!value.isNumber()) return finish(requestId,false,"invalid-scope");}
    // graphics-cut-ties (P3 Task 3): a bool, and a scene id with no NUL.
    else if(key=="suppressEntries") {if(!value.isBool()) return finish(requestId,false,"invalid-cut-ties");}
    else if(key=="sceneId" && type=="graphics-cut-ties") {
      if(!value.isString() || value.asString().size()>256 || value.asString().find('\0')!=std::string::npos) return finish(requestId,false,"invalid-cut-ties");
    }
    else if(key=="lowerThirdSuspendsTileNames") {if(!value.isBool()) return finish(requestId,false,"invalid-slot-settings");}
    else if (key == "cueOwner") {
      if (!value.isString() || !validId(value.asString()))
        return finish(requestId, false, "invalid-cue-owner");
    }
    else if (key == "manifest") {
      if (!value.isString() || value.asString().empty() || value.asString().size() > 256 * 1024)
        return finish(requestId, false, "template-manifest-size");
    } else if (key == "packageRoot" || key == "packRoot") {
      if (!value.isString() || value.asString().size() > 2048 || value.asString().find('\0') != std::string::npos)
        return finish(requestId, false, "graphics-package-root-invalid");
    } else if(key=="image") {if(!value.isNull() && (!value.isObject() || value.asObject().size()!=3)) return finish(requestId,false,"invalid-graphics-image");}
    else if (key == "palette") {if (!graphicsPaletteValid(value)) return finish(requestId, false, "invalid-graphics-palette");}
    else if (key == "motionStyle") {if (const auto refusal = motionStyleRefusal(value); !refusal.empty()) return finish(requestId, false, refusal);}
    else if (key == "configuration") {
      if(type=="graphics-automation-configure") {std::vector<GraphicsAutomation::Rule> rules;Json texts;std::string error;if(!GraphicsAutomation::readConfiguration(value,rules,texts,error)) return finish(requestId,false,error);}
      else {GraphicsClockConfig config;if(!GraphicsClockConfig::read(value,config)) return finish(requestId,false,"invalid-clock-configuration");}
    } else if (key == "placement") {
      std::optional<GraphicsPlacement> parsed; if (!GraphicsPlacement::read(value,parsed)) return finish(requestId,false,"invalid-placement");
    } else if (key == "binding") {
      if (!value.isNull() && !GraphicsSourceCatalog::read(value)) return finish(requestId, false, "invalid-source-binding");
    } else if (key == "animations") {
      Revision parsed;
      if (!readAnimations(value, parsed)) return finish(requestId, false, "invalid-animations");
    } else if (key == "fields" || key == "style") {
      if (!value.isObject() || value.asObject().size() > (key == "fields" ? 32 : 24)) return finish(requestId, false, "invalid-fields-or-style");
      size_t bytes = 0;
      for (const auto& [field, item] : value.asObject())
        if ((bytes += field.size() + (item.isString() ? item.asString().size() : 32)) > 32768 || field.size() > 64 ||
            (item.isString() ? item.asString().size() > (key == "fields" ? 4096 : 512) :
            !(item.isBool() || (item.isNumber() && std::isfinite(item.asNumber())))))
          return finish(requestId, false, "invalid-fields-or-style");
    } else if (key == "schemaVersion" || key == "rackOrder" || key == "expectedRevision" || key == "expectedClockRevision" || key == "expectedAutomationRevision" || key == "expectedActivationRevision" || key == "templateVersion") {
      if (!value.isNumber() || !std::isfinite(value.asNumber()) || std::floor(value.asNumber()) != value.asNumber() ||
          value.asNumber() < 0 || value.asNumber() > 9007199254740991.)
        return finish(requestId, false, "invalid-revision");
    } else if (!value.isString() || value.asString().size() > 256) return finish(requestId, false, "invalid-request-value");
  }
  // Install bytes are copied once for bounded retry identity, never parsed,
  // hashed or re-escaped on the frame/control owner.
  while(!operations_.empty() && monotonicMs_()-operations_.front().admittedMs>300000) operations_.pop_front();
  const auto fingerprint = type + ":" + (type == "graphics-template-install" ? body->getString("manifest") + '\0' + body->getString("packageRoot") + '\0' + body->getString("packRoot") : body->stringify());
  for (const auto& previous : operations_) if (previous.clientId == pendingClient_ && previous.requestId == requestId) {
    if (previous.fingerprint != fingerprint) return finish(requestId, false, "request-id-reused");
    lastResult_ = previous.result; publish();
    return lastResult_.get("accepted")->asBool();
  }
  pendingFingerprint_ = fingerprint;
  if (type == "graphics-template-list") {
    // palette (slice 11): library thumbnails render in the show palette the Builder shows.
    const auto* palette=body->get("palette");
    if(const auto* demand=body->get("includeThumbnails");demand && demand->asBool() && !templates_.requestThumbnails(palette?*palette:Json{})) return finish(requestId,false,"template-library-busy");
    return finish(requestId, true, "template-catalog-observed");
  }
  if (type == "graphics-template-thumbnail") {
    // Row thumbnails (P2): a row's template + fields rendered off Program by the
    // package worker. No instance, no revision clock, no Program state.
    if (const auto* retain = body->get("retainSubjects")) {
      // Prune-only form (final review I1): the shell names the rows it still shows;
      // every other subject leaves the snapshot and its cached picture is released.
      if (body->get("subjectId") || body->get("templateId")) return finish(requestId, false, "invalid-thumbnail-retain");
      std::set<std::string> keep;
      for (const auto& item : retain->asArray()) keep.insert(item.asString());
      return finish(requestId, true, templates_.retainInstanceThumbnails(keep));
    }
    if (!body->get("subjectId")) return finish(requestId, false, "invalid-thumbnail-subject");
    const auto templateId = body->getString("templateId");
    // The same seed graphics-instance-create uses, so the key is Program's content hash.
    Revision revision;
    if (const auto refusal = seedRevision(templateId, body->getNumber("templateVersion", 0), revision); !refusal.empty())
      return finish(requestId, false, refusal);
    if (!readRevision(*body, revision)) return finish(requestId, false, "invalid-fields-or-style");
    applyMotionStyle(revision);
    // Review T9-I2: the style is resolving off this thread; a retryable refusal (the shell's
    // transient thumbnail backoff), never a key for the wrong picture.
    if (revision.stylePending) return finish(requestId, false, "graphics-motion-style-preparing");
    hashRevision(templateId, revision);
    static constexpr char hex[] = "0123456789abcdef";
    for (const auto byte : revision.contentHash) { pendingThumbnailKey_ += hex[byte >> 4]; pendingThumbnailKey_ += hex[byte & 15]; }
    const auto result = templates_.requestInstanceThumbnail({pendingThumbnailKey_, body->getString("subjectId"), revision.templateInput,
        revision.appearance, revision.name, revision.title});
    return finish(requestId, result == "thumbnail-queued" || result == "thumbnail-cached", result);
  }
  if (type == "graphics-template-install" && body->get("packRoot")) {
    // A style pack (graphics styles 6.2): one queued install of every template
    // the pack lists, after the pack lint. Never mixed with a single manifest.
    if (body->get("manifest") || body->get("packageRoot")) return finish(requestId, false, "graphics-pack-root-invalid");
    const auto reason = templates_.submitPack(pendingClient_, requestId, body->getString("packRoot"));
    return finish(requestId, reason == "template-install-queued", reason);
  }
  if (type == "graphics-template-install") {
    const auto reason = templates_.submit(pendingClient_, requestId, body->getString("manifest"), body->getString("packageRoot"));
    return finish(requestId, reason == "template-install-queued", reason);
  }
  if (type == "graphics-template-remove") {
    const auto templateId = body->getString("templateId");
    const auto version = body->getNumber("templateVersion", 0);
    if (version < 1 || version > std::numeric_limits<int>::max()) return finish(requestId, false, "template-not-found");
    if (GraphicsTemplateRegistry::builtIn(templateId, int(version))) return finish(requestId, false, "template-built-in");
    // In-use is decided here, where instances live: any cued, Program or hidden
    // revision whose definition or image reference names this exact version.
    if (templateInUse(templateId, int(version))) return finish(requestId, false, "template-in-use");
    const auto reason = templates_.remove(templateId, int(version));
    updateTemplates();
    return finish(requestId, reason == "template-removed", reason);
  }
  if(type == "graphics-automation-configure") {
    const auto* config=body->get("configuration");if(!config) return finish(requestId,false,"missing-graphics-automation-configuration");
    std::vector<GraphicsAutomation::Rule> rules;Json texts;std::string error;
    if(!GraphicsAutomation::readConfiguration(*config,rules,texts,error)) return finish(requestId,false,error);
    for(const auto& rule:rules) {
      const auto target=instances_.find(rule.instanceId);
      if(target==instances_.end()) return finish(requestId,false,"graphics-automation-target-missing");
      const auto& instance=target->second;
      const auto family=instance.draft->definition?instance.draft->definition->document().getString("family"):"lower-third";
      if(family!="lower-third" || (instance.ties.scoped() && !instance.ties.ties(rule.sceneId))) return finish(requestId,false,"graphics-automation-scope-or-family-conflict");
    }
    for(const auto& [_,value]:texts.asObject()) {
      auto binding=GraphicsSourceCatalog::read(*value.get("binding"));
      if(!binding || !sources_->contains(*binding)) return finish(requestId,false,"graphics-automation-source-text-generation-mismatch");
    }
    std::vector<std::string> owned;for(const auto& [id,_]:instances_) if(automation_.owns(id)) owned.push_back(id);
    const auto previousRevision=automation_.revision();
    const bool accepted=automation_.configure(*config,uint64_t(body->getNumber("expectedAutomationRevision",0)),error);
    if(accepted && automation_.revision()!=previousRevision) for(const auto& id:owned) instances_.at(id).showPending=instances_.at(id).updatePending=false;
    return finish(requestId,accepted,accepted?"graphics-automation-configured-unarmed":error);
  }
  if(type == "graphics-automation-control") {
    std::string error;const auto action=body->getString("action");
    if(action=="arm" && !automation_.acceptsArming(uint64_t(body->getNumber("expectedAutomationRevision",0)),uint64_t(body->getNumber("expectedActivationRevision",0)),body->getString("mode"))) return finish(requestId,false,"graphics-automation-arming-conflict");
    if(action=="enable-automatic" && (body->getString("mode")!="automatic" || !automation_.acceptsActivation(uint64_t(body->getNumber("expectedAutomationRevision",0)),uint64_t(body->getNumber("expectedActivationRevision",0))))) return finish(requestId,false,"graphics-automation-arming-conflict");
    const auto requestedId=body->getString("instanceId");
    if(!requestedId.empty() && std::none_of(automation_.rules().begin(),automation_.rules().end(),[&](const auto& rule){return rule.instanceId==requestedId;})) return finish(requestId,false,"graphics-automation-target-missing");
    std::vector<std::string> owned;for(const auto& [id,_]:instances_) if(automation_.owns(id) && (requestedId.empty()||requestedId==id)) owned.push_back(id);
    const bool accepted=automation_.control(action,body->getString("mode"),body->getString("instanceId"),sources_->status()=="available",error);
    if(accepted && (action=="disarm" || action=="hold" || action=="set-mode" || action=="hide-automatic")) {
      for(const auto& id:owned) {
        auto& instance=instances_.at(id);instance.showPending=instance.updatePending=false;
        if(action=="hide-automatic") {endProgramPresence(instance);instance.timeline.clear(); instance.layered.clear();instance.program.reset();instance.programResource.reset(); instance.programCompactResource.reset();instance.currentlyComposed=false;instance.visibility="hidden";}
      }
      if(action=="hide-automatic") automation_.clear();
    }
    return finish(requestId,accepted,accepted?"graphics-automation-control-accepted":error);
  }
  if(type == "graphics-authority-set") {
    const auto family=body->getString("family"),authority=body->getString("authority");
    if((family!="lower-third" && family!="bug") || (authority!="legacy" && authority!="instances")) return finish(requestId,false,"invalid-graphics-authority");
    if(authority=="instances") managedFamilies_.insert(family);
    else {
      for(auto& [_,instance]:instances_) {
        const auto definition=instance.draft->definition;
        if((definition?definition->document().getString("family"):"lower-third")!=family) continue;
        endProgramPresence(instance);instance.program.reset();instance.clockProgramPending.reset();instance.programResource.reset(); instance.programCompactResource.reset();instance.timeline.clear(); instance.layered.clear();
        instance.awaitingEntrance=instance.showPending=instance.updatePending=instance.currentlyComposed=false;instance.visibility="hidden";instance.firstDrawSubmittedFrame=0;
      }
      if(family=="lower-third") automation_.clear();
      managedFamilies_.erase(family);
    }
    return finish(requestId,true,"graphics-authority-selected");
  }
  if (type == "graphics-program-clear") {
    if(body->getString("channel")=="all") automation_.clear();
    // This compatibility slice supports an explicit all-graphics clear only.
    // Do not silently interpret a selective channel request as clearing all.
    if (body->getString("channel") != "all") return finish(requestId, false, "unsupported-channel");
    for (auto& [_, instance] : instances_) instance.suspendedBy.clear();  // nothing restores during a clear
    bool holdRefused = false;
    for (auto& [_, instance] : instances_) {
      // Scene ties (P3): Clear all is a manual Hide, so tied rows in their
      // scenes stay down until Program next enters their set.
      if (instance.ties.followScene && instance.ties.follows(programSceneId_)) {
        instance.tieHiddenUntilEntry = true;
        // A Tile names group stays down as a group (W6 Task 6.2 fix round 2). Clear all still clears when the hold table is
        // full (fix round 3): the reason says so instead of a silent drop.
        if (!instance.slotGroup.empty() && !holdGroup(instance.slotGroup)) holdRefused = true;
      }
      endProgramPresence(instance);
      instance.program.reset(); instance.clockProgramPending.reset(); instance.awaitingEntrance=false; instance.programResource.reset(); instance.programCompactResource.reset(); instance.showPending = instance.updatePending = false;
      instance.firstDrawSubmittedFrame = 0;
      instance.timeline.clear(); instance.layered.clear(); instance.awaitingEntrance=false; instance.visibility = "hidden";
      instance.entranceHeld = false;  // a held Smart move entrance is cleared, never shown later
    }
    return finish(requestId, true, holdRefused ? "cleared-group-holds-full" : "cleared");
  }
  if (type == "graphics-slots-configure") {
    // Per-show slot settings (P2): both keys required. Nothing on Program
    // changes; a new setting applies from the next slot claim.
    const auto* timing = body->get("replaceTiming");
    const auto* suspends = body->get("lowerThirdSuspendsTileNames");
    if (!timing || !suspends) return finish(requestId, false, "invalid-slot-settings");
    slotSettings_.waitForExit = timing->asString() == "wait";
    slotSettings_.lowerThirdSuspendsTileNames = suspends->asBool();
    slotSettings_.configured = true;
    ++slotSettings_.revision;
    return finish(requestId, true, "graphics-slots-configured");
  }
  if (type == "graphics-cut-ties") {
    // Scene ties (P3 ruling 4): the shell cues a PlayOutOthers layout, so the
    // next cut into that scene enters no tied rows. Both keys required; the
    // pair ""/false clears. Program is unchanged; any cut spends it.
    const auto* scene = body->get("sceneId");
    const auto* suppress = body->get("suppressEntries");
    if (!scene || !suppress || (scene->asString().empty() && suppress->asBool()))
      return finish(requestId, false, "invalid-cut-ties");
    nextCutSceneId_ = scene->asString();
    nextCutSuppress_ = suppress->asBool();
    return finish(requestId, true, "graphics-cut-ties-set");
  }
  if (type == "graphics-group-trigger") {
    // Tile plates (P4): show or hide a whole Tile names group in one apply
    // (GraphicsInstancesTileNames.cpp). No instanceId.
    return applyGroupTrigger(requestId, *body);
  }
  const auto id = body->getString("instanceId");
  if (!validId(id)) return finish(requestId, false, "invalid-instance-id");
  if (socialReviewId(id)) {
    const auto intent = body->getString("action");
    const bool stop = type == "graphics-instance-trigger" && (intent == "hide" || intent == "clear");
    if (!stop && pendingClient_ != "graphics-social-review")
      return finish(requestId, false, "social-graphics-require-operator-review");
    if (type == "graphics-instance-cue" &&
        (!body->get("rideTake") || body->get("rideTake")->asBool() || body->get("cueOwner")))
      return finish(requestId, false, "social-graphics-private-cue-only");
    if (type == "graphics-instance-trigger" && intent == "show" && body->getString("target") != "cue")
      return finish(requestId, false, "social-graphics-require-prepared-cue");
  }
  auto found = instances_.find(id);
  if (type == "graphics-instance-create") {
    if (found != instances_.end()) return finish(requestId, false, "instance-already-exists");
    if (instances_.size() >= kMaxGraphicsInstances) return finish(requestId, false, "instance-capacity");
    const auto templateId = body->getString("templateId");
    Revision revision;
    if (const auto refusal = seedRevision(templateId, body->getNumber("templateVersion", 0), revision); !refusal.empty())
      return finish(requestId, false, refusal);
    Instance instance;
    instance.id = id; instance.templateId = templateId;instance.label=templateId;instance.rackOrder=int(instances_.size());
    if (const auto refusal = readGraphicsSceneTies(*body, instance.scope, instance.ties); !refusal.empty())
      return finish(requestId, false, refusal);
    // Slots (P2): absent slot = free, absent stack = false. slotGroup names a
    // Tile names group and is meaningless anywhere else.
    if (const auto* slot = body->get("slot")) instance.slot = *parseGraphicsSlot(slot->asString());
    if (const auto* stack = body->get("stack")) instance.stack = stack->asBool();
    instance.slotGroup = body->getString("slotGroup");
    if (!instance.slotGroup.empty() && instance.slot != GraphicsSlot::TileNames) return finish(requestId, false, "invalid-slot-group");
    revision.number = revisionClock_ + 1;
    if (!readRevision(*body, revision)) return finish(requestId, false, "invalid-fields-or-style");
    if (revision.binding && !sources_->contains(*revision.binding)) return finish(requestId, false, "source-identity-changed");
    applyMotionStyle(revision);
    // Tile plates (P4): a Tile names plate bound to a person names a compact
    // lower third, prepared beside the full plate.
    if (const auto refusal = readGraphicsTileBinding(*body, instance.stack ? GraphicsSlot::Free : instance.slot,
                                                     revision.binding.has_value(), instance.tile); !refusal.empty())
      return finish(requestId, false, refusal);
    if (instance.tile) {
      Revision compact;
      if (const auto refusal = buildCompactRevision(revision, *instance.tile, compact); !refusal.empty())
        return finish(requestId, false, refusal == "invalid-fields-or-style" ? refusal : "invalid-tile-binding");
      revision.fieldsReady = revision.fieldsReady && compact.fieldsReady;
      revision.compact = std::make_shared<const Revision>(std::move(compact));
    }
    if(!nodeCapacity(id,revision)) return finish(requestId,false,"graphics-bus-node-capacity");
    hashRevision(templateId, revision);
    if(!revisionCapacity(id,revision)) return finish(requestId,false,"graphics-resident-revision-capacity");
    revisionClock_ = revision.number;
    instance.draft = std::make_shared<const Revision>(std::move(revision));
    if (instance.draft->definition && (instance.draft->definition->document().getString("family")=="clock" || instance.draft->definition->document().getString("family")=="countdown") && instance.draft->templateFields.get("time")) {
      GraphicsClockConfig config;
      if (instance.draft->definition->document().getString("family")=="countdown") config.mode="countdown";
      instance.clockRequestedConfiguration=config.json();
      instance.clock=std::make_shared<GraphicsClockController>(config);
      auto waiting=std::make_shared<Revision>(*instance.draft); waiting->fieldsReady=false; instance.draft=waiting;
      instance.preparation="waiting-clock";
    }
    if (socialReviewId(id)) instance.socialExpiresAtMs = monotonicMs_() + 10000;
    instances_.emplace(id, std::move(instance));
    return finish(requestId, true, "created-hidden");
  }
  if (found == instances_.end()) return finish(requestId, false, "instance-not-found");
  auto& instance = found->second;
  const auto triggerTarget = type == "graphics-instance-trigger" ? body->getString("target") : "";
  if (type == "graphics-instance-trigger" && body->get("target") && (triggerTarget != "cue" || body->getString("action") != "show"))
    return finish(requestId, false, "invalid-trigger-target");
  if (triggerTarget == "cue" && !instance.cue) return finish(requestId, false, "cue-not-ready");
  const double expected = body->getNumber("expectedRevision", -1);
  const auto cueOwner = body->getString("cueOwner");
  if (!cueOwner.empty() && type == "graphics-instance-trigger") {
    if (body->getString("action") != "uncue") return finish(requestId, false, "invalid-cue-owner");
    if (instance.cueOwner != cueOwner || expected != static_cast<double>(instance.cueRequestedRevision))
      return finish(requestId, false, "cue-owner-conflict");
    clearCue(instance);
    return finish(requestId, true, "uncued");
  }
  if (!cueOwner.empty() && (instance.cued || instance.cue || instance.pendingCue))
    return finish(requestId, false, "preview-cue-already-exists");
  if (triggerTarget == "cue" && !instance.cueOwner.empty())
    return finish(requestId, false, "layout-cue-requires-guarded-take");
  const auto expectedIdentity = triggerTarget == "cue" ? instance.cue : instance.draft;
  if (expected != static_cast<double>(expectedIdentity->number)) return finish(requestId, false, "revision-conflict");
  if(type=="graphics-instance-update" && (body->get("scope") || body->get("sceneId") || body->get("sceneIds") ||
                                          body->get("exceptSceneIds") || body->get("followScene") || body->get("tieOrder"))) {
    // Scene tie metadata (P3): sent alone, fully replaces every tie field, never
    // bumps the revision and never touches Program, suspensions or occupancy.
    // Ties apply from the next cut. Checked before the rack and slot branches.
    static const std::set<std::string> metadataKeys{"schemaVersion","requestId","clientId","coreEpoch","instanceId","expectedRevision","target",
                                                    "scope","sceneId","sceneIds","exceptSceneIds","followScene","tieOrder"};
    for(const auto& [key,_]:body->asObject()) if(!metadataKeys.count(key)) return finish(requestId,false,"graphics-scene-tie-must-be-separate");
    if(body->getString("target")!="cue") return finish(requestId,false,"graphics-scene-tie-must-be-separate");
    if(const auto refusal=readGraphicsSceneTies(*body,instance.scope,instance.ties);!refusal.empty()) return finish(requestId,false,refusal);
    return finish(requestId,true,"graphics-scene-tie-updated");
  }
  const bool slotMetadata=type=="graphics-instance-update" && (body->get("slot") || body->get("stack") || body->get("slotGroup"));
  if(type=="graphics-instance-update" && !slotMetadata && (body->get("label") || body->get("rackOrder"))) {
    static const std::set<std::string> metadataKeys{"schemaVersion","requestId","clientId","coreEpoch","instanceId","expectedRevision","target","label","rackOrder"};
    for(const auto& [key,_]:body->asObject()) if(!metadataKeys.count(key)) return finish(requestId,false,"graphics-rack-metadata-must-be-separate");
    const auto label=body->getString("label",instance.label);const auto order=body->getNumber("rackOrder",instance.rackOrder);
    if(body->getString("target")!="cue" || label.empty() || label.size()>128 || order<0 || order>=instances_.size()) return finish(requestId,false,"invalid-graphics-rack-metadata");
    const auto previous=instance.rackOrder;
    for(auto& [otherId,other]:instances_) if(otherId!=id) {
      if(previous<order && other.rackOrder>previous && other.rackOrder<=order) --other.rackOrder;
      else if(previous>order && other.rackOrder>=order && other.rackOrder<previous) ++other.rackOrder;
    }
    instance.label=label;instance.rackOrder=int(order);return finish(requestId,true,"graphics-rack-metadata-updated");
  }
  if(slotMetadata) {
    // Slot metadata (P2): never bumps the revision and never touches Program.
    // An on-air instance keeps the slot it occupies until its next Show.
    static const std::set<std::string> metadataKeys{"schemaVersion","requestId","clientId","coreEpoch","instanceId","expectedRevision","target","slot","stack","slotGroup"};
    for(const auto& [key,_]:body->asObject()) if(!metadataKeys.count(key)) return finish(requestId,false,"graphics-slot-metadata-must-be-separate");
    if(body->getString("target")!="cue") return finish(requestId,false,"graphics-slot-metadata-must-be-separate");
    const auto* slotValue=body->get("slot");
    const auto slot=slotValue?*parseGraphicsSlot(slotValue->asString()):instance.slot;
    // Leaving Tile names drops the group unless one is sent (and refused).
    const auto group=body->get("slotGroup")?body->getString("slotGroup"):slot==GraphicsSlot::TileNames?instance.slotGroup:std::string{};
    if(!group.empty() && slot!=GraphicsSlot::TileNames) return finish(requestId,false,"invalid-slot-group");
    // A tile plate stays an effective Tile names graphic (P4): drop its tile first.
    const bool stack=body->get("stack")?body->get("stack")->asBool():instance.stack;
    if(instance.tile && (stack || slot!=GraphicsSlot::TileNames)) return finish(requestId,false,"invalid-tile-binding");
    instance.slot=slot;instance.slotGroup=group;instance.stack=stack;
    return finish(requestId,true,"graphics-slot-metadata-updated");
  }
  if(!automationApplying_ && (type=="graphics-instance-update" || type=="graphics-instance-cue" || type=="graphics-instance-trigger" || type=="graphics-instance-remove")) {
    if(automation_.owns(id)) instance.showPending=instance.updatePending=false;
    automation_.manual(id);
  }
  if (type == "graphics-clock-control") {
    if (!instance.clock) return finish(requestId,false,"instance-has-no-clock");
    const auto action=body->getString("action");
    if (action!="configure" && action!="start" && action!="pause" && action!="resume" && action!="reset") return finish(requestId,false,"invalid-clock-action");
    GraphicsClockConfig config;
    if (action=="configure") {
      if(body->getNumber("expectedClockRevision",-1)!=double(instance.clockConfigurationRevision)) return finish(requestId,false,"clock-configuration-conflict");
      const auto* value=body->get("configuration"); if(!value || !GraphicsClockConfig::read(*value,config)) return finish(requestId,false,"invalid-clock-configuration");
      if(!config.restoreRemainingSeconds && config.json().stringify()==instance.clockRequestedConfiguration.stringify()) return finish(requestId,true,"unchanged");
    }
    else if(body->get("configuration")) return finish(requestId,false,"unexpected-clock-configuration");
    const bool admitted=instance.clock->submit(action,config);
    if(admitted && action=="configure") { ++instance.clockConfigurationRevision; instance.clockRequestedConfiguration=config.json(); }
    return finish(requestId,admitted,admitted ? "clock-control-queued" : "clock-controller-busy");
  }
  if (type == "graphics-instance-update") {
    const auto target = body->getString("target");
    if (target != "cue" && target != "program") return finish(requestId, false, "invalid-target");
    // whileUndrawn (P4 ruling 6): a tile plate's rename that reaches Program
    // only while nothing of the plate is on screen. Only on a plate's Program
    // update; refused while the plate is drawn (its tile present or fading).
    const auto* whileUndrawnValue = body->get("whileUndrawn");
    const bool whileUndrawn = whileUndrawnValue && whileUndrawnValue->asBool();
    if (whileUndrawn) {
      if (target != "program" || !instance.tile) return finish(requestId, false, "invalid-tile-binding");
      if (tileDrawn(instance, monotonicMs_())) return finish(requestId, false, "graphics-plate-drawn");
    }
    // With no Program revision it is the P3 C2 undrawn refresh (one mechanism):
    // it replaces the draft only and keeps a pending Show or cut entry, so the
    // Show that is waiting airs the new name.
    const bool refreshUndrawn = whileUndrawn && !instance.program;
    if(instance.clock) if(const auto* fields=body->get("fields")) if(const auto* time=fields->get("time"))
      if(time->stringify()!=instance.draft->templateFields.get("time")->stringify()) return finish(requestId,false,"clock-time-controlled");
    Revision revision = *instance.draft;
    // The edits below read into the revision as authored; the style is re-applied after them.
    unstyle(revision);
    if(const auto* version=body->get("templateVersion")) {
      const auto value=version->asNumber();
      if(value<1 || value>2147483647.) return finish(requestId,false,"template-version-not-installed");
      if(!revision.definition) { if(value!=1) return finish(requestId,false,"template-version-not-installed"); }
      else {
        const auto found=templatesPublication_->definitions.find({instance.templateId,int(value)});
        if(found==templatesPublication_->definitions.end()) return finish(requestId,false,"template-version-not-installed");
        if(found->second->document().getString("family")!=revision.definition->document().getString("family")) return finish(requestId,false,"template-family-change-requires-new-instance");
        if (revision.definition != found->second) {
          revision.definition = found->second;
          auto fields = revision.definition->defaultFields().asObject();
          for (auto& [key, value] : fields) {
            const auto* previous = revision.templateFields.get(key);
            if (!previous) continue;
            const auto fallback = value;
            value = *previous;
            std::string error;
            if (!revision.definition->validateFields(Json(fields), false, error)) value = fallback;
          }
          revision.templateFields = std::move(fields);
          revision.name = revision.templateFields.getString("name");
          revision.title = revision.templateFields.getString("title");
        }
      }
    }
    if (!readRevision(*body, revision)) return finish(requestId, false, "invalid-fields-or-style");
    if (revision.binding && !sources_->contains(*revision.binding)) return finish(requestId, false, "source-identity-changed");
    applyMotionStyle(revision);
    // Tile plates (P4): `tile` is content. The compact copy is rebuilt from the
    // edited revision, so a field, palette, binding or motion edit reaches it.
    auto tile = instance.tile;
    if (const auto refusal = readGraphicsTileBinding(*body, effectiveSlot(instance), revision.binding.has_value(), tile); !refusal.empty())
      return finish(requestId, false, refusal);
    if (tile && !revision.binding) return finish(requestId, false, "invalid-tile-binding");
    revision.compact.reset();
    if (tile) {
      Revision compact;
      if (const auto refusal = buildCompactRevision(revision, *tile, compact); !refusal.empty())
        return finish(requestId, false, refusal == "invalid-fields-or-style" ? refusal : "invalid-tile-binding");
      revision.fieldsReady = revision.fieldsReady && compact.fieldsReady;
      revision.compact = std::make_shared<const Revision>(std::move(compact));
    }
    if (target == "program" && !revision.fieldsReady) return finish(requestId, false, "required-field-empty");
    // Preserve explicit blanks. Same values must not allocate/raster or replay.
    const auto& old = *instance.draft;
    const auto& a = revision.appearance; const auto& b = old.appearance;
    const bool sameStyle = a.preset == b.preset && a.anchor == b.anchor && a.fontFamily == b.fontFamily &&
        a.nameColor == b.nameColor && a.titleColor == b.titleColor && a.backgroundColor == b.backgroundColor &&
        a.accentColor == b.accentColor && a.nameSize == b.nameSize && a.titleSize == b.titleSize &&
        a.backgroundOpacity == b.backgroundOpacity && a.padding == b.padding && a.width == b.width &&
        a.cornerRadius == b.cornerRadius && a.safeOffsetX == b.safeOffsetX && a.safeOffsetY == b.safeOffsetY &&
        a.logoScale == b.logoScale && a.showLogo == b.showLogo && revision.palette.stringify() == old.palette.stringify();
    const bool sameBinding = revision.binding.has_value() == old.binding.has_value() &&
        (!revision.binding || GraphicsSourceCatalog::same(*revision.binding, *old.binding));
    const bool sameCompact = revision.compact == old.compact ||
        (revision.compact && old.compact && revision.compact->contentHash == old.compact->contentHash);
    if (revision.imageReference.stringify()==old.imageReference.stringify() && revision.name == old.name && revision.title == old.title && revision.sourceId == old.sourceId && sameStyle && sameBinding && sameCompact &&
        sameDefinition(revision.definition,old.definition) && revision.placement == old.placement && revision.entrance == old.entrance && revision.exit == old.exit && revision.layerMotion == old.layerMotion && revision.speed == old.speed && revision.templateFields.stringify() == old.templateFields.stringify() &&
        revision.motionStyle == old.motionStyle && sameDefinition(revision.styled, old.styled) &&
        stylePendingOf(revision) == stylePendingOf(old) &&
        // Review T9-I1: a styled row keeps the in/out it was sent; an edit to them is a change.
        revision.authoredEntrance == old.authoredEntrance && revision.authoredExit == old.authoredExit) {
      if (target == "program" && instance.program && instance.program != instance.draft) {
        instance.updatePending = true;
        instance.updateWhileUndrawn = whileUndrawn;
        if (instance.readyRevision == instance.draft->number) {
          acceptPreparedUpdate(instance);
        }
        return finish(requestId, true, "program-update-accepted");
      }
      return finish(requestId, true, "unchanged");
    }
    if(!nodeCapacity(id,revision)) return finish(requestId,false,"graphics-bus-node-capacity");
    hashRevision(instance.templateId, revision);
    if(!revisionCapacity(id,revision)) return finish(requestId,false,"graphics-resident-revision-capacity");
    revision.number = ++revisionClock_;
    if (revision.compact) {
      auto compact = std::make_shared<Revision>(*revision.compact);
      compact->number = revision.number;
      revision.compact = std::move(compact);
    }
    instance.tile = tile;
    // A pending Show names the accepted revision at trigger time. Editing the
    // cue cannot silently retarget that request to a different revision.
    // Except a cut's tie entry (P3 residual): the cut entered the row, not a
    // revision, so a cue-target refresh of an undrawn entering row keeps the
    // entry; it re-prepares and still enters on readiness, with its original
    // stamp. An entry the edit makes unshowable is refused with the reason.
    // An undrawn plate's rename (whileUndrawn, P4) is the same refresh. A slot
    // wait becomes a pending Show of the renamed draft, keeping its request
    // stamp: on readiness it claims its slot again (and waits again while the
    // exit it waited on still runs), so the waiting Show airs the new name.
    if (refreshUndrawn && !instance.slotWaitFor.empty()) {
      cancelSlotWait(instance);
      instance.occupied.reset();
      instance.showPending = true;
    }
    const bool keepsSceneEntry = instance.showPending && !instance.program &&
        ((instance.showByScene && target == "cue") || refreshUndrawn);
    instance.showPending = keepsSceneEntry && revision.fieldsReady;
    if (keepsSceneEntry && !revision.fieldsReady) instance.tieRefusal = "required-field-empty";
    instance.crawlBoundaryMs.reset();
    instance.draft = std::make_shared<const Revision>(std::move(revision));
    instance.preparation = instance.draft->fieldsReady ? "unprepared" : "failed";
    instance.draftResource.reset(); instance.draftCompactResource.reset();
    instance.readyRevision = 0;
    instance.warning = instance.draft->fieldsReady ? "" : "required-field-empty";
    instance.updatePending = target == "program" && instance.program != nullptr;
    instance.updateWhileUndrawn = whileUndrawn && instance.updatePending;
    return finish(requestId, true, "revision-accepted");
  }
  if (type == "graphics-instance-cue") {
    if (instance.draft->binding && !sources_->contains(*instance.draft->binding)) return finish(requestId, false, "source-identity-changed");
    if (!instance.draft->fieldsReady) return finish(requestId, false, "required-field-empty");
    if (instance.preparation == "failed") return finish(requestId, false, "graphics-preparation-failed");
    if (cueOwner.empty() && !instance.cueOwner.empty()) clearCue(instance);
    instance.cued = true;
    instance.cueOwner = cueOwner;
    instance.rideTake = cueOwner.empty() && (!body->get("rideTake") || body->get("rideTake")->asBool());
    instance.cueRequestedRevision = instance.draft->number;
    instance.cueSequence = ++cueSequence_;
    instance.cueWarning.clear();
    if (instance.readyRevision == instance.draft->number && instance.draftResource) {
      instance.cue = instance.draft; instance.cueResource = instance.draftResource; instance.cueCompactResource = instance.draftCompactResource;
      instance.cueCrawlClock.restart(monotonicMs_());
      instance.pendingCue.reset(); instance.pendingCueResource.reset(); instance.pendingCueCompactResource.reset(); instance.cuePreparation = "ready";
    } else {
      instance.pendingCue = instance.draft; instance.pendingCueResource.reset(); instance.pendingCueCompactResource.reset(); instance.cuePreparation = "preparing";
    }
    return finish(requestId, true, "cue-accepted");
  }
  if (type == "graphics-instance-trigger") {
    const auto action = body->getString("action");
    if (action == "show") {
      if (triggerTarget == "cue") {
        if (instance.cue->binding && !sources_->contains(*instance.cue->binding)) return finish(requestId, false, "source-identity-changed");
        if (!cueReady(instance)) return finish(requestId, false, "cue-not-ready");
        if (!show(instance, true)) return finish(requestId, false, instance.slotRefusal);
        clearCue(instance);  // Play In from Preview empties Preview; it does not ride the next Take.
        return finish(requestId, true, "cue-show-accepted");
      }
      if (instance.draft->binding && !sources_->contains(*instance.draft->binding)) return finish(requestId, false, "source-identity-changed");
      if (!instance.draft->fieldsReady) return finish(requestId, false, "required-field-empty");
      if (instance.preparation == "failed") return finish(requestId, false, "graphics-preparation-failed");
      if (instance.readyRevision == instance.draft->number) {
        // present() resets firstDrawSubmittedFrame for a new revision; a slot
        // refusal leaves the current Program untouched.
        if (!show(instance)) return finish(requestId, false, instance.slotRefusal);
      } else { stampShowRequest(instance); instance.showPending = true; }
      return finish(requestId, true, "show-accepted");
    }
    if (action == "uncue") {
      // Preview only: Program and any pending show are untouched.
      const bool wasCued = instance.cued || instance.cue || instance.pendingCue;
      clearCue(instance);
      return finish(requestId, true, wasCued ? "uncued" : "not-cued");
    }
    if (action == "pause" || action == "resume" || action == "restart") {
      if (!instance.program || !instance.programResource || !instance.programResource->crawl ||
          instance.awaitingEntrance || instance.visibility == "exiting")
        return finish(requestId, false, "crawl-not-on-program");
      const auto now = monotonicMs_();
      if (action == "pause") instance.crawlClock.pause(now);
      else if (action == "resume") instance.crawlClock.resume(now);
      else {
        instance.crawlClock.restart(now);
        instance.crawlComplete = false;
        if (instance.crawlBoundaryMs)
          instance.crawlBoundaryMs = instance.crawlClock.nextBoundary(now, *instance.programResource->crawl);
      }
      return finish(requestId, true, "crawl-playback-accepted");
    }
    if (action != "hide" && action != "clear") return finish(requestId, false, "invalid-trigger");
    // Scene ties (P3): an operator Hide of a tied row in its scenes holds it
    // down until Program leaves its scene set and enters it again.
    if (!automationApplying_ && instance.ties.followScene && instance.ties.follows(programSceneId_))
      instance.tieHiddenUntilEntry = true;
    if (action == "clear") {
      clearProgram(instance);
    } else {
      hideForScene(instance);
      advanceAnimations();
    }
    return finish(requestId, true, instance.program ? "hide-accepted" : "hidden");
  }
  if (type == "graphics-instance-remove") {
    if (instance.program || instance.showPending || !instance.slotWaitFor.empty()) return finish(requestId, false, "instance-visible");
    const auto removedOrder=found->second.rackOrder;instances_.erase(found);
    for(auto& [_,other]:instances_) if(other.rackOrder>removedOrder) --other.rackOrder;
    return finish(requestId, true, "removed");
  }
  return finish(requestId, false, "unsupported-graphics-command");
}

modules::CompositorRenderPlanLayer GraphicsInstances::layer(const Instance& instance, const Revision& revision, int width, int height) const {
  modules::CompositorRenderPlanLayer layer;
  layer.layerId = "graphics:" + instance.id;
  layer.kind = "overlay"; layer.hasOverlayContent = true;
  layer.graphicsInstanceId = instance.id; layer.graphicsRevision = revision.number;
  layer.sourceId = revision.sourceId;
  layer.overlay.title = revision.name; layer.overlay.org = revision.title;
  layer.overlay.appearance = revision.appearance;
  layer.overlay.graphicsContentHash = revision.contentHash;
  layer.overlay.hasGraphicsContentHash = true;
  layer.overlay.graphicsTemplate = revision.templateInput;
  layer.overlay.graphicsImage=revision.image;
  if(revision.image) layer.overlay.imageUri="graphics-asset:"+revision.image->sha256;
  if (revision.binding) {
    layer.graphicsBoundParticipantId = GraphicsSourceCatalog::frameId(revision.binding->sourceId);
    layer.graphicsBoundSourceGeneration = uint64_t(revision.binding->generation);
  }
  layer.overlay.keyPosition = revision.appearance.anchor;
  layer.rect = revisionRect(revision, width, height);
  return layer;
}

modules::CompositorLayerRect GraphicsInstances::revisionRect(const Revision& revision, int width, int height) {
  modules::CompositorLayerRect rect;
  const auto& a = revision.appearance;
  const float h = float(revision.definition ? revision.definition->height() / 1080. : std::min(.4, (a.nameSize + a.titleSize + a.padding * 3) / 1080.));
  const float w = float(revision.definition ? revision.definition->width() * std::max(height, 1) / (1080. * std::max(width, 1)) : std::min(a.width, 1. - a.safeOffsetX));
  rect = {a.anchor.find("right") != std::string::npos ? 1.f - float(a.safeOffsetX) - w : float(a.safeOffsetX),
      a.anchor.find("upper") != std::string::npos ? float(a.safeOffsetY) : 1.f - float(a.safeOffsetY) - h, w, h};
  if (revision.placement) {
    const auto& p=*revision.placement;
    const float x=p.anchor.find("right")!=std::string::npos?1.f:p.anchor.find("left")!=std::string::npos?0.f:.5f;
    const float y=p.anchor.find("upper")!=std::string::npos?0.f:p.anchor.find("lower")!=std::string::npos?1.f:.5f;
    rect.width*=float(p.scale); rect.height*=float(p.scale);
    rect.x=x*(1-rect.width)+float(p.x/1920.);
    rect.y=y*(1-rect.height)+float(p.y/1080.);
  }
  return rect;
}

std::vector<const GraphicsInstances::Instance*> GraphicsInstances::orderedInstances() const {
  std::vector<const Instance*> rows;rows.reserve(instances_.size());for(const auto& [_,instance]:instances_) rows.push_back(&instance);
  std::stable_sort(rows.begin(),rows.end(),[](const auto* a,const auto* b){return a->rackOrder<b->rackOrder;});return rows;
}

void GraphicsInstances::append(modules::CompositorRenderPlan& plan, bool preview,
                               const std::vector<modules::VideoFrame>& frames, ScopePass scope) const {
  if(!preview && automation_.observing()) plan.observeGraphicsSubjects=true;

  plan.layers.erase(std::remove_if(plan.layers.begin(),plan.layers.end(),[&](const auto& item) {
    if(item.layerId.rfind("overlay:",0)!=0) return false;
    return (managedFamilies_.count("lower-third") && (item.layerId=="overlay:lower-third" || item.layerId.ends_with(":lower-third"))) ||
      (managedFamilies_.count("bug") && (item.layerId=="overlay:brand-bug" || item.layerId.ends_with(":bug")));
  }),plan.layers.end());

  const auto now = monotonicMs_();
  bool inserted=false;
  // Tile plates (P4): the plan's tiles are scanned once per pass, on the
  // first plate that needs them, so placement costs O(layers) once plus a
  // walk of the person-video layers per plate. Indices, not pointers: plates
  // are appended to plan.layers below. No allocation (a fixed index array;
  // past 128 person-video layers, or 16 fill layers, each plate falls back to
  // a full scan). Fill layers are the occluders of resolvePersonTile (a dip).
  struct TileScan {
    bool done = false, multiUp = false, overflow = false, fillsOverflow = false;
    double largestPicture = 0;  // solo names: the largest main-picture share (tileNameLargestPictureShare)
    std::array<uint16_t, 128> people{};
    size_t count = 0;
    std::array<uint16_t, 16> fills{};
    size_t fillCount = 0;
  } tiles;
  const double canvasAspect = plan.height > 0 ? double(plan.width) / double(plan.height) : 16.0 / 9.0;
  const auto scanTiles = [&] {
    if (tiles.done) return;
    tiles.done = true;
    int tileCount = 0;
    for (size_t index = 0; index < plan.layers.size(); ++index) {
      const auto& candidate = plan.layers[index];
      if (isTileLayer(candidate, canvasAspect)) ++tileCount;
      if (tileNameMainPictureCandidate(candidate)) tiles.largestPicture = std::max(tiles.largestPicture, tileNameCanvasShare(candidate.rect));
      if (candidate.hasFillColor && !candidate.hasOverlayContent && candidate.opacity > 0.f) {
        if (tiles.fillCount < tiles.fills.size() && index <= UINT16_MAX) tiles.fills[tiles.fillCount++] = uint16_t(index);
        else tiles.fillsOverflow = true;
      }
      if (candidate.kind != "participant-video" || !tileNameVisibleVideo(candidate)) continue;
      if (tiles.count < tiles.people.size() && index <= UINT16_MAX) tiles.people[tiles.count++] = uint16_t(index);
      else tiles.overflow = true;
    }
    tiles.multiUp = tileCount >= 2;
  };
  const auto resolveWith = [&](const auto& accept) -> PersonTile {
    const auto allLayers = [&](const auto& visit) { for (const auto& layer : plan.layers) visit(layer); };
    const auto people = [&](const auto& visit) { for (size_t i = 0; i < tiles.count; ++i) visit(plan.layers[tiles.people[i]]); };
    const auto fills = [&](const auto& visit) { for (size_t i = 0; i < tiles.fillCount; ++i) visit(plan.layers[tiles.fills[i]]); };
    if (tiles.overflow && tiles.fillsOverflow) return resolvePersonLayer(accept, allLayers, allLayers);
    if (tiles.overflow) return resolvePersonLayer(accept, allLayers, fills);
    if (tiles.fillsOverflow) return resolvePersonLayer(accept, people, allLayers);
    return resolvePersonLayer(accept, people, fills);
  };
  const auto findPersonTile = [&](const std::string& frameId) -> PersonTile {
    return resolveWith([&](const modules::CompositorRenderPlanLayer& layer) { return tileNamePersonCandidate(layer, frameId); });
  };
  // Solo names (2026-11-30, S1 and S13): the person whose camera is the main picture. In a multi-up plan
  // only a full-canvas person (a host behind picture-in-picture guests) is a solo shot.
  const auto findSoloPerson = [&](const std::string& frameId) -> PersonTile {
    return resolveWith([&](const modules::CompositorRenderPlanLayer& layer) {
      return tileNameSoloCandidate(layer, frameId, tiles.largestPicture, tiles.multiUp);
    });
  };
  for (const auto* item : orderedInstances()) {
    const auto& instance=*item;
    if (!preview && scope != ScopePass::Scene) {
      // The retained handle validates device/scale on the actual renderer. A
      // ready Cue must remain recoverable even while a different Cue is pending.
      if (instance.cue && (!instance.cue->binding || sources_->contains(*instance.cue->binding))) {
        auto candidate = layer(instance, *instance.cue, plan.width, plan.height);
        candidate.layerId = "accepted-cue:" + instance.id;
        candidate.graphicsPreparedResource = instance.cueResource;
        plan.graphicsPreparations.push_back(std::move(candidate));
        if (instance.cue->compact) {
          // Tile plates (P4): the compact copy is prepared beside the full one.
          auto compact = layer(instance, *instance.cue->compact, plan.width, plan.height);
          compact.layerId = "compact:accepted-cue:" + instance.id;
          compact.graphicsPreparedResource = instance.cueCompactResource;
          plan.graphicsPreparations.push_back(std::move(compact));
        }
      }
      if (instance.clockProgramPending) plan.graphicsPreparations.push_back(layer(instance,*instance.clockProgramPending,plan.width,plan.height));
      if (instance.pendingCue && instance.cuePreparation != "failed" && !stylePendingOf(*instance.pendingCue) &&
          (!instance.pendingCue->binding || sources_->contains(*instance.pendingCue->binding))) {
        if (!instance.pendingCueResource) {
          auto candidate = layer(instance, *instance.pendingCue, plan.width, plan.height);
          candidate.layerId = "pending-cue:" + instance.id;
          plan.graphicsPreparations.push_back(std::move(candidate));
        }
        if (instance.pendingCue->compact && !instance.pendingCueCompactResource) {
          auto compact = layer(instance, *instance.pendingCue->compact, plan.width, plan.height);
          compact.layerId = "compact:pending-cue:" + instance.id;
          plan.graphicsPreparations.push_back(std::move(compact));
        }
      }
    }
    // Preparation is private even when the cue belongs to another scene.
    // Program rendering returns readiness; Preview never needs to mutate core.
    if (!preview && scope != ScopePass::Scene && instance.pendingCue != instance.draft && instance.cue != instance.draft &&
        instance.draft->fieldsReady && !stylePendingOf(*instance.draft) && (!instance.draft->binding || sources_->contains(*instance.draft->binding)) &&
        (instance.cued || instance.showPending || instance.updatePending || instance.ties.followScene)) {
      // A follow-scene row is prepared ahead of its entry (P3), so a cut into
      // its scene presents it at once instead of a frame later.
      const auto candidate = layer(instance, *instance.draft, plan.width, plan.height);
      const int width = int(std::lround(double(candidate.rect.width) * plan.width)), height = int(std::lround(double(candidate.rect.height) * plan.height));
      if (!instance.draftResource || instance.draftResource->width != width || instance.draftResource->height != height)
        plan.graphicsPreparations.push_back(candidate);
      if (instance.draft->compact) {
        auto compact = layer(instance, *instance.draft->compact, plan.width, plan.height);
        const int compactWidth = int(std::lround(double(compact.rect.width) * plan.width)), compactHeight = int(std::lround(double(compact.rect.height) * plan.height));
        if (!instance.draftCompactResource || instance.draftCompactResource->width != compactWidth || instance.draftCompactResource->height != compactHeight) {
          compact.layerId = "compact:" + compact.layerId;
          plan.graphicsPreparations.push_back(std::move(compact));
        }
      }
    }
    // Scene ties (P3, plan ruling 7): every instance composes downstream of the
    // scene transition, in the Global pass; graphics play their own exit and
    // entrance instead of riding the scene's fade. Program presence is decided
    // by cuts (observeProgramScene), never by the plan's scene id, so editing
    // ties never changes Program composition before the next cut.
    if (scope == ScopePass::Scene) continue;
    // Preview draws a legacy scene-scoped cue only on a scene it is tied to: a
    // Take into any other scene presents it held (planCut re-evaluates legacy
    // riders against the target). A follow-scene row's cue rides the Take into
    // any scene (the rider exemption), so Preview draws it like any cue.
    if (preview && instance.ties.scoped() && !instance.ties.followScene && !instance.ties.ties(plan.sceneId)) continue;
    if (instance.socialExpiresAtMs && (preview || now >= *instance.socialExpiresAtMs)) continue;
    // Smart move gate (#1421): a held entrance is on Program but not drawn
    // until the move settles (releaseEntrances).
    if (!preview && instance.entranceHeld && instance.program) continue;
    auto revision = preview ? instance.cue : instance.program;
    auto resource = preview ? instance.cueResource : instance.programResource;
    const auto* compactResource = preview ? &instance.cueCompactResource : &instance.programCompactResource;
    // Preview projection (P3 Task 4): a tied row the cut would enter draws its
    // prepared draft like a cue. A real cue wins; Program is never touched.
    if (preview && !revision && tiePreview_.count(instance.id) && instance.readyRevision == instance.draft->number &&
        resourceMatches(instance.draftResource, instance.draft->contentHash) &&
        (!instance.draft->compact || resourceMatches(instance.draftCompactResource, instance.draft->compact->contentHash))) {
      revision = instance.draft;
      resource = instance.draftResource;
      compactResource = &instance.draftCompactResource;
    }
    // An operator rehearses the Preview shot with its queued/tied graphics plus
    // continuing live rows (e.g. the crawl and armed tile names). Resolve the
    // latter against this shot's people and geometry, never Program positions.
    bool continuing = false;
    if (!revision && preview && scope == ScopePass::Rehearsal && instance.program &&
        instance.suspendedBy.empty() && instance.slotWaitFor.empty() && motionPhase(instance, now) != "hidden" &&
        instance.ties.follows(plan.sceneId)) {
      revision = instance.program;
      resource = instance.programResource;
      compactResource = &instance.programCompactResource;
      continuing = true;
    }
    if (!revision) continue;
    // Tile plates (P4): the tile layer this plate rides, decided every frame.
    const modules::CompositorRenderPlanLayer* tile = nullptr;
    float tileOpacity = 1.f;
    // Program only: the tile presence fade (Task 4). A plate whose tile has
    // gone fades out where it was last placed (fadingOut), never on a tile.
    double presenceAlpha = 1.0;
    bool fadingOut = false;
    PlatePlacement plate;
    bool solo = false;  // placed as a solo shot: the frame's lower third, riding no wall tile
    // S14: the first half of a solo <-> tile move fades out at the old place.
    bool moving = false, moveFromSolo = false, moveHasClip = false;
    double moveAlpha = 1.0;
    modules::CompositorLayerRect moveRect{}, moveTileRect{}, moveClip{};
    TileVariant moveVariant = TileVariant::None;
    double moveScale = 1.0;  // round 3 (review I1): the scale the move is leaving
    if (revision->binding) {
      if (!sources_->contains(*revision->binding)) continue;
      const auto raw = GraphicsSourceCatalog::frameId(revision->sourceId);
      if (std::any_of(frames.begin(), frames.end(), [&](const auto& video) {
        return video.participantId == raw && video.hasContent() && video.sourceGeneration != uint64_t(revision->binding->generation);
      })) continue;
      const bool hasFrame = std::any_of(frames.begin(), frames.end(), [&](const auto& video) {
        return video.participantId == raw && video.sourceGeneration == uint64_t(revision->binding->generation) && video.hasContent();
      });
      if (revision->compact) {
        // A plate rides only its person's participant-video tile (never a
        // screen share, clip or fill), and only in a multi-up scene
        // (ruling 4).
        scanTiles();
        {
          // Solo names (2026-11-30): the person whose camera is the main
          // picture gets the plate at the frame's lower-third spot (S1, S13);
          // everyone else on their own tile, multi-up or not (P4, S13: a
          // picture-in-picture guest of 90 px or more is named in it).
          auto resolved = findSoloPerson(raw);
          bool soloShot = resolved.layer != nullptr;
          if (!soloShot) resolved = findPersonTile(raw);
          const auto* found = resolved.layer;
          if (found) {
            // Full, compact or none from the tile's size; the plate keeps its
            // prepared size and only moves (ruling 3).
            plate = soloShot ? placeSoloPlate(*revision, plan.width, plan.height) : placePlate(*revision, *found, plan.width, plan.height);
            if (plate.placement.variant == TileVariant::None) found = nullptr;  // "too-small"
          }
          // No double names (S7, S10): a Lower third for this person, or one
          // over a solo plate's spot, makes the plate step aside.
          if (found && !preview) {
            const modules::CompositorLayerRect placed{plate.placement.rect.x, plate.placement.rect.y, plate.size.width, plate.size.height};
            if (!stepsAsideFor(*revision, soloShot, placed, plan.width, plan.height, now).empty()) found = nullptr;
          }
          if (found) {
            // Its tile is in the plan: the plate follows it, and only over a
            // drawn picture (a stalled camera hides the plate; never unbound).
            if (!hasFrame) continue;
            // Mid-transition the plate fades with the copy of the tile it rides
            // and changes copy at zero opacity (resolvePersonTile): never drawn
            // over a dip colour or a vanishing picture, never snapping.
            tileOpacity = float(resolved.opacity);
            if (!(tileOpacity > 0.001f)) continue;
            tile = found;
            solo = soloShot;
          }
        }
        if (!preview) {
          // Joins and leaves WITHIN a scene fade over kTileNameFadeMs (review
          // round 1 ruling). Across a Program scene change the plate goes and
          // comes with its picture: a cut since the last observation means no
          // fade, and a Take's mix or dip has already faded it with its tile
          // (the fade-out starts from that last opacity). A plate observeTiles
          // has not seen yet follows its tile.
          const auto& presence = instance.tileState;
          const bool cutSinceObserved = presence.observed && presence.observedCut != cutSequence_;
          if (tile) {
            presenceAlpha = !presence.observed || cutSinceObserved ? 1.0 : tileFadeAlpha(presence.present, presence.changedMs, now);
            // S14: a solo <-> tile change inside one scene (a guest joins a
            // one-up) never snaps across the frame: the plate fades out where
            // it was over the first half of kTileNameFadeMs and in at its new
            // place over the second. On the change frame itself observeTiles
            // has not stamped it yet, so that frame is the start of the fade.
            if (presence.observed && !cutSinceObserved && presence.present && presence.lastVariant != TileVariant::None) {
              const bool changing = solo != presence.lastSolo;
              const double t = changing ? 0.0 : now - presence.moveMs;
              if (t >= 0.0 && t < kTileNameFadeMs) {
                const double half = kTileNameFadeMs / 2.0;
                if (t < half) {
                  moving = true;
                  moveAlpha = 1.0 - t / half;
                  moveRect = changing ? presence.lastRect : presence.moveFromRect;
                  moveVariant = changing ? presence.lastVariant : presence.moveFromVariant;
                  moveScale = changing ? presence.lastScale : presence.moveFromScale;
                  moveFromSolo = changing ? presence.lastSolo : presence.moveFromSolo;
                  moveTileRect = changing ? presence.lastTileRect : presence.moveFromTileRect;
                  moveHasClip = changing ? presence.lastHasClip : presence.moveFromHasClip;
                  moveClip = changing ? presence.lastClip : presence.moveFromClip;
                } else {
                  moveAlpha = (t - half) / half;
                }
              }
            }
          } else if (presence.observed && !cutSinceObserved && presence.lastVariant != TileVariant::None &&
                     (presence.lastSolo || !tileNameRectOccupied(plan, presence.lastTileRect))) {
            // The tile is gone from this plan. `present` is still true only on
            // the leave frame itself (observeTiles flips it after this pass),
            // so the fade starts there without a blank frame.
            presenceAlpha = tileFadeAlpha(presence.present, presence.changedMs, now) * presence.lastOpacity;
            fadingOut = true;
          }
          if (!(presenceAlpha > 0.001)) continue;
        }
        if (!tile && !fadingOut) continue;
      } else if (!hasFrame || std::none_of(plan.layers.begin(), plan.layers.end(), [&](const auto& video) {
        // Match the compositor's explicit frame selector, not a source label
        // that can remain unchanged while a routed participant is replaced.
        return !video.hasOverlayContent && video.opacity > 0 && (video.kind == "participant-video" || video.kind == "screen-share") && video.participantId == raw;
      })) continue;
    }
    const Revision* drawn = revision.get();
    const std::shared_ptr<const GraphicsPreparedResource>* drawnResource = &resource;
    if (tile || fadingOut) {
      const auto variant = moving ? moveVariant : tile ? plate.placement.variant : instance.tileState.lastVariant;
      if (variant == TileVariant::Compact) {
        drawn = revision->compact.get();
        drawnResource = compactResource;
      } else if (variant == TileVariant::CompactScaled && revision->compact) {
        // Round 2: the compact shrunk to fit, drawn from its own raster prepared at the scaled size (never a resize per frame).
        const double scale = moving ? moveScale : tile ? plate.placement.scale : instance.tileState.lastScale;
        const auto& scaled = scaledCompact(instance, *revision->compact, scale, preview);
        drawn = scaled.revision.get();
        drawnResource = &scaled.resource;
      }
    }
    auto content = layer(instance, *drawn, plan.width, plan.height);
    content.graphicsPreparedResource = *drawnResource;
    if (scope == ScopePass::Rehearsal && !slotSettings_.lowerThirdSuspendsTileNames) {
      using Role = modules::RehearsalNameRole;
      if (tile) content.rehearsalNameRole = solo ? Role::SoloName : Role::TileName;
      else if (!instance.tile && effectiveSlot(instance) == GraphicsSlot::LowerThird)
        content.rehearsalNameRole = Role::LowerThird;
    }
    if (tile && moving) {
      // S14: fading out at the old place, at its prepared size; it rides no
      // tile, and a plate leaving a tile stays inside that tile.
      content.rect.x = moveRect.x; content.rect.y = moveRect.y;
      content.overlay.keyPosition = plate.anchor->anchor;
      if (!moveFromSolo) { content.hasClipRect = true; content.clipRect = moveHasClip ? tileNameIntersect(moveTileRect, moveClip) : moveTileRect; }
    } else if (tile && solo) {
      // A solo plate sits in the frame: no wall animation, and only a
      // full-frame layer's clip (a wipe reveal); a smaller layer's clip would
      // cut a plate that lies outside the layer.
      content.rect = {plate.placement.rect.x, plate.placement.rect.y, plate.size.width, plate.size.height};
      content.overlay.keyPosition = plate.anchor->anchor;
      if (tile->hasClipRect && tileNameCanvasShare(tile->rect) >= kTileNameBackgroundShare) { content.hasClipRect = true; content.clipRect = tile->clipRect; }
    } else if (tile) {
      content.rect = {plate.placement.rect.x, plate.placement.rect.y, plate.size.width, plate.size.height};
      // The wall animation (TilesPlanAnimation::applyLatest) moves the plate
      // with this tile, keeping its offset from the anchored corner.
      content.graphicsTileLayerId = tile->layerId;
      content.overlay.keyPosition = plate.anchor->anchor;
      if (tile->hasClipRect) { content.hasClipRect = true; content.clipRect = tile->clipRect; }
    } else if (fadingOut) {
      // Where it was last placed, at its prepared size; it rides no tile.
      const auto& presence = instance.tileState;
      content.rect.x = presence.lastRect.x; content.rect.y = presence.lastRect.y;
      content.overlay.keyPosition = (revision->placement ? revision->placement->anchor : std::string("lower-left"));
      // Inside its old tile (and that tile's clip), so a reflowing wall never
      // shows it outside the place it named.
      // A solo plate fades where it was, in the frame (a speaker hand-over
      // cross-fades in the lower third), not clipped to its old layer.
      if (!presence.lastSolo) {
        content.hasClipRect = true;
        content.clipRect = presence.lastHasClip ? tileNameIntersect(presence.lastTileRect, presence.lastClip) : presence.lastTileRect;
      }
      // Its person's picture has left this pass, so the compositor's
      // bound-subject gate (drawn only after its subject's frame) would drop it
      // at once. The fade-out is drawn unbound: the binding is still in the
      // catalog and no frame of another generation exists (checked above), so
      // it can never land on a rejoined person, and it lasts kTileNameFadeMs.
      content.graphicsBoundParticipantId.clear();
      content.graphicsBoundSourceGeneration = 0;
    }
    if (content.graphicsPreparedResource && content.graphicsPreparedResource->crawl) {
      const auto& playback = *content.graphicsPreparedResource->crawl;
      const auto& clock = preview && !continuing ? instance.cueCrawlClock : instance.crawlClock;
      content.overlay.graphicsCrawlDistance = clock.sample(now, playback.speed, playback.passWidth, playback.loop).distance;
    }
    if (preview && layered(*revision) && drawnDefinition(*revision)->motionSummary().loops) {
      // A cued graphic sits settled on Preview; its loops (P7) keep running.
      content.overlay.graphicsMotion = GraphicsMotionState{GraphicsMotionPhase::Settled, 0, revision->entrance, revision->exit, now};
    }
    if (!preview) {
      content.graphicsAwaitingEntrance = instance.awaitingEntrance;
      if (layered(*revision)) {
        if (instance.awaitingEntrance) {
          content.overlay.graphicsMotion = GraphicsMotionState{GraphicsMotionPhase::In, 0, revision->entrance, revision->exit};
        } else {
          auto motion = instance.layered.state(now);
          if (motion.phase == GraphicsMotionPhase::Hidden) continue;
          content.graphicsExiting = motion.phase == GraphicsMotionPhase::Out;
          motion.graphicIn = revision->entrance;
          motion.graphicOut = revision->exit;
          content.overlay.graphicsMotion = std::move(motion);
        }
      } else if (!instance.awaitingEntrance) {
        if (instance.timeline.phase(now) == "hidden") continue;
        content.graphicsExiting = instance.timeline.phase(now) == "exiting";
        const auto motion = instance.timeline.sample(now);
        content.opacity = static_cast<float>(motion.alpha);
        content.rect.x += static_cast<float>(motion.x) * content.rect.width;
        content.rect.y += static_cast<float>(motion.y) * content.rect.height;
      }
    }
    // Captions are downstream of graphics. Existing scene transition order can
    // contain large offsets, so a vector size is not a safe z-order.
    int highest=-1;
    for (const auto& existing:plan.layers) if(!existing.hasOverlayContent || !existing.overlay.isCaption) highest=std::max(highest,existing.order);
    content.order=highest+1;
    // After motion, which may assign opacity.
    if (tile) content.opacity *= float(double(tileOpacity) * presenceAlpha * moveAlpha);
    else if (fadingOut) content.opacity *= float(presenceAlpha);
    plan.layers.push_back(std::move(content)); inserted=true;
  }
  if(inserted) {
    int highest=-1;
    for(const auto& layer:plan.layers) if(!layer.hasOverlayContent || !layer.overlay.isCaption) highest=std::max(highest,layer.order);
    for(auto& layer:plan.layers) if(layer.hasOverlayContent && layer.overlay.isCaption) layer.order=++highest;
  }
}

void GraphicsInstances::observeSources(const std::vector<modules::ZoomEngineParticipant>& roster, uint64_t sessionEpoch,
                                         const std::vector<modules::VideoFrame>& frames,
                                         const std::function<std::string_view(const std::string&)>& captureLabel) {
  automation_.observeEpoch(sessionEpoch);

  if (!sources_->observeSources(roster, sessionEpoch, frames, captureLabel)) return;
  for (auto& [_, instance] : instances_) {
    if (instance.pendingCue && instance.pendingCue->binding && !sources_->contains(*instance.pendingCue->binding)) {
      instance.pendingCue.reset(); instance.pendingCueResource.reset(); instance.pendingCueCompactResource.reset();
      instance.cuePreparation = "failed"; instance.cueWarning = "source-identity-changed";
    }
    if (instance.cue && instance.cue->binding && !sources_->contains(*instance.cue->binding)) {
      instance.cue.reset(); instance.cueResource.reset(); instance.cueCompactResource.reset();
      if (!instance.pendingCue) { instance.cuePreparation = "failed"; instance.cueWarning = "source-identity-changed"; }
    }
    const bool draftValid = !instance.draft->binding || sources_->contains(*instance.draft->binding);
    if (!draftValid) {
      instance.showPending = instance.updatePending = false;
      instance.draftResource.reset(); instance.draftCompactResource.reset(); instance.readyRevision = 0; instance.preparation = "unprepared";
    }
    if (instance.program && instance.program->binding && !sources_->contains(*instance.program->binding)) {
      // Retire an obsolete subject before composing the changed video. A prior
      // explicit update to a valid replacement remains an explicit reveal intent.
      instance.showPending = instance.showPending || (instance.updatePending && draftValid);
      endProgramPresence(instance);
      instance.updatePending = false; instance.program.reset(); instance.clockProgramPending.reset(); instance.awaitingEntrance=false; instance.programResource.reset(); instance.programCompactResource.reset(); instance.timeline.clear(); instance.layered.clear();
      instance.visibility = "hidden"; instance.firstDrawSubmittedFrame = 0;
    }
  }
  publish();
}

void GraphicsInstances::observe(const modules::ProgramFrame& frame) {
  if (frame.frameNumber > 0) lastFrameNumber_ = frame.frameNumber;
  bool changed = updateTemplates();
  changed = absorbMotionStyles() || changed;
  changed = checkMotionStyleWaits() || changed;
  changed = updateAuthoring() || changed;
  changed = updateClocks() || changed;
  changed = advanceAnimations() || changed;
  if (frame.frameNumber > 0) for (auto& entry : instances_) {
    auto& instance=entry.second;
    const bool composed=instance.program && std::any_of(frame.graphicsFacts.begin(),frame.graphicsFacts.end(),[&](const auto& fact) {
      return fact.instanceId==entry.first && fact.revision==instance.program->number && fact.state=="draw-submitted";
    });
    if (composed!=instance.currentlyComposed) { instance.currentlyComposed=composed; changed=true; }
  }
  for (const auto& fact : frame.graphicsFacts) {
    auto found = instances_.find(fact.instanceId);
    if (found == instances_.end()) continue;
    auto& instance = found->second;
    if (fact.state == "composition-eligible") {
      if (instance.awaitingEntrance && instance.program && instance.program->number == fact.revision) {
        instance.awaitingEntrance = false; startEntrance(instance, monotonicMs_()); changed = true;
      }
      continue;
    }
    if (fact.state == "draw-submitted") {
      if (instance.program && instance.program->number == fact.revision && instance.firstDrawSubmittedFrame == 0) {
        instance.firstDrawSubmittedFrame = frame.frameNumber;automation_.composed(instance.id,fact.revision,monotonicMs_()); changed = true;
        // #1716: the Show's first drawn Program frame (a later Update's revision keeps it).
        if (instance.entryTiming.appliedMs > 0 && instance.entryTiming.firstDrawFrame == 0 && frame.frameNumber > 0) {
          instance.entryTiming.firstDrawFrame = frame.frameNumber;
          instance.entryTiming.firstDrawRenderedMs = monotonicMs_();
          if (tickFrame_ == frame.frameNumber) {
            instance.entryTiming.firstDrawTickStartMs = tickStartMs_;
            instance.entryTiming.firstDrawPlanBuiltMs = tickPlanBuiltMs_;
          }
        }
      }
      // The first frame drawn in its exit motion is the frame its exit started on.
      if (fact.exiting && instance.program && instance.program->number == fact.revision && instance.exitStartFrame == 0 &&
          frame.frameNumber > 0) {
        instance.exitStartFrame = frame.frameNumber; changed = true;
        if (instance.exitTiming.firstDrawRenderedMs == 0) instance.exitTiming.firstDrawRenderedMs = monotonicMs_();
        if (tickFrame_ == frame.frameNumber) {
          instance.exitTiming.firstDrawTickStartMs = tickStartMs_;
          instance.exitTiming.firstDrawPlanBuiltMs = tickPlanBuiltMs_;
        }
      }
      continue;
    }
    // Round 2: a scaled compact copy's fact (its own content identity) only hands over the raster the compositor prepared for it.
    // Internal: nothing is published, and it never reaches the draft's readiness below.
    {
      bool scaledFact = false;
      for (auto& entry : instance.scaledCompacts) {
        if (!entry.revision) continue;
        const auto& hash = entry.revision->contentHash;
        const bool mine = fact.hasRequestedContentHash ? fact.requestedContentHash == hash
            : fact.preparedResource && fact.preparedResource->hasContentHash && fact.preparedResource->contentHash == hash;
        if (!mine) continue;
        // Every slot with this identity adopts it (round 4, re-review N1): Program and Preview on the same wall geometry hold
        // the same copy identity in their two slots.
        if (fact.state == "ready" && fact.preparedResource) entry.resource = fact.preparedResource;
        scaledFact = true;
      }
      // A copy that already left the cache (its geometry changed before its raster finished): ignored (review M5), whether the
      // fact names it by its requested identity (preparing or failed, no resource; re-review N2) or by its resource.
      if (!scaledFact && (fact.hasRequestedContentHash || (fact.preparedResource && fact.preparedResource->hasContentHash))) {
        const auto& named = fact.hasRequestedContentHash ? fact.requestedContentHash : fact.preparedResource->contentHash;
        for (size_t i = 0; i < instance.retiredCount && !scaledFact; ++i) scaledFact = instance.retiredScaled[i] == named;
      }
      if (scaledFact) continue;
    }
    // Tile plates (P4): a compact copy's fact is told apart by its content
    // hash (the plate's own hash covers the compact's, so they never collide).
    const auto compactOf=[&](const std::shared_ptr<const Revision>& revision) {
      return fact.hasRequestedContentHash && revision && revision->number==fact.revision && revision->compact &&
          revision->compact->contentHash==fact.requestedContentHash;
    };
    if (compactOf(instance.draft) || compactOf(instance.cue) || compactOf(instance.pendingCue) || compactOf(instance.program)) {
      const auto readyFor=[&](const std::shared_ptr<const Revision>& revision) {
        return fact.state == "ready" && resourceMatches(fact.preparedResource, revision->compact->contentHash);
      };
      if (compactOf(instance.cue) && readyFor(instance.cue) && instance.cueCompactResource != fact.preparedResource) {
        instance.cueCompactResource = fact.preparedResource; changed = true;
      }
      if (compactOf(instance.program) && readyFor(instance.program) && instance.programCompactResource != fact.preparedResource) {
        instance.programCompactResource = fact.preparedResource; changed = true;
      }
      if (compactOf(instance.pendingCue)) {
        if (readyFor(instance.pendingCue)) {
          instance.pendingCueCompactResource = fact.preparedResource;
          promotePendingCue(instance); changed = true;
        } else if (fact.state == "ready" || fact.state == "failed") {
          instance.cuePreparation = "failed";
          instance.cueWarning = fact.state == "ready" ? "Graphics preparation reported ready without a matching resource." : fact.reasonText();
          instance.pendingCue.reset(); instance.pendingCueResource.reset(); instance.pendingCueCompactResource.reset(); changed = true;
        }
      }
      if (compactOf(instance.draft) && (!instance.draft->binding || sources_->contains(*instance.draft->binding))) {
        const bool fullReady = resourceMatches(instance.draftResource, instance.draft->contentHash);
        if (readyFor(instance.draft)) {
          if (instance.draftCompactResource != fact.preparedResource) changed = true;
          instance.draftCompactResource = fact.preparedResource;
          if (fullReady && instance.readyRevision != fact.revision && instance.preparation != "failed") {
            instance.readyRevision = fact.revision; instance.preparation = "ready"; instance.warning.clear(); changed = true;
            if (instance.showPending) show(instance, false, true);
            else if (instance.updatePending) acceptPreparedUpdate(instance);
          }
        } else if (fact.state == "ready" || fact.state == "failed") {
          // A compact that cannot be prepared fails the plate: never "preparing forever".
          instance.preparation = "failed";
          instance.warning = fact.state == "ready" ? "Graphics preparation reported ready without a matching resource." : fact.reasonText();
          instance.showPending = instance.updatePending = false; changed = true;
        } else if (fullReady && (instance.preparation != fact.state || instance.warning != fact.reasonText())) {
          // The full plate is ready; the compact's state (e.g. waiting for capacity) is the plate's.
          instance.preparation = fact.state; instance.warning = fact.reasonText(); changed = true;
        }
      }
      continue;
    }
    const auto matchesFact=[&](const std::shared_ptr<const Revision>& revision) {
      return revision && (!fact.hasRequestedContentHash || revision->contentHash==fact.requestedContentHash);
    };
    if (instance.clockProgramPending && instance.program && instance.clockProgramPending->number==instance.program->number && instance.clockProgramPending->number==fact.revision && matchesFact(instance.clockProgramPending)) {
      if(fact.state=="ready" && resourceMatches(fact.preparedResource,instance.clockProgramPending->contentHash)) {
        instance.program=instance.clockProgramPending; instance.programResource=fact.preparedResource;
        instance.clockProgramPending.reset(); changed=true;
      } else if(fact.state=="failed") { instance.warning=fact.reasonText(); instance.clockProgramPending.reset(); changed=true; }
    }
    if (fact.state == "ready" && instance.cue && instance.cue->number == fact.revision &&
        resourceMatches(fact.preparedResource, instance.cue->contentHash)) {
      if (instance.cueResource != fact.preparedResource) changed = true;
      instance.cueResource = fact.preparedResource;
    }
    if (instance.pendingCue && instance.pendingCue->number == fact.revision && matchesFact(instance.pendingCue) && !stylePendingOf(*instance.pendingCue)) {
      const bool ready = fact.state == "ready" && resourceMatches(fact.preparedResource, instance.pendingCue->contentHash);
      const auto state = fact.state == "ready" && !ready ? "failed" : fact.state;
      const auto warning = fact.state == "ready" && !ready ? "Graphics preparation reported ready without a matching resource." : fact.reasonText();
      if (instance.cuePreparation != state || instance.cueWarning != warning) changed = true;
      instance.cuePreparation = state; instance.cueWarning = warning;
      if (ready) {
        // A plate's pending cue also waits for its compact (promotePendingCue).
        instance.pendingCueResource = fact.preparedResource;
        promotePendingCue(instance);
        if (instance.pendingCue) instance.cuePreparation = "preparing";
        changed = true;
      } else if (state == "failed") { instance.pendingCue.reset(); instance.pendingCueResource.reset(); instance.pendingCueCompactResource.reset(); changed = true; }
    }
    if (fact.state == "ready" && instance.program && instance.program->number == fact.revision &&
        resourceMatches(fact.preparedResource, instance.program->contentHash)) {
      if (instance.programResource != fact.preparedResource) changed = true;
      instance.programResource = fact.preparedResource;
    }
    if (instance.draft->number != fact.revision || !matchesFact(instance.draft) || stylePendingOf(*instance.draft)) continue;
    // Clock ticks retain the logical edit revision. A completion for previous
    // digits must never fail or replace the latest requested text.
    if (instance.clock && fact.state=="ready" && !resourceMatches(fact.preparedResource,instance.draft->contentHash)) continue;
    if (instance.draft->binding && !sources_->contains(*instance.draft->binding)) continue;
    if (fact.state == "ready" && !resourceMatches(fact.preparedResource, instance.draft->contentHash)) {
      instance.preparation = "failed"; instance.warning = "Graphics preparation reported ready without a matching resource.";
      instance.showPending = instance.updatePending = false; changed = true; continue;
    }
    if (instance.preparation != fact.state || instance.warning != fact.reasonText()) changed = true;
    instance.preparation = fact.state; instance.warning = fact.reasonText();
    if (fact.state == "failed") instance.showPending = instance.updatePending = false;
    if (fact.state != "ready") continue;
    if (instance.draftResource != fact.preparedResource) changed = true;
    instance.draftResource = fact.preparedResource;
    // Tile plates (P4): ready only once the compact copy is prepared too; its
    // fact completes the readiness (and any pending Show or Update).
    if (instance.draft->compact && !resourceMatches(instance.draftCompactResource, instance.draft->compact->contentHash)) {
      instance.preparation = "preparing"; continue;
    }
    instance.readyRevision = fact.revision;
    if (instance.showPending) {
      show(instance, false, true); changed = true;
    } else if (instance.updatePending) {
      acceptPreparedUpdate(instance);
      changed = true;
    }
  }
  changed=applyAutomation(frame)||changed;
  if (changed) publish();
}

bool GraphicsInstances::applyAutomation(const modules::ProgramFrame& frame) {
  if(!automation_.observing() || frame.frameNumber<=0 || !frame.gpuComposed) return false;
  const auto before=automation_.traceSequence();
  std::vector<GraphicsAutomation::Subject> subjects;bool sharing=false;
  for(const auto& fact:frame.graphicsFacts) {
    if(fact.state=="share-draw-submitted") sharing=true;
    if((fact.state!="source-draw-submitted" && fact.state!="share-draw-submitted") || fact.instanceId.rfind("source:",0)!=0 || !fact.revision) continue;
    const auto sourceId=GraphicsSourceCatalog::sourceId(fact.instanceId.substr(7));
    for(const auto& source:sources_->rows().asArray()) {
      const auto* identity=source.get("identity");if(!identity || !source.get("videoOn")->asBool()) continue;
      auto binding=GraphicsSourceCatalog::read(*identity);
      if(binding && binding->sourceId==sourceId && binding->generation==int64_t(fact.revision)) {subjects.push_back({*binding,source.getString("displayName")});break;}
    }
  }
  const auto decisions=automation_.tick(subjects,frame.renderPlanEvidence?frame.renderPlanEvidence->sceneId:"",sharing,monotonicMs_());
  const auto savedResult=lastResult_;
  for(const auto& decision:decisions) {
    auto target=instances_.find(decision.instanceId);if(target==instances_.end()) {automation_.result(decision,false,"graphics-automation-target-missing",0,monotonicMs_());continue;}
    const auto send=[&](const std::string& type,Json::Object body) {
      body["schemaVersion"]=1;body["coreEpoch"]=epoch_;body["clientId"]="native-graphics-rules";body["instanceId"]=decision.instanceId;
      body["requestId"]="rule-"+std::to_string(++automationSequence_);body["expectedRevision"]=double(target->second.draft->number);
      const bool previous=automationApplying_;automationApplying_=true;
      bool accepted=false;try {accepted=apply(Json::Object{{"type",type},{"graphics",std::move(body)}});} catch(...) {automationApplying_=previous;throw;}
      automationApplying_=previous;return accepted;
    };
    bool accepted;
    if(decision.action=="hide") accepted=send("graphics-instance-trigger",{{"action","hide"}});
    else {
      Json::Object fields{{"name",decision.name},{"title",decision.secondary}};
      const auto definition=target->second.draft->definition;
      if(definition) {
        const auto* declared=definition->document().get("fields");
        for(auto field=fields.begin();field!=fields.end();) {
          if(std::none_of(declared->asArray().begin(),declared->asArray().end(),[&](const auto& d){return d.getString("id")==field->first && d.getString("type")=="string" && d.get("bindable") && d.get("bindable")->asBool();})) field=fields.erase(field);else ++field;
        }
        if(!fields.count("name")) {automation_.result(decision,false,"graphics-automation-name-field-not-bindable",target->second.draft->number,monotonicMs_());continue;}
      }
      accepted=send("graphics-instance-update",{{"target",decision.action=="update"?"program":"cue"},{"fields",fields},{"binding",decision.binding?contracts::toJson(*decision.binding):Json{}}});
      if(accepted && decision.action=="cue") accepted=send("graphics-instance-cue",{{"rideTake",false}});  // rehearsal never rides the Take
      else if(accepted && decision.action=="show") accepted=send("graphics-instance-trigger",{{"action","show"}});
    }
    automation_.result(decision,accepted,lastResult_.getString("reason"),target->second.draft->number,monotonicMs_());
  }
  // Rule acknowledgements cannot replace the last external operator result.
  lastResult_=savedResult;
  return before!=automation_.traceSequence() || !decisions.empty();
}

void GraphicsInstances::setProgramRevision(Instance& instance, const std::shared_ptr<const Revision>& revision) {
  const bool nextLayered = layered(*revision);
  const bool changesMode = instance.program && layered(*instance.program) != nextLayered;
  instance.program = revision;
  if (changesMode) {
    instance.awaitingEntrance = false;
    const double now = monotonicMs_();
    instance.timeline.clear();
    instance.layered.clear();
    if (!instance.suspendedBy.empty() || instance.entranceHeld) {
      instance.visibility = instance.entranceHeld ? "awaiting-composition" : "hidden";
    } else {
      if (nextLayered) {
        instance.layered.configure(0, 0);
        instance.layered.show(now);
      } else {
        instance.timeline.show({}, now);
      }
      ++instance.entrances;  // a motion-mode change restarts the timeline
      instance.visibility = "on-air";
    }
  }
  if (nextLayered) {
    const auto& summary = drawnDefinition(*revision)->motionSummary();
    instance.layered.configure(motionTotal(summary, revision->entrance, true),
        motionTotal(summary, revision->exit, false), revision->speed);
  }
}

void GraphicsInstances::acceptPreparedUpdate(Instance& instance) {
  // A whileUndrawn rename (P4) is adopted only if the plate is still undrawn
  // now that it is prepared; a plate drawn meanwhile keeps its Program name and
  // the draft waits for Update.
  if (instance.updateWhileUndrawn) {
    instance.updateWhileUndrawn = false;
    if (tileDrawn(instance, monotonicMs_())) { instance.updatePending = false; return; }
  }
  if (instance.programResource && instance.programResource->crawl &&
      instance.draftResource && instance.draftResource->crawl &&
      sameDefinition(instance.program->definition, instance.draft->definition) &&
      sameDefinition(instance.program->styled, instance.draft->styled)) {
    const auto& playback = *instance.programResource->crawl;
    if (playback.loop && !instance.crawlBoundaryMs)
      instance.crawlBoundaryMs = instance.crawlClock.nextBoundary(monotonicMs_(), playback);
    instance.updatePending = playback.loop;
    return;
  }
  const bool startsCrawl = instance.draftResource && instance.draftResource->crawl;
  setProgramRevision(instance, instance.draft);
  instance.programResource = instance.draftResource;
  instance.programCompactResource = instance.draftCompactResource;
  instance.updatePending = false;
  instance.firstDrawSubmittedFrame = 0;
  instance.crawlBoundaryMs.reset();
  if (startsCrawl) {
    instance.crawlClock.restart(monotonicMs_());
    instance.crawlComplete = false;
  }
}

void GraphicsInstances::advanceCrawls() {
  const auto now = monotonicMs_();
  bool changed = false;
  for (auto& [_, instance] : instances_) {
    if (!instance.program || !instance.programResource || !instance.programResource->crawl || instance.awaitingEntrance ||
        instance.entranceHeld)
      continue;
    if (instance.updatePending && instance.crawlBoundaryMs &&
        instance.crawlClock.reached(now, *instance.crawlBoundaryMs)) {
      instance.crawlClock.adopt(*instance.crawlBoundaryMs);
      instance.firstDrawSubmittedFrame = 0;
      setProgramRevision(instance, instance.draft);
      instance.programResource = instance.draftResource;
      instance.programCompactResource = instance.draftCompactResource;
      instance.updatePending = false;
      instance.crawlBoundaryMs.reset();
      changed = true;
    }
    const auto& playback = *instance.programResource->crawl;
    const bool complete = instance.crawlClock.sample(now, playback.speed, playback.passWidth, playback.loop).complete;
    if (complete != instance.crawlComplete) {
      instance.crawlComplete = complete;
      changed = true;
    }
  }
  if (changed) publish();
}

void GraphicsInstances::startEntrance(Instance& instance, double now) {
  instance.exitStartFrame = 0;  // a new entrance: the next exit records its own start
  ++instance.entrances;
  instance.crawlClock.restart(now);
  instance.crawlComplete = false;
  if (layered(*instance.program)) {
    instance.layered.show(now);
    instance.visibility = instance.layered.visibility(now);
  } else {
    instance.timeline.show(instance.program->entrance.scaled(instance.program->speed), now);
    instance.visibility = instance.timeline.phase(now);
  }
}

void GraphicsInstances::stampShowRequest(Instance& instance) {
  instance.showRequestSequence = ++showSequence_;
  instance.showByAutomation = automationApplying_;
  instance.showByScene = sceneEntryApplying_;  // a cut's tie entry (P3)
  instance.showByTake = takeEntryApplying_;    // a Take's rider or layout cue (Smart move gate)
  instance.slotRefusal.clear();
  // #1716: the Show's latency trace starts at the request that asked for it (a pending Show
  // adopted later keeps it; adoptPending never re-stamps).
  instance.entryTiming = {};
  instance.entryTiming.request = requestStamp_;
  instance.entryTiming.appliedMs = monotonicMs_();
}

bool GraphicsInstances::show(Instance& instance, bool fromCue, bool adoptPending) {
  if (!adoptPending) stampShowRequest(instance);
  auto revision = fromCue ? instance.cue : instance.draft;
  auto resource = fromCue ? instance.cueResource : instance.draftResource;
  auto compactResource = fromCue ? instance.cueCompactResource : instance.draftCompactResource;
  const auto claim = claimSlot(instance, adoptPending);
  if (claim == SlotClaim::Refused) {
    instance.showPending = false;  // the refused intent is dropped, never retried later
    return false;
  }
  // Scene ties (P3). A Show presents: it ends a manual "hidden until entry"
  // hold and the last cut's refusal. It presents held ("@scene", never
  // visible) in two cases: an automation Show of a global row into one of its
  // except scenes (an operator Show there shows it: the except rule fires on
  // entry only), and a legacy scene-scoped Show while Program is elsewhere
  // (today's meaning: visible only in its scene). Otherwise a Show drops any
  // "@scene" hold.
  instance.tieHiddenUntilEntry = false;
  instance.tieRefusal.clear();
  const auto& ties = instance.ties;
  const bool heldByScene = programSceneId_ != "unloaded" &&
      ((instance.showByAutomation && !ties.scoped() && ties.excepts(programSceneId_)) ||
       (ties.scoped() && !ties.followScene && !ties.ties(programSceneId_)));
  if (heldByScene) instance.suspendedBy.insert(std::string(kSceneHold));
  else instance.suspendedBy.erase(std::string(kSceneHold));
  if (claim == SlotClaim::Wait) {
    // Wait timing: accepted, held off Program until the exit it waits on ends.
    instance.slotWaitRevision = std::move(revision);
    instance.slotWaitResource = std::move(resource);
    instance.slotWaitCompactResource = std::move(compactResource);
    instance.showPending = instance.updatePending = false;
    return true;
  }
  present(instance, std::move(revision), std::move(resource), std::move(compactResource));
  return true;
}

GraphicsSlot GraphicsInstances::effectiveSlot(const Instance& instance) const {
  return instance.stack ? GraphicsSlot::Free : instance.slot;
}

// Program presentation claims the slot: every other occupant (for Tile names,
// only another group) is replaced with its own exit. Replace timing "overlap"
// presents the incoming instance at once, as its occupant's exit starts.
// Two refusals keep Program as it is (owner rulings, Task 1 review):
// - newest intent wins: a pending Show adopted on ready never replaces a
//   graphic that was shown after that pending Show was requested;
// - an automation Show replaces only automation-owned occupants, never an
//   operator's graphic.
// Suspension (Task 2, spec 6.2):
// 1. a Full screen suspends every Lower third and Tile names occupant;
// 2. a Lower third suspends Tile names occupants (lowerThirdSuspendsTileNames);
// 3. Tile names replace a Lower third occupant (the newest explicit Show is the
//    one the operator sees; under the same per-show setting as rule 2);
// 4. a Lower third or Tile names shown under a Full screen presents suspended
//    and never becomes visible until the Full screen leaves.
// A replaced suspender hands its suspensions to the incoming one (no flicker).
// Replace timing "wait" (Task 3) runs every rule above at claim time, then
// holds the incoming entrance (SlotClaim::Wait, holding the slot) while any
// exit that blocks it is running: an evicted occupant's, or one that started
// earlier and so no longer occupies the slot (holdsEntrance). An exit of
// "none" or an already-suspended occupant blocks nothing.
GraphicsInstances::SlotClaim GraphicsInstances::claimSlot(Instance& incoming, bool adoptPending) {
  const auto slot = effectiveSlot(incoming);
  if (slot == GraphicsSlot::Free) return SlotClaim::Present;
  const bool overTileNames = slotSettings_.lowerThirdSuspendsTileNames;
  std::vector<Instance*> occupants;
  for (auto& [id, other] : instances_) {
    if (id == incoming.id || !other.occupied) continue;
    const bool sameSlot = *other.occupied == slot &&
        !(slot == GraphicsSlot::TileNames && other.slotGroup == incoming.slotGroup);
    const bool lowerThirdUnderTileNames = overTileNames && slot == GraphicsSlot::TileNames &&
        *other.occupied == GraphicsSlot::LowerThird;
    if (sameSlot || lowerThirdUnderTileNames) occupants.push_back(&other);
  }
  for (const auto* occupant : occupants) {
    if (adoptPending && occupant->presentedSequence > incoming.showRequestSequence) {
      incoming.slotRefusal = "graphics-show-superseded-by-newer-graphic";
      return SlotClaim::Refused;
    }
    if (incoming.showByAutomation && !automation_.owns(occupant->id)) {
      incoming.slotRefusal = "graphics-slot-held-by-operator-graphic";
      return SlotClaim::Refused;
    }
  }
  const std::string via = incoming.showByAutomation ? "automation" : incoming.showByScene ? "scene-tie" :
      adoptPending ? "pending-show" : "operator";
  const bool suspender = slot == GraphicsSlot::FullScreen || (slot == GraphicsSlot::LowerThird && overTileNames);
  if (suspender)
    for (auto* occupant : occupants)
      if (occupant->occupied == slot) releaseSuspensionsBy(occupant->id, incoming.id);
  for (auto* occupant : occupants) evict(*occupant, incoming.id, via);
  if (suspender)
    for (auto& [id, other] : instances_) {
      if (id == incoming.id || !other.occupied) continue;
      if (*other.occupied == GraphicsSlot::TileNames ||
          (slot == GraphicsSlot::FullScreen && *other.occupied == GraphicsSlot::LowerThird))
        suspend(other, incoming.id);
    }
  if (slot == GraphicsSlot::LowerThird || slot == GraphicsSlot::TileNames)
    for (const auto& [id, other] : instances_)
      if (id != incoming.id && other.occupied == GraphicsSlot::FullScreen) {
        // Rule 4: present() sees the suspension and never starts the entrance.
        incoming.suspendedBy.insert(id);
        if (std::find(lastSuspended_.begin(), lastSuspended_.end(), incoming.id) == lastSuspended_.end())
          lastSuspended_.push_back(incoming.id);
      }
  if (slotSettings_.waitForExit) {
    const auto now = monotonicMs_();
    const Instance* last = nullptr;
    double lastEnd = 0;
    for (const auto& [id, other] : instances_) {
      if (id == incoming.id || !holdsEntrance(other, slot, incoming, now)) continue;
      const double end = exitEndsAtMs(other, now);
      if (!last || end > lastEnd) { last = &other; lastEnd = end; }
    }
    if (last) {
      incoming.slotWaitFor = last->id;
      incoming.slotWaitSlot = slot;
      incoming.occupied = slot;  // a later Show in this slot replaces the waiting one
      incoming.presentedSequence = incoming.showRequestSequence;
      incoming.replacedBy.clear(); incoming.replacedVia.clear(); incoming.slotRefusal.clear();
      return SlotClaim::Wait;
    }
  }
  return SlotClaim::Present;
}

bool GraphicsInstances::holdsEntrance(const Instance& exiting, GraphicsSlot slot, const Instance& incoming, double now) const {
  if (!exiting.exitingFrom || !exiting.program || motionPhase(exiting, now) != "exiting") return false;
  const auto from = *exiting.exitingFrom;
  if (from == slot) return !(slot == GraphicsSlot::TileNames && exiting.slotGroup == incoming.slotGroup);
  if (slot == GraphicsSlot::TileNames && from == GraphicsSlot::LowerThird) return slotSettings_.lowerThirdSuspendsTileNames;
  // A Full screen's exit holds what it suspends (its restores also wait for it).
  return (slot == GraphicsSlot::LowerThird || slot == GraphicsSlot::TileNames) && from == GraphicsSlot::FullScreen;
}

double GraphicsInstances::exitEndsAtMs(const Instance& instance, double now) {
  return layered(*instance.program) ? instance.layered.exitEndsAtMs(now) : instance.timeline.endsAtMs();
}

void GraphicsInstances::cancelSlotWait(Instance& instance) {
  instance.slotWaitFor.clear();
  instance.slotWaitRevision.reset();
  instance.slotWaitResource.reset();
  instance.slotWaitCompactResource.reset();
  instance.slotWaitSlot = GraphicsSlot::Free;
}

// Presents every waiting instance whose awaited exit has ended (or whose
// awaited graphic left Program another way or entered again).
bool GraphicsInstances::completeSlotWaits() {
  bool changed = false;
  const auto now = monotonicMs_();
  for (auto& [_, instance] : instances_) {
    if (instance.slotWaitFor.empty()) continue;
    const auto awaited = instances_.find(instance.slotWaitFor);
    if (awaited != instances_.end() && awaited->second.program && motionPhase(awaited->second, now) == "exiting") continue;
    auto revision = std::move(instance.slotWaitRevision);
    auto resource = std::move(instance.slotWaitResource);
    auto compactResource = std::move(instance.slotWaitCompactResource);
    const auto claimed = instance.slotWaitSlot;
    cancelSlotWait(instance);
    changed = true;
    if (!revision || (revision->binding && !sources_->contains(*revision->binding))) {
      instance.slotRefusal = "source-identity-changed";
      if (!instance.program) endProgramPresence(instance);
      continue;
    }
    // Into the slot the wait claimed (still held: every way a claim is lost
    // cancels the wait), never a slot set by metadata while it waited.
    present(instance, std::move(revision), std::move(resource), std::move(compactResource), claimed);
  }
  return changed;
}

void GraphicsInstances::evict(Instance& occupant, const std::string& by, const std::string& via) {
  occupant.replacedBy = by;
  occupant.replacedVia = via;
  const auto from = occupant.occupied;
  occupant.occupied.reset();
  lastReplaced_.push_back(occupant.id);
  // No automation_.manual() here: a slot replace is not an operator override
  // of the occupant, so its rule (if any) stays armed (owner ruling).
  const auto now = monotonicMs_();
  if (occupant.program && !occupant.suspendedBy.empty() && motionPhase(occupant, now) == "hidden") {
    // A suspended occupant is already off screen: clear it without a second exit.
    clearProgram(occupant);
    return;
  }
  // Visible, or still playing its suspension exit: it finishes that exit and
  // is not restored later.
  occupant.suspendedBy.clear();
  startHide(occupant);  // also cancels a slot wait (a waiting occupant shows nothing)
  if (occupant.program) occupant.exitingFrom = from;
  // Publish the exit now (advanceAnimations may erase instances, so it is
  // not run inside claimSlot's walk); hidden is retired by the next tick.
  if (occupant.program) occupant.visibility = motionPhase(occupant, now);
}

void GraphicsInstances::suspend(Instance& target, const std::string& by) {
  const bool wasShown = target.suspendedBy.empty();
  target.suspendedBy.insert(by);
  if (std::find(lastSuspended_.begin(), lastSuspended_.end(), target.id) == lastSuspended_.end())
    lastSuspended_.push_back(target.id);
  if (!wasShown || !target.program) return;
  // Only the motion: a suspended graphic keeps its slot, its revision and the
  // suspensions it holds itself (a suspended Lower third still hides Tile names).
  const auto now = monotonicMs_();
  if (target.awaitingEntrance || target.entranceHeld) {
    // Never composed yet (or held by the Smart move gate, which it stays
    // under): it never appears, so it plays no exit.
    target.awaitingEntrance = false;
    target.timeline.clear(); target.layered.clear();
  } else {
    // Review of #1703: only a hide that starts a NEW exit clears the start frame; on an
    // instance already exiting (or hidden) the hide is a no-op for the motion, and
    // clearing it would re-anchor the exit later than it really started.
    const auto before = motionPhase(target, now);
    if (before != "exiting" && before != "hidden") target.exitStartFrame = 0;
    if (layered(*target.program)) target.layered.hide(now);
    else target.timeline.hide(target.program->exit.scaled(target.program->speed), now);
  }
  target.visibility = motionPhase(target, now);
}

void GraphicsInstances::releaseSuspensionsBy(const std::string& id, const std::string& transferTo) {
  for (auto& [otherId, other] : instances_) {
    if (!other.suspendedBy.erase(id)) continue;
    if (!transferTo.empty() && transferTo != otherId) { other.suspendedBy.insert(transferTo); continue; }
    if (other.suspendedBy.empty() && other.program) restore(other);
  }
}

void GraphicsInstances::restore(Instance& instance) {
  // Restoring is part of the explicit action that removed the suspender; the
  // graphic replays its own entrance. One whose Program revision was never
  // drawn (shown under a Full screen, or updated while suspended) waits for
  // composition first, like any first Show. One the Smart move gate holds
  // stays held; releaseEntrances starts it.
  if (instance.entranceHeld) {
    instance.visibility = "awaiting-composition";
    return;
  }
  if (instance.firstDrawSubmittedFrame == 0 && entranceDurationMs(*instance.program) > 0 && !tileArmed(instance) &&
      entranceAwaitsComposition(instance)) {
    instance.timeline.clear(); instance.layered.clear();
    instance.awaitingEntrance = true;
    instance.visibility = "awaiting-composition";
    return;
  }
  startEntrance(instance, monotonicMs_());
}

std::string GraphicsInstances::motionPhase(const Instance& instance, double now) {
  return instance.program && layered(*instance.program) ? instance.layered.visibility(now) : instance.timeline.phase(now);
}

double GraphicsInstances::entranceDurationMs(const Revision& revision) {
  return (layered(revision) ? motionTotal(drawnDefinition(revision)->motionSummary(), revision.entrance, true) :
      (revision.entrance.type != "none" ? revision.entrance.durationMs : 0)) / revision.speed;
}

// #1719: waiting for the compositor's composition-eligible fact costs a full round trip through the
// Program composition, which runs a tick behind its plan (D3D11 source budget): the fact for the first
// plan comes back after the next plan is built, so the entrance's first frame was drawn 3 ticks after
// the Show while a Hide's exit draws on the next. When the Program revision's complete raster is already
// prepared on the renderer (a Show requires it) and nothing else gates the draw, the wait proves nothing.
bool GraphicsInstances::entranceAwaitsComposition(const Instance& instance) {
  const auto& revision = instance.program;
  if (!revision || revision->binding || revision->compact) return true;
  return !resourceMatches(instance.programResource, revision->contentHash);
}

double GraphicsInstances::exitDurationMs(const Revision& revision) {
  return (layered(revision) ? motionTotal(drawnDefinition(revision)->motionSummary(), revision.exit, false) :
      (revision.exit.type != "none" ? revision.exit.durationMs : 0)) / revision.speed;
}

std::vector<int64_t> GraphicsInstances::framesAwaitingDelivery() const {
  std::vector<int64_t> frames;
  for (const auto& [id, instance] : instances_) {
    if (instance.exitStartFrame > 0 && instance.exitTiming.firstDrawDeliveredMs == 0) frames.push_back(instance.exitStartFrame);
    if (instance.program && instance.entryTiming.firstDrawFrame > 0 && instance.entryTiming.firstDrawDeliveredMs == 0)
      frames.push_back(instance.entryTiming.firstDrawFrame);
  }
  return frames;
}

void GraphicsInstances::noteDelivered(int64_t frameNumber, double deliveredMs) {
  if (frameNumber <= 0) return;
  bool changed = false;
  for (auto& [id, instance] : instances_) {
    if (instance.exitStartFrame == frameNumber && instance.exitTiming.firstDrawDeliveredMs == 0) {
      instance.exitTiming.firstDrawDeliveredMs = deliveredMs; changed = true;
    }
    if (instance.entryTiming.firstDrawFrame == frameNumber && instance.entryTiming.firstDrawDeliveredMs == 0) {
      instance.entryTiming.firstDrawDeliveredMs = deliveredMs; changed = true;
    }
  }
  if (changed) publish();
}

void GraphicsInstances::noteReply(double requestReceivedMs, const ReplyStamp& reply) {
  if (requestReceivedMs <= 0) return;
  bool changed = false;
  for (auto& [id, instance] : instances_) {
    if (instance.exitTiming.request.receivedMs == requestReceivedMs) { instance.exitTiming.reply = reply; changed = true; }
    if (instance.entryTiming.request.receivedMs == requestReceivedMs) { instance.entryTiming.reply = reply; changed = true; }
  }
  if (changed) publish();
}

void GraphicsInstances::clearProgram(Instance& instance) {
  endProgramPresence(instance);
  instance.crawlBoundaryMs.reset();
  instance.showPending = instance.updatePending = false;
  instance.program.reset(); instance.clockProgramPending.reset(); instance.awaitingEntrance = false; instance.programResource.reset(); instance.programCompactResource.reset();
  instance.timeline.clear(); instance.layered.clear(); instance.visibility = "hidden"; instance.firstDrawSubmittedFrame = 0;
  instance.entranceHeld = false;
}

// Every way Program presence ends releases the slot and the suspensions this
// instance holds (restoring what only it was hiding) and drops its own.
void GraphicsInstances::endProgramPresence(Instance& instance) {
  instance.occupied.reset();
  instance.exitingFrom.reset();
  cancelSlotWait(instance);
  instance.suspendedBy.clear();
  releaseSuspensionsBy(instance.id);
}

void GraphicsInstances::present(Instance& instance, std::shared_ptr<const Revision> revision,
                                std::shared_ptr<const GraphicsPreparedResource> resource,
                                std::shared_ptr<const GraphicsPreparedResource> compactResource,
                                std::optional<GraphicsSlot> claimed) {
  const auto slot = claimed ? *claimed : effectiveSlot(instance);
  instance.occupied = slot == GraphicsSlot::Free ? std::nullopt : std::optional<GraphicsSlot>(slot);
  instance.exitingFrom.reset();
  cancelSlotWait(instance);
  instance.presentedSequence = instance.showRequestSequence;
  instance.replacedBy.clear(); instance.replacedVia.clear(); instance.slotRefusal.clear();
  if (instance.socialExpiresAtMs) instance.socialExpiresAtMs = monotonicMs_() + 15000;
  const bool starting = !instance.program;
  // Smart move gate (#1421): a graphic Program is drawing now (composed, not
  // held, its motion not hidden) is on air in both looks, so it is never held:
  // re-shown by a Take, a layout or a cut it stays drawn on every frame.
  const bool wasDrawn = instance.program && !instance.entranceHeld && instance.firstDrawSubmittedFrame != 0 &&
      motionPhase(instance, monotonicMs_()) != "hidden";
  if (instance.program != revision) instance.firstDrawSubmittedFrame = 0;
  instance.clockProgramPending.reset();
  setProgramRevision(instance, revision);
  const auto family=revision->definition?revision->definition->document().getString("family"):"lower-third";
  if(family=="lower-third" || family=="bug") managedFamilies_.insert(family);
  instance.programResource = std::move(resource);
  instance.programCompactResource = revision->compact ? std::move(compactResource) : nullptr;
  instance.crawlBoundaryMs.reset();
  // Smart move gate (#1421): a cut's tie entry or a Take's graphic waits,
  // undrawn, for the move to settle (releaseEntrances). A manual Show is not
  // held, nor is a graphic already drawn (wasDrawn). A suspended one stays held
  // when restored before the release.
  instance.entranceHeld = entrancesHeld_ && !wasDrawn && (instance.showByScene || instance.showByTake);
  if (!instance.suspendedBy.empty()) {
    // Shown under a Full screen (claimSlot rule 4): on Program, suspended, never
    // visible. A graphic still playing its suspension exit finishes it.
    const auto now = monotonicMs_();
    instance.awaitingEntrance = false;
    if (motionPhase(instance, now) != "exiting") { instance.timeline.clear(); instance.layered.clear(); }
    instance.visibility = motionPhase(instance, now);
  } else {
    if (instance.entranceHeld) {
      instance.awaitingEntrance = false;
      instance.timeline.clear(); instance.layered.clear();
      instance.visibility = "awaiting-composition";
    } else {
      // An armed tile plate (its tile absent, P4) is never composed until its tile
      // appears, so its entrance starts at once; the tile's arrival fades it in.
      if (starting && entranceDurationMs(*revision) > 0 && !tileArmed(instance) && entranceAwaitsComposition(instance))
        instance.awaitingEntrance = true;
      if (instance.awaitingEntrance) instance.visibility = "awaiting-composition";
      else startEntrance(instance, monotonicMs_());
    }
  }
  instance.showPending = instance.updatePending = false;
}

void GraphicsInstances::startHide(Instance& instance) {
  // An exiting graphic no longer holds its slot: a Show during its exit does
  // not replace it again (it finishes its own exit). Hiding ends its own
  // suspension (a hidden suspended graphic is retired by the next tick). In
  // overlap timing what it suspends is restored as its exit starts; in wait
  // timing, when the exit ends (advanceAnimations -> endProgramPresence).
  // A pending slot wait is cancelled: the waiting Show never appears.
  // A graphic the Smart move gate still holds was never seen: it leaves
  // Program at once, with no exit motion (#1421).
  if (instance.entranceHeld && instance.program) {
    clearProgram(instance);
    return;
  }
  if (instance.occupied && instance.program) instance.exitingFrom = instance.occupied;
  cancelSlotWait(instance);
  instance.occupied.reset();
  instance.suspendedBy.clear();
  if (!slotSettings_.waitForExit || !instance.program) releaseSuspensionsBy(instance.id);
  instance.crawlBoundaryMs.reset();
  instance.showPending = instance.updatePending = false;
  if (!instance.program) return;
  instance.awaitingEntrance = false;
  const auto now = monotonicMs_();
  // Only a hide that starts a NEW exit clears the start frame (set again by the first
  // frame drawn exiting, observe): an instance already exiting keeps its real start.
  const auto before = motionPhase(instance, now);
  if (before != "exiting" && before != "hidden") {
    instance.exitStartFrame = 0;
    instance.exitTiming = {};
    instance.exitTiming.request = requestStamp_;
    instance.exitTiming.appliedMs = now;
  }
  if (layered(*instance.program)) instance.layered.hide(now);
  else instance.timeline.hide(instance.program->exit.scaled(instance.program->speed), now);
}

std::string GraphicsInstances::unavailableLayoutCue(const std::string& owner,
    const std::vector<LayoutCue>& cues) const {
  for (const auto& cue : cues) {
    const auto found = instances_.find(cue.instanceId);
    if (found == instances_.end()) return cue.instanceId;
    const auto& instance = found->second;
    if (!instance.cued || instance.cueOwner != owner || instance.pendingCue || !instance.cue ||
        instance.cue->number != cue.revision ||
        (instance.cue->binding && !sources_->contains(*instance.cue->binding)) ||
        !cueReady(instance))
      return cue.instanceId;
  }
  return {};
}

// Two graphics interact when showing both would hide one of them: the same
// capacity-1 effective slot (Tile names: different groups), Lower third and
// Tile names while lowerThirdSuspendsTileNames is on (either way round), and
// a Full screen with a Lower third or Tile names. Free and stacked graphics
// never interact.
bool GraphicsInstances::slotsInteract(const Instance& a, const Instance& b) const {
  // The one shared table (GraphicsSlots.h; the shell mirrors it for its layout check).
  return graphicsSlotsInteract(effectiveSlot(a), effectiveSlot(b), a.slotGroup == b.slotGroup, slotSettings_.lowerThirdSuspendsTileNames);
}

// A guarded layout Take whose cues interact is refused whole: one Take must
// never show a graphic and hide it again.
std::string GraphicsInstances::layoutSlotConflict(const std::vector<LayoutCue>& cues) const {
  for (std::size_t second = 1; second < cues.size(); ++second) {
    const auto later = instances_.find(cues[second].instanceId);
    if (later == instances_.end()) continue;
    for (std::size_t first = 0; first < second; ++first) {
      const auto earlier = instances_.find(cues[first].instanceId);
      if (earlier == instances_.end() || earlier == later) continue;
      if (slotsInteract(earlier->second, later->second)) return cues[second].instanceId;
    }
  }
  return {};
}

bool GraphicsInstances::commitLayoutTake(const std::string& owner,
    const std::vector<LayoutCue>& cues, bool playOutOthers) {
  if (cues.empty() || !unavailableLayoutCue(owner, cues).empty() || !layoutSlotConflict(cues).empty()) return false;
  lastReplaced_.clear(); lastSuspended_.clear();
  if (playOutOthers) {
    const auto playsOut = [&](const std::string& id, const Instance& instance) {
      return (instance.program || instance.showPending || !instance.slotWaitFor.empty()) &&
          std::none_of(cues.begin(), cues.end(), [&](const auto& cue) { return cue.instanceId == id; });
    };
    for (auto& [id, instance] : instances_) if (playsOut(id, instance)) instance.suspendedBy.clear();
    for (auto& entry : instances_) {
      const auto& id = entry.first;
      auto& instance = entry.second;
      if ((!instance.program && !instance.showPending && instance.slotWaitFor.empty()) ||
          std::any_of(cues.begin(), cues.end(), [&](const auto& cue) { return cue.instanceId == id; })) continue;
      startHide(instance);
      automation_.manual(id);
    }
  }
  takeEntryApplying_ = true;  // the Smart move gate holds a layout's own rows (#1421)
  for (const auto& cue : cues) {
    auto& instance = instances_.at(cue.instanceId);
    if (show(instance, true)) clearCue(instance);
  }
  takeEntryApplying_ = false;
  // The layout's cues ride its cut; PlayOutOthers suppresses every tie entry
  // for that cut (P3 ruling 4).
  cutRiders_.clear();
  for (const auto& cue : cues) cutRiders_.insert(cue.instanceId);
  cutSuppress_ = playOutOthers;
  advanceAnimations();
  publish();
  return true;
}

bool GraphicsInstances::cueReady(const Instance& instance) {
  return instance.cue && resourceMatches(instance.cueResource, instance.cue->contentHash) &&
      (!instance.cue->compact || resourceMatches(instance.cueCompactResource, instance.cue->compact->contentHash));
}

void GraphicsInstances::promotePendingCue(Instance& instance) {
  const auto& pending = instance.pendingCue;
  if (!pending || !resourceMatches(instance.pendingCueResource, pending->contentHash)) return;
  if (pending->compact && !resourceMatches(instance.pendingCueCompactResource, pending->compact->contentHash)) return;
  instance.cue = pending; instance.cueResource = std::move(instance.pendingCueResource);
  instance.cueCompactResource = pending->compact ? std::move(instance.pendingCueCompactResource) : nullptr;
  instance.cueCrawlClock.restart(monotonicMs_());
  instance.pendingCue.reset(); instance.pendingCueResource.reset(); instance.pendingCueCompactResource.reset();
  instance.cuePreparation = "ready";
}

void GraphicsInstances::clearCue(Instance& instance) {
  instance.cueOwner.clear();
  instance.cue.reset(); instance.cueResource.reset(); instance.pendingCue.reset();
  instance.cueCompactResource.reset(); instance.pendingCueResource.reset(); instance.pendingCueCompactResource.reset();
  instance.cued = false; instance.cuePreparation = "unprepared"; instance.cueWarning.clear();
}

// Ordinary Take (P2 Task 4). The most recently cued eligible instance wins
// against every cue it interacts with (slotsInteract: same slot, Lower third /
// Tile names, Full screen over either); the losers stay cued on Preview,
// untouched, so one Take never shows a graphic and evicts it again (and never
// draws an exit for a graphic that never entered). A Tile names winner brings
// its whole group. Rehearsal cues (rideTake=false) are never eligible, so they
// never displace Program. Each shown cue goes through show(), so slot rules
// apply to Program occupants. Winners are shown oldest first.
std::vector<std::string> GraphicsInstances::takeWinnerIds() const {
  std::vector<const Instance*> eligible;
  for (const auto& [_, instance] : instances_) {
    if (!instance.cued || !instance.rideTake || !instance.cue) continue;
    if (instance.cue->binding && !sources_->contains(*instance.cue->binding)) continue;
    if (!cueReady(instance)) continue;
    eligible.push_back(&instance);
  }
  // Newest first; each cue rides unless it interacts with one already riding.
  std::sort(eligible.begin(), eligible.end(), [](const Instance* a, const Instance* b) { return a->cueSequence > b->cueSequence; });
  std::vector<const Instance*> riding;
  for (const auto* instance : eligible) {
    if (std::any_of(riding.begin(), riding.end(), [&](const Instance* rider) { return slotsInteract(*rider, *instance); })) continue;
    riding.push_back(instance);
  }
  std::vector<std::string> ids;
  for (const auto* instance : riding) ids.push_back(instance->id);
  return ids;
}

// Preview projection (P3 Task 4): the riders a Take from this state would
// present. Ordinary winners, plus every layout cue (non-empty cueOwner) that is
// ready, the condition unavailableLayoutCue checks at commit.
std::set<std::string> GraphicsInstances::projectedRiders() const {
  const auto winners = takeWinnerIds();
  std::set<std::string> riders(winners.begin(), winners.end());
  for (const auto& [id, instance] : instances_) {
    if (instance.cueOwner.empty() || !instance.cued || !instance.cue || instance.pendingCue) continue;
    if (instance.cue->binding && !sources_->contains(*instance.cue->binding)) continue;
    if (!cueReady(instance)) continue;
    riders.insert(id);
  }
  return riders;
}

// The graphics this Take presents are the next cut's riders (P3 Task 3): they
// beat entering tied rows in interacting slots and skip that cut's exit,
// hold and release rules.
void GraphicsInstances::promoteCuedForTake() {
  lastReplaced_.clear(); lastSuspended_.clear();
  auto winners = takeWinnerIds();
  std::reverse(winners.begin(), winners.end());
  cutRiders_.clear();
  cutSuppress_ = false;
  takeEntryApplying_ = true;  // the Smart move gate holds the Take's riders (#1421)
  for (const auto& id : winners) {
    auto& instance = instances_.at(id);
    if (show(instance, true)) {
      clearCue(instance);
      cutRiders_.insert(id);
    }
  }
  takeEntryApplying_ = false;
  if (!winners.empty()) publish();
}

void GraphicsInstances::holdEntrances() {
  if (entrancesHeld_) return;
  entrancesHeld_ = true;
  publish();
}

void GraphicsInstances::releaseEntrances() {
  const bool wasHeld = entrancesHeld_;
  entrancesHeld_ = false;
  bool released = false;
  const auto now = monotonicMs_();
  for (auto& [_, instance] : instances_) {
    if (!instance.entranceHeld) continue;
    instance.entranceHeld = false;
    released = true;
    if (!instance.program) continue;
    // A suspended one replays its entrance when restored (restore()).
    if (instance.suspendedBy.empty()) startEntrance(instance, now);
    else instance.visibility = "hidden";
  }
  if (wasHeld || released) publish();
}

double GraphicsInstances::exitRemainingMs() const {
  const auto now = monotonicMs_();
  double longest = 0;
  for (const auto& [_, instance] : instances_) {
    if (!instance.program || instance.entranceHeld || motionPhase(instance, now) != "exiting") continue;
    const double remaining = exitEndsAtMs(instance, now) - now;
    if (std::isfinite(remaining)) longest = std::max(longest, remaining);
  }
  return longest;
}

bool GraphicsInstances::updateAuthoring() {
  if(!authoringCompiler_) return false;
  auto publication=authoringCompiler_->poll();
  if(!publication || publication->key!=authoringKey_ || publication==authoringPublication_) return false;
  authoringPublication_=publication;
  authoringCompileMs_=publication->compileMs;
  authoringState_=Json::Object{{"key",publication->key},{"input",authoringInput_},{"state",publication->definition ? "validated" : "invalid"},{"reason",publication->error},{"layout",publication->layout}};
  return true;
}

bool GraphicsInstances::updateClocks() {
  bool changed=false;
  for (auto& entry:instances_) {
    auto& instance=entry.second; if(!instance.clock) continue;
    auto sample=instance.clock->sample(); if(!sample || sample==instance.clockSample) continue;
    instance.clockSample=sample; changed=true;
    const auto text=sample->getString("text");
    const auto revise=[&](const std::shared_ptr<const Revision>& before) -> std::shared_ptr<const Revision> {
      if(!before || (before->fieldsReady && before->templateFields.getString("time")==text)) return before;
      auto revision=std::make_shared<Revision>(*before); revision->fieldsReady=true; auto fields=revision->templateFields.asObject(); fields["time"]=text;
      revision->templateFields=std::move(fields); hashRevision(instance.templateId,*revision); return revision;
    };
    const auto draft=revise(instance.draft);
    if(draft!=instance.draft) {
      instance.draft=draft; instance.draftResource.reset(); instance.draftCompactResource.reset(); instance.readyRevision=0; instance.preparation="unprepared";
    }
    if(instance.pendingCue) {instance.pendingCue=revise(instance.pendingCue); instance.pendingCueResource.reset(); instance.pendingCueCompactResource.reset();}
    else if(instance.cue && instance.cue->templateFields.getString("time")!=text) {
      instance.pendingCue=revise(instance.cue); instance.cuePreparation="unprepared";
    }
    if(instance.program && instance.program->templateFields.getString("time")!=text) instance.clockProgramPending=revise(instance.program);
    if(sample->getString("finishAction")=="hide") {
      endProgramPresence(instance);
      instance.program.reset(); instance.clockProgramPending.reset(); instance.programResource.reset(); instance.programCompactResource.reset(); instance.timeline.clear(); instance.layered.clear();
      instance.awaitingEntrance=false; instance.visibility="hidden"; instance.showPending=instance.updatePending=false;
    }
  }
  return changed;
}

bool GraphicsInstances::advanceAnimations() {
  bool changed = false;
  const auto now = monotonicMs_();
  for (auto it = instances_.begin(); it != instances_.end();) {
    auto& instance = (it++)->second;
    if (instance.socialExpiresAtMs && now >= *instance.socialExpiresAtMs) {
      endProgramPresence(instance);
      const auto order = instance.rackOrder;
      instances_.erase(instance.id);
      for (auto& [_, other] : instances_) if (other.rackOrder > order) --other.rackOrder;
      changed = true;
      continue;
    }
    if ((instance.awaitingEntrance || instance.entranceHeld) && instance.program) continue;
    const bool useLayers = instance.program && layered(*instance.program);
    if (useLayers) instance.layered.settle(now);
    const auto phase = useLayers ? instance.layered.visibility(now) : instance.timeline.phase(now);
    if (phase != instance.visibility) { instance.visibility = phase; changed = true; }
    if (phase == "hidden" && instance.program && instance.suspendedBy.empty()) {
      endProgramPresence(instance);
      instance.program.reset(); instance.clockProgramPending.reset(); instance.awaitingEntrance=false; instance.programResource.reset(); instance.programCompactResource.reset(); instance.updatePending = false;
      instance.firstDrawSubmittedFrame = 0; changed = true;
    }
  }
  return completeSlotWaits() || changed;
}

bool GraphicsInstances::hasCue() const {
  return std::any_of(instances_.begin(), instances_.end(), [](const auto& item) { return item.second.cued && !item.second.socialExpiresAtMs; });
}

void GraphicsInstances::publish() {
  projectPreview();
  // #1705 exit / #1716 entry latency trace, on the core's steady clock (ms).
  const auto latencyJson = [](const auto& timing, int64_t firstDrawFrame) {
    return Json(Json::Object{
        {"requestReceivedMs", timing.request.receivedMs}, {"requestReceivedUtcMs", timing.request.receivedUtcMs},
        {"requestDequeuedMs", timing.request.dequeuedMs}, {"coreAcquiredMs", timing.request.coreAcquiredMs},
        {"appliedMs", timing.appliedMs}, {"firstDrawFrame", double(firstDrawFrame)},
        {"firstDrawTickStartMs", timing.firstDrawTickStartMs}, {"firstDrawPlanBuiltMs", timing.firstDrawPlanBuiltMs},
        {"firstDrawRenderedMs", timing.firstDrawRenderedMs}, {"firstDrawDeliveredMs", timing.firstDrawDeliveredMs},
        {"replyAssembleStartMs", timing.reply.assembleStartMs}, {"replyProjectedMs", timing.reply.projectedMs},
        {"replySerializedMs", timing.reply.serializedMs}, {"replyEnqueuedMs", timing.reply.enqueuedMs},
        {"replyWrittenMs", timing.reply.writtenMs}});
  };
  const auto sortedIds = [](const std::set<std::string>& values) {
    Json::Array ids; for (const auto& id : values) ids.emplace_back(id); return ids;  // std::set: sorted
  };
  const auto suspendedIds = [](const Instance& instance) {
    Json::Array ids; for (const auto& id : instance.suspendedBy) ids.emplace_back(id); return ids;  // std::set: sorted
  };
  Json::Array rows;
  const double now = monotonicMs_();
  for (const auto* item : orderedInstances()) {
    const auto& instance=*item;
    const auto& a = instance.draft->appearance;
    const contracts::GraphicsRevisionIdentity identity{instance.id, epoch_, static_cast<int64_t>(instance.draft->number)};
    const auto firstComposition = instance.program && instance.firstDrawSubmittedFrame > 0
        ? contracts::toJson(contracts::GraphicsCompositionFact{
            {instance.id, epoch_, static_cast<int64_t>(instance.program->number)}, instance.firstDrawSubmittedFrame, "draw-submitted"})
        : Json{};
    rows.emplace_back(Json::Object{
      {"identity", contracts::toJson(identity)},
      {"preparationObservation", contracts::toJson(contracts::GraphicsPreparationFact{identity, instance.preparation, instance.warning})},
      {"firstCompositionObservation", firstComposition},
      {"label",instance.label},{"rackOrder",instance.rackOrder},{"instanceId", instance.id}, {"templateId", instance.templateId}, {"templateVersion", instance.draft->definition ? instance.draft->definition->version() : 1},
      {"scope", instance.scope},
      // Scene ties (P3). sceneId: the single tied id, else "" (compatibility).
      {"sceneId", instance.ties.sceneIds.size() == 1 ? *instance.ties.sceneIds.begin() : std::string{}},
      {"sceneIds", sortedIds(instance.ties.sceneIds)}, {"exceptSceneIds", sortedIds(instance.ties.exceptSceneIds)},
      {"followScene", instance.ties.followScene}, {"tieOrder", double(instance.ties.tieOrder)},
      {"tieHold", heldDown(instance) ? "hidden-until-entry" : ""}, {"tieRefusal", instance.tieRefusal},
      {"tiePreview", tiePreview_.count(instance.id) != 0}, {"tieStays", tieStays_.count(instance.id) != 0},
      {"slot", std::string(graphicsSlotName(instance.slot))}, {"stack", instance.stack}, {"slotGroup", instance.slotGroup},
      {"occupiedSlot", instance.occupied ? std::string(graphicsSlotName(*instance.occupied)) : std::string{}},
      {"suspendedBy", suspendedIds(instance)},
      {"replacedBy", instance.replacedBy}, {"replacedVia", instance.replacedVia}, {"slotRefusal", instance.slotRefusal},
      {"slotWaitFor", instance.slotWaitFor},
      {"clock",instance.clockSample ? *instance.clockSample : Json{}},
      {"crawlPlayback", instance.programResource && instance.programResource->crawl ?
          (instance.crawlComplete ? "complete" : instance.crawlClock.paused() ? "paused" : "playing") : ""},
      {"crawlPendingRevision", instance.programResource && instance.programResource->crawl && instance.updatePending ?
          double(instance.draft->number) : 0.},
      {"clockConfigurationRevision",instance.clock ? double(instance.clockConfigurationRevision) : 0.},
      {"clockRequestedConfiguration",instance.clockRequestedConfiguration},
      {"revision", double(instance.draft->number)}, {"programRevision", instance.program ? double(instance.program->number) : 0.},
      {"cueRevision", instance.cue ? double(instance.cue->number) : 0.},
      {"cueTemplateVersion",instance.cue && instance.cue->definition ? instance.cue->definition->version() : 1},
      {"programTemplateVersion",instance.program && instance.program->definition ? instance.program->definition->version() : 1},
      {"cueRequestedRevision", double(instance.cueRequestedRevision)},
      {"cuePending", instance.pendingCue != nullptr}, {"cueOwner", instance.cueOwner}, {"cuePreparation", instance.cuePreparation}, {"cueWarning", instance.cueWarning},
      {"cueFields", instance.cue ? (instance.cue->definition ? instance.cue->templateFields : Json{Json::Object{{"name", instance.cue->name}, {"title", instance.cue->title}}}) : Json{}},
      {"cueStyle", instance.cue ? styleState(instance.cue->appearance) : Json{}},
      {"cuePalette", instance.cue ? instance.cue->palette : Json{}},
      {"cueBinding", instance.cue && instance.cue->binding ? contracts::toJson(*instance.cue->binding) : Json{}},
      {"cueAnimations", instance.cue ? Json{instance.cue->speed != 1 ? Json::Object{{"in", instance.cue->entrance.json()}, {"out", instance.cue->exit.json()}, {"speed", instance.cue->speed}} :
          Json::Object{{"in", instance.cue->entrance.json()}, {"out", instance.cue->exit.json()}}} : Json{}},
      {"cueResource", resourceState(instance.cueResource)},
      {"preparation", instance.preparation}, {"cued", instance.cued}, {"rideTake", instance.rideTake}, {"showPending", instance.showPending},
      {"preparedResource", resourceState(instance.draftResource)}, {"programResource", resourceState(instance.programResource)},
      {"readyRevision", double(instance.readyRevision)},
      // Tile plates (P4): tile presence from observeTiles; drawn = visible or fading.
      {"tile", instance.tile ? [&] {
          Json::Object tile{{"compactTemplateId", instance.tile->compactTemplateId},
              {"compactTemplateVersion", instance.tile->compactTemplateVersion}, {"state", instance.tileState.state},
              {"variant", tileVariantName(instance.tileState.variant)}, {"drawn", tileDrawn(instance, now)},
              {"asideFor", instance.tileState.asideFor}};
          // Round 2: a shrunk-to-fit plate says by how much (absent otherwise, so older readers and vectors are unchanged).
          if (instance.tileState.variant == TileVariant::CompactScaled) tile["scale"] = instance.tileState.scale;
          return Json{std::move(tile)};
        }() : Json{}},
      {"visibility", !instance.program ? (instance.slotWaitFor.empty() ? "hidden" : "waiting-for-slot") :
          !instance.suspendedBy.empty() && instance.visibility == "hidden" ? "suspended" :
          // An armed plate (on Program, its tile absent) is on air, not entering.
          instance.visibility == "on-air" && instance.firstDrawSubmittedFrame == 0 && !(instance.tile && !tileDrawn(instance, now)) ? "entering" : instance.visibility},
      {"entranceHeld", instance.entranceHeld && instance.program != nullptr},
      {"firstDrawSubmittedFrame", double(instance.firstDrawSubmittedFrame)},
      {"programExitMs", instance.program ? exitDurationMs(*instance.program) : 0.},
      {"programExitStartFrame", instance.program ? double(instance.exitStartFrame) : 0.},
      {"programExitTiming", instance.program && instance.exitTiming.appliedMs > 0 ? latencyJson(instance.exitTiming, instance.exitStartFrame) : Json{}},
      {"programEntryTiming", instance.program && instance.entryTiming.appliedMs > 0 ? latencyJson(instance.entryTiming, instance.entryTiming.firstDrawFrame) : Json{}},
      {"entrances", double(instance.entrances)},
      {"currentlyComposed", instance.currentlyComposed && instance.program != nullptr},
      {"warning", instance.warning}, {"sourceId", instance.draft->sourceId},
      {"binding", instance.draft->binding ? contracts::toJson(*instance.draft->binding) : Json{}},
      {"bindingState", !instance.draft->binding ? "unbound" : sources_->contains(*instance.draft->binding) ? "bound" : "source-identity-changed"},
      {"programBinding", instance.program && instance.program->binding ? contracts::toJson(*instance.program->binding) : Json{}},
      {"image",instance.draft->imageReference},{"cueImage",instance.cue?instance.cue->imageReference:Json{}},{"programImage",instance.program?instance.program->imageReference:Json{}},
      {"fields", instance.draft->definition ? instance.draft->templateFields : Json{Json::Object{{"name", instance.draft->name}, {"title", instance.draft->title}}}},
      {"style", styleState(a)}, {"palette", instance.draft->palette},
      {"placement",instance.draft->placement ? instance.draft->placement->json() : Json{}},
      {"programPlacement",instance.program && instance.program->placement ? instance.program->placement->json() : Json{}},
      {"cuePlacement",instance.cue && instance.cue->placement ? instance.cue->placement->json() : Json{}},
      {"animations", animationsState(*instance.draft)},
      {"programAnimations", instance.program ? animationsState(*instance.program) : Json{}},
      {"programSourceId", instance.program ? instance.program->sourceId : ""},
      {"programFields", instance.program ? (instance.program->definition ? instance.program->templateFields : Json{Json::Object{{"name", instance.program->name}, {"title", instance.program->title}}}) : Json{}},
      {"programStyle", instance.program ? styleState(instance.program->appearance) : Json{}},
      {"programPalette", instance.program ? instance.program->palette : Json{}},
      // Pack motion style (#1420 Task 9): the pack id each revision was sent with; null for none.
      {"motionStyle", instance.draft->motionStyle.empty() ? Json{} : Json{instance.draft->motionStyle}},
      // Review T9-I2: the draft's styled definition is still resolving off the control owner.
      {"motionStylePending", stylePendingOf(*instance.draft) || (instance.pendingCue && stylePendingOf(*instance.pendingCue))},
      {"motionStyleWarning", instance.motionStyleWarning},
      {"cueMotionStyle", instance.cue && !instance.cue->motionStyle.empty() ? Json{instance.cue->motionStyle} : Json{}},
      {"programMotionStyle", instance.program && !instance.program->motionStyle.empty() ? Json{instance.program->motionStyle} : Json{}}});
  }
  Json::Object occupancy;
  const auto ordered = orderedInstances();
  for (size_t index = 0; index < kGraphicsSlotNames.size(); ++index) {
    const auto slot = static_cast<GraphicsSlot>(index);
    if (slot == GraphicsSlot::Free) continue;
    Json::Array ids;
    for (const auto* item : ordered) if (item->occupied == slot) ids.emplace_back(item->id);
    occupancy[std::string(kGraphicsSlotNames[index])] = std::move(ids);
  }
  Json slots = Json::Object{{"replaceTiming", slotSettings_.waitForExit ? "wait" : "overlap"},
      {"lowerThirdSuspendsTileNames", slotSettings_.lowerThirdSuspendsTileNames},
      {"configured", slotSettings_.configured}, {"revision", double(slotSettings_.revision)},
      {"occupancy", std::move(occupancy)}};
  // Scene ties (P3): the settled on-air scene and the last cut (null until one).
  Json sceneTies = Json::Object{{"programSceneId", programSceneId_}, {"previewSceneId", previewSceneId_},
      {"nextCut", Json::Object{{"sceneId", nextCutSceneId_}, {"suppressEntries", nextCutSuppress_}}}, {"lastCut", lastCut_},
      {"groupHolds", [&] { Json::Array ids; for (const auto& [id, _] : groupHolds_) ids.emplace_back(id); return ids; }()},
      {"entrancesHeld", entrancesHeld_}, {"previewTieChanges", double(previewTieChanges_)}};
  const auto budget = GraphicsResourceBudget::process().counters();
  Json::Array operations;for(const auto& operation:operations_) operations.push_back(operation.result);
  Json::Object state{{"operations",operations},{"automation",automation_.snapshot()},{"familyAuthorities",Json::Object{{"lower-third",managedFamilies_.count("lower-third")?"instances":"legacy"},{"bug",managedFamilies_.count("bug")?"instances":"legacy"}}},{"schemaVersion", 1}, {"coreEpoch", epoch_}, {"authoring",authoringState_}, {"instances", std::move(rows)}, {"slots", std::move(slots)}, {"sceneTies", std::move(sceneTies)},
      {"resourceBudgetAtStatePublication", Json::Object{{"kind", "allocation-model"},{"residentResources",double(budget.residentResources)},{"residentHighWater",double(budget.residentHighWater)},{"residentLimit",double(budget.residentLimit)},
          {"cpuBytes", double(budget.cpuBytes)}, {"gpuBytes", double(budget.gpuBytes)},
          {"activePreparations", double(budget.activePreparations)}, {"cpuHighWater", double(budget.cpuHighWater)},
          {"gpuHighWater", double(budget.gpuHighWater)}, {"preparationHighWater", double(budget.preparationHighWater)},
          {"refused", double(budget.refused)}, {"cpuLimit", double(budget.cpuLimit)},
          {"gpuLimit", double(budget.gpuLimit)}, {"preparationLimit", double(budget.preparationLimit)}}},
      // F.0: an opted-in shell gets the summary and fetches full rows by revision.
      {"templates", !templateCatalogByFetch_ ? templatesPublication_->catalog :
          templatesPublication_->catalogDefaultVersionSummaries.count(catalogDefaultVersion_)
              ? templatesPublication_->catalogDefaultVersionSummaries.at(catalogDefaultVersion_) : templatesPublication_->catalogSummary},
      {"templatesRevision", double(templatesPublication_->templatesRevision)}, {"templateInstalls", templatesPublication_->installs},
      {"templatePacks", templatesPublication_->packs}, {"thumbnails", templatesPublication_->instanceThumbnails}, {"thumbnailsRevision", double(templatesPublication_->instanceThumbnailsRevision)}, {"templateThumbnailPalette", templatesPublication_->thumbnailPalette},
      {"encodedTemplateAssetBytes", double(templatesPublication_->encodedAssetBytes)}, {"encodedTemplateAssetLimit", 128 * 1024 * 1024},
      {"sources", sources_->rows()}, {"sourceBindingStatus", sources_->status()}, {"lastResult", lastResult_}};
  if (templateCatalogByFetch_) state.emplace("templatesByFetch", true);
  snapshot_ = std::move(state);
}
}  // namespace corevideo::graphics
