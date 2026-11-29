#pragma once

// Designer delta edits (perf/designer-delta-edits, step 4 of the live canvas).
//
// While a private Designer preview is open the shell may send, instead of the
// whole edited template document, a short list of property edits against the
// document the core already holds for that preview (the "base", named by the
// shell's hash of it). This header applies such a list. It is pure and
// portable (Windows and Mac cores share it); the caller checks the base, and
// the result then goes through exactly the validation and limits a full
// document gets (GraphicsTemplate::loadDocument), so a garbage edit list can
// only produce a refused draft, never a different graphic.
//
// Wire form (lowerThirdPreview.graphics.scratch):
//   {"base": "<hash of the held document>", "hash": "<hash of the result>",
//    "ops": [ {"layer": "<id>", "set": {"x": 54, ...}, "unset": ["shadow"]},
//             {"root": true, "set": {"animations": {...}}, "unset": [...]} ],
//    "packageRoot": "..."?}
// A layer op edits the first layer with that id anywhere in the tree (layers
// and children), as GraphicsTemplateEditor does. "id" and "children" are never
// edited by an op, nor "layers" at the root: adding, removing, reordering or
// regrouping layers is a structural change and the shell sends the whole
// document for it.

#include <string>

#include "rpc/Json.h"

namespace corevideo::graphics {

inline constexpr size_t kAuthoringDeltaMaxOps = 256;
inline constexpr size_t kAuthoringDeltaMaxKeys = 64;

namespace authoringdelta {
using rpc::Json;

inline bool applyEdits(Json::Object& target, const Json& op, bool root, std::string& error) {
  if (const auto* set = op.get("set")) {
    if (!set->isObject() || set->asObject().size() > kAuthoringDeltaMaxKeys) { error = "authoring-delta-set"; return false; }
    for (const auto& [key, value] : set->asObject()) {
      if (key.empty() || key.size() > 128 || key == "id" || key == "children" || (root && key == "layers")) {
        error = "authoring-delta-structural-key"; return false;
      }
      target[key] = value;
    }
  }
  if (const auto* unset = op.get("unset")) {
    if (!unset->isArray() || unset->asArray().size() > kAuthoringDeltaMaxKeys) { error = "authoring-delta-unset"; return false; }
    for (const auto& key : unset->asArray()) {
      if (!key.isString() || key.asString() == "id" || key.asString() == "children" || (root && key.asString() == "layers")) {
        error = "authoring-delta-structural-key"; return false;
      }
      target.erase(key.asString());
    }
  }
  return true;
}

// Rebuilds `layers` with the first layer whose id is `id` edited; found tells
// whether one was.
inline Json editLayer(const Json& layers, const std::string& id, const Json& op, bool& found, std::string& error) {
  if (!layers.isArray() || found) return layers;
  Json::Array out;
  out.reserve(layers.asArray().size());
  for (const auto& layer : layers.asArray()) {
    if (found || !layer.isObject()) { out.push_back(layer); continue; }
    const auto* identity = layer.get("id");
    if (identity && identity->isString() && identity->asString() == id) {
      Json::Object edited = layer.asObject();
      found = true;
      if (!applyEdits(edited, op, false, error)) return layers;
      out.push_back(Json(std::move(edited)));
      continue;
    }
    if (const auto* children = layer.get("children"); children && children->isArray()) {
      const auto rebuilt = editLayer(*children, id, op, found, error);
      if (found) {
        Json::Object parent = layer.asObject();
        parent["children"] = rebuilt;
        out.push_back(Json(std::move(parent)));
        continue;
      }
    }
    out.push_back(layer);
  }
  return Json(std::move(out));
}
}  // namespace authoringdelta

// Applies `ops` to `base`. False with a reason when the list is malformed or
// names a layer the base does not have; `out` is then unspecified.
inline bool applyAuthoringDelta(const rpc::Json& base, const rpc::Json& ops, rpc::Json& out, std::string& error) {
  using rpc::Json;
  error.clear();
  if (!base.isObject()) { error = "authoring-delta-base"; return false; }
  if (!ops.isArray() || ops.asArray().size() > kAuthoringDeltaMaxOps) { error = "authoring-delta-ops"; return false; }
  Json::Object root = base.asObject();
  for (const auto& op : ops.asArray()) {
    if (!op.isObject() || op.asObject().size() > 3) { error = "authoring-delta-op"; return false; }
    for (const auto& [key, _] : op.asObject())
      if (key != "layer" && key != "root" && key != "set" && key != "unset") { error = "authoring-delta-op"; return false; }
    const auto* layer = op.get("layer");
    const auto* rootFlag = op.get("root");
    if ((layer != nullptr) == (rootFlag != nullptr)) { error = "authoring-delta-op-target"; return false; }
    if (rootFlag) {
      if (!rootFlag->isBool() || !rootFlag->asBool()) { error = "authoring-delta-op-target"; return false; }
      if (!authoringdelta::applyEdits(root, op, true, error)) return false;
      continue;
    }
    if (!layer->isString() || layer->asString().empty() || layer->asString().size() > 64) { error = "authoring-delta-layer"; return false; }
    const auto found = root.find("layers");
    if (found == root.end()) { error = "authoring-delta-layer-missing"; return false; }
    bool edited = false;
    auto rebuilt = authoringdelta::editLayer(found->second, layer->asString(), op, edited, error);
    if (!error.empty()) return false;
    if (!edited) { error = "authoring-delta-layer-missing"; return false; }
    found->second = std::move(rebuilt);
  }
  out = Json(std::move(root));
  error.clear();
  return true;
}

}  // namespace corevideo::graphics
