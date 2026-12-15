#include "graphics/GraphicsMotionStyle.h"
#include "core/BoundedAsyncLog.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>

namespace corevideo::graphics {
using rpc::Json;
namespace {
constexpr double kContainTolerance = 0.5;  // px

struct Entry {
  const Json* node = nullptr;
  std::string id, type;
  std::vector<size_t> children;
};

bool contains(const GraphicsBox& outer, const GraphicsBox& inner) {
  return inner.x >= outer.x - kContainTolerance && inner.y >= outer.y - kContainTolerance &&
      inner.x + inner.width <= outer.x + outer.width + kContainTolerance &&
      inner.y + inner.height <= outer.y + outer.height + kContainTolerance;
}

bool isShape(const std::string& type) { return type == "rect" || type == "ellipse" || type == "line"; }

class Resolver {
 public:
  Resolver(const Json& document, const std::vector<GraphicsNodeGeometry>& nodes) {
    for (const auto& node : nodes) boxes_[node.id] = node.box;
    if (const auto* layers = document.get("layers"); layers && layers->isArray())
      for (const auto& layer : layers->asArray()) walk(layer);
    for (size_t i = 0; i < entries_.size(); ++i)
      if (entries_[i].type == "text" && boxes_.count(entries_[i].id)) texts_.push_back(i);
    roles_.resize(entries_.size());
    done_.assign(entries_.size(), false);
  }
  std::vector<GraphicsLayerRoleAssignment> run(const std::vector<GraphicsNodeGeometry>& nodes) {
    for (size_t i = 0; i < entries_.size(); ++i) resolve(i);
    std::vector<GraphicsLayerRoleAssignment> result;
    result.reserve(nodes.size());
    for (const auto& node : nodes) {
      GraphicsLayerRoleAssignment assignment{node.id, {}, false};
      if (const auto found = index_.find(node.id); found != index_.end()) assignment = roles_[found->second];
      result.push_back(std::move(assignment));
    }
    return result;
  }

