#include "ograf/OgrafSchema.h"

#include "OgrafSchemaFiles.generated.h"

#include <cmath>
#include <memory>
#include <regex>
#include <set>
#include <unordered_map>

namespace corevideo::ograf {
namespace {

using rpc::Json;

// Assertions and applicators the validator checks, plus annotations it reads
// past (they assert nothing). The GDD annotations are OGraf's own.
const std::set<std::string, std::less<>>& supportedKeywords() {
  static const std::set<std::string, std::less<>> keywords = {
      "$schema", "$id", "$ref", "type", "properties", "required", "items", "enum", "const",
      "minimum", "maximum", "exclusiveMinimum", "exclusiveMaximum", "minLength", "maxLength",
      "minItems", "maxItems", "uniqueItems", "pattern", "oneOf", "anyOf", "allOf",
      "patternProperties", "additionalProperties", "propertyNames", "if", "then", "else",
      // annotations (2020-12 meta-data vocabulary, plus `label`, which OGraf's
      // samples use for a field's UI label)
      "default", "description", "title", "example", "examples", "$comment", "deprecated", "readOnly",
      "writeOnly", "label",
      // GDD annotations
      "gddType", "gddOptions", "hidden", "order"};
  return keywords;
}

constexpr int kMaxDepth = 64;

std::string escapePointer(const std::string& key) {
  std::string out;
  for (const char c : key) {
    if (c == '~') out += "~0";
    else if (c == '/') out += "~1";
    else out += c;
  }
  return out;
}

size_t codePoints(const std::string& text) {
  size_t count = 0;
  for (const unsigned char c : text) {
    if ((c & 0xC0) != 0x80) ++count;
  }
  return count;
}

bool sameValue(const Json& a, const Json& b) {
  if (a.isNumber() && b.isNumber()) return a.asNumber() == b.asNumber();
  return a.stringify() == b.stringify();
}

bool isInteger(const Json& value) {
  if (!value.isNumber()) return false;
  const double n = value.asNumber();
  return std::isfinite(n) && std::floor(n) == n;
}

bool matchesType(const Json& value, const std::string& type) {
  if (type == "null") return value.isNull();
  if (type == "boolean") return value.isBool();
  if (type == "object") return value.isObject();
  if (type == "array") return value.isArray();
  if (type == "string") return value.isString();
  if (type == "number") return value.isNumber();
  if (type == "integer") return isInteger(value);
  return false;
}

// Compiled patterns, per thread (validation runs on the RPC and supervisor threads).
std::shared_ptr<const std::regex> compiledPattern(const std::string& pattern) {
  thread_local std::unordered_map<std::string, std::shared_ptr<const std::regex>> cache;
  if (const auto it = cache.find(pattern); it != cache.end()) return it->second;
  std::shared_ptr<const std::regex> compiled;
  try {
    compiled = std::make_shared<const std::regex>(pattern, std::regex::ECMAScript);
  } catch (const std::regex_error&) {
    compiled = nullptr;
  }
  if (cache.size() > 256) cache.clear();
  cache.emplace(pattern, compiled);
  return compiled;
}

struct Context {
  const SchemaSet* set = nullptr;
  bool partial = false;
};

std::optional<SchemaError> check(const Json& value, const Json& schema, const std::string& path,
                                 const Context& context, int depth);

// anyOf / oneOf report the most specific branch failure (the longest path).
void keepDeepest(std::optional<SchemaError>& best, std::optional<SchemaError> candidate) {
  if (!candidate) return;
  if (!best || candidate->path.size() > best->path.size()) best = std::move(candidate);
}

std::optional<SchemaError> patternSearch(const std::string& pattern, const std::string& text,
                                         const std::string& path, bool& matched) {
  const auto regex = compiledPattern(pattern);
  if (!regex) return SchemaError{path, "invalid pattern " + pattern};
  try {
    matched = std::regex_search(text, *regex);
  } catch (const std::regex_error&) {
    return SchemaError{path, "invalid pattern " + pattern};
  }
  return std::nullopt;
}

std::optional<SchemaError> checkObject(const Json& value, const Json::Object& schema, const std::string& path,
                                       const Context& context, int depth) {
  if (!value.isObject()) return std::nullopt;
  const auto& object = value.asObject();
  const Json* properties = nullptr;
  const Json* patternProperties = nullptr;
  if (const auto it = schema.find("properties"); it != schema.end() && it->second.isObject()) properties = &it->second;
  if (const auto it = schema.find("patternProperties"); it != schema.end() && it->second.isObject())
    patternProperties = &it->second;

  if (!context.partial) {
    if (const auto it = schema.find("required"); it != schema.end() && it->second.isArray()) {
      for (const auto& name : it->second.asArray()) {
        if (name.isString() && !object.contains(name.asString()))
          return SchemaError{path + "/" + escapePointer(name.asString()), "required"};
      }
    }
  }
  const auto additional = schema.find("additionalProperties");
  const auto propertyNames = schema.find("propertyNames");
  for (const auto& [key, member] : object) {
    const std::string memberPath = path + "/" + escapePointer(key);
    if (propertyNames != schema.end()) {
      if (auto error = check(Json(key), propertyNames->second, memberPath, context, depth + 1)) {
        error->path = memberPath;
        return error;
      }
    }
    bool evaluated = false;
    if (properties) {
      if (const Json* sub = properties->get(key)) {
        evaluated = true;
        if (auto error = check(member, *sub, memberPath, context, depth + 1)) return error;
      }
    }
    if (patternProperties) {
      for (const auto& [pattern, sub] : patternProperties->asObject()) {
        bool matched = false;
        if (auto error = patternSearch(pattern, key, memberPath, matched)) return error;
        if (!matched) continue;
        evaluated = true;
        if (auto error = check(member, sub, memberPath, context, depth + 1)) return error;
      }
    }
    if (!evaluated && additional != schema.end()) {
      if (additional->second.isBool() && !additional->second.asBool())
        return SchemaError{memberPath, "additional property"};
      if (auto error = check(member, additional->second, memberPath, context, depth + 1)) return error;
    }
  }
  return std::nullopt;
}

std::optional<SchemaError> check(const Json& value, const Json& schema, const std::string& path,
                                 const Context& context, int depth) {
  if (depth > kMaxDepth) return SchemaError{path, "schema nesting too deep"};
  if (schema.isBool()) {
    if (schema.asBool()) return std::nullopt;
    return SchemaError{path, "not allowed"};
  }
  if (!schema.isObject()) return SchemaError{path, "invalid schema"};
  const auto& s = schema.asObject();
  const auto has = [&](const char* key) -> const Json* {
    const auto it = s.find(key);
    return it == s.end() ? nullptr : &it->second;
  };

  if (const Json* ref = has("$ref"); ref && ref->isString()) {
    const std::string& uri = ref->asString();
    if (uri != kMetaSchemaId) {
      const Json* target = context.set ? context.set->find(uri) : nullptr;
      if (!target) return SchemaError{path, "unresolved $ref " + uri};
      if (auto error = check(value, *target, path, context, depth + 1)) return error;
    }
  }

  if (const Json* type = has("type")) {
    bool ok = false;
    std::string expected;
    if (type->isString()) {
      ok = matchesType(value, type->asString());
      expected = type->asString();
    } else if (type->isArray()) {
      for (const auto& t : type->asArray()) {
        if (!t.isString()) continue;
        ok = ok || matchesType(value, t.asString());
        expected += (expected.empty() ? "" : " or ") + t.asString();
      }
    }
    if (!ok) return SchemaError{path, "expected " + expected};
  }
  if (const Json* constant = has("const"); constant && !sameValue(value, *constant))
    return SchemaError{path, "expected " + constant->stringify()};
  if (const Json* values = has("enum"); values && values->isArray()) {
    bool found = false;
    for (const auto& candidate : values->asArray()) found = found || sameValue(value, candidate);
    if (!found) return SchemaError{path, "not one of " + values->stringify()};
  }

  if (value.isNumber()) {
    const double n = value.asNumber();
    if (const Json* bound = has("minimum"); bound && bound->isNumber() && n < bound->asNumber())
      return SchemaError{path, "below minimum " + bound->stringify()};
    if (const Json* bound = has("maximum"); bound && bound->isNumber() && n > bound->asNumber())
      return SchemaError{path, "above maximum " + bound->stringify()};
    if (const Json* bound = has("exclusiveMinimum"); bound && bound->isNumber() && n <= bound->asNumber())
      return SchemaError{path, "not above " + bound->stringify()};
    if (const Json* bound = has("exclusiveMaximum"); bound && bound->isNumber() && n >= bound->asNumber())
      return SchemaError{path, "not below " + bound->stringify()};
  }
  if (value.isString()) {
    const size_t length = codePoints(value.asString());
    if (const Json* bound = has("minLength"); bound && bound->isNumber() && length < bound->asNumber())
      return SchemaError{path, "shorter than " + bound->stringify()};
    if (const Json* bound = has("maxLength"); bound && bound->isNumber() && length > bound->asNumber())
      return SchemaError{path, "longer than " + bound->stringify()};
    if (const Json* pattern = has("pattern"); pattern && pattern->isString()) {
      bool matched = false;
      if (auto error = patternSearch(pattern->asString(), value.asString(), path, matched)) return error;
      if (!matched) return SchemaError{path, "does not match " + pattern->asString()};
    }
  }
  if (value.isArray()) {
    const auto& items = value.asArray();
    if (const Json* bound = has("minItems"); bound && bound->isNumber() && items.size() < bound->asNumber())
      return SchemaError{path, "fewer than " + bound->stringify() + " items"};
    if (const Json* bound = has("maxItems"); bound && bound->isNumber() && items.size() > bound->asNumber())
      return SchemaError{path, "more than " + bound->stringify() + " items"};
    if (const Json* unique = has("uniqueItems"); unique && unique->asBool()) {
      for (size_t i = 0; i < items.size(); ++i)
        for (size_t j = i + 1; j < items.size(); ++j)
          if (sameValue(items[i], items[j]))
            return SchemaError{path + "/" + std::to_string(j), "duplicate item"};
    }
    if (const Json* itemSchema = has("items")) {
      for (size_t i = 0; i < items.size(); ++i) {
        if (auto error = check(items[i], *itemSchema, path + "/" + std::to_string(i), context, depth + 1))
          return error;
      }
    }
  }
  if (auto error = checkObject(value, s, path, context, depth)) return error;

  if (const Json* all = has("allOf"); all && all->isArray()) {
    for (const auto& sub : all->asArray())
      if (auto error = check(value, sub, path, context, depth + 1)) return error;
  }
  if (const Json* any = has("anyOf"); any && any->isArray()) {
    std::optional<SchemaError> best;
    bool passed = false;
    for (const auto& sub : any->asArray()) {
      auto error = check(value, sub, path, context, depth + 1);
      if (!error) { passed = true; break; }
      keepDeepest(best, std::move(error));
    }
    if (!passed) return best ? best : SchemaError{path, "matches no anyOf branch"};
  }
  if (const Json* one = has("oneOf"); one && one->isArray()) {
    std::optional<SchemaError> best;
    int passes = 0;
    for (const auto& sub : one->asArray()) {
      auto error = check(value, sub, path, context, depth + 1);
      if (!error) ++passes;
      else keepDeepest(best, std::move(error));
    }
    if (passes == 0) return best ? best : SchemaError{path, "matches no oneOf branch"};
    if (passes > 1) return SchemaError{path, "matches more than one oneOf branch"};
  }
  if (const Json* condition = has("if")) {
    const bool holds = !check(value, *condition, path, context, depth + 1).has_value();
    if (const Json* branch = has(holds ? "then" : "else")) {
      if (auto error = check(value, *branch, path, context, depth + 1)) return error;
    }
  }
  return std::nullopt;
}

std::optional<std::string> walkKeywords(const Json& schema, int depth) {
  if (depth > kMaxDepth || !schema.isObject()) return std::nullopt;
  const auto& keywords = supportedKeywords();
  for (const auto& [key, sub] : schema.asObject()) {
    if (key.starts_with("v_")) continue;
    if (!keywords.contains(key)) return key;
    if (key == "properties" || key == "patternProperties") {
      if (!sub.isObject()) continue;
      for (const auto& [name, member] : sub.asObject()) {
        (void)name;
        if (auto found = walkKeywords(member, depth + 1)) return found;
      }
    } else if (key == "allOf" || key == "anyOf" || key == "oneOf") {
      if (!sub.isArray()) continue;
      for (const auto& member : sub.asArray())
        if (auto found = walkKeywords(member, depth + 1)) return found;
    } else if (key == "items" || key == "additionalProperties" || key == "propertyNames" || key == "if" ||
               key == "then" || key == "else") {
      if (auto found = walkKeywords(sub, depth + 1)) return found;
    }
  }
  return std::nullopt;
}

}  // namespace

SchemaSet::SchemaSet(std::map<std::string, rpc::Json, std::less<>> documents) : documents_(std::move(documents)) {}

const SchemaSet& SchemaSet::vendored() {
  static const SchemaSet set = [] {
    std::map<std::string, rpc::Json, std::less<>> documents;
    for (const auto& file : generated_schema::kOgrafSchemaFiles) {
      const std::string text(reinterpret_cast<const char*>(file.data), static_cast<size_t>(file.size));
      auto parsed = rpc::Json::parse(text);
      if (!parsed || !parsed->isObject()) continue;
      const std::string id = parsed->getString("$id");
      if (!id.empty()) documents.emplace(id, std::move(*parsed));
    }
    return SchemaSet(std::move(documents));
  }();
  return set;
}

const rpc::Json* SchemaSet::find(std::string_view schemaId) const {
  const auto it = documents_.find(schemaId);
  return it == documents_.end() ? nullptr : &it->second;
}

std::optional<SchemaError> SchemaSet::validate(const rpc::Json& value, std::string_view schemaId) const {
  const rpc::Json* schema = find(schemaId);
  if (!schema) return SchemaError{"", "unresolved $ref " + std::string(schemaId)};
  Context context{this, false};
  return check(value, *schema, "", context, 0);
}

std::optional<SchemaError> validateData(const rpc::Json& data, const rpc::Json& gddSchema, bool partial) {
  if (auto keyword = firstUnsupportedKeyword(gddSchema)) return SchemaError{"", "unsupported schema keyword " + *keyword};
  Context context{&SchemaSet::vendored(), partial};
  return check(data, gddSchema, "", context, 0);
}

std::optional<std::string> firstUnsupportedKeyword(const rpc::Json& schema) { return walkKeywords(schema, 0); }

}  // namespace corevideo::ograf
