// Wave 1 style packs (graphics styles spec 6.3, slice 10). The pack lint
// (GraphicsPack.ShippedPacksPassTheLint) checks each pack's format, fonts and
// colours; this checks the shipped set itself: all eight packs (the seven launch
// packs plus Studio Hour, Task 8.2), the spec 6.3
// deliverables, 2-3 palettes each, and every template resolving under every
// one of its palettes. Pixels are judged by the parity fixtures.

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "graphics/GraphicsAssets.h"
#include "graphics/GraphicsCompatibility.h"
#include "graphics/GraphicsMotion.h"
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
  // Loaded with its flag PNGs, so the location and the flag (default flag-ng) are judged too (Plan 2 Task 2).
  const auto definition = loadOh2Question(error);
  ASSERT_TRUE(definition) << error;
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
        const GraphicsBox area = open.clip ? *open.clip : panel->box;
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
    // Minimal Line's plates are version 2 since they gained a band (Task 8.1 fix round 1, M2); a pair's two plates share a version.
    const int version = std::string(id) == "minimal-line" ? 2 : 1;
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

}  // namespace