 private:
  size_t walk(const Json& node) {
    const size_t at = entries_.size();
    entries_.push_back({&node, node.getString("id"), node.getString("type"), {}});
    index_.emplace(entries_[at].id, at);
    if (entries_[at].type == "group")
      if (const auto* children = node.get("children"); children && children->isArray())
        for (const auto& child : children->asArray()) {
          const size_t childAt = walk(child);
          entries_[at].children.push_back(childAt);
        }
    return at;
  }
  bool containsText(const GraphicsBox& shape, const std::vector<size_t>& among) const {
    for (const size_t text : among)
      if (contains(shape, boxes_.at(entries_[text].id))) return true;
    return false;
  }
  void descendants(size_t at, std::vector<size_t>& out) const {
    for (const size_t child : entries_[at].children) { out.push_back(child); descendants(child, out); }
  }
  void resolve(size_t at) {
    if (done_[at]) return;
    done_[at] = true;
    const auto& entry = entries_[at];
    GraphicsLayerRoleAssignment assignment{entry.id, {}, false};
    if (const auto explicitRole = entry.node->getString("role"); !explicitRole.empty()) {
      assignment.role = explicitRole;
    } else if (entry.type == "group") {
      std::vector<size_t> below;
      descendants(at, below);
      std::vector<size_t> belowTexts;
      size_t largest = entries_.size();
      double largestArea = -1;
      for (const size_t i : below) {
        if (entries_[i].type == "text" && boxes_.count(entries_[i].id)) belowTexts.push_back(i);
        if ((entries_[i].type == "rect" || entries_[i].type == "ellipse") && boxes_.count(entries_[i].id)) {
          resolve(i);
          if (roles_[i].role == "decoration") continue;  // decoration never decides a group's role
          const auto& box = boxes_.at(entries_[i].id);
          if (box.width * box.height > largestArea) { largestArea = box.width * box.height; largest = i; }
        }
      }
      if (largest != entries_.size() && containsText(boxes_.at(entries_[largest].id), belowTexts)) {
        resolve(largest);
        assignment.role = roles_[largest].role;
        assignment.inferred = !assignment.role.empty();
      }
    } else {
      assignment.inferred = true;
      assignment.role = infer(entry);
      if (assignment.role.empty()) assignment.inferred = false;
    }
    roles_[at] = std::move(assignment);
  }
  std::string infer(const Entry& entry) const {
    if (entry.type == "text") {
      std::string field;
      if (const auto* text = entry.node->get("text"); text && text->isObject()) field = text->getString("field");
      if (field == "name" || field == "question" || field == "asker") return "primary";
      if (field == "title" || field == "location" || field == "topic") return "secondary";
      if (field == "label") return "label";
      return {};
    }
    if (entry.type == "image") return "media";
    if (entry.type == "crawl") return "crawl";
    if (entry.type == "rect" || entry.type == "ellipse") {
      const auto box = boxes_.find(entry.id);
      if (box != boxes_.end() && containsText(box->second, texts_)) return "plate";
      return "accent";
    }
    if (isShape(entry.type)) return "accent";
    return {};
  }
  std::vector<Entry> entries_;
  std::map<std::string, size_t> index_;
  std::map<std::string, GraphicsBox> boxes_;
  std::vector<size_t> texts_;
  std::vector<GraphicsLayerRoleAssignment> roles_;
  std::vector<bool> done_;
};
}  // namespace

bool isGraphicsLayerRole(std::string_view role) {
  return std::find(kGraphicsLayerRoles.begin(), kGraphicsLayerRoles.end(), role) != kGraphicsLayerRoles.end();
}

std::vector<GraphicsLayerRoleAssignment> resolveLayerRoles(const Json& document, const std::vector<GraphicsNodeGeometry>& nodes) {
  return Resolver(document, nodes).run(nodes);
}

namespace {
// A refusal carries its stable name first: "pack-motion-order: ...".
struct StyleError : std::runtime_error {
  StyleError(const char* name, const std::string& detail) : std::runtime_error(std::string(name) + ": " + detail) {}
};
[[noreturn]] void refuse(const char* name, const std::string& detail) { throw StyleError(name, detail); }

void keysOnly(const Json& object, const std::set<std::string>& allowed, const std::string& where) {
  for (const auto& [key, _] : object.asObject())
    if (!allowed.count(key)) refuse("pack-motion-shape", where + ": unsupported key \"" + key + "\"");
}

double number(const Json& object, const char* key, const std::string& where, double fallback, double low, double high,
              const char* name = "pack-motion-shape") {
  const auto* value = object.get(key);
  if (!value) return fallback;
  if (!value->isNumber() || !std::isfinite(value->asNumber())) refuse("pack-motion-shape", where + "." + key + " must be a number");
  if (value->asNumber() < low || value->asNumber() > high)
    refuse(name, where + "." + key + " must be " + std::to_string(low) + ".." + std::to_string(high));
  return value->asNumber();
}

GraphicsRoleMove readMove(const Json& value, const std::string& where) {
  if (!value.isObject()) refuse("pack-motion-shape", where + " must be an object");
  Json::Object move = value.asObject();
  GraphicsRoleMove result;
  if (const auto stagger = move.find("stagger"); stagger != move.end()) {
    const auto& s = stagger->second;
    if (!s.isObject()) refuse("pack-motion-move", where + ".stagger must be an object");
    for (const auto& [key, _] : s.asObject())
      if (key != "by" && key != "ms") refuse("pack-motion-move", where + ".stagger: unsupported key \"" + key + "\"");
    result.staggerBy = s.getString("by");
    if (result.staggerBy != "line" && result.staggerBy != "word") refuse("pack-motion-move", where + ".stagger.by must be line or word");
    const auto* ms = s.get("ms");
    if (!ms || !ms->isNumber() || !std::isfinite(ms->asNumber()) || ms->asNumber() < 10 || ms->asNumber() > 1000)
      refuse("pack-motion-move", where + ".stagger.ms must be 10..1000");
    result.staggerMs = ms->asNumber();
    move.erase(stagger);
  }
  try {
    result.motion = GraphicsLayerMotion::read(Json(move));
  } catch (const std::exception& e) {
    refuse("pack-motion-move", where + ": " + e.what());
  }
  return result;
}

GraphicsMotionPhaseStyle readPhase(const Json& value, const std::string& where, bool orderRequired) {
  if (!value.isObject()) refuse("pack-motion-shape", where + " must be an object");
  keysOnly(value, {"order", "gapMs", "roles"}, where);
  GraphicsMotionPhaseStyle phase;
  if (const auto* order = value.get("order")) {
    if (!order->isArray() || order->asArray().empty()) refuse("pack-motion-shape", where + ".order must be a non-empty array");
    std::set<std::string> seen;
    for (const auto& item : order->asArray()) {
      if (!item.isString()) refuse("pack-motion-shape", where + ".order entries are role names");
      const auto& role = item.asString();
      if (!isGraphicsLayerRole(role)) refuse("pack-motion-order", where + ".order names an unknown role \"" + role + "\"");
      if (!seen.insert(role).second) refuse("pack-motion-order", where + ".order names \"" + role + "\" twice");
      phase.order.push_back(role);
    }
  } else if (orderRequired) {
    refuse("pack-motion-shape", where + ".order is required");
  }
  phase.hasGap = value.get("gapMs") != nullptr;
  phase.gapMs = number(value, "gapMs", where, 0, 0, 3000);
  if (const auto* roles = value.get("roles")) {
    if (!roles->isObject()) refuse("pack-motion-shape", where + ".roles must be an object");
    for (const auto& [role, move] : roles->asObject()) {
      if (!isGraphicsLayerRole(role)) refuse("pack-motion-role-unknown", where + ".roles names an unknown role \"" + role + "\"");
      phase.roles[role] = readMove(move, where + ".roles." + role);
    }
  }
  return phase;
}

GraphicsMotionStyleBody readBody(const Json& value, const std::string& where, bool isBase) {
  if (!value.isObject()) refuse("pack-motion-shape", where + " must be an object");
  keysOnly(value, isBase ? std::set<std::string>{"in", "out", "families"} : std::set<std::string>{"in", "out"}, where);
  GraphicsMotionStyleBody body;
  if (const auto* in = value.get("in")) body.in = readPhase(*in, where + ".in", isBase);
  if (const auto* out = value.get("out")) {
    if (!out->isObject()) refuse("pack-motion-shape", where + ".out must be an object");
    const std::string at = where + ".out";
    keysOnly(*out, {"mirror", "speed", "order", "gapMs", "roles"}, at);
    const bool ownRoles = out->get("roles") != nullptr;
    if (const auto* mirror = out->get("mirror")) {
      if (!mirror->isBool()) refuse("pack-motion-shape", at + ".mirror must be true or false");
      body.mirrorOut = mirror->asBool();
      body.hasMirror = true;
      if (body.mirrorOut && ownRoles) refuse("pack-motion-shape", at + " cannot mirror and carry its own roles");
    } else {
      body.mirrorOut = !ownRoles;
    }
    body.hasSpeed = out->get("speed") != nullptr;
    body.outSpeed = number(*out, "speed", at, 1, kGraphicsMotionOutSpeedMin, kGraphicsMotionOutSpeedMax, "pack-motion-out-speed");
    if (ownRoles) {
      Json::Object phase = out->asObject();
      phase.erase("mirror");
      phase.erase("speed");
      body.out = readPhase(Json(phase), at, isBase);
    } else if (out->get("order") || out->get("gapMs")) {
      refuse("pack-motion-shape", at + " gives order or gapMs without roles");
    }
  }
  return body;
}

// Worst case of one phase: the last role starts (order.size()-1) gaps in, and
// the slowest move runs its duration plus its stagger spread at the word cap.
double phaseTotalMs(const GraphicsMotionPhaseStyle& phase) {
  double longest = 0;
  for (const auto& [role, move] : phase.roles) {
    const double spread = move.staggerBy.empty() ? 0 : move.staggerMs * (kGraphicsStaggerMaxWords - 1);
    longest = std::max(longest, move.motion.startMs + move.motion.durationMs + spread);
  }
  const double gaps = phase.order.empty() ? 0 : double(phase.order.size() - 1) * phase.gapMs;
  return gaps + longest;
}

void checkEffective(const GraphicsMotionStyleBody& body, const std::string& where) {
  for (const auto* phase : {body.in ? &*body.in : nullptr, body.out ? &*body.out : nullptr})
    if (phase && phase->order.empty())
      refuse("pack-motion-shape", where + " ends up with a phase that has no order (a family phase over a base without that phase needs its own order)");
  double inTotal = 0;
  if (body.in) {
    inTotal = phaseTotalMs(*body.in);
    if (inTotal > 3000) refuse("pack-motion-too-long", where + ".in worst case is " + std::to_string(inTotal) + " ms (limit 3000)");
  }
  if (body.out) {
    const double total = phaseTotalMs(*body.out);
    if (total > 3000) refuse("pack-motion-too-long", where + ".out worst case is " + std::to_string(total) + " ms (limit 3000)");
  } else if (body.mirrorOut && inTotal / body.outSpeed > 3000) {
    refuse("pack-motion-too-long", where + ".out mirrors .in at speed " + std::to_string(body.outSpeed) + " and runs past 3000 ms");
  }
}

// An explicit stagger written inside the `tile-name` family is refused (the merged
// tile-name body drops base stagger on its own; see motionStyleBodyFor).
void checkTileNameFamily(const GraphicsMotionStyleBody& body, const std::string& where) {
  for (const auto* phase : {body.in ? &*body.in : nullptr, body.out ? &*body.out : nullptr})
    if (phase) for (const auto& [role, move] : phase->roles)
      if (!move.staggerBy.empty())
        refuse("pack-motion-tile-name-stagger", where + " role \"" + role + "\" staggers; Tile names run on a 16-up wall and take no stagger");
}

// Spec 6.6: Tile names run on a 16-up wall and take scale and opacity only, so the
// merged tile-name body (base plus its family) may never play a focus pull.
void checkTileNameFocus(const GraphicsMotionStyleBody& body, const std::string& where) {
  for (const auto* phase : {body.in ? &*body.in : nullptr, body.out ? &*body.out : nullptr})
    if (phase) for (const auto& [role, move] : phase->roles)
      if (move.motion.type == "focus")
        refuse("pack-motion-tile-name-focus", where + " role \"" + role + "\" focuses; Tile names take no focus pull (override the role in the tile-name family)");
}

void mergePhase(std::optional<GraphicsMotionPhaseStyle>& into, const std::optional<GraphicsMotionPhaseStyle>& from) {
  if (!from) return;
  if (!into) { into = *from; return; }
  if (!from->order.empty()) into->order = from->order;
  if (from->hasGap) { into->gapMs = from->gapMs; into->hasGap = true; }
  for (const auto& [role, move] : from->roles) into->roles[role] = move;
}
}  // namespace

namespace {
void mergeFamily(GraphicsMotionStyleBody& merged, const GraphicsMotionStyleBody& over) {
  mergePhase(merged.in, over.in);
  mergePhase(merged.out, over.out);
  if (over.hasMirror || over.out) { merged.mirrorOut = over.mirrorOut; merged.hasMirror = true; }
  // Mirror and own out roles are exclusive: a family that mirrors drops the base's own out.
  if (over.hasMirror && over.mirrorOut) merged.out.reset();
  if (over.hasSpeed) { merged.outSpeed = over.outSpeed; merged.hasSpeed = true; }
}
}  // namespace

bool readGraphicsMotionStyle(const Json& value, const std::string& packId, const std::string& packVersion,
                             GraphicsMotionStyle& out, std::string& error) {
  out = {};
  error.clear();
  try {
    out.packId = packId;
    out.packVersion = packVersion;
    out.base = readBody(value, "motion", true);
    if (const auto* families = value.get("families")) {
      if (!families->isObject()) refuse("pack-motion-shape", "motion.families must be an object");
      for (const auto& [family, body] : families->asObject()) {
        if (family.empty() || family.size() > 64) refuse("pack-motion-shape", "motion.families names must be 1..64 bytes");
        out.families[family] = readBody(body, "motion.families." + family, false);
      }
    }
    if (!out.base.in) refuse("pack-motion-shape", "motion.in is required (the entrance order every family builds on)");
    checkEffective(out.base, "motion");
    if (const auto tile = out.families.find("tile-name"); tile != out.families.end()) checkTileNameFamily(tile->second, "motion.families.tile-name");
    for (const auto& [family, _] : out.families) checkEffective(motionStyleBodyFor(out, family), "motion.families." + family);
    checkTileNameFocus(motionStyleBodyFor(out, "tile-name"), "motion.families.tile-name");
    checkEffective(motionStyleBodyFor(out, "tile-name"), "motion.families.tile-name");
    return true;
  } catch (const StyleError& e) {
    error = e.what();
  }
  out = {};
  return false;
}

GraphicsMotionStyleBody motionStyleBodyFor(const GraphicsMotionStyle& style, const std::string& family) {
  GraphicsMotionStyleBody merged = style.base;
  const auto found = style.families.find(family);
  if (found != style.families.end()) mergeFamily(merged, found->second);
  // Tile names run on a 16-up wall: base stagger never reaches them.
  if (family == "tile-name")
    for (auto* phase : {merged.in ? &*merged.in : nullptr, merged.out ? &*merged.out : nullptr})
      if (phase) for (auto& [role, move] : phase->roles) { move.staggerBy.clear(); move.staggerMs = 0; }
  return merged;
}


std::string motionFamilyOf(const Json& templateDocument) {
  if (const auto* metadata = templateDocument.get("metadata"); metadata && metadata->isObject()) {
    if (const auto family = metadata->getString("motionFamily"); !family.empty()) return family;
    if (!metadata->getString("tileName").empty()) return "tile-name";
  }
  return templateDocument.getString("family");
}
}  // namespace corevideo::graphics

