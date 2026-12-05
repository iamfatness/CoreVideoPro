// Wave 1 style packs (graphics styles spec 6.3, slice 10). The pack lint
// (GraphicsPack.ShippedPacksPassTheLint) checks each pack's format, fonts and
// colours; this checks the shipped set itself: all eight packs (the seven launch
// packs plus Studio Hour, Task 8.2), the spec 6.3
// deliverables, 2-3 palettes each, and every template resolving under every
// one of its palettes. Pixels are judged by the parity fixtures.

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>

#include "graphics/GraphicsCompatibility.h"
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
  for (const char* id : kWaveOne) {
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
