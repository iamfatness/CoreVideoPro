// Wave 1 style packs (graphics styles spec 6.3, slice 10). The pack lint
// (GraphicsPack.ShippedPacksPassTheLint) checks each pack's format, fonts and
// colours; this checks the shipped set itself: all eight packs (the seven launch
// packs plus Studio Hour, Task 8.2), the spec 6.3
// deliverables, 2-3 palettes each, and every template resolving under every
// one of its palettes. Pixels are judged by the parity fixtures.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "graphics/GraphicsAssets.h"
#include "graphics/GraphicsCompatibility.h"
#include "graphics/GraphicsMotion.h"
#include "graphics/GraphicsMotionStyle.h"
#include "graphics/GraphicsPack.h"
#include "graphics/GraphicsTemplate.h"
#include "gtest/gtest.h"

namespace {
namespace fs = std::filesystem;
using corevideo::graphics::GraphicsDrawing;
using corevideo::graphics::GraphicsTemplate;
using corevideo::rpc::Json;

const fs::path kPacks = fs::path(COREVIDEO_REPO_ROOT) / "native" / "resources" / "graphics-packs";

std::string readText(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

const char* const kWaveOne[] = {"news-signal", "sports-kinetic", "worship-grace", "corporate-clarity",
                                "esports-neon", "talk-studio", "minimal-line", "studio-hour"};
// Office Hours (OH2 SPX look, design 2026-12-08-oh2-graphics-pack-design.md): a question lower third and the tile
// name pair only, deliberately no title, bug or shared broadcast panels, so it is not part of the wave 1 deliverables.
const char* const kOh2 = "oh2";

// The oh2 question with its flag PNGs, loaded the way a pack install loads it (GraphicsTemplateRegistry::prepare with the pack root).
std::string utf8Path(const fs::path& path) {
  const auto value = path.u8string();
  return std::string(value.begin(), value.end());
}

std::shared_ptr<const GraphicsTemplate> loadOh2Question(std::string& error) {
  const auto text = readText(kPacks / kOh2 / "templates" / "qa-question.json");
  const auto document = Json::parse(text);
  if (!document) { error = "qa-question.json does not parse"; return {}; }
  corevideo::graphics::GraphicsAssets assets;
  if (!corevideo::graphics::loadGraphicsAssets(*document, utf8Path(kPacks / kOh2), assets, error)) return {};
  return GraphicsTemplate::load(text, error, std::move(assets));
}

Json oh2Brand() {
  const auto colors = Json::parse(readText(kPacks / kOh2 / "palettes" / "oh2-teal.json"));
  return corevideo::graphics::graphicsBrand(corevideo::graphics::defaultAppearance("compact-solid"),
                                            colors->getString("brand.primary"), false, *colors);
}

const corevideo::graphics::GraphicsPrimitive* primitiveById(const GraphicsDrawing& drawing, const std::string& id) {
  for (const auto& p : drawing.primitives) if (p.id == id) return &p;
  return nullptr;
}

const corevideo::graphics::GraphicsNodeGeometry* nodeById(const GraphicsDrawing& drawing, const std::string& id) {
  for (const auto& n : drawing.nodes) if (n.id == id) return &n;
  return nullptr;
}

TEST(GraphicsStylePacks, AllEightPacksShipTheSpecDeliverables) {
  for (const char* id : kWaveOne) {
    const auto manifest = Json::parse(readText(kPacks / id / "pack.json"));
    ASSERT_TRUE(manifest && manifest->isObject()) << id;
    const auto& palettes = manifest->get("palettes")->asArray();
    EXPECT_GE(palettes.size(), 2u) << id;
    EXPECT_LE(palettes.size(), 3u) << id;
    std::set<std::string> families, templates;
    for (const auto& file : manifest->get("templates")->asArray()) {
      const auto document = Json::parse(readText(kPacks / id / file.asString()));
      ASSERT_TRUE(document) << id << ": " << file.asString();
      families.insert(document->getString("family"));
      templates.insert(document->getString("templateId"));
    }
    // Spec 6.3: lower thirds, a full-width title and a corner bug in every pack.
    for (const char* family : {"lower-third", "title", "bug"})
      EXPECT_TRUE(families.count(family)) << id << " has no " << family << " template";
    for (const char* look : {"segment-opener", "question-sidebar", "qa-question", "bulletin-sidebar"})
      EXPECT_TRUE(templates.count(std::string(id) + "-" + look)) << id << " has no " << look;
  }
}

TEST(GraphicsStylePacks, EveryTemplateResolvesUnderEveryPaletteOfItsPack) {
  std::vector<const char*> ids(std::begin(kWaveOne), std::end(kWaveOne));
  ids.push_back(kOh2);
  for (const char* id : ids) {
    const auto manifest = Json::parse(readText(kPacks / id / "pack.json"));
    ASSERT_TRUE(manifest) << id;
    std::vector<Json> brands;
    for (const auto& file : manifest->get("palettes")->asArray()) {
      const auto colors = Json::parse(readText(kPacks / id / file.asString()));
      ASSERT_TRUE(colors && colors->isObject()) << id << ": " << file.asString();
      EXPECT_TRUE(corevideo::graphics::graphicsPaletteValid(*colors)) << id << ": " << file.asString();
      const auto appearance = corevideo::graphics::defaultAppearance("compact-solid");
      brands.push_back(corevideo::graphics::graphicsBrand(appearance, colors->getString("brand.primary"), false, *colors));
    }
    for (const auto& file : manifest->get("templates")->asArray()) {
      const auto where = std::string(id) + "/" + file.asString();
      std::string error;
      const auto definition = GraphicsTemplate::load(readText(kPacks / id / file.asString()), error);
      ASSERT_TRUE(definition) << where << ": " << error;
      EXPECT_EQ(0u, definition->id().rfind(std::string(id) + "-", 0)) << where << ": template id " << definition->id();
      // Defaults, with a sample in any required text a template leaves empty.
      auto fields = definition->defaultFields().asObject();
      for (const auto& field : definition->document().get("fields")->asArray())
        if (field.get("required") && field.get("required")->asBool() && field.getString("type") == "string" &&
            fields[field.getString("id")].asString().empty())
          fields[field.getString("id")] = "Sample";
      for (const auto& brand : brands) {
        GraphicsDrawing drawing;
        EXPECT_TRUE(definition->resolve(Json(fields), brand, drawing, error)) << where << ": " << error;
        EXPECT_FALSE(drawing.primitives.empty()) << where;
      }
    }
  }
}

TEST(GraphicsStylePacks, Oh2ShipsTheOfficeHoursLooks) {
  const auto manifest = Json::parse(readText(kPacks / kOh2 / "pack.json"));
  ASSERT_TRUE(manifest && manifest->isObject());
  EXPECT_EQ("Office Hours", manifest->getString("name"));
  EXPECT_EQ("office-hours", manifest->getString("genre"));
  std::set<std::string> ids;
  for (const auto& file : manifest->get("templates")->asArray())
    ids.insert(Json::parse(readText(kPacks / kOh2 / file.asString()))->getString("templateId"));
  EXPECT_EQ((std::set<std::string>{"oh2-qa-question", "oh2-tile-name", "oh2-tile-name-compact"}), ids);
  const auto teal = Json::parse(readText(kPacks / kOh2 / "palettes" / "oh2-teal.json"));
  ASSERT_TRUE(teal && teal->isObject());
  EXPECT_EQ("#05A5AFFF", teal->getString("brand.accent"));
  EXPECT_EQ("#AAAAAAFF", teal->getString("brand.onPrimary"));
  EXPECT_EQ("palettes/oh2-teal.json", manifest->get("metadata")->getString("defaultPalette"));
  const auto compact = Json::parse(readText(kPacks / kOh2 / "templates" / "tile-name-compact.json"));
  ASSERT_TRUE(compact && compact->isObject());
  EXPECT_EQ(240, compact->get("bounds")->getNumber("width"));
}

TEST(GraphicsStylePacks, Oh2QuestionFitsTheLongestMukanaQuestion) {
  // 300 chars (owner ruling 2026-11-14): the panel must wrap, not clip at the bounds.
  std::string error;
  const auto definition = GraphicsTemplate::load(readText(kPacks / kOh2 / "templates" / "qa-question.json"), error);
  ASSERT_TRUE(definition) << error;
  const auto colors = Json::parse(readText(kPacks / kOh2 / "palettes" / "oh2-teal.json"));
  ASSERT_TRUE(colors && colors->isObject());
  const auto brand = corevideo::graphics::graphicsBrand(corevideo::graphics::defaultAppearance("compact-solid"),
                                                        colors->getString("brand.primary"), false, *colors);
  // The question sits inside the panel's revealed group, so look through children too.
  const std::function<double(const Json&)> minFontSize = [&](const Json& layers) {
    for (const auto& layer : layers.asArray()) {
      if (layer.getString("id") == "question-text") return layer.getNumber("minFontSize");
      if (const auto* children = layer.get("children"))
        if (const double found = minFontSize(*children); found > 0) return found;
    }
    return 0.;
  };
  const double minimum = minFontSize(*definition->document().get("layers"));
  ASSERT_GT(minimum, 0.) << "question-text declares no minFontSize";
  const auto question = [&](const std::string& name) {
    auto fields = definition->defaultFields().asObject();
    fields["name"] = name;
    GraphicsDrawing drawing;
    EXPECT_TRUE(definition->resolve(Json(fields), brand, drawing, error)) << error;
    EXPECT_FALSE(drawing.primitives.empty());
    const auto found = std::find_if(drawing.primitives.begin(), drawing.primitives.end(),
                                    [](const auto& p) { return p.id == "question-text"; });
    EXPECT_NE(found, drawing.primitives.end()) << "no question-text primitive";
    return std::make_pair(drawing, found == drawing.primitives.end() ? corevideo::graphics::GraphicsPrimitive() : *found);
  };
  // The worst case: 300 wide capitals in 7-letter words. What the engine does: it still resolves to a drawing with the
  // whole question in a wrapping layer, but no size down to the floor fits it in three lines, so the minFontSize search
  // ends at the floor and the raster ends the third line with an ellipsis (wrap-then-ellipsis). Never a failed resolve.
  std::string wide(300, 'W');
  for (size_t i = 7; i < wide.size(); i += 8) wide[i] = ' ';
  ASSERT_EQ(300u, wide.size());
  const auto text = question(wide).second;
  EXPECT_EQ(wide, text.text) << "the question is case-transformed or truncated before layout";
  EXPECT_EQ("wrap-then-ellipsis", text.overflow);
  EXPECT_EQ(3, text.maxLines);
  EXPECT_EQ(minimum, text.fontSize) << "300 Ws fit above the floor: the box or the floor changed";
  // A real 300-character question fits in the box's lines above the minimum size: the minFontSize search only rises above
  // its floor when a size fits (lines and height), so no ellipsis. Below its declared size, so it did not fit on fewer lines.
  const std::string real =
      "Thank you so much for this session. I run a small studio in Lagos and we stream twice a week. How do you decide when to "
      "cut away from the speaker to the audience, and what would you change first if the show feels slow? Also, which microphone "
      "would you recommend for a guest who joins from home today?";
  ASSERT_EQ(300u, real.size());
  const auto realText = question(real).second;
  EXPECT_EQ(real, realText.text);
  EXPECT_GE(realText.fontSize, minimum);
  // Only a native measurer (the same condition measureText in GraphicsTemplate.cpp uses) knows real glyph widths. The stub
  // builds' fallback estimate (chars x size x 0.55) puts any 300-character question at the floor, so there the valid
  // resolve and the floor are all that can be judged.
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && (COREVIDEO_WITH_D3D11 || COREVIDEO_WITH_METAL)
  EXPECT_GT(realText.fontSize, minimum) << "a real 300-character question no longer fits; it would end in an ellipsis";
  EXPECT_LT(realText.fontSize, 38.) << "a 300-character question fit at the full size: the box is larger than the look";
#endif
}

TEST(GraphicsStylePacks, Oh2QuestionTextNeverShowsOutsideTheOpeningPanel) {
  // Live run 2026-12-08: the question appeared at its place while the panel was still opening, over the bar and over
  // nothing. Sample every 5 ms of the in and out motion: wherever the question or asker is visible at all, it lies inside the
  // panel's revealed area at that instant.
  using corevideo::graphics::GraphicsBox;
  using corevideo::graphics::GraphicsMotionPhase;
  using corevideo::graphics::GraphicsMotionState;
  std::string error;
  // Loaded with its flag PNGs, so the location and the flag (default flag-ng) are judged too (Plan 2 Task 2), and played
  // the way the rail plays it: under the oh2 pack's motion style, which leaves this authored look exactly as it is (owner
  // ruling 2026-12-17: OH2's own reveal-and-ride, version 1, no roles; the style's legacy skip), so the authored motion is judged.
  const auto shipped = loadOh2Question(error);
  ASSERT_TRUE(shipped) << error;
  corevideo::graphics::GraphicsPackManifest manifest;
  ASSERT_TRUE(corevideo::graphics::readGraphicsPackManifest(utf8Path(kPacks / kOh2), manifest, error)) << error;
  ASSERT_TRUE(manifest.motion.has_value()) << "oh2 ships no motion style";
  const auto definition = corevideo::graphics::styleTemplate(shipped, *manifest.motion);
  ASSERT_EQ(definition, shipped) << "the oh2 style moved the owner's authored Q&A look";
  const auto brand = oh2Brand();
  GraphicsDrawing drawing;
  ASSERT_TRUE(definition->resolve(definition->defaultFields(), brand, drawing, error)) << error;
  const auto primitive = [&](const char* id) -> const corevideo::graphics::GraphicsPrimitive* {
    for (const auto& p : drawing.primitives) if (p.id == id) return &p;
    return nullptr;
  };
  const auto* panel = primitive("panel");
  ASSERT_TRUE(panel && panel->unit >= 0);
  const auto document = definition->document();
  GraphicsMotionState state;
  ASSERT_TRUE(corevideo::graphics::GraphicsTransition::read(*document.get("animations")->get("in"), state.graphicIn));
  ASSERT_TRUE(corevideo::graphics::GraphicsTransition::read(*document.get("animations")->get("out"), state.graphicOut));
  size_t visibleSamples = 0;
  for (const char* id : {"question-text", "asker-text", "location-text", "flag-image"}) {
    const auto* text = primitive(id);
    ASSERT_TRUE(text && text->unit >= 0) << id;
    for (const auto phase : {GraphicsMotionPhase::In, GraphicsMotionPhase::Out}) {
      for (double ms = 0; ms <= 1500; ms += 5) {
        state.phase = phase;
        state.elapsedMs = ms;
        const auto open = corevideo::graphics::sampleRun(drawing, panel->unit, state);
        const auto sample = corevideo::graphics::sampleRun(drawing, text->unit, state);
        if (sample.opacity <= 0) continue;
        GraphicsBox shown = sample.transform.apply(text->box);
        if (sample.clip) {
          const double left = std::max(shown.x, sample.clip->x), top = std::max(shown.y, sample.clip->y);
          const double right = std::min(shown.x + shown.width, sample.clip->x + sample.clip->width);
          const double bottom = std::min(shown.y + shown.height, sample.clip->y + sample.clip->height);
          shown = {left, top, std::max(0., right - left), std::max(0., bottom - top)};
        }
        if (shown.width <= 0 || shown.height <= 0) continue;
        ++visibleSamples;
        // The panel's area at this instant: its box moved by its own unit (the push scales it), cut by its clip.
        GraphicsBox area = open.transform.apply(panel->box);
        if (open.clip) {
          const double left = std::max(area.x, open.clip->x), top = std::max(area.y, open.clip->y);
          const double right = std::min(area.x + area.width, open.clip->x + open.clip->width);
          const double bottom = std::min(area.y + area.height, open.clip->y + open.clip->height);
          area = {left, top, std::max(0., right - left), std::max(0., bottom - top)};
        }
        const auto where = std::string(id) + (phase == GraphicsMotionPhase::In ? " in " : " out ") + std::to_string(ms) + " ms";
        EXPECT_GE(shown.y, area.y - 1e-6) << where << ": drawn above the panel's open edge";
        EXPECT_LE(shown.y + shown.height, area.y + area.height + 1e-6) << where;
        EXPECT_GE(shown.x, area.x - 1e-6) << where;
        EXPECT_LE(shown.x + shown.width, area.x + area.width + 1e-6) << where;
      }
    }
  }
  EXPECT_GT(visibleSamples, 100u) << "the texts were never visible: the sampling proves nothing";
}

TEST(GraphicsStylePacks, Oh2QuestionShowsAskerLocationAndFlag) {
  // OH2 #personZone (Plan 2 Task 2): the asker in bold caps, the location under it, the country flag right of the location.
  std::string error;
  const auto definition = loadOh2Question(error);
  ASSERT_TRUE(definition) << error;
  const auto brand = oh2Brand();
  auto fields = definition->defaultFields().asObject();
  fields["asker"] = "Jeff Veley";
  fields["location"] = "Henderson, TX";
  fields["flag"] = "flag-us";
  GraphicsDrawing drawing;
  ASSERT_TRUE(definition->resolve(Json(fields), brand, drawing, error)) << error;
  const auto* asker = primitiveById(drawing, "asker-text");
  const auto* location = primitiveById(drawing, "location-text");
  const auto* flag = primitiveById(drawing, "flag-image");
  const auto* panel = primitiveById(drawing, "panel");
  const auto* question = primitiveById(drawing, "question-text");
  ASSERT_TRUE(asker && location && flag && panel && question);
  EXPECT_EQ("JEFF VELEY", asker->text);
  EXPECT_EQ("HENDERSON, TX", location->text);
  EXPECT_GE(location->box.y, asker->box.y + asker->box.height - 1e-6) << "the location is not below the asker";
  ASSERT_TRUE(flag->image) << "flag-us has no PNG loaded";
  EXPECT_EQ("flag-us", flag->image->id);
  const auto* flagNode = nodeById(drawing, "flag-image");
  ASSERT_TRUE(flagNode);
  EXPECT_TRUE(flagNode->visible);
  EXPECT_GE(flag->box.x, location->box.x + location->box.width - 1e-6) << "the flag is not right of the location";
  // Within the person zone (the asker's column, left of the question) and within the panel and the bounds.
  EXPECT_GE(flag->box.x, asker->box.x - 1e-6);
  EXPECT_LE(flag->box.x + flag->box.width, asker->box.x + asker->box.width + 1e-6);
  EXPECT_LE(flag->box.x + flag->box.width, question->box.x);
  EXPECT_GE(flag->box.y, panel->box.y);
  EXPECT_LE(flag->box.y + flag->box.height, panel->box.y + panel->box.height);
  EXPECT_LE(flag->box.x + flag->box.width, drawing.width);
  EXPECT_LE(flag->box.y + flag->box.height, drawing.height);

  // No location and no flag: both collapse, the asker and the question still draw.
  fields["location"] = "";
  fields["flag"] = "";
  GraphicsDrawing bare;
  ASSERT_TRUE(definition->resolve(Json(fields), brand, bare, error)) << error;
  for (const char* id : {"location-text", "flag-image"}) {
    const auto* node = nodeById(bare, id);
    ASSERT_TRUE(node) << id;
    EXPECT_FALSE(node->visible) << id;
    EXPECT_FALSE(primitiveById(bare, id)) << id;
  }
  ASSERT_TRUE(primitiveById(bare, "asker-text"));
  EXPECT_EQ("JEFF VELEY", primitiveById(bare, "asker-text")->text);
  EXPECT_TRUE(primitiveById(bare, "question-text"));
}

TEST(GraphicsStylePacks, Oh2QuestionAppendsTheTopicToTheBar) {
  // The topic follows the label in the bar as "·  TOPIC", and leaves no stray dot when it is empty.
  std::string error;
  const auto definition = loadOh2Question(error);
  ASSERT_TRUE(definition) << error;
  const auto brand = oh2Brand();
  auto fields = definition->defaultFields().asObject();
  fields["topic"] = "General Questions";
  GraphicsDrawing drawing;
  ASSERT_TRUE(definition->resolve(Json(fields), brand, drawing, error)) << error;
  const auto* label = primitiveById(drawing, "label-text");
  const auto* dot = primitiveById(drawing, "topic-dot");
  const auto* topic = primitiveById(drawing, "topic-text");
  ASSERT_TRUE(label && dot && topic);
  EXPECT_EQ("GENERAL QUESTIONS", topic->text);
  EXPECT_LT(label->box.width, 1300.) << "the label box is not its measured width: the topic would sit far right";
  EXPECT_GT(dot->clip.width, 0.) << "the dot is clipped away while a topic shows";
  EXPECT_GE(dot->box.x, label->box.x + label->box.width) << "the dot overlaps the label";
  EXPECT_GE(topic->box.x, dot->box.x + dot->box.width) << "the topic overlaps the dot";
  EXPECT_LE(topic->clip.x + topic->clip.width, drawing.width);

  fields["topic"] = "";
  GraphicsDrawing bare;
  ASSERT_TRUE(definition->resolve(Json(fields), brand, bare, error)) << error;
  const auto* bareNode = nodeById(bare, "topic-text");
  ASSERT_TRUE(bareNode);
  EXPECT_FALSE(bareNode->visible);
  if (const auto* bareDot = primitiveById(bare, "topic-dot"))
    EXPECT_LE(bareDot->clip.width * bareDot->clip.height, 0.) << "a dot is left in the bar with no topic";
  ASSERT_TRUE(primitiveById(bare, "label-text"));
}

TEST(GraphicsStylePacks, Oh2QuestionDeclaresEveryShippedFlag) {
  std::string error;
  const auto document = Json::parse(readText(kPacks / kOh2 / "templates" / "qa-question.json"));
  ASSERT_TRUE(document && document->get("assets") && document->get("assets")->isArray()) << "qa-question.json declares no assets";
  const auto& declared = document->get("assets")->asArray();
  EXPECT_EQ(125u, declared.size());
  std::set<std::string> ids;
  for (const auto& asset : declared) {
    const auto id = asset.getString("id");
    EXPECT_TRUE(id.size() == 7 && id.rfind("flag-", 0) == 0 && std::islower(static_cast<unsigned char>(id[5])) &&
                std::islower(static_cast<unsigned char>(id[6]))) << id;
    EXPECT_TRUE(ids.insert(id).second) << id << " declared twice";
  }
  const auto definition = loadOh2Question(error);
  ASSERT_TRUE(definition) << error;
  EXPECT_EQ(125u, definition->assets().size()) << "a declared flag PNG is missing from the pack";
  const auto problems = corevideo::graphics::lintGraphicsPack(utf8Path(kPacks / kOh2));
  std::string joined;
  for (const auto& problem : problems) joined += problem + "\n";
  EXPECT_TRUE(problems.empty()) << joined;
}

TEST(GraphicsStylePacks, Oh2CompactPlateShrinksALongNameBeforeEllipsis) {
  // Review focus 4: a long name-only Zoom name on the 240 px compact plate shrinks before it ellipsizes.
  std::string error;
  const auto definition = GraphicsTemplate::load(readText(kPacks / kOh2 / "templates" / "tile-name-compact.json"), error);
  ASSERT_TRUE(definition) << error;
  double minimum = 0;
  for (const auto& layer : definition->document().get("layers")->asArray())
    if (layer.getString("id") == "name-text" && layer.get("minFontSize")) minimum = layer.getNumber("minFontSize");
  ASSERT_GT(minimum, 0.) << "name-text declares no minFontSize";
  auto fields = definition->defaultFields().asObject();
  fields["name"] = "JONAS LINDQVIST";
  GraphicsDrawing drawing;
  ASSERT_TRUE(definition->resolve(Json(fields), oh2Brand(), drawing, error)) << error;
  const auto* name = primitiveById(drawing, "name-text");
  ASSERT_TRUE(name);
  EXPECT_EQ("JONAS LINDQVIST", name->text);
  EXPECT_GE(name->fontSize, minimum);
  EXPECT_LE(name->box.x + name->box.width, drawing.width);
  EXPECT_LE(name->box.y + name->box.height, drawing.height);
  // Only a native measurer knows real glyph widths (the same guard as Oh2QuestionFitsTheLongestMukanaQuestion). The minFontSize
  // search only rises above its floor when a size fits, so a size above the floor means the whole name fits: no ellipsis.
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && (COREVIDEO_WITH_D3D11 || COREVIDEO_WITH_METAL)
  EXPECT_LT(name->fontSize, 30.) << "JONAS LINDQVIST fit at the full 30 px: the test no longer proves the shrink";
  EXPECT_GT(name->fontSize, minimum) << "JONAS LINDQVIST does not fit above the floor: it ends in an ellipsis";
#endif
}

// P4 smart tile names: every pack ships a full plate and a compact plate, found by metadata.tileName.
std::map<std::string, Json> tileNameTemplates(const std::string& id, std::string& error) {
  std::map<std::string, Json> found;  // "full" / "compact" -> document; "dup:<kind>" when a kind repeats
  const auto manifest = Json::parse(readText(kPacks / id / "pack.json"));
  if (!manifest) { error = "no pack.json"; return found; }
  for (const auto& file : manifest->get("templates")->asArray()) {
    const auto document = Json::parse(readText(kPacks / id / file.asString()));
    if (!document) { error = "unparsable " + file.asString(); return found; }
    const auto* metadata = document->get("metadata");
    const std::string kind = metadata ? metadata->getString("tileName") : std::string();
    if (kind.empty()) continue;
    found[found.count(kind) ? "dup:" + kind : kind] = *document;
  }
  return found;
}

TEST(GraphicsStylePacks, EveryPackShipsATileNamePair) {
  for (const char* id : kWaveOne) {
    std::string error;
    const auto found = tileNameTemplates(id, error);
    ASSERT_TRUE(error.empty()) << id << ": " << error;
    EXPECT_EQ(2u, found.size()) << id << " must ship exactly one full and one compact tile name template";
    ASSERT_TRUE(found.count("full")) << id;
    ASSERT_TRUE(found.count("compact")) << id;
    EXPECT_EQ(std::string(id) + "-tile-name", found.at("full").getString("templateId"));
    EXPECT_EQ(std::string(id) + "-tile-name-compact", found.at("compact").getString("templateId"));
    // Minimal Line's plates are version 2 since they gained a band (Task 8.1 fix round 1, M2), and every template moved one
    // version up when the packs gained motion styles and roles (#1420 Task 12); a pair's two plates share a version.
    // Talk Studio's plates are version 3 since they hug their text (owner defect 2026-12-17).
    const int version = std::string(id) == "minimal-line" || std::string(id) == "talk-studio" ? 3 : 2;
    EXPECT_EQ(version, int(found.at("full").getNumber("templateVersion"))) << id;
    EXPECT_EQ(version, int(found.at("compact").getNumber("templateVersion"))) << id;
    EXPECT_EQ("lower-third", found.at("full").getString("family")) << id;
    EXPECT_EQ("lower-third", found.at("compact").getString("family")) << id;
  }
}

TEST(GraphicsStylePacks, TileNameTemplatesFitTheirBounds) {
  for (const char* id : kWaveOne) {
    std::string error;
    const auto found = tileNameTemplates(id, error);
    ASSERT_TRUE(found.count("full") && found.count("compact")) << id;
    const auto* full = found.at("full").get("bounds");
    const auto* compact = found.at("compact").get("bounds");
    ASSERT_TRUE(full && compact) << id;
    EXPECT_LE(full->getNumber("width"), 560) << id;
    EXPECT_LE(full->getNumber("height"), 96) << id;
    EXPECT_LE(compact->getNumber("width"), 400) << id;
    EXPECT_LE(compact->getNumber("height"), 56) << id;
    // The plate placement: 16 px in from the tile corner (worship centres).
    for (const char* kind : {"full", "compact"}) {
      const auto* placement = found.at(kind).get("defaultPlacement");
      ASSERT_TRUE(placement) << id;
      const bool centre = std::string(id) == "worship-grace";
      EXPECT_EQ(centre ? "lower-center" : "lower-left", placement->getString("anchor")) << id << " " << kind;
      EXPECT_EQ(centre ? 0 : 16, int(placement->getNumber("x"))) << id << " " << kind;
      EXPECT_EQ(-16, int(placement->getNumber("y"))) << id << " " << kind;
    }
  }
}

TEST(GraphicsStylePacks, TileNameFieldsAreNameAndOptionalTitle) {
  const auto summary = [](const Json& document) {
    std::vector<const Json*> fields;
    for (const auto& field : document.get("fields")->asArray()) fields.push_back(&field);
    return fields;
  };
  for (const char* id : kWaveOne) {
    std::string error;
    const auto found = tileNameTemplates(id, error);
    ASSERT_TRUE(found.count("full") && found.count("compact")) << id;
    const auto full = summary(found.at("full"));
    ASSERT_EQ(2u, full.size()) << id;
    EXPECT_EQ("name", full[0]->getString("id")) << id;
    EXPECT_TRUE(full[0]->get("required") && full[0]->get("required")->asBool()) << id;
    EXPECT_TRUE(full[0]->get("bindable") && full[0]->get("bindable")->asBool()) << id;
    EXPECT_EQ(128, int(full[0]->getNumber("maxLength"))) << id;
    EXPECT_EQ("title", full[1]->getString("id")) << id;
    EXPECT_FALSE(full[1]->get("required") && full[1]->get("required")->asBool()) << id << ": title is optional";
    const auto compact = summary(found.at("compact"));
    ASSERT_EQ(1u, compact.size()) << id;
    EXPECT_EQ("name", compact[0]->getString("id")) << id;
    EXPECT_TRUE(compact[0]->get("required") && compact[0]->get("required")->asBool()) << id;
    EXPECT_TRUE(compact[0]->get("bindable") && compact[0]->get("bindable")->asBool()) << id;
  }
}

// ---- Pack motion styles and roles (#1420, Task 12) ----

using corevideo::graphics::GraphicsMotionStyle;
using corevideo::graphics::GraphicsMotionStyleBody;

std::vector<std::string> allPacks() {
  std::vector<std::string> ids(std::begin(kWaveOne), std::end(kWaveOne));
  ids.push_back(kOh2);
  return ids;
}

// pack.json metadata.authoredMotion (owner ruling 2026-12-17): templates that keep their own authored layer motion and no roles,
// so the pack style leaves them as they are (Office Hours' three, at version 1).
bool authoredMotion(const std::string& pack, const std::string& file) {
  const auto manifest = Json::parse(readText(kPacks / pack / "pack.json"));
  const auto* metadata = manifest ? manifest->get("metadata") : nullptr;
  const auto* list = metadata ? metadata->get("authoredMotion") : nullptr;
  if (!list || !list->isArray()) return false;
  for (const auto& item : list->asArray()) if (item.isString() && item.asString() == file) return true;
  return false;
}

std::vector<std::string> packTemplateFiles(const fs::path& root, const std::string& pack) {
  std::vector<std::string> files;
  const auto manifest = Json::parse(readText(root / pack / "pack.json"));
  if (!manifest || !manifest->get("templates")) return files;
  for (const auto& file : manifest->get("templates")->asArray()) files.push_back(file.asString());
  return files;
}

// A shipped template loaded the way a pack install loads it (assets from the pack root).
std::shared_ptr<const GraphicsTemplate> loadPackTemplate(const fs::path& root, const std::string& pack, const std::string& file,
                                                         std::string& error) {
  const auto text = readText(root / pack / file);
  const auto document = Json::parse(text);
  if (!document) { error = file + " does not parse"; return {}; }
  corevideo::graphics::GraphicsAssets assets;
  if (document->get("assets") && !corevideo::graphics::loadGraphicsAssets(*document, utf8Path(root / pack), assets, error)) return {};
  return GraphicsTemplate::load(text, error, std::move(assets));
}

std::optional<GraphicsMotionStyle> packMotionStyle(const std::string& pack, std::string& error) {
  corevideo::graphics::GraphicsPackManifest manifest;
  if (!corevideo::graphics::readGraphicsPackManifest(utf8Path(kPacks / pack), manifest, error)) return std::nullopt;
  return manifest.motion;
}

std::string hashHex(const GraphicsTemplate& definition) {
  static constexpr char hex[] = "0123456789abcdef";
  std::string out;
  for (const auto byte : definition.hash()) { out += hex[byte >> 4]; out += hex[byte & 15]; }
  return out;
}

void forEachLayer(const Json& layers, const std::function<void(const Json&, const Json* parent)>& visit, const Json* parent = nullptr) {
  if (!layers.isArray()) return;
  for (const auto& layer : layers.asArray()) {
    visit(layer, parent);
    if (const auto* children = layer.get("children")) forEachLayer(*children, visit, &layer);
  }
}

TEST(GraphicsStylePacks, EveryPackDeclaresAMotionStyle) {
  for (const auto& pack : allPacks()) {
    std::string error;
    const auto style = packMotionStyle(pack, error);
    ASSERT_TRUE(error.empty()) << pack << ": " << error;
    ASSERT_TRUE(style.has_value()) << pack << " ships no motion block";
    ASSERT_TRUE(style->base.in.has_value()) << pack;
    EXPECT_FALSE(style->base.in->order.empty()) << pack;
    EXPECT_FALSE(style->base.in->roles.empty()) << pack;
    const auto manifest = Json::parse(readText(kPacks / pack / "pack.json"));
    // 1.3.0: Minimal Line's earlier tile plates; Office Hours back to its authored v1.4.0 templates and Talk Studio's version 3 looks
    // (owner rulings 2026-12-17).
    const bool bumped = pack == "minimal-line" || pack == kOh2 || pack == "talk-studio";
    EXPECT_EQ(bumped ? "1.3.0" : "1.2.0", manifest->getString("version")) << pack;
  }
}

TEST(GraphicsStylePacks, EveryShippedLayerHasAnExplicitRole) {
  size_t layers = 0;
  for (const auto& pack : allPacks())
    for (const auto& file : packTemplateFiles(kPacks, pack)) {
      const auto document = Json::parse(readText(kPacks / pack / file));
      ASSERT_TRUE(document) << pack << "/" << file;
      if (authoredMotion(pack, file)) continue;   // RoleRule: pack.json metadata.authoredMotion, checked by lintGraphicsPackRoles
      forEachLayer(*document->get("layers"), [&](const Json& layer, const Json*) {
        ++layers;
        const auto role = layer.getString("role");
        EXPECT_TRUE(corevideo::graphics::isGraphicsLayerRole(role))
            << pack << "/" << file << ": layer " << layer.getString("id") << " has no role (\"" << role << "\")";
      });
    }
  EXPECT_GT(layers, 500u);
}

// Ruling 12: a v2 template played without a motion style (an old shell, the control API, the outputs drill) still enters
// and leaves with a template-level transition, never a hard cut.
TEST(GraphicsStylePacks, AV2TemplateWithNoMotionStyleNeverCuts) {
  for (const auto& pack : allPacks())
    for (const auto& file : packTemplateFiles(kPacks, pack)) {
      const auto document = Json::parse(readText(kPacks / pack / file));
      ASSERT_TRUE(document) << pack << "/" << file;
      const auto where = pack + "/" + file;
      if (authoredMotion(pack, file)) continue;   // an authored look keeps its own transitions (Office Hours: in none, layer motion)
      EXPECT_GE(document->getNumber("templateVersion"), 2) << where;
      const auto* animations = document->get("animations");
      ASSERT_TRUE(animations) << where;
      for (const char* phase : {"in", "out"}) {
        const auto* transition = animations->get(phase);
        ASSERT_TRUE(transition) << where << " " << phase;
        const auto type = transition->getString("type");
        EXPECT_TRUE(type == "fade" || type == "slide") << where << " " << phase << " is " << type;
        EXPECT_GT(transition->getNumber("durationMs"), 0) << where << " " << phase;
      }
      forEachLayer(*document->get("layers"), [&](const Json& layer, const Json*) {
        const auto* in = layer.get("animations") ? layer.get("animations")->get("in") : nullptr;
        if (in) EXPECT_FALSE(in->getString("type") == "cut" && in->getNumber("startMs", 0) == 0)
            << where << ": layer " << layer.getString("id") << " cuts in at 0 ms";
      });
    }
}

// Spec 8.1.2 and ruling 20: an id@version never changes content. contracts/graphics-pack-template-hashes.json holds the
// catalog's manifest hash of every shipped id@version (the v1 rows seeded from origin/main before Task 12 regenerated
// the packs). Rows are only ever added: COREVIDEO_WRITE_TEMPLATE_HASHES=1 adds the rows of new versions and never
// rewrites one.
TEST(GraphicsStylePacks, ShippedTemplateVersionsAreImmutable) {
  const fs::path file = fs::path(COREVIDEO_REPO_ROOT) / "contracts" / "graphics-pack-template-hashes.json";
  const bool write = std::getenv("COREVIDEO_WRITE_TEMPLATE_HASHES") != nullptr;
  std::map<std::string, std::string> rows;
  if (const auto existing = Json::parse(readText(file)); existing && existing->get("rows"))
    for (const auto& [key, value] : existing->get("rows")->asObject()) rows[key] = value.asString();
  ASSERT_TRUE(write || !rows.empty()) << "no hash file at " << utf8Path(file);
  size_t shipped = 0, added = 0;
  for (const auto& pack : allPacks())
    for (const auto& name : packTemplateFiles(kPacks, pack)) {
      std::string error;
      const auto definition = loadPackTemplate(kPacks, pack, name, error);
      ASSERT_TRUE(definition) << pack << "/" << name << ": " << error;
      ++shipped;
      const auto key = definition->id() + "@" + std::to_string(definition->version());
      const auto hash = hashHex(*definition);
      if (const auto row = rows.find(key); row != rows.end()) {
        EXPECT_EQ(row->second, hash) << key << " (" << pack << "/" << name << ") changed content without a new templateVersion";
      } else if (write) {
        rows[key] = hash;
        ++added;
      } else {
        EXPECT_TRUE(false) << key << " is not in " << utf8Path(file) << " (a new version: add its row with COREVIDEO_WRITE_TEMPLATE_HASHES=1)";
      }
    }
  EXPECT_GE(shipped, 100u);
  if (write && added) {
    std::ofstream out(file, std::ios::binary);
    out << "{\n \"note\": \"Manifest hash (sha256 of the canonical document, the catalog's manifestHash) of every shipped "
           "pack template id@version. Rows are only ever added; GraphicsStylePacks.ShippedTemplateVersionsAreImmutable fails "
           "when a shipped id@version no longer matches its row.\",\n \"rows\": {";
    size_t i = 0;
    for (const auto& [key, hash] : rows) out << (i++ ? ",\n" : "\n") << "  \"" << key << "\": \"" << hash << "\"";
    out << "\n }\n}\n";
  }
}

// ---- The style each row resolves to (golden: native/tests/fixtures/graphics-motion-style/packs.json) ----

struct StyledLayer {
  const Json* base = nullptr;    // the shipped node
  const Json* styled = nullptr;  // the same node in the styled document
  std::string id, role, motionRole;  // motionRole: "" when the node rides (decoration, crawl)
  bool owner = false, topLevel = false;
};

std::vector<StyledLayer> styledLayers(const Json& baseDocument, const Json& styledDocument) {
  std::map<std::string, const Json*> styled;
  forEachLayer(*styledDocument.get("layers"), [&](const Json& layer, const Json*) { styled[layer.getString("id")] = &layer; });
  std::vector<StyledLayer> out;
  std::map<std::string, std::string> ownerRoleAbove;  // node id -> the motion role carried above it
  forEachLayer(*baseDocument.get("layers"), [&](const Json& layer, const Json* parent) {
    StyledLayer entry;
    entry.base = &layer;
    entry.id = layer.getString("id");
    entry.styled = styled.count(entry.id) ? styled.at(entry.id) : nullptr;
    entry.role = layer.getString("role");
    entry.motionRole = entry.role == "decoration" || entry.role == "crawl" ? std::string() : entry.role;
    entry.topLevel = parent == nullptr;
    const std::string above = parent ? ownerRoleAbove[parent->getString("id")] : std::string();
    entry.owner = !entry.motionRole.empty() && entry.motionRole != above;
    ownerRoleAbove[entry.id] = entry.motionRole.empty() ? above : entry.motionRole;
    out.push_back(entry);
  });
  return out;
}

std::string mirroredEasing(const std::string& easing) {
  if (easing == "ease-in") return "ease-out";
  if (easing == "ease-out" || easing == "back-out") return "ease-in";
  return easing;
}

const Json* phaseOf(const Json* node, const char* phase) {
  const auto* animations = node ? node->get("animations") : nullptr;
  return animations ? animations->get(phase) : nullptr;
}

struct PackRow { std::string pack, file, kind; };

std::vector<PackRow> motionRows() {
  std::vector<PackRow> rows;
  for (const auto& pack : allPacks()) {
    if (pack != kOh2) rows.push_back({pack, "templates/lower-third-2-line.json", "lower third"});
    rows.push_back({pack, "templates/tile-name.json", "tile name"});
    rows.push_back({pack, "templates/tile-name-compact.json", "tile name (compact)"});
    rows.push_back({pack, "templates/qa-question.json", "Q&A"});
    if (pack == "studio-hour") rows.push_back({pack, "templates/crawl.json", "crawl"});
    else if (pack == "news-signal") rows.push_back({pack, "templates/ticker.json", "crawl"});
    else if (pack != kOh2) rows.push_back({pack, "templates/bulletin-sidebar.json", "crawl"});
  }
  return rows;
}

// Owner ruling 2026-12-17 ("it didn't look like the one I use for questions"): Office Hours ships the v1.4.0 documents, version 1,
// with OH2's own motion and no roles, listed as authored in pack.json, so the style and the pack motion upgrade leave the owner's
// show as it is. Byte identity with v1.4.0 is ShippedTemplateVersionsAreImmutable (their v1 hash rows); this pins the shape.
TEST(GraphicsStylePacks, OfficeHoursKeepsItsAuthoredVersion1Motion) {
  const std::set<std::string> expected{"templates/qa-question.json", "templates/tile-name.json", "templates/tile-name-compact.json"};
  const auto files = packTemplateFiles(kPacks, kOh2);
  EXPECT_EQ(expected, std::set<std::string>(files.begin(), files.end()));
  for (const auto& file : files) {
    EXPECT_TRUE(authoredMotion(kOh2, file)) << file << " is not listed in oh2 pack.json metadata.authoredMotion";
    const auto document = Json::parse(readText(kPacks / kOh2 / file));
    ASSERT_TRUE(document) << file;
    EXPECT_EQ(1, int(document->getNumber("templateVersion"))) << file;
  }
  const auto qa = Json::parse(readText(kPacks / kOh2 / "templates/qa-question.json"));
  ASSERT_TRUE(qa);
  EXPECT_EQ("none", qa->get("animations")->get("in")->getString("type"));
  std::map<std::string, Json> layers;
  forEachLayer(*qa->get("layers"), [&](const Json& layer, const Json*) { layers.emplace(layer.getString("id"), layer); });
  for (const char* id : {"panel", "panel-glow", "panel-edge", "panel-content"}) {
    ASSERT_TRUE(layers.count(id)) << id;
    const auto* in = phaseOf(&layers.at(id), "in");
    ASSERT_TRUE(in) << id;
    EXPECT_EQ("reveal", in->getString("type")) << id;
    EXPECT_EQ("down", in->getString("direction")) << id;
    EXPECT_EQ(800, int(in->getNumber("durationMs"))) << id;
    EXPECT_EQ("ease-in-out", in->getString("easing")) << id;
    const auto* out = phaseOf(&layers.at(id), "out");
    ASSERT_TRUE(out) << id;
    EXPECT_EQ(150, int(out->getNumber("startMs"))) << id;
    EXPECT_EQ(700, int(out->getNumber("durationMs"))) << id;
  }
  for (const char* id : {"bar", "bar-edge", "bar-content"}) {
    ASSERT_TRUE(layers.count(id)) << id;
    const auto* in = phaseOf(&layers.at(id), "in");
    ASSERT_TRUE(in) << id;
    EXPECT_EQ("slide", in->getString("type")) << id;
    EXPECT_EQ(248, int(in->getNumber("distance"))) << id;
    EXPECT_EQ(800, int(in->getNumber("durationMs"))) << id;
  }
}

TEST(GraphicsStylePacks, Oh2ShipsNoLowerThirdOrCrawlTemplate) {
  for (const auto& file : packTemplateFiles(kPacks, kOh2))
    for (const char* absent : {"lower-third", "crawl", "ticker", "bulletin-sidebar"})
      EXPECT_EQ(std::string::npos, file.find(absent)) << "oh2 ships " << file << ": add its row to ResolvedMotionMatchesThePackStyle";
}

TEST(GraphicsStylePacks, ResolvedMotionMatchesThePackStyle) {
  const fs::path goldenFile = fs::path(COREVIDEO_REPO_ROOT) / "native" / "tests" / "fixtures" / "graphics-motion-style" / "packs.json";
  const bool update = std::getenv("UPDATE_GRAPHICS_FIXTURES") != nullptr;
  const auto golden = Json::parse(readText(goldenFile));
  ASSERT_TRUE(update || (golden && golden->get("rows"))) << "no golden at " << utf8Path(goldenFile)
                                                        << " (run with UPDATE_GRAPHICS_FIXTURES=1)";
  std::map<std::string, Json> computed;
  for (const auto& row : motionRows()) {
    const auto where = row.pack + "/" + row.file + " (" + row.kind + ")";
    std::string error;
    const auto style = packMotionStyle(row.pack, error);
    ASSERT_TRUE(style) << where << ": " << error;
    const auto base = loadPackTemplate(kPacks, row.pack, row.file, error);
    ASSERT_TRUE(base) << where << ": " << error;
    const auto styled = corevideo::graphics::styleTemplate(base, *style);
    if (authoredMotion(row.pack, row.file)) {
      // Owner ruling 2026-12-17: the style leaves an authored look exactly as it is (legacy skip), so it has no resolved row.
      EXPECT_EQ(styled, base) << where << ": the pack style moved an authored-motion template";
      continue;
    }
    ASSERT_NE(styled, base) << where << ": the pack style did not apply";
    const auto family = corevideo::graphics::motionFamilyOf(base->document());
    const auto body = corevideo::graphics::motionStyleBodyFor(*style, family);
    ASSERT_TRUE(body.in) << where;
    const auto layers = styledLayers(base->document(), styled->document());
    // The roles that take a slot: in `order`, with a move, carried by a unit owner.
    const auto present = [&](const corevideo::graphics::GraphicsMotionPhaseStyle& phase) {
      std::vector<std::string> roles;
      for (const auto& role : phase.order)
        if (phase.roles.count(role) &&
            std::any_of(layers.begin(), layers.end(), [&](const StyledLayer& l) { return l.owner && l.motionRole == role; }))
          roles.push_back(role);
      return roles;
    };
    const auto inRoles = present(*body.in);
    ASSERT_FALSE(inRoles.empty()) << where;
    auto outRoles = inRoles;
    std::reverse(outRoles.begin(), outRoles.end());
    ASSERT_TRUE(body.mirrorOut && !body.out) << where << ": the shipped styles mirror their out";
    Json::Array resolved;
    for (const auto& layer : layers) {
      ASSERT_NE(layer.styled, nullptr) << where << ": " << layer.id;
      const auto* baseIn = phaseOf(layer.base, "in");
      const auto* baseOut = phaseOf(layer.base, "out");
      const auto* in = phaseOf(layer.styled, "in");
      const auto* out = phaseOf(layer.styled, "out");
      // Explicit exceptions (the esports glitch cut) are byte-identical; a loop (the news sweep) is untouched.
      if (baseIn) EXPECT_EQ(baseIn->stringify(), in ? in->stringify() : "") << where << ": " << layer.id << " explicit in changed";
      if (baseOut) EXPECT_EQ(baseOut->stringify(), out ? out->stringify() : "") << where << ": " << layer.id << " explicit out changed";
      if (const auto* loop = layer.base->get("loop"))
        EXPECT_EQ(loop->stringify(), layer.styled->get("loop") ? layer.styled->get("loop")->stringify() : "") << where << ": " << layer.id;
      // A role with a move that its family leaves out of `order` takes no slot and rides its parent (Talk Studio's tile names
      // order only the plate, owner defect 2026-12-17).
      if (layer.owner && body.in->roles.count(layer.motionRole) &&
          std::find(inRoles.begin(), inRoles.end(), layer.motionRole) != inRoles.end()) {
        const auto& move = body.in->roles.at(layer.motionRole);
        const auto slot = size_t(std::find(inRoles.begin(), inRoles.end(), layer.motionRole) - inRoles.begin());
        ASSERT_LT(slot, inRoles.size()) << where << ": " << layer.id;
        if (!baseIn) {
          ASSERT_TRUE(in) << where << ": " << layer.id << " (" << layer.role << ") got no in";
          EXPECT_EQ(move.motion.type, in->getString("type")) << where << ": " << layer.id;
          EXPECT_EQ(move.motion.easing, in->getString("easing")) << where << ": " << layer.id;
          EXPECT_NEAR(move.motion.durationMs, in->getNumber("durationMs"), 1e-9) << where << ": " << layer.id;
          EXPECT_NEAR(double(slot) * body.in->gapMs + move.motion.startMs, in->getNumber("startMs", 0), 1e-9)
              << where << ": " << layer.id << " (" << layer.role << ") starts off its slot";
        }
        if (!baseOut) {
          const auto back = size_t(std::find(outRoles.begin(), outRoles.end(), layer.motionRole) - outRoles.begin());
          ASSERT_TRUE(out) << where << ": " << layer.id << " got no out";
          EXPECT_EQ(move.motion.type, out->getString("type")) << where << ": " << layer.id;
          EXPECT_EQ(mirroredEasing(move.motion.easing), out->getString("easing")) << where << ": " << layer.id;
          EXPECT_NEAR((double(back) * body.in->gapMs + move.motion.startMs) / body.outSpeed, out->getNumber("startMs", 0), 1e-9)
              << where << ": " << layer.id;
        }
      } else if (!layer.topLevel && !baseIn && !baseOut) {
        EXPECT_EQ(nullptr, layer.styled->get("animations")) << where << ": " << layer.id << " rides its parent";
      }
      if (in || out) {
        Json::Object entry{{"id", layer.id}, {"role", layer.role}};
        if (in) entry["in"] = *in;
        if (out) entry["out"] = *out;
        if (const auto* stagger = layer.styled->get("stagger")) entry["stagger"] = *stagger;
        resolved.push_back(Json(std::move(entry)));
      }
    }
    // Spec 5 anti-goal / ruling 19: in-moves finish in about 400-900 ms; tile names and crawls never run past 900 ms.
    const double inMs = styled->motionSummary().inMs;
    if (row.kind == "lower third" || row.kind == "Q&A") {
      EXPECT_GE(inMs, 400) << where << ": in " << inMs << " ms";
      EXPECT_LE(inMs, 900) << where << ": in " << inMs << " ms (stagger counted at its worst case)";
    } else {
      EXPECT_LE(inMs, 900) << where << ": in " << inMs << " ms";
    }
    std::printf("[pack-motion] %-36s %-20s in %4.0f ms out %4.0f ms units %zu\n", (row.pack + "/" + row.file).c_str(), row.kind.c_str(),
                inMs, styled->motionSummary().outMs, styled->motionSummary().units);
    computed[row.pack + "/" + row.file] = Json(Json::Object{
        {"template", base->id() + "@" + std::to_string(base->version())}, {"family", family}, {"layers", Json(std::move(resolved))}});
  }
  if (update) {
    std::ofstream out(goldenFile, std::ios::binary);
    out << "{\n \"note\": \"Per-layer motion each shipped pack row resolves to under its pack style (#1420 Task 12). "
           "Regenerate with UPDATE_GRAPHICS_FIXTURES=1 after a pack style or template change.\",\n \"rows\": {";
    size_t i = 0;
    for (const auto& [key, value] : computed) out << (i++ ? ",\n" : "\n") << "  \"" << key << "\": " << value.stringify();
    out << "\n }\n}\n";
    return;
  }
  for (const auto& [key, value] : computed) {
    const auto* want = golden->get("rows")->get(key);
    ASSERT_TRUE(want) << key << " has no golden row (run with UPDATE_GRAPHICS_FIXTURES=1)";
    EXPECT_EQ(want->stringify(), value.stringify()) << key;
  }
  EXPECT_EQ(golden->get("rows")->asObject().size(), computed.size()) << "the golden has rows no shipped template resolves";
}

// Spec 6.6 and the 64 MiB tile-plate budget: a pack's Tile name plates never focus-pull and stay within 5 motion units.
TEST(GraphicsStylePacks, TileNameFamilyNeverFocusPullsAndFitsThePlateBudget) {
  for (const auto& pack : allPacks()) {
    std::string error;
    const auto style = packMotionStyle(pack, error);
    ASSERT_TRUE(style) << pack << ": " << error;
    for (const char* file : {"templates/tile-name.json", "templates/tile-name-compact.json"}) {
      const auto where = pack + "/" + file;
      const auto base = loadPackTemplate(kPacks, pack, file, error);
      ASSERT_TRUE(base) << where << ": " << error;
      EXPECT_EQ("tile-name", corevideo::graphics::motionFamilyOf(base->document())) << where;
      const auto styled = corevideo::graphics::styleTemplate(base, *style);
      if (authoredMotion(pack, file)) { EXPECT_EQ(styled, base) << where << ": the pack style moved an authored-motion template"; continue; }
      ASSERT_NE(styled, base) << where << ": the pack style did not apply";
      forEachLayer(*styled->document().get("layers"), [&](const Json& layer, const Json*) {
        for (const char* phase : {"in", "out"})
          if (const auto* move = phaseOf(&layer, phase)) EXPECT_NE("focus", move->getString("type")) << where << ": " << layer.getString("id");
        EXPECT_EQ(nullptr, layer.get("stagger")) << where << ": " << layer.getString("id");
      });
      EXPECT_LE(styled->motionSummary().units + styled->motionSummary().staggerUnits, 5u) << where;
    }
  }
}

// Ruling 22: a crawl rides its band's move; its scroll (speed, pass width, window) is the same styled or not.
TEST(GraphicsStylePacks, ACrawlRidesItsBandAndScrollsTheSameDistance) {
  for (const auto& pack : allPacks())
    for (const auto& file : packTemplateFiles(kPacks, pack)) {
      std::string error;
      const auto base = loadPackTemplate(kPacks, pack, file, error);
      ASSERT_TRUE(base) << pack << "/" << file << ": " << error;
      if (!base->motionSummary().crawl) continue;
      const auto where = pack + "/" + file;
      EXPECT_EQ("crawl", corevideo::graphics::motionFamilyOf(base->document())) << where << " is not stamped motionFamily crawl";
      const auto style = packMotionStyle(pack, error);
      ASSERT_TRUE(style) << where << ": " << error;
      const auto styled = corevideo::graphics::styleTemplate(base, *style);
      ASSERT_NE(styled, base) << where;
      forEachLayer(*styled->document().get("layers"), [&](const Json& layer, const Json* parent) {
        if (layer.getString("type") != "crawl") return;
        EXPECT_EQ(nullptr, layer.get("animations")) << where << ": the crawl moves on its own";
        ASSERT_TRUE(parent) << where << ": the crawl is not inside its band";
        EXPECT_TRUE(phaseOf(parent, "in") && phaseOf(parent, "out")) << where << ": the crawl's band does not move";
      });
      const auto manifest = Json::parse(readText(kPacks / pack / "pack.json"));
      const auto colors = Json::parse(readText(kPacks / pack / manifest->get("palettes")->asArray().front().asString()));
      const auto brand = corevideo::graphics::graphicsBrand(corevideo::graphics::defaultAppearance("compact-solid"),
                                                            colors->getString("brand.primary"), false, *colors);
      GraphicsDrawing before, after;
      ASSERT_TRUE(base->resolve(base->defaultFields(), brand, before, error)) << where << ": " << error;
      ASSERT_TRUE(styled->resolve(styled->defaultFields(), brand, after, error)) << where << ": " << error;
      ASSERT_TRUE(before.crawl && after.crawl) << where;
      EXPECT_EQ(before.crawl->speed, after.crawl->speed) << where;
      EXPECT_EQ(before.crawl->passWidth, after.crawl->passWidth) << where;
      EXPECT_EQ(before.crawl->window.x, after.crawl->window.x) << where;
      EXPECT_EQ(before.crawl->window.width, after.crawl->window.width) << where;
      EXPECT_EQ(before.crawl->loop, after.crawl->loop) << where;
    }
}

}  // namespace