// ---- Pack motion style resolution (#1420, Task 3) ----
namespace corevideo::graphics {
namespace {
struct StyleNode {
  const Json* json = nullptr;
  std::string id, type;
  std::string role;  // the motion role after eligibility and group sharing; "" rides
  int parent = -1;
  std::vector<int> children;
  bool animated = false, ownIn = false, ownOut = false, loops = false, ownStagger = false, wraps = false;
  bool owner = false;
};

// One role's move in a phase, at its absolute start.
struct PlacedMove {
  GraphicsLayerMotion motion;
  std::string staggerBy;
  double staggerMs = 0;
};
using PhaseMoves = std::map<std::string, PlacedMove>;

struct NodeEdit {
  bool in = false, out = false;
  bool fadeIn = false, fadeOut = false;  // ruling T3-cv1: a top-level rider's synthesized graphic fade
};

void collectStyleNodes(const Json& nodes, int parent, const std::map<std::string, std::string>& roles,
                       std::vector<StyleNode>& out) {
  if (!nodes.isArray()) return;
  for (const auto& node : nodes.asArray()) {
    const int at = int(out.size());
    StyleNode entry;
    entry.json = &node;
    entry.id = node.getString("id");
    entry.type = node.getString("type");
    entry.parent = parent;
    if (const auto role = roles.find(entry.id); role != roles.end()) entry.role = role->second;
    if (const auto* animations = node.get("animations"); animations && animations->isObject()) {
      entry.animated = true;
      entry.ownIn = animations->get("in") != nullptr;
      entry.ownOut = animations->get("out") != nullptr;
    }
    entry.loops = node.get("loop") != nullptr;
    entry.ownStagger = node.get("stagger") != nullptr;
    entry.wraps = node.getString("overflow") == "wrap-then-ellipsis";
    out.push_back(std::move(entry));
    if (parent >= 0) out[size_t(parent)].children.push_back(at);
    if (out[size_t(at)].type == "group")
      if (const auto* children = node.get("children")) collectStyleNodes(*children, at, roles, out);
  }
}

std::string mirroredEasing(const std::string& easing) {
  if (easing == "ease-in") return "ease-out";
  if (easing == "ease-out" || easing == "back-out") return "ease-in";  // no overshoot when leaving
  return easing;
}

// The roles of `phase` that take a slot: in `order`, given a move, carried by a
// unit owner and not folded. Each starts gapMs after the previous one.
std::vector<std::string> presentRoles(const GraphicsMotionPhaseStyle& phase, const std::set<std::string>& owned,
                                      const std::set<std::string>& folded) {
  std::vector<std::string> roles;
  for (const auto& role : phase.order)
    if (phase.roles.count(role) && owned.count(role) && !folded.count(role)) roles.push_back(role);
  return roles;
}

PhaseMoves placePhase(const GraphicsMotionPhaseStyle& phase, const std::vector<std::string>& roles) {
  PhaseMoves moves;
  double slot = 0;
  for (size_t i = 0; i < roles.size(); ++i) {
    if (i) slot += phase.gapMs;
    const auto& move = phase.roles.at(roles[i]);
    PlacedMove placed{move.motion, move.staggerBy, move.staggerMs};
    placed.motion.startMs = slot + move.motion.startMs;
    moves[roles[i]] = std::move(placed);
  }
  return moves;
}

// Mirrored out: the in roles reversed with the same gaps, timing divided by
// speed, eases reversed. A stagger keeps its ms.
PhaseMoves mirrorPhase(const GraphicsMotionPhaseStyle& in, std::vector<std::string> roles, double speed) {
  std::reverse(roles.begin(), roles.end());
  PhaseMoves moves;
  double slot = 0;
  for (size_t i = 0; i < roles.size(); ++i) {
    if (i) slot += in.gapMs;
    const auto& move = in.roles.at(roles[i]);
    PlacedMove placed{move.motion, move.staggerBy, move.staggerMs};
    placed.motion.startMs = (slot + move.motion.startMs) / speed;
    placed.motion.durationMs = move.motion.durationMs / speed;
    if (placed.motion.type != "cut") placed.motion.durationMs = std::max(1.0, placed.motion.durationMs);
    placed.motion.easing = mirroredEasing(move.motion.easing);
    moves[roles[i]] = std::move(placed);
  }
  return moves;
}

Json rebuildLayers(const Json& nodes, const std::map<std::string, Json::Object>& edits) {
  Json::Array result;
  for (const auto& node : nodes.asArray()) {
    const auto edit = edits.find(node.getString("id"));
    const auto* children = node.get("children");
    if (edit == edits.end() && !(children && children->isArray())) {
      result.push_back(node);
      continue;
    }
    Json::Object object = node.asObject();
    if (edit != edits.end())
      for (const auto& [key, value] : edit->second) object[key] = value;
    if (children && children->isArray()) object["children"] = rebuildLayers(*children, edits);
    result.push_back(Json(std::move(object)));
  }
  return Json(std::move(result));
}
}  // namespace

bool applyGraphicsMotionStyle(const GraphicsTemplate& base, const GraphicsMotionStyle& style, GraphicsStyledDocument& out,
                              std::string& error) {
  out = {};
  error.clear();
  const Json& document = base.document();
  out.document = document;
  const auto* layers = document.get("layers");
  if (!layers || !layers->isArray()) {
    error = "template has no layers";
    return false;
  }
  std::map<std::string, std::string> roles;
  for (const auto& node : base.defaultLayout()) roles[node.id] = node.role;
  std::vector<StyleNode> nodes;
  collectStyleNodes(*layers, -1, roles, nodes);

  // Rule 1: legacy-authored (baked motion, no explicit role anywhere) is left alone.
  bool anyAnimated = false, anyExplicitRole = false;
  for (const auto& node : nodes) {
    anyAnimated = anyAnimated || node.animated;
    anyExplicitRole = anyExplicitRole || node.json->get("role") != nullptr;
  }
  if (anyAnimated && !anyExplicitRole) return true;

  const auto family = motionFamilyOf(document);
  const auto body = motionStyleBodyFor(style, family);
  const size_t cap = family == "tile-name" ? kGraphicsMotionStyleTileNameUnitCap : kGraphicsMotionStyleUnitCap;
  // Ruling 22: crawl rides its band unless the crawl family names a crawl move.
  bool crawlMoves = false;
  if (family == "crawl")
    if (const auto found = style.families.find("crawl"); found != style.families.end())
      for (const auto* phase : {found->second.in ? &*found->second.in : nullptr, found->second.out ? &*found->second.out : nullptr})
        crawlMoves = crawlMoves || (phase && phase->roles.count("crawl"));

  // Rule 2: eligibility, then same-role sharing (children come after their parent in `nodes`).
  for (auto& node : nodes)
    if (node.role == "decoration" || (node.role == "crawl" && !crawlMoves)) node.role.clear();
  for (size_t i = nodes.size(); i-- > 0;) {
    auto& node = nodes[i];
    if (node.type != "group" || !node.role.empty() || node.animated) continue;
    std::string shared;
    size_t carriers = 0;
    bool same = true;
    for (const int child : node.children) {
      const auto& role = nodes[size_t(child)].role;
      if (role.empty()) continue;
      if (carriers++ == 0) shared = role;
      else same = same && role == shared;
    }
    if (carriers >= 2 && same) node.role = shared;
  }
  // The unit owner is the highest node of its role: its nearest role-bearing ancestor has another role (or none).
  std::vector<std::string> above(nodes.size());
  std::set<std::string> owned;
  for (size_t i = 0; i < nodes.size(); ++i) {
    auto& node = nodes[i];
    if (node.parent >= 0) {
      const auto& parent = nodes[size_t(node.parent)];
      above[i] = parent.role.empty() ? above[size_t(node.parent)] : parent.role;
    }
    node.owner = !node.role.empty() && above[i] != node.role;
    if (node.owner) owned.insert(node.role);
  }

  // Priority, highest first: the in order, then any role only the own out orders.
  std::vector<std::string> priority;
  for (const auto* phase : {body.in ? &*body.in : nullptr, body.out ? &*body.out : nullptr})
    if (phase)
      for (const auto& role : phase->order)
        if (std::find(priority.begin(), priority.end(), role) == priority.end()) priority.push_back(role);

  // Rules 3-5 and 7: place the phases, fold the lowest priority role while the units exceed the cap.
  std::set<std::string> folded;
  std::set<size_t> fadeFolded;  // top-level riders whose synthesized fade was folded (they cut)
  PhaseMoves inMoves, outMoves;
  std::vector<NodeEdit> edits(nodes.size());
  for (;;) {
    inMoves.clear();
    outMoves.clear();
    std::vector<std::string> inRoles;
    if (body.in) {
      inRoles = presentRoles(*body.in, owned, folded);
      inMoves = placePhase(*body.in, inRoles);
    }
    if (body.out) outMoves = placePhase(*body.out, presentRoles(*body.out, owned, folded));
    else if (body.mirrorOut && body.in) outMoves = mirrorPhase(*body.in, inRoles, body.outSpeed);
    size_t units = 0;
    for (size_t i = 0; i < nodes.size(); ++i) {
      const auto& node = nodes[i];
      edits[i] = {};
      if (node.owner && !folded.count(node.role)) {
        edits[i].in = !node.ownIn && inMoves.count(node.role);
        edits[i].out = !node.ownOut && outMoves.count(node.role);
      }
      // Ruling T3-cv1: a top-level node that would otherwise ride the graphic (whose transition becomes
      // `none`) fades the missing phase instead of cutting.
      if (node.parent < 0 && !fadeFolded.count(i)) {
        edits[i].fadeIn = !node.ownIn && !edits[i].in;
        edits[i].fadeOut = !node.ownOut && !edits[i].out;
      }
      if (node.animated || node.loops || edits[i].in || edits[i].out || edits[i].fadeIn || edits[i].fadeOut) ++units;
    }
    if (units <= cap) break;
    // Synthesized fades are the lowest priority: fold them first, last layer first.
    bool foldedFade = false;
    for (size_t i = nodes.size(); i-- > 0 && !foldedFade;)
      if ((edits[i].fadeIn || edits[i].fadeOut) && !edits[i].in && !edits[i].out && !nodes[i].animated && !nodes[i].loops) {
        fadeFolded.insert(i);
        foldedFade = true;
      }
    if (foldedFade) continue;
    std::string victim;
    for (auto role = priority.rbegin(); role != priority.rend() && victim.empty(); ++role) {
      if (folded.count(*role)) continue;
      for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].role == *role && (edits[i].in || edits[i].out) && !nodes[i].animated && !nodes[i].loops) { victim = *role; break; }
    }
    if (victim.empty()) break;  // only explicit units remain over the cap; they are never dropped
    folded.insert(victim);
    out.foldedRoles.push_back(victim);
  }

  // Ruling T3-cv1 timing: in from 0 ms for the duration of the first role in `order` with a move; out ends
  // when the last out unit ends (stagger spread included), with the same duration.
  bool anyStyle = false;
  for (const auto& edit : edits) anyStyle = anyStyle || edit.in || edit.out;
  double fadeMs = 200;
  if (body.in) {
    for (const auto& role : body.in->order)
      if (const auto move = body.in->roles.find(role); move != body.in->roles.end() && move->second.motion.type != "cut") {
        fadeMs = std::max(1.0, move->second.motion.durationMs);
        break;
      }
  }
  const auto spread = [](const StyleNode& node, const std::string& by, double ms) {
    if (by.empty()) return 0.0;
    const double pieces = by == "word" ? double(kGraphicsStaggerMaxWords) : node.json->getNumber("maxLines", 1);
    return (pieces - 1) * ms;
  };
  double outEnd = 0;
  for (size_t i = 0; i < nodes.size(); ++i) {
    const auto& node = nodes[i];
    if (edits[i].out) {
      const auto& move = outMoves.at(node.role);
      const bool staggers = node.type == "text" && !node.animated && !node.ownStagger;
      const std::string by = move.staggerBy == "word" && node.wraps ? "line" : move.staggerBy;
      outEnd = std::max(outEnd, move.motion.startMs + move.motion.durationMs + (staggers ? spread(node, by, move.staggerMs) : 0));
    } else if (node.ownOut) {
      const auto* motion = node.json->get("animations")->get("out");
      double own = motion->getNumber("startMs", 0) + motion->getNumber("durationMs", 0);
      if (const auto* stagger = node.json->get("stagger")) own += spread(node, stagger->getString("by"), stagger->getNumber("ms", 0));
      outEnd = std::max(outEnd, own);
    }
  }
  GraphicsLayerMotion fadeIn, fadeOut;
  fadeIn.type = fadeOut.type = "fade";
  fadeIn.easing = "ease-out";
  fadeOut.easing = "ease-in";
  fadeIn.durationMs = fadeMs;
  if (outEnd <= 0) outEnd = fadeMs;
  fadeOut.startMs = std::max(0.0, outEnd - fadeMs);
  fadeOut.durationMs = std::max(1.0, outEnd - fadeOut.startMs);
  if (anyStyle && !fadeFolded.empty()) {
    std::string ids;
    for (const size_t i : fadeFolded) ids += (ids.empty() ? "" : ",") + nodes[i].id;
    out.notes.push_back("graphic fade folded on " + ids + " (cap " + std::to_string(cap) + "); they cut");
  }

  // Rules 4 and 6: write the motion (and a stagger on a text that owns its unit).
  std::map<std::string, Json::Object> changes;
  for (size_t i = 0; i < nodes.size(); ++i) {
    const auto& node = nodes[i];
    const bool fades = anyStyle && (edits[i].fadeIn || edits[i].fadeOut);
    if (!edits[i].in && !edits[i].out && !fades) continue;
    Json::Object animations;
    if (node.animated) animations = node.json->get("animations")->asObject();
    if (edits[i].in) animations["in"] = inMoves.at(node.role).motion.json();
    if (edits[i].out) animations["out"] = outMoves.at(node.role).motion.json();
    if (fades && edits[i].fadeIn) animations["in"] = fadeIn.json();
    if (fades && edits[i].fadeOut) animations["out"] = fadeOut.json();
    Json::Object change{{"animations", Json(std::move(animations))}};
    if (!edits[i].in && !edits[i].out) {
      changes[node.id] = std::move(change);
      continue;
    }
    const PlacedMove* staggered = nullptr;
    if (edits[i].in && !inMoves.at(node.role).staggerBy.empty()) staggered = &inMoves.at(node.role);
    else if (edits[i].out && !outMoves.at(node.role).staggerBy.empty()) staggered = &outMoves.at(node.role);
    if (staggered) {
      if (node.type != "text") {
        out.notes.push_back("stagger skipped on " + node.id + " (role " + node.role + " is carried by a " + node.type + ", not a text)");
      } else if (node.animated || node.ownStagger) {
        out.notes.push_back("stagger skipped on " + node.id + " (it has motion of its own)");
      } else {
        const std::string by = staggered->staggerBy == "word" && node.wraps ? "line" : staggered->staggerBy;
        change["stagger"] = Json(Json::Object{{"by", by}, {"ms", staggered->staggerMs}});
      }
    }
    changes[node.id] = std::move(change);
  }
  if (!anyStyle) {
    out.foldedRoles.clear();
    out.notes.clear();
    return true;  // nothing in the template carries a role the style moves
  }

  // Rules 8 and 9.
  Json::Object styled = document.asObject();
  styled["layers"] = rebuildLayers(*layers, changes);
  styled["animations"] = Json(Json::Object{{"in", Json(Json::Object{{"type", "none"}})}, {"out", Json(Json::Object{{"type", "none"}})}});
  Json::Object metadata;
  if (const auto* existing = document.get("metadata"); existing && existing->isObject()) metadata = existing->asObject();
  metadata["motionStyle"] = style.packId + "@" + style.packVersion;
  styled["metadata"] = Json(std::move(metadata));
  out.document = Json(std::move(styled));
  out.applied = true;
  return true;
}

