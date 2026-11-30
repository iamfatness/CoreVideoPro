#include "rpc/Json.h"
#include <gtest/gtest.h>
#include <type_traits>
#include <utility>

using corevideo::rpc::Json;
TEST(ImmutableJsonCapture, CopiesLeaseTheSameTreeAndEditingACopyCannotChangeCapturedValues) {
  Json current = Json::Object{{"scene", "old"}, {"rows", Json::Array{Json::Object{{"name","Guest"}}}}};
  const auto capture = current;
  EXPECT_EQ(&current.asObject(), &capture.asObject());
  auto edited = current.asObject(); edited["scene"] = "new";
  current = std::move(edited);
  EXPECT_EQ(capture.getString("scene"), "old"); EXPECT_EQ(current.getString("scene"), "new");
  EXPECT_EQ(&current.get("rows")->asArray(), &capture.get("rows")->asArray());
}
TEST(ImmutableJsonCapture, MoveLeavesAValidNullInsteadOfADanglingContainer) {
  Json first = Json::Object{{"value", "payload"}};
  Json second(std::move(first)); EXPECT_TRUE(first.isNull());
  EXPECT_EQ(second.getString("value"), "payload");
  first = std::move(second); EXPECT_TRUE(second.isNull());
  EXPECT_EQ(first.getString("value"), "payload");
}
// Graphics operate P2 Task 12: string escaping copies runs of plain bytes in
// bulk (thumbnail pixels are long base64 strings). Every byte value must still
// escape exactly as the per-character writer did.
TEST(ImmutableJsonCapture, StringEscapingIsUnchangedForEveryByteValue) {
  const auto reference = [](const std::string& value) {
    std::string out = "\"";
    constexpr char hex[] = "0123456789abcdef";
    for (char ch : value) {
      switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
          if (static_cast<unsigned char>(ch) < 0x20) { out += "\\u00"; out += hex[(ch >> 4) & 0xf]; out += hex[ch & 0xf]; }
          else out += ch;
      }
    }
    return out + "\"";
  };
  std::string every;
  for (int i = 0; i < 256; ++i) { every += static_cast<char>(i); every += "plain run "; }
  EXPECT_EQ(reference(every), Json(every).stringify());
  EXPECT_EQ("\"\"", Json(std::string()).stringify());
  EXPECT_EQ("\"abc\"", Json("abc").stringify());
  EXPECT_EQ("\"\\\"\"", Json("\"").stringify());
  EXPECT_EQ("{\"a\\nb\":\"x\\u0001\"}",Json(Json::Object{{"a\nb", "x\x01"}}).stringify());
}

// A temporary's container comes back by value, so a range-for over
// f().asArray() owns what it iterates on every compiler (C++20 destroys the
// range-init temporary before the loop body; a borrowed reference dangled and
// segfaulted the GCC/glibc stub build, GraphicsInstanceThumbnails.EvictionReleasesTheBudget).
static_assert(std::is_same_v<decltype(std::declval<Json>().asArray()), Json::Array>);
static_assert(std::is_same_v<decltype(std::declval<const Json>().asArray()), Json::Array>);
static_assert(std::is_same_v<decltype(std::declval<Json>().asObject()), Json::Object>);
static_assert(std::is_same_v<decltype(std::declval<const Json&>().asArray()), const Json::Array&>);
static_assert(std::is_same_v<decltype(std::declval<const Json&>().asObject()), const Json::Object&>);
TEST(ImmutableJsonCapture, RangeForOverATemporaryOwnsItsContainer) {
  const auto make = [] {
    Json::Array rows;
    for (int i = 0; i < 16; ++i) rows.emplace_back(Json::Object{{"state", "ready"}, {"n", i}});
    return Json(std::move(rows));
  };
  int seen = 0;
  for (const auto& row : make().asArray()) {
    EXPECT_EQ("ready", row.getString("state"));
    EXPECT_EQ(double(seen++), row.getNumber("n"));
  }
  EXPECT_EQ(16, seen);
  size_t keys = 0;
  for (const auto& [key, value] : Json(Json::Object{{"a", 1}, {"b", 2}}).asObject()) keys += key.size() + size_t(value.asNumber());
  EXPECT_EQ(5u, keys);
  const Json lvalue = make();
  EXPECT_EQ(&lvalue.asArray(), &lvalue.asArray()) << "an lvalue still borrows, copying nothing";
}
