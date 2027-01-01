// OGraf lane 2 Task 1: the vendored OGraf v1 JSON Schemas (third_party/ograf) and
// the core's validator over rpc::Json. Manifests are checked against the pinned
// graphics schema; a graphic's own GDD `schema` checks load/update data.

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "ograf/OgrafSchema.h"
#include "rpc/Json.h"

#include <string>

namespace {

using corevideo::rpc::Json;
namespace ograf = corevideo::ograf;

Json parse(const std::string& text) {
  std::string error;
  auto value = Json::parse(text, &error);
  EXPECT_TRUE(value.has_value()) << error;
  return value ? *value : Json();
}

const char* kMinimalManifest = R"({
  "$schema": "https://ograf.ebu.io/v1/specification/json-schemas/graphics/schema.json",
  "id": "io.corevideo.test.minimal",
  "name": "Minimal",
  "main": "graphic.mjs",
  "supportsRealTime": true,
  "supportsNonRealTime": false
})";

}  // namespace

TEST(OgrafSchema, VendoredSchemasUseOnlySupportedKeywords) {
  const auto& set = ograf::SchemaSet::vendored();
  EXPECT_GE(set.documents().size(), 9u);
  for (const auto& [id, document] : set.documents()) {
    const auto keyword = ograf::firstUnsupportedKeyword(document);
    EXPECT_FALSE(keyword.has_value()) << id << " uses " << keyword.value_or("");
  }
}

TEST(OgrafSchema, MetaSchemaRefResolvesToTrue) {
  const auto& set = ograf::SchemaSet::vendored();
  // gdd/object.json's allOf carries the draft 2020-12 meta-schema $ref; a
  // GDD schema object therefore validates through it.
  const auto ok = set.validate(parse(R"({"type":"string","gddType":"single-line"})"),
                               "https://ograf.ebu.io/v1/specification/json-schemas/gdd/object.json");
  EXPECT_FALSE(ok.has_value()) << (ok ? ok->path + " " + ok->message : "");
  // Any other $ref that is not in the vendored set is a loud error.
  const auto bad = ograf::validateData(parse(R"({"a":1})"),
                                       parse(R"({"type":"object","properties":{"a":{"$ref":"https://example.com/x.json"}}})"),
                                       false);
  ASSERT_TRUE(bad.has_value());
  EXPECT_EQ(bad->message, std::string("unresolved $ref https://example.com/x.json"));
}

TEST(OgrafSchema, ValidManifestPasses) {
  const auto error = ograf::SchemaSet::vendored().validate(parse(kMinimalManifest), ograf::kManifestSchemaId);
  EXPECT_FALSE(error.has_value()) << (error ? error->path + " " + error->message : "");
}

TEST(OgrafSchema, EbuExampleShapedManifestPasses) {
  // The l3rd-name sample's shape: schema, stepCount, thumbnails, customActions.
  const auto error = ograf::SchemaSet::vendored().validate(parse(R"({
    "$schema": "https://ograf.ebu.io/v1/specification/json-schemas/graphics/schema.json",
    "id": "l3rd-name", "name": "Name", "version": "0", "main": "graphic.mjs",
    "supportsRealTime": true, "supportsNonRealTime": false, "stepCount": 1,
    "thumbnails": [{"file": "thumbnail.webp", "resolution": {"width": 640, "height": 360}}],
    "customActions": [{"id": "highlight", "name": "Highlight", "schema": null}],
    "actionDurations": [{"type": "playAction", "duration": 500}],
    "renderRequirements": [{"resolution": {"width": {"min": 1280}}, "frameRate": {"exact": 60}}],
    "schema": {"type": "object", "properties": {
      "name": {"type": "string", "gddType": "single-line", "default": "Jane"},
      "shade": {"type": "string", "gddType": "color-rrggbb", "pattern": "^#[0-9a-f]{6}$", "default": "#ff0000"}}}
  })"), ograf::kManifestSchemaId);
  EXPECT_FALSE(error.has_value()) << (error ? error->path + " " + error->message : "");
}

TEST(OgrafSchema, GddTypeRulesAreEnforced) {
  // gdd-types.json: a color-rrggbb field must carry its pattern.
  const auto error = ograf::SchemaSet::vendored().validate(
      parse(R"({"type":"string","gddType":"color-rrggbb"})"),
      "https://ograf.ebu.io/v1/specification/json-schemas/gdd/object.json");
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->path, std::string("/pattern"));
}

