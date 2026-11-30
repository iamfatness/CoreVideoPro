# Graphics Operate P5: Show graphics export and import (.cvpgraphics) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Manage gets **Export…** and **Import…**. Export writes `<show name>.cvpgraphics`: one zip with a manifest of hashes, the show graphics subset, the templates and images it needs, and references to the built-in packs and fonts it uses. The default is the whole show, or the operator can pick rows. Import opens a review screen:
- every item is marked New, Same name or Same content, and set to Add, Replace or Skip;
- the palette is offered as Replace or Keep current;
- scene ties and layout scenes are matched by scene name, and unmatched ones are mapped or dropped;
- a timestamped backup is written first;
- nothing on Program changes.

`graphics.show.export` and `graphics.show.import` (dry run, then apply) let a script provision a cloud instance.

**Architecture:**
- **Shell only.** There is no native change. The core already validates every template install, and Program state never passes through the graphics document.
- **Pure stages:**
  1. `GraphicsShowExport.Select` turns the document into an export plan: what goes in, what is stripped, which fonts are left out.
  2. `GraphicsShowPackageWriter` writes the zip.
  3. `GraphicsShowPackageReader` is the one bounded parser of untrusted bytes.
  4. `GraphicsShowImportPlanner.Plan` diffs the package against the target show and applies the choices. It returns either a complete new document or blocking reasons.
  5. `GraphicsShowFileService` runs the side effects in a fixed order: re-verify, back up, stage assets, one save, then install designs and refresh the Preview palette.
- **The control API and the UI call the same service.**
- **Program neutrality comes from existing paths, not from new code.** Import only saves the document. P1's rule (Program changes only on Update) makes a replaced on-air row amber. The palette ruling sends a palette change to Preview at once and to Program only on Update on air. P3's arming creates hidden instances only.

**Tech Stack:** C# / .NET 9 (`System.IO.Compression`, `System.Text.Json`, `SHA256`), WinUI 3, xUnit (MediaCore.Tests, Control.Tests, WinUI.Tests), the WinUI probes (`scripts/test-studio-layout.ps1`), and the contract generator (`npm run contract:generate|check`).

**Spec:** `docs/superpowers/specs/2026-11-28-graphics-operate-design.md`, sections 2 (anti-goals), 3, 4 ("Show graphics file format"), 6.5, 6.6 (row menu "Export…"), 7 P5 and 8. Execution: `docs/superpowers/plans/2026-11-28-graphics-operate-execution.md`, slices 5.1 (Tasks 1–4) and 5.2 (Tasks 5–8), lane E.

**Depends on:**
- P1–P3 Task 6 on `feat/graphics-operate`. Consumed names:
  - `GraphicsSceneTies`/`GraphicsSceneTie` (P3 Task 5) and `StudioViewModel.GraphicsTieSceneNames` (id → live name);
  - `GraphicsPlayoutService.ArmTiedRowsAsync`, `RowDirtyOnAir`, `RowDesignChangedOnAir`, `RefreshPaletteAsync`, `ConfigureSlotsAsync`;
  - `GraphicsDesignService.EnsureInstalledForPlaylistAsync`;
  - `GraphicsWorkspaceLibrary.EffectivePalette`;
  - `GraphicsDocumentStore` (schema 3);
  - `GraphicsPackageReader.NoReparse`.
- **Not on P3 Tasks 7–9 or P4.** P5 only reads the persisted tie model. P4's Tile names settings travel through the extension point in Task 1.
- **Pre-flight** (record the output in the Task 1 report):
  `git log --oneline -1; grep -n "SceneTies\|SlotSettings\|Palette" native-shell/CoreVideoPro.MediaCore/Services/GraphicsDocumentStore.cs | head; grep -n "TileNames" native-shell/CoreVideoPro.MediaCore/Models/GraphicsPlaylist.cs | head -3; grep -n "Actions.length" contracts/control-manifest.test.mjs`.
  If P4 has added Tile names fields to `GraphicsPlaylistRow`, note them; Task 1's extension point is where they get any stripping.

## Global Constraints

- **No native change.** P5 is shell-only (MediaCore, Control, WinUI). If a worker believes the core must change, stop and report. Rules if one is ever approved: `npm run build:native-dev` (Release), core exe under 5 MB, and the memory-kill rule: never wait for a go after a memory-killed build; clean up the orphans and retry, at most 3 times, with pauses.
- **File format (exact):**
  - Extension `.cvpgraphics`. Manifest `format: "cvpgraphics"`, `formatVersion: 1`.
  - Zip entries:
    - `manifest.json` (at most 1 MiB);
    - `show.json` (at most 2 MiB, the `GraphicsDocumentStore.ByteLimit`);
    - `templates/<templateId>-v<version>.json` (at most 256 KiB each);
    - `assets/<64 lowercase hex>.png|.jpg|.jpeg` (at most 16 MiB each; the real extension is kept, `GraphicsShowPackageFormat.AssetExtensions`).
  - Nothing else; no directory entries.
  - Archive at most 64 MiB compressed and 256 MiB expanded, at most 512 entries and at most 256 assets.
  - An entry whose declared size is over 64 KiB and over 200 times its compressed size is refused.
  - Bytes are counted while reading; a header size is never trusted.
  - The older single-template `.cvgraphics` package (`GraphicsPackageWriter`/`GraphicsPackageReader`) is a different format and stays unchanged.