std::shared_ptr<const GraphicsTemplate> styleTemplate(const std::shared_ptr<const GraphicsTemplate>& base,
                                                      const GraphicsMotionStyle& style) {
  if (!base) return base;
  const std::string who = base->id() + "@" + std::to_string(base->version()) + " " + style.packId;
  GraphicsStyledDocument styled;
  std::string error;
  if (!applyGraphicsMotionStyle(*base, style, styled, error)) {
    core::nativeLogf("[graphics-motion-style] %s: not applied: %s\n", who.c_str(), error.c_str());
    return base;
  }
  if (!styled.applied) return base;
  auto definition = GraphicsTemplate::load(styled.document.stringify(), error, base->assets());
  if (!definition) {
    core::nativeLogf("[graphics-motion-style] %s: not applied: %s\n", who.c_str(), error.c_str());
    return base;
  }
  for (const auto& note : styled.notes) core::nativeLogf("[graphics-motion-style] %s: %s\n", who.c_str(), note.c_str());
  if (!styled.foldedRoles.empty()) {
    std::string roles;
    for (const auto& role : styled.foldedRoles) roles += (roles.empty() ? "" : ",") + role;
    const size_t cap = motionFamilyOf(base->document()) == "tile-name" ? kGraphicsMotionStyleTileNameUnitCap : kGraphicsMotionStyleUnitCap;
    core::nativeLogf("[graphics-motion-style] %s: folded %s (cap %zu)\n", who.c_str(), roles.c_str(), cap);
  }
  return definition;
}

