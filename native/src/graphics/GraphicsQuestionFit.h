#pragma once
#include "graphics/GraphicsTemplate.h"
#include <algorithm>
#include <functional>
#include <map>

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#include "graphics/GraphicsTextLayoutDirectWrite.h"
#endif

namespace corevideo::graphics {
inline bool validQuestionFitRequest(const rpc::Json& request) {
  const auto* items = request.get("items");
  const auto token = request.getString("token");
  if (!request.isObject() || request.asObject().size() != 2 || token.size() != 32 ||
      token.find_first_not_of("0123456789abcdef") != std::string::npos ||
      !items || !items->isArray() || items->asArray().empty() || items->asArray().size() > 201) return false;
  size_t bytes = 0;
  for (const auto& item : items->asArray()) {
    if (!item.isObject() || item.asObject().size() != 2) return false;
    for (const auto* key : {"text", "title"}) {
      const auto* value = item.get(key);
      if (!value || !value->isString() || value->asString().size() > 4096) return false;
      bytes += value->asString().size();
    }
  }
  // The loaded row can contain longer manually entered fields; the normal
  // waiting feed contributes at most 256 UTF-8 bytes per field per question.
  return bytes <= 128 * 1024;
}

namespace question_fit {
inline void bindings(const rpc::Json& layers, std::map<std::string, std::string>& byId) {
  for (const auto& layer : layers.asArray()) {
    if (layer.getString("type") == "text") {
      const auto* source = layer.get("text");
      if (source && source->isObject()) {
        const auto field = source->getString("field");
        if (field == "name" || field == "title") byId[layer.getString("id")] = field;
      }
    }
    if (const auto* children = layer.get("children"); children && children->isArray()) bindings(*children, byId);
  }
}

enum class Fit { absent, fits, unknown, clips };
inline const char* name(Fit fit) {
  switch (fit) {
    case Fit::absent: return "absent";
    case Fit::fits: return "fits";
    case Fit::clips: return "clips";
    default: return "unknown";
  }
}

inline Fit check(const GraphicsPrimitive& p, const GraphicsBox& clip) {
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
  using modules::ComPtrLite;
  thread_local ComPtrLite<IDWriteFactory> factory;
  if (!factory && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
      reinterpret_cast<IUnknown**>(factory.put())))) return Fit::unknown;
  const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p.text.data(), int(p.text.size()), nullptr, 0);
  if (!n) return Fit::unknown;
  std::wstring wide(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p.text.data(), int(p.text.size()), wide.data(), n);
  ComPtrLite<IDWriteTextLayout> layout;
  if (!layoutGraphicsText(factory.get(), resolveDirectWriteGraphicsFont(factory.get(), p.font), p, wide, layout)) return Fit::unknown;
  std::vector<DWRITE_LINE_METRICS> lines(wide.size() + 1);
  UINT32 count = 0;
  if (FAILED(layout->GetLineMetrics(lines.data(), UINT32(lines.size()), &count))) return Fit::unknown;
  if (std::any_of(lines.begin(), lines.begin() + count, [](const auto& line) { return line.isTrimmed; })) return Fit::clips;
  // Some DirectWrite versions lay out an extra line beyond the vertical clip
  // rather than reporting trimming. Measure ink against the effective node clip.
  DWRITE_OVERHANG_METRICS ink{};
  if (FAILED(layout->GetOverhangMetrics(&ink))) return Fit::unknown;
  const auto& b = p.box;
  constexpr double tolerance = .5;
  if (b.x - ink.left < clip.x - tolerance || b.y - ink.top < clip.y - tolerance ||
      b.x + layout->GetMaxWidth() + ink.right > clip.x + clip.width + tolerance ||
      b.y + layout->GetMaxHeight() + ink.bottom > clip.y + clip.height + tolerance) return Fit::clips;
  return Fit::fits;
#else
  (void)p; (void)clip;
  return Fit::unknown;
#endif
}
}  // namespace question_fit

// Only called on the private draft worker, on demand. Re-resolve conditions,
// text transforms, autofit, flow and palette for each pair of actual row fields.
inline rpc::Json checkQuestionFit(const GraphicsTemplate& definition, const rpc::Json& fields, const rpc::Json& brand,
    const rpc::Json& request, const std::function<bool()>& cancelled, std::optional<GraphicsPlacement> placement = {}) {
  using namespace question_fit;
  std::map<std::string, std::string> byId;
  bindings(*definition.document().get("layers"), byId);
  // Express the output frame in template coordinates so dragged or scaled
  // graphics are checked against the same anchored frame as the monitor.
  if (!placement) placement = definition.defaultPlacement();
  GraphicsBox viewport{0, 0, definition.width(), definition.height()};
  if (placement) {
    const auto& p = *placement;
    const auto ax = p.anchor.find("left") != std::string::npos ? 0. : p.anchor.find("right") != std::string::npos ? 1. : .5;
    const auto ay = p.anchor.find("upper") != std::string::npos ? 0. : p.anchor.find("lower") != std::string::npos ? 1. : .5;
    viewport = {-(ax * (1920 - definition.width() * p.scale) + p.x) / p.scale,
                -(ay * (1080 - definition.height() * p.scale) + p.y) / p.scale, 1920 / p.scale, 1080 / p.scale};
  }
  rpc::Json::Array results;
  for (const auto& item : request.get("items")->asArray()) {
    if (cancelled()) return {};
    auto values = fields.asObject();
    values["name"] = *item.get("text");
    values["title"] = *item.get("title");
    GraphicsDrawing drawing;
    std::string error;
    Fit body = Fit::absent, title = Fit::absent;
    if (!definition.resolve(values, brand, drawing, error)) body = title = Fit::unknown;
    else {
      for (const auto& node : drawing.nodes) {
        const auto binding = byId.find(node.id);
        if (!node.visible || binding == byId.end()) continue;
        const auto primitive = std::find_if(drawing.primitives.begin(), drawing.primitives.end(),
            [&](const auto& p) { return p.type == "text" && p.id == node.id; });
        if (primitive == drawing.primitives.end() || primitive->text.empty()) continue;
        auto& fit = binding->second == "name" ? body : title;
        const double x = std::max(viewport.x, node.clip.x), y = std::max(viewport.y, node.clip.y);
        const double w = std::min(viewport.x + viewport.width, node.clip.x + node.clip.width) - x;
        const double h = std::min(viewport.y + viewport.height, node.clip.y + node.clip.height) - y;
        fit = std::max(fit, w <= 0 || h <= 0 ? Fit::clips : check(*primitive, {x, y, w, h}));
      }
    }
    results.emplace_back(rpc::Json::Object{{"text", name(body)}, {"title", name(title)}});
  }
  return rpc::Json::Object{{"token", request.getString("token")}, {"items", std::move(results)}};
}
}  // namespace corevideo::graphics
