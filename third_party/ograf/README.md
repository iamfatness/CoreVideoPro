# EBU OGraf v1 (vendored)

Source: https://github.com/ebu/ograf, `main` at `4e28f1eecec8b78e720128035bc95dfbe3808d67`.
Licence: MIT (`LICENSE`, copied verbatim).

Files, unchanged from the repo's `v1/specification/`:

| Here | Upstream |
|---|---|
| `v1/json-schemas/graphics/schema.json` | `v1/specification/json-schemas/graphics/schema.json` |
| `v1/json-schemas/gdd/*.json`, `gdd/README.md` | `v1/specification/json-schemas/gdd/` |
| `v1/json-schemas/lib/action.json`, `lib/constraints/*.json` | `v1/specification/json-schemas/lib/` |
| `v1/open-api/server-api.yaml` | `v1/specification/open-api/server-api.yaml` (Server API 1.0.0) |

The core embeds the JSON schemas at configure time (`native/src/ograf/OgrafSchema.cpp`). To update,
copy the files from a newer commit, change the commit above, and run the `OgrafSchema.*` tests.