GraphicsMotionStyleResolver::GraphicsMotionStyleResolver() : worker_([this] { run(); }) {}

GraphicsMotionStyleResolver::~GraphicsMotionStyleResolver() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
}

void GraphicsMotionStyleResolver::request(std::shared_ptr<const GraphicsTemplate> base,
                                          std::shared_ptr<const GraphicsMotionStyle> style) {
  if (!base || !style) return;
  {
    std::lock_guard lock(mutex_);
    if (stopping_) return;
    // Already queued, or resolved and not yet taken: nothing to do.
    for (const auto& queued : queue_)
      if (queued.base == base && queued.style == style) return;
    for (const auto& finished : done_)
      if (finished.base == base && finished.style == style) return;
    queue_.push_back(Result{std::move(base), nullptr, std::move(style)});
  }
  wake_.notify_one();
}

std::vector<GraphicsMotionStyleResolver::Result> GraphicsMotionStyleResolver::take() {
  std::vector<Result> out;
  if (!hasDone_.load(std::memory_order_acquire)) return out;
  std::lock_guard lock(mutex_);
  out.swap(done_);
  hasDone_.store(false, std::memory_order_release);
  return out;
}

void GraphicsMotionStyleResolver::setPausedForTest(bool paused) {
  {
    std::lock_guard lock(mutex_);
    paused_ = paused;
  }
  wake_.notify_all();
}

void GraphicsMotionStyleResolver::run() {
  for (;;) {
    Result job;
    {
      std::unique_lock lock(mutex_);
      wake_.wait(lock, [&] { return stopping_ || (!paused_ && !queue_.empty()); });
      if (stopping_) return;
      job = queue_.front();  // stays queued (deduplicating) until resolved
    }
    // The parse, validation and logging happen here, never under the caller's lock.
    job.styled = styleTemplate(job.base, *job.style);
    {
      std::lock_guard lock(mutex_);
      if (!queue_.empty() && queue_.front().base == job.base && queue_.front().style == job.style) queue_.pop_front();
      resolutions_.fetch_add(1, std::memory_order_acq_rel);
      done_.push_back(std::move(job));
      hasDone_.store(true, std::memory_order_release);
    }
  }
}
}  // namespace corevideo::graphics
