#pragma once

// OGraf lane 2 Task 1: the vendored OGraf v1 JSON Schemas (third_party/ograf,
// embedded at configure time) and a JSON Schema 2020-12 validator over the core's
// rpc::Json, limited to the keywords those schemas and graphic data schemas use.
//
// Two uses:
//   - a package manifest against the pinned graphics schema (kManifestSchemaId);
//   - load/update data against a graphic's own GDD `schema`. A keyword the
//     validator does not check is a loud error naming it, never silently skipped.

#include "rpc/Json.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace corevideo::ograf {

struct SchemaError {
  std::string path;     // JSON pointer into the validated value, "/items/0/name"; "" = the root
  std::string message;  // "required", "additional property", "expected string", ...
};

inline constexpr std::string_view kManifestSchemaId =
    "https://ograf.ebu.io/v1/specification/json-schemas/graphics/schema.json";
// gdd/object.json refers to the draft 2020-12 meta-schema. It is the only $ref
// outside the vendored set that is accepted, and it validates anything.
inline constexpr std::string_view kMetaSchemaId = "https://json-schema.org/draft/2020-12/schema";

class SchemaSet {
 public:
  // The vendored files, by their $id. Built once; never throws.
  static const SchemaSet& vendored();

  explicit SchemaSet(std::map<std::string, rpc::Json, std::less<>> documents);

  // Validates `value` against the schema with `$id`, resolving $ref across the set.
  [[nodiscard]] std::optional<SchemaError> validate(const rpc::Json& value, std::string_view schemaId) const;
  [[nodiscard]] const rpc::Json* find(std::string_view schemaId) const;
  [[nodiscard]] const std::map<std::string, rpc::Json, std::less<>>& documents() const { return documents_; }

 private:
  std::map<std::string, rpc::Json, std::less<>> documents_;
};

// A graphic's own GDD `schema` (load/update data). `partial` skips `required`
// (updateAction sends partial data). An unsupported keyword is the error
// "unsupported schema keyword <k>"; $refs resolve against the vendored set.
[[nodiscard]] std::optional<SchemaError> validateData(const rpc::Json& data, const rpc::Json& gddSchema, bool partial);

// The first keyword in `schema` (walking every subschema) that the validator
// does not support, or nullopt. `v_` vendor keys are ignored.
[[nodiscard]] std::optional<std::string> firstUnsupportedKeyword(const rpc::Json& schema);

}  // namespace corevideo::ograf