TEST(OgrafSchema, MissingMainFailsWithPath) {
  auto manifest = parse(kMinimalManifest).asObject();
  manifest.erase("main");
  const auto error = ograf::SchemaSet::vendored().validate(Json(manifest), ograf::kManifestSchemaId);
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->path, std::string("/main"));
  EXPECT_EQ(error->message, std::string("required"));
}

TEST(OgrafSchema, VendorFieldsAreIgnored) {
  auto manifest = parse(kMinimalManifest).asObject();
  manifest["v_anything"] = Json(Json::Object{{"x", Json(1)}});
  EXPECT_FALSE(ograf::SchemaSet::vendored().validate(Json(manifest), ograf::kManifestSchemaId).has_value());
  manifest["x_anything"] = Json(true);
  const auto error = ograf::SchemaSet::vendored().validate(Json(manifest), ograf::kManifestSchemaId);
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->path, std::string("/x_anything"));
  EXPECT_EQ(error->message, std::string("additional property"));
}

TEST(OgrafSchema, DataTypeMismatchNamesPath) {
  const auto error = ograf::validateData(parse(R"({"name": 3})"),
                                         parse(R"({"type":"object","properties":{"name":{"type":"string"}}})"),
                                         false);
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->path, std::string("/name"));
  EXPECT_EQ(error->message, std::string("expected string"));
}

TEST(OgrafSchema, NestedArrayPathUsesIndex) {
  const auto error = ograf::validateData(
      parse(R"({"items":[{"name":"a"},{"name":5}]})"),
      parse(R"({"type":"object","properties":{"items":{"type":"array","items":{"type":"object","properties":{"name":{"type":"string"}}}}}})"),
      false);
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->path, std::string("/items/1/name"));
}

TEST(OgrafSchema, PartialDataSkipsRequired) {
  const auto schema = parse(R"({"type":"object","required":["name"],"properties":{"name":{"type":"string"},"n":{"type":"integer"}}})");
  const auto full = ograf::validateData(parse(R"({"n": 2})"), schema, false);
  ASSERT_TRUE(full.has_value());
  EXPECT_EQ(full->path, std::string("/name"));
  EXPECT_EQ(full->message, std::string("required"));
  EXPECT_FALSE(ograf::validateData(parse(R"({"n": 2})"), schema, true).has_value());
  // Partial still checks the types of what is present.
  EXPECT_TRUE(ograf::validateData(parse(R"({"n": 2.5})"), schema, true).has_value());
}

TEST(OgrafSchema, UnsupportedDataKeywordIsAnError) {
  const auto error = ograf::validateData(parse(R"("a@b.c")"), parse(R"({"type":"string","format":"email"})"), false);
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->message, std::string("unsupported schema keyword format"));
  // `label` is an annotation the EBU samples put on data fields.
  EXPECT_FALSE(ograf::validateData(parse(R"("x")"), parse(R"({"type":"string","label":"Name"})"), false).has_value());
}

TEST(OgrafSchema, ConstraintKeywordsAreChecked) {
  const auto schema = parse(R"({"type":"object","properties":{
    "s":{"type":"string","minLength":2,"maxLength":3,"pattern":"^[a-z]+$"},
    "n":{"type":"number","minimum":0,"exclusiveMaximum":10},
    "e":{"enum":["a","b"]},
    "l":{"type":"array","maxItems":2,"uniqueItems":true}}})");
  EXPECT_FALSE(ograf::validateData(parse(R"({"s":"ab","n":0,"e":"a","l":[1,2]})"), schema, false).has_value());
  EXPECT_TRUE(ograf::validateData(parse(R"({"s":"a"})"), schema, false).has_value());
  EXPECT_TRUE(ograf::validateData(parse(R"({"s":"abcd"})"), schema, false).has_value());
  EXPECT_TRUE(ograf::validateData(parse(R"({"s":"AB"})"), schema, false).has_value());
  EXPECT_TRUE(ograf::validateData(parse(R"({"n":10})"), schema, false).has_value());
  EXPECT_TRUE(ograf::validateData(parse(R"({"n":-1})"), schema, false).has_value());
  EXPECT_TRUE(ograf::validateData(parse(R"({"e":"c"})"), schema, false).has_value());
  EXPECT_TRUE(ograf::validateData(parse(R"({"l":[1,1]})"), schema, false).has_value());
  EXPECT_TRUE(ograf::validateData(parse(R"({"l":[1,2,3]})"), schema, false).has_value());
}

TEST(OgrafSchema, InvalidPatternIsASchemaErrorNotAThrow) {
  const auto error = ograf::validateData(parse(R"("x")"), parse(R"({"type":"string","pattern":"(["})"), false);
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->message.rfind("invalid pattern", 0), 0u);
}
