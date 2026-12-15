#include "graphics/GraphicsMotionStyle.h"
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
