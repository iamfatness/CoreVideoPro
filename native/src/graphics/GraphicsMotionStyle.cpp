#include "graphics/GraphicsMotionStyle.h"
#include <algorithm>
#include <map>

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
}  // namespace corevideo::graphics