- **Never in a package:**
  - feed bearer tokens and `CredentialReference` (forced to null);
  - `Enabled` on feeds (forced to false);
  - `ImagePath` (an operator's local file path; forced to null);
  - row thumbnails (the core renders them);
  - the seven built-in packs and the curated built-ins (referenced by template id, version and pack id/version, never copied);
  - font files (format 1 carries none; see ruling 3);
  - saved cues, the Studio lower-third assignment, `StylePresets`, `TemplateStyles`, `Brand`, `SourceOverrides`, automation rules, social review state.
- **Spec subset in a package:**
  - rows, with their slot, stack, hotkey and scene ties;
  - shot layouts;
  - palette and slot settings;
  - designs and pinned templates referenced by rows, with their assets;
  - the datasets, feeds and Sources columns that rows reference (data bindings);
  - a scene table `{sceneId, sceneName}` for every scene a tie or layout names.
- **Untrusted input:**
  - only `GraphicsShowPackageReader` opens a `.cvpgraphics`;
  - JSON `MaxDepth = 32`, and duplicate keys are refused;
  - unknown JSON members in `show.json` are refused (`JsonUnmappedMemberHandling.Disallow`);
  - every entry must be declared in the manifest with its SHA-256 and byte count, and every declared entry must be present;
  - one mismatch refuses the whole file;
  - no path from the archive is ever used as a filesystem path: assets land content-addressed by their verified hash, through `NoReparse`, under the session asset root.
- **Integrity wording is honest.** Hashes detect damage and partial edits. They do not prove who made the file. Docs and UI never say "signed" or "verified author".
- **Program never changes on import.**
  - Import writes the graphics document, stages assets, installs design templates (library only, no instance), and arms tied rows (hidden instances, P3).
  - It never sends `graphics.instance.trigger`, never sends an instance update with `target:"program"`, and never sends `graphics.palette.updateOnAir`.
  - A replaced on-air row shows amber Update (P1). A replaced palette reaches Program only on Update on air (2026-11-27 ruling).
- **Backup before apply.** The current show graphics go to `<graphics folder>/backups/before-import-<yyyyMMdd-HHmmss>.cvpgraphics` (whole show, written by the same writer). The raw document is also copied, as `<document name>.import-<yyyyMMdd-HHmmss>.bak` beside it. If either write fails, the import is refused and nothing else happens.
- **"Graphics folder"** is `Path.GetDirectoryName(GraphicsDocumentStore.DocumentPath)`, so probes and tests that set `COREVIDEO_GRAPHICS_DOCUMENT_PATH` and `COREVIDEO_GRAPHICS_ASSET_ROOT` never touch `%LOCALAPPDATA%`. No test, probe or tool reads or writes the owner's real settings or graphics data.
- **API ids never renamed.** New control ids: `graphics.show.export` and `graphics.show.import`. Rows in `contracts/control.platforms.json`: `{"id":"graphics.show.export","mac":"blocked","blockedOn":"GFX"}` and the same for import.
- **Mac:** out of scope (spec 2, non-goals). The Mac shell sees a consistent contract: both ids are listed as blocked on GFX, and nothing in `mac-shell/` changes.
- **Words (UI and API text, exact):**
  - buttons "Export…", "Import…"; titles "Export show graphics", "Import show graphics";
  - "Show name", "Whole show", "Choose graphics", "Fonts not included", "Export without these fonts";
  - statuses "New", "Same name", "Same content"; choices "Add", "Replace", "Skip", "Keep current"; "Drop tie";
  - section headers "Templates", "Graphics", "Shot layouts", "Palette", "Slot settings", "Scenes", "Notes", "Can't import".
  - The rest is in `GraphicsShowFileWords` (Task 1).
- **Honest UI:** a refused item shows its reason in place. A disabled Import button carries its reason. The success line names the backup file. No progress is invented: a busy state shows "Importing…" until the service returns.
- **Local gate (every task runs the rows it touches; Task 8 runs all):**
  - `dotnet test` on MediaCore.Tests, Control.Tests and WinUI.Tests (WinUI flags `-p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true`) → 0 failed;
  - `npm run contract:check` → clean (revert EOL-only diffs);
  - `npm run test:scripts` → pass;
  - `npm test && npm run lint && npm run build` in `companion-module-corevideopro` → pass;
  - `npm test -w show-engine` → pass;
  - the Release WinUI build, then `scripts/test-studio-layout.ps1` → every check PASS.
- **Anti-goals (spec 2):** no Program change; one path per graphic; no shell layout stutter (the dialogs are modal and the rail is untouched); no tolerance change.

## Rulings made by this plan (the owner can overturn)

1. **Rows match by name, not id** (case-insensitive, trimmed). Starter ids such as `title` and `logo` exist on every PC, so id matching would mark unrelated rows as the same row. "Same content" means the rows are equal after canonical JSON, ignoring `id`, once design and dependency references are remapped.
   - Add renames on a name clash: "Name (2)", "Name (3)" and so on. Add also mints `<id>-2`… on an id clash.
   - Replace keeps the target row's id, so layouts and hotkeys that point at it stay valid.

   *Cost if wrong:* a re-key of the matcher.
2. **Dependencies follow the rows that need them.** These are designs, pinned templates, datasets, feeds and Sources columns.
   - A dependency is matched by id. Equal content is reused. Different content is added as a renamed copy, with references rewritten. A dependency is never replaced, because other target rows may use it.
   - Designs are the exception: they appear as items under "Templates" with Add/Replace/Skip (spec 6.5). Skip is allowed only when the target already has the same content or no chosen row needs the design; otherwise the plan is blocked with "{Row} needs the template {Design}."

   *Cost if wrong:* duplicate datasets after a merge import.
3. **Fonts in format 1 are references only.** The app has no user-font feature. Graphics text uses pack fonts or system fonts, and system font files are not ours to copy.
   - Export lists each literal `font` family found in the exported design and pinned template definitions (token fonts are skipped):
     - `pack`: the family appears in a catalog built-in pack template; recorded with the pack id and version;
     - `windows`: in `GraphicsShowFonts.WindowsStock`;
     - otherwise `left-out`.
   - A `left-out` family needs "Export without these fonts" (UI) or `withoutFonts:true` (API).
   - Copying user font files with their licence becomes format 2 when such a feature exists.

   *Cost if wrong:* a format-2 follow-up.
4. **A missing pack refuses the items that need it, not the whole file.** The check is exact: the target catalog must hold the built-in `(templateId, templateVersion)`. The reason names the pack id and version. A newer `formatVersion`, a damaged file, or an unknown JSON member refuses the whole file. *Cost if wrong:* a one-line switch to whole-file refusal.
5. **Scene matching:**
   - Trimmed, case-insensitive, and the match must be unique. Two target scenes with the same name count as unmatched.
   - An unmatched scene defaults to "Drop tie". The plan lists it under "Scenes" with every row and layout that uses it.
   - Dropping a row's last tied scene makes the row untied (All scenes) with a note. A dropped layout scene becomes `SceneId ""` (no scene change) with a note.

   *Cost if wrong:* an operator who ignores the Scenes list re-imports to get the ties back (the backup and the file are both kept).
6. **Palette and slot settings default to Replace when the target show has no saved value** (`Document.Palette`/`SlotSettings` null: a clean profile, the cloud case), and to Keep current otherwise. *Cost if wrong:* one click.
7. **Replacing a design re-pins the target rows that used it** to the new version: the next version number, the same template id, the incoming definition. On-air rows turn amber through P1's `RowDesignChangedOnAir`; Program changes only on Update. *Cost if wrong:* an operator who wanted only new rows on the new look must re-pin old rows by hand.
8. **Hotkey clashes keep the target's key.** An incoming row or layout whose F-key or Shift+F-key is held by a target row or layout it does not replace loses the key, with the note "{Row}: F3 is used by {Other} here; no hotkey set." *Cost if wrong:* the operator reassigns one key.
9. **Picked-row export** carries those rows, their dependencies, the palette and the slot settings, but no shot layouts. **Whole-show export** carries every row and layout. *Cost if wrong:* layouts with partial rows would need a filter rule.
10. **Feed addresses are exported as-is.** They are configuration; only the DPAPI bearer is a credential. The export summary lists each included feed's host, so a key embedded in a URL is visible before writing. Imported feeds arrive disabled. A feed that had a credential gets the note "Authorize {Feed} on this PC." *Cost if wrong:* a URL-embedded key travels; the owner may want a per-feed "leave out address" option.
11. **There is no "show name" in the document today.** The export dialog asks for one (default "Show graphics"). It is stored in the manifest and used for the file name through `GraphicsShowFileNames.Safe`. *Cost if wrong:* none (additive).
12. **The service refuses a preview** when the package references built-in templates and the live catalog has none (core not running): "Start the media core so CoreVideo Pro can check the file's style packs." *Cost if wrong:* a scripted import must wait for the core.

## Review Focus

1. **Credentials never leave.** A show with a feed holding a stored bearer is exported. Neither the token, nor its `CredentialReference` GUID, nor an `ImagePath` appears anywhere in the package bytes (Task 1 and Task 2 tests).
2. **An import during a live show changes nothing on Program.** Replacing an on-air row, replacing its design, and replacing the palette send no trigger, no `target:"program"` update and no palette update on air. The row reports dirty on air (Task 5 test).
3. **Importing the same file twice is a no-op.** The second preview is all "Same content" and Skip, and the apply adds no row, design, dataset or asset (Task 4 and Task 5 tests).
4. **A show near its limits is refused before any write,** with an honest reason. This covers 64 rows, 32 designs, 16 template pins, 32 layouts and a full 256-file asset cache. The document is untouched and no backup is written (Task 4 and Task 5 tests).
5. **A file that changes between preview and apply** (a different SHA-256, or damage after a good preview) is refused whole and nothing is written (Task 5 test).

---

## Phase A: format, writer, reader, planner (slice 5.1)

### Task 1: Package model, export selection, credential stripping, font classification (sonnet)

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsShowPackage.cs`: format constants, manifest and content records.
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowExport.cs`: `Select`, `GraphicsShowFonts`, `GraphicsShowFileNames`, `GraphicsShowPackageHash`.
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowPackageRows.cs`: the per-kind row hooks, including the P4 extension point.
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowFileWords.cs`.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDocumentStore.cs`:
  - `public string DocumentPath => _path;`
  - `public static JsonSerializerOptions JsonOptions => Options;`
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsShowExportTests.cs`.

**Interfaces (Produces):**
- `public static class GraphicsShowPackageFormat`:
  - `Extension = ".cvpgraphics"`, `Format = "cvpgraphics"`, `Version = 1`;
  - `MaxArchiveBytes = 64L<<20`, `MaxExpandedBytes = 256L<<20`;
  - `MaxEntries = 512`, `MaxAssets = 256`;
  - `MaxManifestBytes = 1<<20`, `MaxShowBytes = GraphicsDocumentStore.ByteLimit`, `MaxTemplateBytes = 256*1024`, `MaxAssetBytes = 16<<20`;
  - `MaxRatio = 200`, `RatioFloorBytes = 64*1024`, `MaxShowNameLength = 80`;
  - `ManifestPath = "manifest.json"`, `ShowPath = "show.json"`;
  - `static string TemplatePath(string id, int version) => $"templates/{id}-v{version}.json"`.
- Records (all `sealed`, camelCase through `GraphicsDocumentStore.JsonOptions`):
  - `GraphicsShowManifest { string Format; int FormatVersion; string AppVersion; string ShowName; DateTimeOffset ExportedAt; IReadOnlyList<GraphicsShowManifestEntry> Entries; IReadOnlyList<GraphicsShowManifestItem> Items; IReadOnlyList<GraphicsShowSceneRef> Scenes; IReadOnlyList<GraphicsShowTemplateRef> BuiltInTemplates; IReadOnlyList<GraphicsShowFontRef> Fonts; }`
  - `GraphicsShowManifestEntry(string Path, string Sha256, long Bytes)`
  - `GraphicsShowManifestItem(string Key, string Kind, string Name, string ContentHash)`
    - `Kind` ∈ `row|layout|design|template|dataset|feed|sourceColumn|palette|slotSettings`.
    - `Key` = `"{kind}:{id}"`; `palette` and `slotSettings` use `"palette"` and `"slotSettings"`; a template uses `"template:{id}@{version}"`.
  - `GraphicsShowSceneRef(string SceneId, string SceneName)`
  - `GraphicsShowTemplateRef(string TemplateId, int TemplateVersion, string? PackId, string? PackVersion)` (`PackId` null = curated built-in)
  - `GraphicsShowFontRef(string Family, string Source, string? PackId, string? PackVersion)` (`Source` ∈ `pack|windows|left-out`)
  - `GraphicsShowPackageContent { IReadOnlyList<GraphicsPlaylistRow> Rows; IReadOnlyList<ShotLayout> ShotLayouts; GraphicsPalette? Palette; GraphicsSlotSettings? SlotSettings; IReadOnlyList<GraphicsShowPackageDesign> Designs; IReadOnlyList<GraphicsShowPackageTemplate> Templates; IReadOnlyList<GraphicsDataSource> DataSources; IReadOnlyList<GraphicsFeedDefinition> Feeds; IReadOnlyList<GraphicsSourceColumn> SourceColumns; }`
  - `GraphicsShowPackageDesign(string DesignId, string Name, string Family, string TemplateId, int TemplateVersion, string DefinitionPath, IReadOnlyList<GraphicsDesignAsset> Assets, DateTimeOffset UpdatedAt)`
  - `GraphicsShowPackageTemplate(string TemplateId, int TemplateVersion, string ManifestHash, string DefinitionPath)`
- `public sealed record GraphicsShowExportOptions(string ShowName, IReadOnlyCollection<string>? RowIds)` (null = whole show).
- `public sealed record GraphicsShowExportContext(IReadOnlyList<NativeGraphicsTemplate> Catalog, IReadOnlyList<NativeGraphicsPackStatus> Packs, IReadOnlyDictionary<string, string> LiveSceneNames, GraphicsPalette EffectivePalette, string AppVersion, DateTimeOffset Now)`
- `public sealed record GraphicsShowExportPlan(GraphicsShowManifest Manifest, GraphicsShowPackageContent Content, IReadOnlyList<GraphicsShowExportDefinition> Definitions, IReadOnlyList<GraphicsShowExportAsset> Assets, IReadOnlyList<string> Notes, string? Refusal)`
  - `Manifest.Entries` is empty here; the writer fills it.
- `public sealed record GraphicsShowExportDefinition(string Path, JsonElement Definition, string PackageRoot)`
- `public sealed record GraphicsShowExportAsset(string Path, string Sha256, string PackageRoot)`
- `public static GraphicsShowExportPlan GraphicsShowExport.Select(GraphicsShowDocument document, GraphicsShowExportOptions options, GraphicsShowExportContext context)`:
  - **Rows:** all rows (whole show) or the picked ids in playlist order. An unknown picked id → `Refusal = "That playlist row does not exist: {id}."`.
  - **Template resolution** for each row's `(TemplateId, TemplateVersion)` and `Image` reference, in this order:
    1. a `Document.Designs` entry with that template id and version → design;
    2. a `Document.Templates` pin → template;
    3. a catalog entry with `BuiltIn` → a `BuiltInTemplates` ref (`PackId`/`PackVersion` from `Pack.Id` and the matching `Packs[].Version`);
    4. a non-built-in catalog entry with a `Definition` → template, with its `PackageRoot`.
    - Nothing found → `Refusal = "{Row} uses a template this PC no longer has ({id} v{version}). Re-pin the row first."`.
  - **Assets:** each definition's `assets[]` `{file, sha256}` becomes an asset entry `assets/<sha>.<ext>`, deduplicated by hash.
  - **Data dependencies:**
    - `DataBinding.SourceId` brings that `DataSource`, plus the feed with the same id;
    - `SourceMappings` values bring those `SourceColumns`.
  - **Layouts and settings:** whole show → every layout; picked rows → none (ruling 9). Palette = `document.Palette ?? context.EffectivePalette`. Slot settings = `document.SlotSettings ?? new()`.
  - **Scenes:** every tie `SceneId` and layout `SceneId`, with the name from `LiveSceneNames`, else the tie's stored `SceneName`, else `""`.
  - **Rows pass through** `GraphicsShowPackageRows.ForExport`. Feeds become `with { CredentialReference = null, Enabled = false }`.
  - **Notes:**
    - `"{Feed}: the address {host} is included; its sign-in is not."` for every feed;
    - `"Authorize {Feed} on the other PC."` when it had a credential.
  - **Fonts:** `Fonts = GraphicsShowFonts.Classify(definitions, context.Catalog, context.Packs)`.
  - **Items:** one per included object; `ContentHash` from `GraphicsShowPackageHash.ItemHash`.
- `public static class GraphicsShowPackageRows`:
  - `GraphicsPlaylistRow ForExport(GraphicsPlaylistRow row)` → `row with { ImagePath = null }`.
  - `GraphicsPlaylistRow ForImport(GraphicsPlaylistRow row)` → `row with { ImagePath = null }`.
  - Each is a `switch (row.Kind)` with an explicit `case GraphicsPlaylistRow.TileNames:` that passes the row through, commented: `// P4 extension point: strip or remap Tile names row settings that name this PC's sources or scenes here.`
  - Rows serialize through `GraphicsDocumentStore.JsonOptions`, so additive row fields (P4) travel with no change here.
- `public static class GraphicsShowFonts`:
  - `IReadOnlySet<string> WindowsStock` = {"Segoe UI", "Segoe UI Semibold", "Segoe UI Light", "Segoe UI Black", "Arial", "Arial Black", "Calibri", "Cambria", "Consolas", "Courier New", "Georgia", "Tahoma", "Times New Roman", "Trebuchet MS", "Verdana", "Selawik"} (ordinal ignore case).
  - `IReadOnlyList<GraphicsShowFontRef> Classify(IEnumerable<JsonElement> definitions, IReadOnlyList<NativeGraphicsTemplate> catalog, IReadOnlyList<NativeGraphicsPackStatus> packs)`:
    - collect every string-valued property named `font` at any depth of the definitions;
    - a family found as a literal `font` in a catalog template with `Pack != null` → `pack` (that pack's id and version);
    - else in `WindowsStock` → `windows`;
    - else `left-out`;
    - distinct by family, ordered by family.
- `public static class GraphicsShowFileNames`:
  - `string Safe(string showName)`: invalid file-name and control chars → `-`; runs of `-` collapse; leading and trailing spaces and dots are trimmed; at most 80 chars; Windows device names (`CON`, `PRN`, `AUX`, `NUL`, `COM1`–`COM9`, `LPT1`–`LPT9`, any case, with or without an extension) get a `_` prefix; empty → `"Show graphics"`.
- `public static class GraphicsShowPackageHash`:
  - `string Sha256Hex(ReadOnlySpan<byte>)` (lowercase);
  - `byte[] Canonical(JsonElement)`: object keys sorted ordinally at every depth, no whitespace, `Utf8JsonWriter` defaults;
  - `string ItemHash(object record, params string[] ignoredTopLevelKeys)`: serialize with `JsonOptions`, drop the ignored keys, canonical, SHA-256.
  - Rows and layouts ignore `"id"`. Designs hash their definition with `"templateId"` and `"templateVersion"` ignored.
- `GraphicsShowFileWords` holds every string quoted in this plan's tasks, as `const string` or `static string F(...)` members. Names: `Exported`, `NeedsPack`, `Damaged`, `NewerFormat`, `UnknownSettings`, `Imported`, `BackupFailed`, `FileChanged`, `CoreNeeded`, `FontsLeftOut`, `NoHotkey`, `NeedsTemplate`, `TooMany`, `CacheFull`, `TieDropped`, `LayoutSceneDropped`, `AuthorizeFeed`, `WebPageSource`, and `NothingToImport = "Nothing to import"` (a package with no items).

- [ ] **Step 1: Write failing tests** (`GraphicsShowExportTests`; build documents in memory with `GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarters.All[0], state)` and a fake catalog like `GraphicsPlayoutServiceTests`):
  - `WholeShowCarriesEveryRowLayoutPaletteAndSlotSettings`.
  - `PickedRowsCarryTheirDesignAndAssetsButNoLayouts`: a row on a design with two assets → one `Designs` entry, two `Assets`, no layouts.
  - `BuiltInPackTemplatesAreReferencedNeverCopied`: a row on `news-signal-lower-third` v1 → `BuiltInTemplates == [{news-signal-lower-third, 1, news-signal, 1.0.0}]` and no `Definitions`.
  - `FeedCredentialAndEnabledAreStripped` (Review Focus 1): a feed with `CredentialReference = "0123456789abcdef0123456789abcdef"`, `Enabled = true` → the exported feed has null and false. The serialized `Content` contains neither the GUID nor `"credentialReference"`, and Notes contains `"Authorize Scores on the other PC."`.
  - `ImagePathIsNeverExported`.
  - `DataBindingBringsItsDatasetAndPushFeedPair`; `SourceMappingsBringTheirColumns`.
  - `SceneTableUsesLiveNamesThenStoredNames`.
  - `FontsAreClassifiedPackWindowsOrLeftOut`: `"Barlow Semi Condensed"` (in a pack template) → `pack`; `"Segoe UI"` → `windows`; `"Comic Neue"` → `left-out`; a `{"token":"brand.fontBody"}` value is not listed.
  - `MissingTemplateRefusesWithTheRowName`.
  - `SafeFileNames`: `"CON"` → `"_CON"`; `"a/b:c?"` → `"a-b-c"`; `"  ..  "` → `"Show graphics"`; an 200-char name → 80 chars.
  - `ItemHashIgnoresRowIdAndKeyOrder`: two rows equal except `id` and `Fields` insertion order → equal hashes.
  - `TileNamesRowsPassThroughTheExtensionPoint`.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter "FullyQualifiedName~GraphicsShowExportTests"` → FAIL (types missing).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus all of MediaCore.Tests (0 failed).
- [ ] **Step 5: Commit:** `git commit -m "Show graphics package model and export selection: subset, references, credential stripping, font classes (P5)"`

### Task 2: `.cvpgraphics` writer (sonnet)

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowPackageWriter.cs`.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPackageWriter.cs`: factor the asset-opening block (the `PackageRoot` path check plus the built-in logo resource fallback) into `internal static Stream? OpenAsset(string packageRoot, string file, string sha256)`, used by both writers. The `.cvgraphics` behaviour is unchanged; its existing tests must pass.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsShowPackageWriterTests.cs`.

**Interfaces:**
- Consumes: `GraphicsShowExportPlan` and the Task 1 constants.
- Produces: `public static Task<GraphicsShowManifest> GraphicsShowPackageWriter.WriteAsync(GraphicsShowExportPlan plan, string destination, bool overwrite, CancellationToken ct = default)`:
  - Refuses: a non-null `plan.Refusal`; a destination that is not absolute or does not end in `.cvpgraphics`; a missing parent directory; a reparse point (`NoReparse`); an existing file when `!overwrite` → `"A file already exists there; choose another name."`.
  - Writes `show.json`, then the definitions, then the assets (each re-hashed while copying; a mismatch → `"{file} changed while exporting. Nothing was written."`), then `manifest.json` last, with `Entries` for every other entry.
  - Writes to a temporary file in the destination folder, enforces the limits from Global Constraints, then moves it into place. A failure leaves an existing destination untouched and deletes the temporary file.
  - Returns the manifest written.

- [ ] **Step 1: Write failing tests:**
  - `WritesManifestLastWithEveryEntryHashed`: open the zip; the entry names equal `manifest.Entries` plus `manifest.json`; each SHA-256 and byte count matches.
  - `PackageBytesNeverContainTheCredentialOrImagePath` (Review Focus 1): export a show with a credentialed feed and an `ImagePath` of `C:\Users\someone\logo.png`. The raw bytes of every entry, decompressed, contain neither the GUID nor `someone`.
  - `AssetChangedDuringExportWritesNothing`.
  - `RefusesExistingFileWithoutOverwriteAndKeepsIt`.
  - `RefusesRelativePathAndWrongExtension`.
  - `OverLimitShowIsRefusedAndNoTempFileRemains`.
  - `CvgraphicsTemplateExportUnchanged`: existing tests in `GraphicsPackageWriter*` pass.
- [ ] **Step 2: Run them and see them fail:** `--filter "FullyQualifiedName~GraphicsShowPackageWriterTests"`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus all of MediaCore.Tests.
- [ ] **Step 5: Commit:** `"Show graphics writer: one zip, manifest of hashes written last, atomic replace (P5)"`

### Task 3: `.cvpgraphics` reader: bounded, verified, untrusted (opus)

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowPackageReader.cs`.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsShowPackageReaderTests.cs`. Hostile archives are built in the test with `ZipArchive`; zip bombs use a stored or deflated stream of zeros.

**Interfaces:**
- Consumes: the Task 1 records and limits, and `GraphicsDocumentStore.JsonOptions`.
- Produces:
  - `public sealed class GraphicsShowPackageException(string reason) : InvalidDataException(reason)`
  - `public sealed record GraphicsShowPackage(GraphicsShowManifest Manifest, GraphicsShowPackageContent Content, IReadOnlyDictionary<string, JsonElement> Definitions, IReadOnlyDictionary<string, string> AssetHashes, string PackageSha256)`
    - `Definitions` is keyed by entry path. `AssetHashes` maps path → sha256. The asset bytes stay in the file.
  - `public static Task<GraphicsShowPackage> GraphicsShowPackageReader.ReadAsync(string path, CancellationToken ct = default)`
  - `public static Task<int> GraphicsShowPackageReader.StageAssetsAsync(string path, string expectedPackageSha256, IReadOnlyCollection<string> assetPaths, string assetRoot, CancellationToken ct = default)`:
    - re-hashes the whole file and refuses `FileChanged` on a mismatch;
    - copies each asset to `<assetRoot>/assets/<sha>.<ext>` through a temporary file and `NoReparse`, verifying its hash;
    - an existing file with the same hash is kept; an existing file with a different hash → `"A graphics asset on this PC needs repair: {name}."`;
    - returns the number newly written.
- Read rules, in order. The first failure throws with the exact reason:
  1. Path: absolute, `.cvpgraphics` (ignoring case), `NoReparse`, at most `MaxArchiveBytes` → `"The file is larger than 64 MiB."`. Compute `PackageSha256` over the bytes read.
  2. Entries:
     - at most 512;
     - names follow the existing `GraphicsPackageReader` rules (no `\`, `:`, leading `/`, `.`/`..` segment, trailing space or dot, at most 200 chars);
     - no directory entries and no links or special files (external attributes as in `GraphicsPackageReader`);
     - no duplicates (ordinal ignore case);
     - only the four name shapes from Global Constraints (`templates/` via `^templates/[a-z][a-z0-9-]{0,63}-v[1-9][0-9]{0,5}\.json$`, `assets/` via `^assets/[0-9a-f]{64}\.(png|jpg|jpeg)$`);
     - at most 256 assets.

     Any failure → `Damaged`: `"The file is damaged or was changed after export: {entry}."`.
  3. Sizes: the declared per-kind caps, the expanded total, and the ratio rule → `"The file expands too far to be a show graphics file."`.
  4. `manifest.json`: read bounded, `MaxDepth = 32`, duplicate keys refused.
     - `format != "cvpgraphics"` → `Damaged`.
     - `formatVersion > 1` → `NewerFormat`: `"This file was made by a newer CoreVideo Pro (format {n}). Update this app to import it."`.
     - `< 1` → `Damaged`.
  5. Entry set equals `manifest.Entries` exactly. Each entry is read through the bounded copy; actual bytes and SHA-256 must equal the declared values → otherwise `Damaged`.
  6. `show.json`: deserialized with a copy of `JsonOptions` plus `UnmappedMemberHandling = Disallow` and `MaxDepth = 32`.
     - An unknown member → `UnknownSettings`: `"This file uses graphics settings this version of CoreVideo Pro doesn't know. Update this app to import it."`.
     - Then each object is checked: rows `IsValid`, layouts `IsValid`, palette and slot settings `IsValid`, datasets and feeds `Valid()`, columns `IsValid()`. Counts are within `GraphicsDocumentStore` limits and ids are unique per kind → otherwise `Damaged`.
     - Rows pass through `GraphicsShowPackageRows.ForImport`. Feeds are forced to `CredentialReference = null, Enabled = false`.
  7. Definitions: each design and template `DefinitionPath` exists, is at most 256 KiB, has `MaxDepth` 32 and no duplicate keys, and carries `templateId`/`templateVersion` equal to its record. Each `assets[]` `file` exists in `AssetHashes` with the same hash.
  8. Each `manifest.Items[].ContentHash` equals the hash recomputed from the content (Task 1 `ItemHash`) → otherwise `Damaged`.
- The reader never writes to disk. `StageAssetsAsync` is its only writing member, and it writes only content-addressed names derived from verified hashes.

- [ ] **Step 1: Write failing tests:**
  - `RoundTripsAWriterPackage`: Task 2 writes, the reader reads; content equals and `PackageSha256` equals the file hash.
  - `RefusesPathTraversalEntry` (`../evil.json`), `RefusesBackslashAndDriveEntries`, `RefusesDirectoryAndSymlinkEntries` (unix mode `0xA000`).
  - `RefusesUndeclaredEntry`, `RefusesMissingDeclaredEntry`, `RefusesHashMismatch`, `RefusesByteCountMismatch` (each reason is `Damaged`).
  - `RefusesZipBomb`: a 200 MiB zero entry compressing to under 1 MiB → the expansion reason, with no more than `RatioFloorBytes` read.
  - `RefusesHeaderThatUnderstatesSize`: the declared length is small, the real stream is larger → refused by the bounded copy.
  - `RefusesNewerFormatWithTheVersionNumber` (`formatVersion: 2` → the exact `NewerFormat` text with `2`).
  - `RefusesUnknownShowMember` (a row with `"futureSetting": 1` → `UnknownSettings`).
  - `RefusesDuplicateJsonKeysAndDeepJson` (depth 40).
  - `RefusesTemplateWhoseInnerIdDiffersFromItsRecord`.
  - `RefusesTamperedItemHash`.
  - `StripsCredentialReferenceAndEnablesNothing`: a hand-built package with a feed credential → read succeeds; the credential is null and `Enabled` false.
  - `StageAssetsRefusesAChangedFile`, `StageAssetsKeepsSameHashFile`, `StageAssetsNeverWritesOutsideAssetRoot` (a reparse-point asset root → refused).
  - `RefusesOver512EntriesAndOver256Assets`.
- [ ] **Step 2: Run them and see them fail:** `--filter "FullyQualifiedName~GraphicsShowPackageReaderTests"`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus all of MediaCore.Tests.
- [ ] **Step 5: Commit:** `"Show graphics reader: bounded untrusted zip, manifest hashes, strict show JSON, content-addressed asset staging (P5)"`

### Task 4: Import planner: statuses, choices, renames, remaps, scene mapping, limits (sonnet)

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowImportPlanner.cs` (pure: no I/O, no clock).
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDocumentStore.cs`: `internal static void ValidateForImport(GraphicsShowDocument document) => Validate(document);` (rule 10).
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsShowImportPlannerTests.cs`.

**Interfaces:**
- Consumes: `GraphicsShowPackage` (Task 3), `GraphicsShowPackageHash.ItemHash`, `GraphicsDesignIds.NewTemplateId`.
- Produces:
  - `public sealed record GraphicsShowImportTarget(GraphicsShowDocument Document, IReadOnlyList<NativeGraphicsTemplate> Catalog, IReadOnlyDictionary<string, string> Scenes, Func<string> Hex6)` (`Scenes`: target scene id → live name)
  - `public sealed record GraphicsShowImportChoices { IReadOnlyDictionary<string, string> Items = {}; string? Palette; string? SlotSettings; IReadOnlyDictionary<string, string> Scenes = {}; }`
    - Item values are `add|replace|skip`. `Palette` and `SlotSettings` are `replace|keep`. Scene values are a target scene id or `"drop"`. Null or missing means the default.
  - `public sealed record GraphicsShowImportItem(string Key, string Kind, string Name, string Status, string Choice, IReadOnlyList<string> Allowed, string? Refusal, string ResultName)`
    - `Status` ∈ `new|same-name|same-content`. `Kind` ∈ `row|layout|design`. `ResultName` is the name after any rename.
  - `public sealed record GraphicsShowImportSetting(string Status, string Choice)` (`Status` ∈ `same-content|different`)
  - `public sealed record GraphicsShowSceneMatch(string PackageSceneId, string SceneName, string? MatchedSceneId, string Choice, IReadOnlyList<string> UsedBy)`
  - `public sealed record GraphicsShowImportPlan(string PackageSha256, string ShowName, IReadOnlyList<GraphicsShowImportItem> Items, GraphicsShowImportSetting Palette, GraphicsShowImportSetting SlotSettings, IReadOnlyList<GraphicsShowSceneMatch> Scenes, IReadOnlyList<string> Notes, IReadOnlyList<string> Blocking, GraphicsShowDocument? Result, IReadOnlyList<string> AssetsToStage, int Changes)`
    - `Result` is null exactly when `Blocking` is non-empty. `Changes` counts the items and settings that alter the target.
  - `public static GraphicsShowImportPlan GraphicsShowImportPlanner.Plan(GraphicsShowPackage package, GraphicsShowImportTarget target, GraphicsShowImportChoices? choices)`
- Rules, in evaluation order:
  1. **Unknown choice keys or values** → Blocking `"Unknown import choice: {key}."`.
  2. **Built-in refs:** a row whose template or image ref is in `BuiltInTemplates` but missing from `target.Catalog` (an exact id and version with `BuiltIn`) → that row is refused with `NeedsPack`: `"Needs style pack {packId} {packVersion}, which this CoreVideo Pro doesn't have."`; for a curated built-in: `"Needs the built-in template {id} v{version}."`. Refused items have `Choice "skip"` and `Allowed []`.
  3. **Pinned templates:**
     - same `(id, version)` and same `ManifestHash` in the target `Templates` or catalog → reuse;
     - same `(id, version)` with a different hash → the dependent rows are refused: `"A different template {id} v{version} is installed here."`;
     - absent → added to `Templates` (`PackageRoot` = the asset root, filled by the service).
  4. **Designs** (items, ruling 2 and ruling 7). The target match is a design with the same name (ignoring case, trimmed).
     - Same content → status `same-content`, default `skip`, and incoming rows are remapped to the target design's id and version.
     - Different → `same-name`, default `add`.
     - No match → `new`, default `add`.
     - **Add:** if the incoming template id is free in the target (designs, templates, catalog) and the name is free, keep both. Otherwise mint `NewTemplateId(name, existing, Hex6)` (`DesignId` equals it, version 1) and rename on a name clash, and rewrite `templateId`/`templateVersion` inside the definition.
     - **Replace** (only for `same-name`): target id, version = max(target's versions of that id across designs, templates and catalog) + 1. The definition is rewritten. Every target row pinned to that design id is re-pinned to the new version.
     - **Skip:** allowed when the status is `same-content` or no chosen row needs the design. Otherwise Blocking: `"{Row} needs the template {Design}."`.
  5. **Datasets, feeds, columns** (ruling 2), by id: absent → add; equal `ItemHash` → reuse; different → add a copy with id `<id>-2`, `-3`, … (`GraphicsPlaylistRow.ValidId`, base truncated to fit 48). Row `DataBinding.SourceId` and `SourceMappings` values are rewritten. A push feed and its dataset share the new id.
  6. **Scenes:**
     - each `manifest.Scenes` entry matches a unique target scene by trimmed, case-insensitive name;
     - the choice defaults to the match, else `"drop"`;
     - a choice naming an id not in `target.Scenes` → Blocking `"Scene {id} is not in this show."`;
     - `UsedBy` lists row and layout names.
     - Row ties are rewritten to the chosen ids with the live names. Dropped scenes are removed; a row left with none becomes untied with note `TieDropped`: `"{Row} lost its last scene tie and now shows in all scenes (manual)."`. Duplicate ids after mapping collapse.
     - A layout `SceneId` maps likewise; dropped → `""` with note `LayoutSceneDropped`: `"{Layout} no longer changes scene."`.
  7. **Rows** (after the remaps above):
     - Match by name.
     - `same-content` when the canonical JSON is equal, ignoring `id` → default `skip`. `same-name` → default `add`. `new` → `add`.
     - **Add:** the name becomes "Name (n)" on a clash; the id becomes `<id>-n` on a clash.
     - **Replace:** the target id and position are kept; the incoming content otherwise.
     - **New rows** append in package order.
     - **Hotkey clash** (ruling 8) → `Hotkey = ""` with note `NoHotkey`: `"{Row}: {key} is used by {Other} here; no hotkey set."`.
     - **Web page rows** get note `WebPageSource`: `"{Row} keys browser source {id}; pick one in Manage if this PC doesn't have it."`.
     - The same name-based Add/Replace/Skip applies to **layouts**, which run last: `RowIds` are rewritten through the row id map; a row skipped without a target counterpart, or refused, is removed from `RowIds` (and its `RowSettings`) with a note; Shift+F clashes follow ruling 8.
  8. **Settings:** palette and slot settings: `same-content` when the canonical JSON is equal; otherwise `different`. Default per ruling 6; `keep` leaves the target value.
  9. **Limits:** if the result exceeds 64 rows, 32 layouts, 32 designs, 16 templates, 32 datasets, 32 feeds or 30 Sources columns → Blocking `TooMany`: `"This import would give the show {n} {things}; a show holds {max}. Skip {n-max}."`.
  10. **Result:** the target document with the changes applied, no other field touched (cues, rules, styles, social and flags stay), then validated with the same rules `GraphicsDocumentStore.SaveAsync` uses (call it through a new `internal static void GraphicsDocumentStore.ValidateForImport(GraphicsShowDocument)` that wraps the private `Validate`). An `InvalidDataException` becomes Blocking with its message. `AssetsToStage` = the asset paths of the designs and templates being added or replaced.

- [ ] **Step 1: Write failing tests** (build packages with Task 2, then read them with Task 3, into a temp folder; target documents in memory):
  - `CleanTargetImportsEverythingAsNewWithPaletteReplace`: target is `new GraphicsShowDocument()` → every item `new`/`add`; palette choice `replace`; `Result` rows, layouts, hotkeys, slots and ties equal the source after scene mapping (spec 7 P5, first bullet).
  - `SameFileTwiceIsAllSameContentAndChangesNothing` (Review Focus 3): plan, apply `Result` as the new target, plan again → every item `same-content`/`skip`, palette `same-content`/`keep`, `Changes == 0`, `AssetsToStage` empty.
  - `SameNameDifferentContentAddsARenamedCopy` (`"Guest (2)"`, a new id); `ReplaceKeepsTargetIdAndPosition`.
  - `RowIdClashWithoutNameClashMintsANewId`.
  - `HotkeyClashClearsTheIncomingKeyWithANote`.
  - `MissingPackRefusesOnlyItsRows`: the reason text exactly `"Needs style pack news-signal 1.0.0, which this CoreVideo Pro doesn't have."`; the other rows are importable; a layout loses that row with a note.
  - `ConflictingPinnedTemplateRefusesDependentRows`.
  - `DesignSameContentIsReusedAndRowsRemapped`; `DesignAddOnIdClashMintsANewDesignId`; `DesignReplaceBumpsVersionAndRepinsTargetRows`; `SkippingANeededDesignBlocks`.
  - `DatasetWithDifferentContentIsAddedAsACopyAndBindingRewritten`.
  - `ScenesMatchByNameIgnoringCaseAndAmbiguousIsUnmatched`; `UnmatchedSceneDefaultsToDropAndUntiesTheRowWithANote`; `MappedSceneRewritesTieIdAndName`; `ChoiceNamingAMissingSceneBlocks`.
  - `LayoutRowIdsFollowTheRowMapAndDropSkippedRows`.
  - `TargetNearLimitsBlocksWithTheCount` (Review Focus 4): 60 target rows plus 8 new → `"This import would give the show 68 rows; a show holds 64. Skip 4."`, and `Result == null`.
  - `PaletteKeepWhenTargetHasOne`; `UnknownChoiceKeyBlocks`.
  - `ResultNeverTouchesCuesRulesOrStyles`.
- [ ] **Step 2: Run them and see them fail:** `--filter "FullyQualifiedName~GraphicsShowImportPlannerTests"`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus all of MediaCore.Tests.
- [ ] **Step 5: Commit:** `"Show graphics import planner: new/same name/same content, Add/Replace/Skip, remaps, scene mapping by name, limits (P5)"`

## Phase B: apply, API, UI (slice 5.2)

### Task 5: `GraphicsShowFileService`: export, preview, backup, apply, Program neutrality (sonnet)

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowFileService.cs`.
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsWorkspaceLibrary.ShowFile.cs`:
  - `public string GraphicsFolder`;
  - `internal Task<bool> SaveImportedAsync(GraphicsShowDocument document, string success)`, which goes through the private `Save`;
  - `public Task<string> BackupDocumentAsync(DateTime localNow)`.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDocumentStore.cs`: `public Task<string> BackupCopyAsync(string tag, DateTime localNow, CancellationToken ct = default)`. It always writes `<name>.<tag>-<yyyyMMddHHmmss>.bak` (adding `-2`, `-3` if that exists), throws on failure, and never overwrites.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsWorkspaceSession.cs`: `internal string AssetRootPath => AssetRoot;`.
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsShowFile.cs`: `public GraphicsShowFileService GraphicsShowFile => _graphicsShowFile ??= new(...)`, wired to `GraphicsLibrary`, `GraphicsDesigns`, `GraphicsPlayout`, `GraphicsWorkspace`, `() => _bridge.LastSnapshot?.Graphics`, `() => GraphicsTieSceneNames`, and the `AssemblyInformationalVersionAttribute` (as `UpdateNotificationService` reads it).
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsShowFileServiceTests.cs` (fakes as in `GraphicsPlayoutServiceTests.cs:45-60`: `Invoke` records `(action, body)`, plus a fake `NativeGraphicsState` with a built-in catalog).

**Interfaces:**
- Consumes: Tasks 1–4, `GraphicsDesignService.EnsureInstalledForPlaylistAsync`, `GraphicsPlayoutService.RefreshPaletteAsync`/`ConfigureSlotsAsync`.
- Produces:
  - `public sealed record GraphicsShowExportResult(bool Ok, string Message, string? Path, IReadOnlyList<GraphicsShowFontRef> FontsLeftOut, IReadOnlyList<string> Notes)`
  - `public sealed record GraphicsShowImportResult(bool Ok, string Message, string? BackupPath, GraphicsShowImportPlan? Plan)`
  - `public sealed class GraphicsShowFileService`:
    - `public GraphicsShowFileService(GraphicsWorkspaceLibrary library, GraphicsDesignService designs, GraphicsPlayoutService playout, Func<string> assetRoot, Func<NativeGraphicsState?> observe, Func<IReadOnlyDictionary<string, string>> scenes, string appVersion, Func<DateTimeOffset> now, Func<string> hex6)`
    - `public bool Busy { get; }`: one operation at a time; a second call → `"A show graphics export or import is already running."`.
    - `Task<GraphicsShowExportPlan> PlanExportAsync(GraphicsShowExportOptions options)`: builds the context from `observe()` (catalog and packs), `scenes()` and `library.EffectivePalette`.
    - `Task<GraphicsShowExportResult> ExportAsync(GraphicsShowExportOptions options, string? destination, bool overwrite, bool withoutFonts, CancellationToken ct = default)`:
      - `destination` null → `<GraphicsFolder>/exports/<Safe(showName)>-<yyyyMMdd-HHmmss>.cvpgraphics` (folder created).
      - Any `left-out` font while `!withoutFonts` → not Ok with `FontsLeftOut`: `"These fonts can't be included (no licence file): {families}. Export again without them to leave them out."`.
      - Success message `Exported`: `"Exported {n} items to {file}. Fonts and sign-ins are not included."`.
    - `Task<GraphicsShowImportResult> PreviewAsync(string path, GraphicsShowImportChoices? choices, CancellationToken ct = default)`: reads (Task 3), refuses `CoreNeeded` (ruling 12), plans (Task 4). Never writes.
    - `Task<GraphicsShowImportResult> ApplyAsync(string path, string expectedPackageSha256, GraphicsShowImportChoices choices, CancellationToken ct = default)`. Fixed order:
      1. Re-read (Task 3). `PackageSha256 != expected` → `FileChanged`: `"The file changed since the preview. Preview it again."`. Re-plan with `choices`; non-empty Blocking → not Ok with the plan.
      2. Asset cache check: existing files plus new ≤ 256 and bytes ≤ 512 MiB (the `GraphicsImageImport` cache limits) → otherwise `CacheFull`: `"The graphics image folder is full ({n} files). Remove unused designs, then import again."`.
      3. Backup: the whole show through `GraphicsShowExport.Select` (left-out fonts never block a backup; the plan's `Refusal` does, as `BackupFailed`) → `<GraphicsFolder>/backups/before-import-<yyyyMMdd-HHmmss>.cvpgraphics`, plus `library.BackupDocumentAsync`. Any failure → `BackupFailed`: `"Couldn't save a backup ({reason}). Nothing was imported."`.
      4. `StageAssetsAsync(path, expected, plan.AssetsToStage, assetRoot())`.
      5. Fill `PackageRoot = assetRoot()` on the added designs and templates in `plan.Result`, then `library.SaveImportedAsync(plan.Result, ...)`. False → not Ok with `library.Status`; the backup stays.
      6. After the save: `designs.EnsureInstalledForPlaylistAsync()` (problems go into `Message`, never undoing the save); when the palette choice was `replace`, `playout.RefreshPaletteAsync()` (Preview only); when the slot settings were replaced, `playout.ConfigureSlotsAsync(saved)`. P3's library `Changed` handler arms tied rows.
      7. Message `Imported`: `"Imported {Changes} items. Backup saved as {backup file name}. Nothing on Program changed; graphics on air keep their content until you press Update."`.

- [ ] **Step 1: Write failing tests:**
  - `ExportWritesToTheGraphicsFolderExportsByDefault`: the path is under the temp document's folder, never `%LOCALAPPDATA%`; assert `!path.StartsWith(Environment.GetFolderPath(LocalApplicationData))`.
  - `ExportWithLeftOutFontRefusesUntilWithoutFonts`.
  - `PreviewNeverWrites`: the document bytes and the asset folder listing are unchanged.
  - `PreviewWithoutCatalogRefusesWhenPacksAreReferenced`.
  - `ApplyWritesBackupFirstThenSavesOnce`: the backup `.cvpgraphics` and `.bak` exist, the backup reads back with Task 3, and the document holds the result.
  - `ImportWhileOnAirChangesNothingOnProgram` (Review Focus 2; spec 7 P5 second bullet): the default playlist with `title` on air (fake state `visibility "on-air"`); import a package that Replaces `title` (new text), Replaces its design, and Replaces the palette.
    - The commands recorded during apply contain no `graphics.instance.trigger`, no body with `"target":"program"` and no `graphics.palette.updateOnAir`.
    - `playout.RowDirtyOnAir("title") || playout.RowDesignChangedOnAir("title")` is true.
  - `SecondApplyOfSameFileAddsNothing` (Review Focus 3): the document is equal after the second apply, apart from the backup files.
  - `FileSwappedAfterPreviewIsRefusedAndNothingWritten` (Review Focus 5): preview, overwrite the file with another valid package, apply with the first hash → `FileChanged`; no backup, the document is unchanged, no assets are staged.
  - `DamagedAfterPreviewIsRefusedWhole`.
  - `FullAssetCacheRefusesBeforeBackup` (Review Focus 4): 256 files in the asset folder → `CacheFull`; no backup is written.
  - `BackupFailureImportsNothing`: make `backups` a file, not a folder → `BackupFailed`; the document is unchanged.
  - `ConcurrentOperationsAreRefused`.
- [ ] **Step 2: Run them and see them fail:** `--filter "FullyQualifiedName~GraphicsShowFileServiceTests"`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus MediaCore.Tests and WinUI.Tests (WinUI flags), 0 failed.
- [ ] **Step 5: Commit:** `"Show graphics file service: export, preview, backup-first apply, Program untouched (P5)"`

### Task 6: Control API `graphics.show.export` / `graphics.show.import` and contracts (sonnet)

**Files:**
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs`: after `graphics.slots.settings.set`, under a `// Graphics operate P5: show graphics file. Neither action changes Program.` comment.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`: the supported-ids list (next to `graphics.playlist.ties.set`) and two `case` handlers that call `_vm.GraphicsShowFile`.
- Modify: `contracts/control.platforms.json` (two rows, Global Constraints), `contracts/control.fixtures.json` (cases below), the generated manifest, and `contracts/control-manifest.test.mjs` (the action count becomes the value on the branch when this task starts **plus 2**, with an inventory note naming P5).
- Test: `native-shell/CoreVideoPro.Control.Tests` (`ControlActionRegistryTests`, `ControlFixtureTests`), `native-shell/CoreVideoPro.WinUI.Tests/StudioControlSurfaceShowFileTests.cs` (the pure validation statics below).

**Interfaces:**
- `graphics.show.export`, "Export show graphics": "Write the show's graphics to a .cvpgraphics file and return its path. Fonts and sign-ins are never included. Program is unchanged." Params:
  - `path` (s, optional): blank = the graphics folder's exports;
  - `showName` (s, optional, default "Show graphics");
  - `rowIds` (s, optional, comma-separated; blank = whole show);
  - `withoutFonts` (b, optional).
  - Reply: `WithData({"path", "items", "fontsLeftOut":[...], "notes":[...]})`.
  - Refusals:
    - `"path must be an absolute path ending in .cvpgraphics."`;
    - the writer and service texts;
    - `"showName must be 1 to 80 characters."`.
- `graphics.show.import`, "Import show graphics": "Preview a .cvpgraphics file (default) or apply it with per-item choices. Apply needs the packageSha256 from the preview, backs up the current show graphics first, and never changes Program." Params:
  - `path` (s, required);
  - `apply` (b, optional);
  - `packageSha256` (s, required when apply);
  - `choicesJson` (s, optional: `{"items":{key:choice}, "palette", "slotSettings", "scenes":{packageSceneId: targetSceneId|"drop"}}`).
  - Reply: `WithData` of the plan, or of `{ok, message, backupPath, plan}` on apply. The JSON is serialized with `GraphicsDocumentStore.JsonOptions`; the plan's `Result` document is never included (a `JsonIgnore` on the reply DTO).
  - Refusals:
    - `"path must be an absolute path ending in .cvpgraphics."`;
    - `"That file does not exist."`;
    - `"apply needs the packageSha256 from the preview."`;
    - `"choicesJson is not valid: {message}."`;
    - every reader, planner and service reason unchanged.
- `internal static string? StudioControlSurface.ShowFilePathRefusal(string path, bool mustExist)` and `internal static GraphicsShowImportChoices? ParseImportChoices(string json, out string? error)` are the testable seams.
- Contract procedure (as P3 Task 6):
  1. `$env:COREVIDEO_WRITE_CONTROL_CONTRACT=1; dotnet test native-shell/CoreVideoPro.Control.Tests --filter ControlManifestExportTests`;
  2. platform rows;
  3. fixtures `graphics-show-export-relative-path-refused` and `graphics-show-import-missing-file-refused`;
  4. `npm run contract:generate`, then `npm run contract:check`, then revert EOL-only diffs.

- [ ] **Step 1: Write failing tests:**
  - `ControlActionRegistryTests.RegistryExposesShowExportAndImport` (exact ids, params, required flags).
  - The two fixture cases.
  - `StudioControlSurfaceShowFileTests.PathRefusals`: a relative path, `.zip`, a missing file with `mustExist`.
  - `ChoicesJsonParsesItemsPaletteAndScenes`; `ChoicesJsonRejectsUnknownTopLevelKey`.
  - `ImportReplyNeverCarriesTheResultDocument`.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.Control.Tests` and the WinUI.Tests filter `StudioControlSurfaceShowFile`.
- [ ] **Step 3: Implement and regenerate the contracts.**
- [ ] **Step 4: Run them and see them pass.** All three .NET projects → 0 failed. `npm run contract:check` → clean. `npm run test:scripts` → pass.
- [ ] **Step 5: Commit:** `"graphics.show.export and graphics.show.import: scripted export, dry-run then apply with choices (P5)"`

### Task 7: Manage Export… / Import…, the review screen, the row menu Export…, probes (sonnet)

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.ShowFile.cs` (partial): the `_showFileBar` with **Export…** and **Import…**, the pickers (`FileSavePicker`/`FileOpenPicker` with `InitializeWithWindow`, as `GraphicsWorkspaceControl.cs:429-443`; type "CoreVideo Pro show graphics", `.cvpgraphics`), and the status line.
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsShowExportDialog.cs`: a `ContentDialog`, "Export show graphics":
  - "Show name";
  - "Whole show" / "Choose graphics" (a checkbox list of rows);
  - the feed-address notes;
  - "Fonts not included" with "Export without these fonts", shown only when needed; the primary button is disabled with the reason until it is checked;
  - primary "Export".
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsShowImportDialog.cs`: a `ContentDialog`, "Import show graphics".
  - A header with the show name, export date and app version.
  - Sections "Templates", "Graphics", "Shot layouts": one line per item, with the name, a status text ("New", "Same name", "Same content") and a `ComboBox` of the allowed choices ("Add", "Replace", "Skip"; Replace is absent for New); the result name shows when renamed.
  - "Palette" and "Slot settings": `RadioButtons` "Replace" / "Keep current".
  - "Scenes": one line per package scene, with the name, its users and a `ComboBox` of the target scenes plus "Drop tie".
  - "Notes".
  - "Can't import": refused items with their reasons.
  - A package with no items shows `NothingToImport` and Import is disabled. A reader refusal (damaged, newer format) never opens the dialog: its exact reason goes to the status line.
  - Every choice change re-runs `PreviewAsync` with the current choices and updates only the changed texts. Primary "Import" is disabled with the first Blocking reason as its tooltip and visible text. While apply runs, the dialog shows "Importing…".
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.cs`: the Manage header (`if (IsManage) { headerHost.Children.Add(...) }`) adds `ShowFileBar()`. One line.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/GraphicsRowMenuBuilder.cs`:
  - add `public const string Export = "local.export";`;
  - an item "Export…" (access key `E`) between Duplicate and Remove, always enabled (exporting changes nothing).
  - The row menu's local dispatcher opens `GraphicsShowExportDialog` with "Choose graphics" and that row checked.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsWorkspaceLayoutProbe.cs`: the checks below.
  - The probe sets `COREVIDEO_GRAPHICS_DOCUMENT_PATH` (already) and `COREVIDEO_GRAPHICS_ASSET_ROOT` to its temp directory, restores both in `finally`, and calls the controls' path-taking seams (`ExportToAsync(path)`, `OpenImportAsync(path)`), never the pickers.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsRowMenuBuilderTests.cs`, the probe.

**Interfaces:**
- Consumes: `StudioViewModel.GraphicsShowFile` (Task 5) and `GraphicsShowFileWords`.
- Produces: `internal Task<GraphicsShowExportResult> GraphicsPlayoutControl.ExportToAsync(string path, GraphicsShowExportOptions options, bool withoutFonts)` and `internal Task GraphicsPlayoutControl.OpenImportAsync(string path)`: probe seams that the picker handlers also call.

- [ ] **Step 1: Write failing tests:**
  - `GraphicsRowMenuBuilderTests.ExportItemSitsBetweenDuplicateAndRemoveAndIsNotAProgramAction`: the action id is not in P1's Program allow-list.
  - Probe checks:
    - `manage-show-file-bar-has-export-and-import`;
    - `manage-export-writes-cvpgraphics-in-isolated-folder`: the file exists under the probe temp directory, and `%LOCALAPPDATA%\CoreVideoPro\graphics` has no new file (compare listings before and after, if it exists);
    - `import-review-lists-items-with-status-and-choice`: re-import the file just written → every row reads "Same content" with "Skip" selected;
    - `import-review-unmatched-scene-offers-drop-tie`: the probe document's tie names a scene missing from the probe scene list;
    - `import-review-blocked-import-shows-reason`: a needed design set to Skip → the Import button is disabled and the reason text is visible;
    - `import-apply-writes-backup-and-leaves-program`: no `graphics.instance.trigger` is sent, and the probe's `ActiveSceneId` is unchanged;
    - `import-review-keyboard-reaches-every-choice`: Tab order covers every ComboBox and RadioButtons; focus stays on the changed ComboBox after the re-plan;
    - `row-menu-export-opens-choose-graphics-with-row-checked`.
- [ ] **Step 2: Run them and see them fail.**
  - The WinUI.Tests filter `GraphicsRowMenuBuilderTests`.
  - `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64`, then `powershell -File scripts/test-studio-layout.ps1` → the new checks FAIL and the existing ones PASS.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass.** Save probe screenshots as `ui-quality` evidence:
  - the Manage bar;
  - the export dialog, with and without the fonts block;
  - the import review: populated, all Same content, a blocked state, unmatched scenes, Can't import;
  - the success status;
  - at 1280×720 and at the minimum dialog width.
- [ ] **Step 5: Commit:** `"Manage Export and Import with a per-item review screen, row menu Export (P5)"`

## Phase C: docs and acceptance

### Task 8: Docs, full local gate, acceptance evidence (haiku)

**Files:**
- Modify: `docs/reference/graphics-playout.md`:
  - a "Show graphics file (.cvpgraphics)" section after "Scene ties", covering: the format and limits; what is never included; fonts (format 1 = references); the import review and its defaults (rulings 1–8); scene mapping; the backup paths; Program neutrality; the honest integrity wording; and the P4 extension point (`GraphicsShowPackageRows`);
  - "Control API": the two ids, their params and the dry-run → apply flow, with a PowerShell example that previews, then applies with `packageSha256`.
- Modify: `CLAUDE.md`, the graphics-playout row: append "**Show graphics file** (P5): `.cvpgraphics` zip (`GraphicsShowPackageWriter`/`Reader`, manifest hashes, references for built-in packs and fonts, never credentials), `GraphicsShowImportPlanner` (New / Same name / Same content, Add / Replace / Skip, scenes by name), backup-first `GraphicsShowFileService`, `graphics.show.export/import`".
- Modify: `CHANGELOG.md` `[Unreleased]`. It is CRLF on disk; edit it as bytes.
- [ ] **Step 1: Run the full local gate** (Global Constraints list) and record each output line:
  1. `dotnet test` ×3 → 0 failed;
  2. `npm run contract:check` → clean;
  3. `npm run test:scripts` → pass;
  4. Companion → pass;
  5. show-engine → pass;
  6. the Release WinUI build, then `scripts/test-studio-layout.ps1` → every check PASS;
  7. Native: not run, untouched. Record `git diff --stat <P5 base>..HEAD -- native/` → empty.
- [ ] **Step 2: Fill in the `ui-quality` evidence table** from the Task 7 screenshots:
  - hierarchy, alignment, labels and contrast;
  - keyboard operation with focus surviving a re-plan;
  - populated, empty (a package with no rows: "Nothing to import"), error (a damaged file: the exact reason in the status line) and recovery (a backup path shown) states.
  - List anything unchecked as unverified.
- [ ] **Step 3: Commit:** `"Show graphics export and import: docs and acceptance evidence (P5)"`
- [ ] **Step 4: Owner acceptance on an installed build** (spec 7 P5), after P1–P6 are integrated:
  - Export from this PC and import into a clean profile (`COREVIDEO_GRAPHICS_DOCUMENT_PATH` and `COREVIDEO_GRAPHICS_ASSET_ROOT` pointed at an empty folder) or a second CoreVideo Pro. After mapping scenes, the graphics, palette, hotkeys, slots and ties match.
  - An import while a graphic is on air changes nothing on Program. Check by API (`GET /snapshot`: the on-air instance's `programRevision` is unchanged), without input injection.
