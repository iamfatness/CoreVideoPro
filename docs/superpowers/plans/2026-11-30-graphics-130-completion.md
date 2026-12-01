# Graphics 1.3.0 Completion Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Finish CoreVideo Pro 1.3.0 graphics: Tile names plates designed in the Designer (W3), a picture-first Studio graphics rail (W4), thumbnails drawn with real on-air data (W5), automated acceptance including an outputs drill with a graphic on air and Fade to black (W6), and the v1.3.0 release (W7).

**Architecture:** The shell (WinUI 3, .NET 9) owns rows, designs and the rail. The C++ media core owns templates, plates, thumbnails and every pixel. W3 pins two linked designs (full and compact) on the one Tile names row. The core already accepts any declarative lower third as a plate, so W3 adds pins, a contract check and a budget figure from the core. W5 extends the existing lock-free thumbnail cache: larger boxes, per-person subjects, and the Program subject's text. W4 rebuilds the rail from pure projections (sections, tally, people on this shot) plus a core-rendered live key preview that only runs while it is leased. W6 adds a headless probe that owns its own core and the fake engine, and extends the outputs drill with NDI, a graphic on air and Fade to black.

**Tech Stack:** C# / .NET 9 / WinUI 3 (MediaCore, WinUI, xUnit), C++20 / D3D11 / GoogleTest (native core), PowerShell 5.1 and Python 3 (QA scripts), libNDI through ctypes.

**Spec:** `docs/superpowers/specs/2026-11-30-graphics-130-completion-design.md` (binding). Executors read the spec and `docs/reference/graphics-playout.md` (sections "Tile names row", "Row thumbnails", "Smart tile names (P4)", "Designs", "The Designer") before their first task.

## Global Constraints

- Native code builds only through `npm run build:native-dev` (with `ZOOM_SDK_DIR` set). Never hand-write cmake. Run `native/build-dev/corevideo-native-tests.exe --gtest_filter=<Suite.ExactName>`, exact names only: the shim takes no wildcards and no `:` lists. Before you trust any native result, confirm the exe is the Release build (about 2.1 MB, not about 8.3 MB).
- Release builds only: `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64`. Use `-c Release` on every `dotnet test`.
- WinUI tests always run with `-p:Platform=x64 -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --blame-hang-timeout 2m`. MediaCore tests run with `--blame-hang-timeout 2m`.
- Every layout probe run writes into a fresh directory: `powershell -NoProfile -File scripts/test-studio-layout.ps1 -ReportDirectory artifacts/test-results/<task>-<yyyyMMdd-HHmmss>`. The script refuses an existing directory, and a run must never reuse one.
- Never read, write, back up or restore anything under the owner's `%LOCALAPPDATA%\CoreVideoPro`. Probes use `VerificationIsolation`, tests use temp folders, and drills use `COREVIDEO_GRAPHICS_DOCUMENT_PATH` / `COREVIDEO_GRAPHICS_ASSET_ROOT` pointing into their evidence folder.
- Never launch, close or drive the owner's CoreVideo Pro. A headless probe starts its own `corevideo-native.exe` with the fake engine. Live outputs-drill runs are owner-gated W7 steps that the coordinator runs. Implementers never run them.
- Never use bare `git stash`. Other agents commit in this worktree (`feat/graphics-operate`): `git add` only the files your task names. Never `git add -A` and never `git commit -a`.
- Every commit message ends with a blank line, then `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Implementers do not push. Only the coordinator pushes, in W7.
- Honest UI (`docs/reference/honest-reporting.md`). Every value the operator sees is measured or removed. A missing picture is an honest placeholder, and a sample name is labelled "Sample". A refusal names its reason, and a setting the operator typed is never dropped without a message.
- Program never changes without an explicit operator action. Background syncs, saves, re-pins, migrations, thumbnail work and key-preview leases send no Program-targeted command. Spec anti-goal: "Anything on Program changes without an explicit operator action."
- Per-frame output identity is the release gate. Program recording, ISO, the OS virtual camera, the stream and NDI deliver every frame exactly once. Nothing in this plan may add work to the render thread unless that work is bounded, leased and measured. GPU path only.
- Spec values to keep verbatim: Update-on-air amber; names leave with the picture on a cut; 200 ms in-scene fades; 32-instance cap; 16 full + 16 compact plates within 64 MiB; compact plate fits 90..180 px tall tiles; rail width 380 px default, 300..560, 44 px collapsed tally column; F-keys, Ctrl+F cue, Shift+F1..F11 layouts, Ctrl+Shift+F12 Clear all with confirm, Menu-key context menus (Shift+F10 never a menu); red `#E5433F` on air, green `#22C86E` cued, amber `#E8A41F` changed.
- WinUI crash-class rules apply to every XAML change (`docs/reference/winui-crash-class-0xc000027b.md`): keyed in-place updates, no bound-collection resets from a non-UI thread, and detach on `Studio = null`.
- Docs change in the same commit as the behaviour (`docs/reference/graphics-playout.md`, plus the `CLAUDE.md` reference-table row when a rail term changes). The Mac shell UI is out of scope. Record Mac parity as follow-up in `docs/BACKLOG.md` (W7).

## Review Focus

1. **Core restart with designed plates pinned.** The full design is reinstalled but the compact design is not, so plates in small tiles silently fail. Expected: every template the Tile names row pins is reinstalled. Test: `EnsureInstalledReinstallsTheTileNamesCompactDesign` (Task 3.4).
2. **Deleting the compact design while the row pins it.** Expected: refused with "Used by: Tile names". Test: `DeleteRefusesADesignPinnedAsTheTileNamesCompact` (Task 3.4).
3. **Up to 16 rows and 16 people competing for thumbnail subjects.** People evict rows and the Show tiles go blank. Expected: both fit, and the rows are never displaced. Tests: `PublishesAtMostThirtyTwoSubjectsNewestFirst` (Task 5.1) and `RowsAndPeopleTogetherNeverExceedTheCoreSubjectCap` (Task 5.2).
4. **The rail at its 300 px minimum** with 16 rows, long names and a live state refresh. Tiles clip, F-key tags become unreadable, or focus jumps. Expected: everything fits, contrast stays at 4.5:1, and focus survives. Probe checks: `rail-tiles-fit-300` and `rail-focus-survives-state-refresh` (Task 4.10).
5. **A key-preview lease left running** after the rail collapses, the Studio tab is left or the shell crashes. This is continuous GPU work that eats output deadlines. Expected: the core stops within 3 s of the last renewal. Tests: native `GraphicsKeyPreview.LeaseExpiresAfterThreeSeconds` (Task 4.4) and WinUI `KeyPreviewLeaseStopsWhenRailCollapsesOrTabLeaves` (Task 4.5).

## Dependency: W2 (solo names), being implemented by another agent; do not plan or edit it

W3 and W4 consume these W2 interfaces exactly as they exist on `feat/graphics-operate`. If W2 renames one, update the consuming task. Do not re-implement anything here.

- `GraphicsPlayoutService.TilePeople(string rowId) : IReadOnlyList<GraphicsTilePerson>`. `GraphicsTilePerson.TileState` is the core's state of that person's plate, one of `shown`, `one-up`, `not-in-scene`, `too-small` or `lower-third` (ruling S9), or `""` when the person has no plate.
- `GraphicsPlayoutService.PlatesOf(string rowId) : IReadOnlyList<GraphicsTileNamePlate>`, `RowArmed(rowId)` and `TileRowState`.
- `StudioViewModel.SetSceneNames(string sceneId, bool enabled) : Task`, the "Name people on screen" switch. A tie edit never changes Program before the next cut.
- `SoloNames.IsSoloScene(...)`, `SoloNames.FollowRoutePeople(...)` and `StudioViewModel.TileNameCandidates()`.
- `GraphicsTileNamesChip.Group` and its words "Tile names · {n} people" / "Tile names · armed (nobody on screen)".

## Execution order

W5.1, then W5.2 and W5.3 (W4's tiles need them). W3.1 to W3.7 can run in parallel with W5. Then W4.1 (owner pick), then W4.2 to W4.10. W6.1 to W6.5 start after W3.5 and W4.9. W7 comes last. W4.4 (core key preview) can start any time after W4.1.

## File map

| File | Responsibility | Tasks |
|---|---|---|
| `native-shell/CoreVideoPro.MediaCore/Models/GraphicsPlaylist.cs` | `GraphicsTemplateRef`, `GraphicsPlaylistRow.TileCompact`, `TemplateRefs()` | 3.1 |
| `native-shell/CoreVideoPro.MediaCore/Models/GraphicsDesign.cs` | `GraphicsDesignTileName` link on a design | 3.1 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNames.cs` | `Templates()` honours the pinned pair | 3.1 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesEdits.cs` | full-template test accepts linked designs; save backstop | 3.1 |
| `native/src/graphics/GraphicsTemplateRegistry.cpp` | `plateAdmissionBytes` on tile-name catalog and summary rows | 3.2 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesDesign.cs` (new) | pure contract, fit and budget checks; variant stamp | 3.3 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesDesigns.cs` (new) | open / switch / save-to-row for the linked pair | 3.4 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDesignService.cs`, `GraphicsDesignWorkflow.cs`, `GraphicsDesignEviction.cs` | accept hook; references include the compact pin | 3.4 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.Update.cs`, `.TileNames.cs`, `GraphicsTileNamesLook.cs` | designed plates on air; Start from a look | 3.5 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowExport.cs`, `GraphicsShowImportPlanner.cs`, `Models/GraphicsShowPackage.cs` | `.cvpgraphics` carries both designs and the link | 3.6 |
| `native-shell/CoreVideoPro.WinUI/Controls/GraphicsDesignerControl.cs`, `GraphicsBuilderControl.Packs.cs`, `GraphicsPlayoutControl.TileNames.cs`, `GraphicsWorkspaceControl.Designs.cs` | entry points, Full/Compact tabs, Save to Tile names | 3.7 |
| `native/src/graphics/GraphicsInstanceThumbnails.{h,cpp}` | 256x144 box, 32 subjects, 48 cached, 32 KiB cap | 5.1 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsRowThumbnails.cs` | Program-subject text, person subjects, `IsSample` | 5.2 |
| `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsPlayout.cs`, `Services/GraphicsThumbnailImageCache.cs` | requests people on Program; person picture events | 5.3 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsRailSections.cs` (new) | section of a row; tile tally | 4.2 |
| `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShotPeople.cs` (new) | the people on Program with their name state | 4.3 |
| `native/src/modules/D3D11CompositorAdapter.cpp`, `native/src/core/MediaCore.cpp`, `native/src/modules/GraphicsKeyPreview.h` (new) | leased live key preview export | 4.4 |
| `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailOnAir.cs` (new), `Services/GraphicsKeyPreviewLease.cs` (new) | ON AIR section, key preview surface, lease | 4.5 |
| `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailTile.cs` (new) | picture tile | 4.6 |
| `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailShot.cs` (new) | FOR THIS SHOT section | 4.7 |
| `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailBranding.cs`, `GraphicsRailData.cs` (new) | BRANDING switches, DATA cards | 4.8 |
| `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailControl.cs`, `Services/GraphicsHotkeyRouter.cs`, `contracts/control.manifest.json` | assembly (Direction A), step key | 4.9 |
| `native-shell/CoreVideoPro.WinUI/Services/StudioWorkspaceLayoutProbe.cs` | rail probe checks and captures | 4.10 |
| `native-shell/CoreVideoPro.WinUI/Services/GraphicsAcceptanceProbe*.cs` (new), `Program.cs`, `scripts/qa/graphics-acceptance.ps1` (new) | headless acceptance against own core + fake engine | 6.1 to 6.3 |
| `scripts/qa/ndi-receive.py` (new), `scripts/qa/graphics-ftb-verdict.py` (new) | NDI Program/key capture; FTB and key judgments | 6.4 |
| `scripts/qa/outputs-drill.ps1`, `outputs-drill-lib.ps1`, `outputs-drill-judge.py`, `docs/qa/outputs-drill.md` | `-GraphicsFtb` plan | 6.5 |

---

## W3 Designer-backed Tile names

### Task 3.1: Row pins a compact design; designs carry their tile-name link

Model tier: sonnet. Reviewer: sonnet.

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsPlaylist.cs` (add after `SceneTies`, around line 108; extend `ValidTileNamesShape`)
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsDesign.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNames.cs` (`Templates`)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesEdits.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsWorkspaceLibrary.Playlist.cs` (the `SaveRefusal` call passes `Document.Designs`)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsTileNamesDesignPinTests.cs` (new)

**Interfaces:**
- Produces:
  - `public sealed record GraphicsTemplateRef(string TemplateId, int TemplateVersion)`.
  - `GraphicsPlaylistRow.TileCompact : GraphicsTemplateRef?`. The JSON name is `tileCompact`, written only when set. It is valid only on a `TileNames` row whose `TemplateId` is a design id (`GraphicsDesignIds.IsDesignTemplateId`), and must be null elsewhere.
  - `GraphicsPlaylistRow.TemplateRefs() : IEnumerable<(string TemplateId, int TemplateVersion)>` returns, in order and distinct: the row template (when non-empty), `Image`, then `TileCompact`.
  - `public sealed record GraphicsDesignTileName(string Variant, string PartnerDesignId)`, where `Variant` is `"full"` or `"compact"`. `GraphicsDesign.TileName : GraphicsDesignTileName?` is an init property, written only when set.
  - `GraphicsTileNames.Templates(row, catalog)`: when `row.TileCompact` is set and `row.TemplateId` is a design id, it returns `(row.TemplateId, row.TemplateVersion, TileCompact.TemplateId, TileCompact.TemplateVersion, Chosen: true)` without needing the catalog to list either design.
  - `GraphicsTileNamesEdits.IsFullTileNameTemplate(string templateId, IReadOnlyList<NativeGraphicsTemplate>? catalog, IReadOnlyList<GraphicsDesign>? designs)`: a design whose `TileName.Variant == "full"` counts. Keep the old two-argument overload, delegating with `designs: null`.
  - `GraphicsTileNamesEdits.SaveRefusal(saved, next, catalog, designs)`: refuses when `TileCompact` names a design whose variant is not `"compact"`, with `"{row.Name}: the compact plate must be a compact tile name design."` `GraphicsTileNamesEdits.Keep` keeps `TileCompact` from `edited`.

- [ ] **Step 1: Write the failing tests**

```csharp
[Fact] public void TileCompactRoundTripsAndIsOmittedWhenUnset() {
    var row = TileRow() with { TemplateId = "design-plate-a1b2c3", TemplateVersion = 3, TileCompact = new("design-plate-compact-d4e5f6", 2) };
    var json = JsonSerializer.Serialize(row, GraphicsDocumentStore.JsonOptions);
    Assert.Contains("\"tileCompact\":{\"templateId\":\"design-plate-compact-d4e5f6\",\"templateVersion\":2}", json);
    Assert.Equal(row.TileCompact, JsonSerializer.Deserialize<GraphicsPlaylistRow>(json, GraphicsDocumentStore.JsonOptions)!.TileCompact);
    Assert.DoesNotContain("tileCompact", JsonSerializer.Serialize(TileRow(), GraphicsDocumentStore.JsonOptions));
}
[Fact] public void TileCompactIsInvalidOnAnyOtherKindOrOnAPackTemplate() {
    Assert.False((TitleRow() with { TileCompact = new("design-x-a1b2c3", 1) }).IsValid);
    Assert.False((TileRow() with { TemplateId = "news-signal-tile-name", TileCompact = new("design-x-a1b2c3", 1) }).IsValid);
}
[Fact] public void TemplateRefsListsTemplateImageAndCompactOnce() =>
    Assert.Equal(new[] { ("design-plate-a1b2c3", 3), ("design-plate-compact-d4e5f6", 2) },
        (TileRow() with { TemplateId = "design-plate-a1b2c3", TemplateVersion = 3, TileCompact = new("design-plate-compact-d4e5f6", 2) }).TemplateRefs());
[Fact] public void TemplatesReturnsThePinnedDesignPairEvenWhenTheCatalogLacksThem() {
    var pair = GraphicsTileNames.Templates(TileRow() with { TemplateId = "design-plate-a1b2c3", TemplateVersion = 3, TileCompact = new("design-plate-compact-d4e5f6", 2) }, []);
    Assert.Equal(("design-plate-a1b2c3", 3, "design-plate-compact-d4e5f6", 2, true), pair);
}
[Fact] public void ALinkedFullDesignIsAFullTileNameTemplate() =>
    Assert.True(GraphicsTileNamesEdits.IsFullTileNameTemplate("design-plate-a1b2c3", [], [Design("design-plate-a1b2c3", new GraphicsDesignTileName("full", "design-plate-compact-d4e5f6"))]));
[Fact] public void SaveRefusesACompactPinThatIsNotACompactDesign() {
    var saved = new[] { TileRow() }; var next = new[] { TileRow() with { TemplateId = "design-plate-a1b2c3", TemplateVersion = 1, TileCompact = new("design-plate-a1b2c3", 1) } };
    Assert.Equal("Tile names: the compact plate must be a compact tile name design.",
        GraphicsTileNamesEdits.SaveRefusal(saved, next, [], [Design("design-plate-a1b2c3", new("full", "design-plate-compact-d4e5f6"))]));
}
[Fact] public void KeepPreservesTheCompactPin() =>
    Assert.Equal(new GraphicsTemplateRef("design-c-a1b2c3", 1), GraphicsTileNamesEdits.Keep(TileRow(), TileRow() with { TileCompact = new("design-c-a1b2c3", 1) }).TileCompact);
```

- [ ] **Step 2: Run the tests and confirm they fail**
Run: `dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj -c Release --filter FullyQualifiedName~GraphicsTileNamesDesignPinTests --blame-hang-timeout 2m`
Expected: compile failure (`GraphicsTemplateRef`, `TileCompact` not defined).

- [ ] **Step 3: Implement the interfaces listed above**
Add `TileCompact` validity to `ValidTileNamesShape()`. Add `&& TileCompact is null` to the non-Tile-names branch of `ValidKindShape()`. Pass `_library.Document.Designs` (or the document being saved) to `SaveRefusal` in `GraphicsWorkspaceLibrary.Playlist.cs`.

- [ ] **Step 4: Run the new tests and the regressions; confirm they pass**
Run the Step 2 command, then `--filter "FullyQualifiedName~GraphicsTileNames|FullyQualifiedName~GraphicsPlayoutTileNames|FullyQualifiedName~GraphicsDocumentStore"`.
Expected: all PASS.

- [ ] **Step 5: Commit**
```bash
git add native-shell/CoreVideoPro.MediaCore/Models/GraphicsPlaylist.cs native-shell/CoreVideoPro.MediaCore/Models/GraphicsDesign.cs native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNames.cs native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesEdits.cs native-shell/CoreVideoPro.MediaCore/Services/GraphicsWorkspaceLibrary.Playlist.cs native-shell/CoreVideoPro.MediaCore.Tests/GraphicsTileNamesDesignPinTests.cs
git commit -m "Tile names (W3): the row pins a compact design; designs carry their tile-name link

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>"
```

### Task 3.2: Core reports each tile-name template's plate admission bytes

Model tier: sonnet. Reviewer: opus (native).

**Files:**
- Modify: `native/src/graphics/GraphicsTemplateRegistry.cpp` (catalog row at lines 184-200; summary `brief` at line 226)
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/NativeGraphicsState.cs` (`NativeGraphicsTemplate`) and the summary converter `NativeGraphicsTemplateCatalogConverter`
- Modify: the shells' "core keys" drop lists that rebuild a package document. The comment at `GraphicsTemplateRegistry.cpp:186` names them. Find them with `grep -rn "manifestHash" native-shell/CoreVideoPro.MediaCore mac-shell/Sources` and add `plateAdmissionBytes` to each, Swift included, so exports never carry the key.
- Test: `native/tests/GraphicsTileNamesTest.cpp`, `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsTileNamesDesignPinTests.cs`

**Interfaces:**
- Produces: a catalog row and a summary row for any template whose `metadata.tileName` is `full` or `compact` carry `plateAdmissionBytes`. The value is `overlayAdmissionBytes(input, bounds.width, bounds.height)` for that definition at its 1920x1080 canvas, the same figure as `PlateRastersFitTheGpuBudget`. Shell: `NativeGraphicsTemplate.PlateAdmissionBytes : long`, where 0 means unknown.

- [ ] **Step 1: Write the failing native test**
```cpp
TEST(GraphicsTileNames, CatalogRowsCarryPlateAdmissionBytes) {
  // Load the shipped packs into a registry (same fixture as PlateRastersFitTheGpuBudget), publish the catalog.
  // For every row with tileName full|compact: plateAdmissionBytes == overlayAdmissionBytes(definition, bounds.w, bounds.h) and > 0.
  // For a row without tileName: no plateAdmissionBytes key. The same holds for the summary rows.
}
```
- [ ] **Step 2: Build and run it; confirm it fails**
Run: `npm run build:native-dev`, then `native/build-dev/corevideo-native-tests.exe --gtest_filter=GraphicsTileNames.CatalogRowsCarryPlateAdmissionBytes`.
Expected: FAIL (key missing).
- [ ] **Step 3: Implement.** Compute the value once per definition at publish time on the package worker, never on the render thread, and cache it next to `manifestHash`.
- [ ] **Step 4: Write the C# test `SummaryRowReadsPlateAdmissionBytes`.** Deserialize a summary row with `"plateAdmissionBytes":1362108` and assert `PlateAdmissionBytes == 1362108`. Also assert that an exported pack template document does not contain `plateAdmissionBytes`.
- [ ] **Step 5: Run the native test, the C# test and `GraphicsShowPackageWriterTests`; confirm they pass.**
- [ ] **Step 6: Commit** the files above with message `Tile names (W3): the core reports plate admission bytes for tile name templates`, ending with the Co-Authored-By trailer.

### Task 3.3: Tile-name design contract, fit and budget checks (pure)

Model tier: sonnet. Reviewer: sonnet.

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesDesign.cs`
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsTileNamesDesignTests.cs`

**Interfaces:**
- Produces (static class `GraphicsTileNamesDesign`):
  - `const double CompactMaxHeightPx = 58; const double FullMaxHeightPx = 148;`. These are 90 − 2×16 and 180 − 2×16: the tile heights the core switches at (`kTileNameHardMinimumPx`, `kTileNameCompactBelowPx`) minus the 16 px minimum inset on each edge.
  - `static string? ContractRefusal(JsonElement manifest, string variant, double scale)`. Height in reference px = `bounds.height × 1080 / canvas.height × scale`.
  - `static string? BudgetRefusal(long fullBytes, long compactBytes, double scale)`. The figure is `16 × (fullBytes + compactBytes) × scale²` against `GraphicsTileNamesLook.GpuBudgetBytes`. Either byte count at 0 refuses with the unknown-size message.
  - `static JsonNode Stamp(JsonNode manifest, string variant)` sets `metadata.tileName` to the variant and keeps every other key.
- Exact refusal copy (spec: "Saving refuses with a reason"; nothing is saved). Checks run in this order:
  - not `family: "lower-third"`: `"Tile names: a name plate must be a lower third design. Nothing was saved."`
  - no `name` field of type string: `"Tile names: the plate needs a text variable called name (each person's name goes there). Add it under Variables, then save again."`
  - `title` present and `required: true`: `"Tile names: title must be optional, because some people have no title. Untick Required on title, then save again."`
  - any other field `required: true` with no `default`: `"Tile names: {id} is required, but people do not have one. Untick Required on {id} or give it a default, then save again."`
  - compact over 58 px: `"Tile names: the compact plate is {h:0} px tall at this size; it must be at most 58 px to fit a 90 px tile. Make it shorter or pick a smaller size, then save again."`
  - full over 148 px: `"Tile names: the full plate is {h:0} px tall at this size; it must be at most 148 px to fit a 180 px tile. Make it shorter or pick a smaller size, then save again."`
  - budget: `"Tile names: these plates would need {mib:0.#} MiB of graphics memory for 16 people (full and compact plates); the limit is 64 MiB. Simplify the design or pick a smaller size. Nothing was saved."`
  - unknown bytes: `"Tile names: the core has not measured this plate yet. Try Save again in a moment. Nothing was saved."`

- [ ] **Step 1: Write the failing tests.** Every shipped pack pair passes at sizes S, M and L. Read the pack JSONs from `native/resources/graphics-packs/*/templates/tile-name*.json`. `worship-grace` compact is 56 px.
```csharp
[Theory, MemberData(nameof(ShippedPairs))] public void EveryShippedPackPairPassesAtEverySize(string full, string compact) {
    foreach (var (_, _, scale) in GraphicsTileNamesLook.SizeChoices.Where(c => c.Scale <= 1.0)) {
        Assert.Null(GraphicsTileNamesDesign.ContractRefusal(Load(full), "full", scale));
        Assert.Null(GraphicsTileNamesDesign.ContractRefusal(Load(compact), "compact", scale)); } }
[Fact] public void CompactTallerThan58PxIsRefusedWithItsHeight() =>
    Assert.Equal("Tile names: the compact plate is 60 px tall at this size; it must be at most 58 px to fit a 90 px tile. Make it shorter or pick a smaller size, then save again.",
        GraphicsTileNamesDesign.ContractRefusal(WithBounds(Load(MinimalCompact), 400, 60), "compact", 1.0));
[Fact] public void MissingNameIsRefused() => Assert.StartsWith("Tile names: the plate needs a text variable called name", GraphicsTileNamesDesign.ContractRefusal(WithoutField(Load(MinimalFull), "name"), "full", 1.0));
[Fact] public void RequiredTitleIsRefused() => Assert.StartsWith("Tile names: title must be optional", GraphicsTileNamesDesign.ContractRefusal(WithRequired(Load(MinimalFull), "title"), "full", 1.0));
[Fact] public void NotALowerThirdIsRefused() => Assert.StartsWith("Tile names: a name plate must be a lower third design", GraphicsTileNamesDesign.ContractRefusal(WithFamily(Load(MinimalFull), "title"), "full", 1.0));
[Fact] public void BudgetAcceptsTheHeaviestPackAtMAndRefusesAbove64MiB() {
    Assert.Null(GraphicsTileNamesDesign.BudgetRefusal(1_362_108, 614_332, 1.0));
    Assert.StartsWith("Tile names: these plates would need 75.4 MiB", GraphicsTileNamesDesign.BudgetRefusal(3_000_000, 2_000_000, 1.0));
    Assert.StartsWith("Tile names: the core has not measured this plate yet", GraphicsTileNamesDesign.BudgetRefusal(0, 614_332, 1.0)); }
[Fact] public void StampSetsMetadataTileNameAndKeepsTheRest() { /* stamped["metadata"]["tileName"] == "compact"; other metadata keys unchanged */ }
```
- [ ] **Step 2: Run** `dotnet test ... --filter FullyQualifiedName~GraphicsTileNamesDesignTests --blame-hang-timeout 2m`. Expected: compile failure.
- [ ] **Step 3: Implement `GraphicsTileNamesDesign`.**
- [ ] **Step 4: Run the tests; confirm they pass.**
- [ ] **Step 5: Commit** the two files with message `Tile names (W3): the tile name design contract, fit and budget checks`, ending with the trailer.

### Task 3.4: The linked design pair: open, switch, save to the row; references include the compact pin

Model tier: opus. Reviewer: opus.

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesDesigns.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDesignService.cs`. Add an optional `accept` parameter to `SaveAsync`. `DeleteAsync` "Used by" uses `TemplateRefs()`. `Pins(...)` and `EnsureInstalledForPlaylistAsync` use `TemplateRefs()`. `CreateFromAsync` accepts an optional `tileName` link.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDesignWorkflow.cs`. Add `SaveAsync(Func<NativeGraphicsTemplate, string?>? accept)`. `SaveToRowAsync` refuses to re-pin a Tile names row with a design. The row is re-pinned only through `GraphicsTileNamesDesigns`.
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsDesignEviction.cs` (referenced versions come from `TemplateRefs()`)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsTileNamesDesignsTests.cs` (new); extend `GraphicsDesignServiceTests.cs`

**Interfaces:**
- Consumes: Task 3.1 (`TileCompact`, `TemplateRefs`, `GraphicsDesignTileName`, `Templates`), Task 3.2 (`PlateAdmissionBytes`), Task 3.3 (`ContractRefusal`, `BudgetRefusal`, `Stamp`).
- Produces:
  - `GraphicsDesignService.SaveAsync(string designId, NativeGraphicsScratch scratch, CancellationToken ct = default, Func<NativeGraphicsTemplate, string?>? accept = null)`. After the install, a non-null `accept(template)` removes that installed version and returns `Fail(refusal)`. The document is unchanged.
  - `sealed class GraphicsTileNamesDesigns(GraphicsDesignService designs, GraphicsDesignWorkflow workflow, GraphicsWorkspaceSession session, GraphicsWorkspaceLibrary library, Func<NativeGraphicsState?> observe)` with these members:
    - `Task<GraphicsDesignResult> OpenAsync(string rowId, string variant = "full")`. When the row pins no designs, it creates both from the row's current pair (`GraphicsTileNames.Templates(row, state.TemplateSummary)`). The names are `"{row.Name} plate"` and `"{row.Name} plate (compact)"`. Each design gets a `TileName` link to the other and its manifest is `Stamp`ed. The pair is stored in one document write, and the variant's design opens in the Designer. Creating the pair does not change the row: the row is re-pinned only on Save to Tile names.
    - `string? CurrentVariant` is the open draft's design `TileName.Variant`, or null.
    - `Task<GraphicsDesignResult> SwitchAsync(string variant)` opens the partner design through `workflow.OpenInDesignerAsync`. Unsaved edits on the design you leave stay in the session's browse edits.
    - `Task<GraphicsDesignResult> SaveToRowAsync(string rowId)`. It saves the open variant with `accept` = contract (`ContractRefusal(manifest, variant, row scale)`) and budget (`BudgetRefusal` with this template's `PlateAdmissionBytes` and the partner's installed version's bytes, installing the partner first when the core lacks it). It then pins the row: `TemplateId/Version` = the full design's current version and `TileCompact` = the compact design's current version, through `GraphicsTileNamesEdits.Keep` and `SavePlaylistAsync`.
    - Messages: `GraphicsTileNamesDesigns.SavedNotOnAir = "Saved. Tile names use the new design now."`. When any plate of the row is on Program, `GraphicsOperateWords.TileNamesLookShowAgain`.

- [ ] **Step 1: Write the failing tests.** Use a fake invoke/observe like `GraphicsDesignServiceTests`.
```csharp
[Fact] public async Task OpenCreatesBothLinkedDesignsFromTheCurrentPackPairAndLeavesTheRowAlone() {
    var result = await designs.OpenAsync("tile-names");
    Assert.True(result.Ok);
    var full = Doc.Designs.Single(d => d.TileName?.Variant == "full"); var compact = Doc.Designs.Single(d => d.TileName?.Variant == "compact");
    Assert.Equal(compact.DesignId, full.TileName!.PartnerDesignId); Assert.Equal(full.DesignId, compact.TileName!.PartnerDesignId);
    Assert.Equal("Tile names plate", full.Name); Assert.Equal("Tile names plate (compact)", compact.Name);
    Assert.Equal("news-signal-tile-name", Row("tile-names").TemplateId);   // unchanged until Save to Tile names
    Assert.Null(Row("tile-names").TileCompact); }
[Fact] public async Task OpenTwiceReusesThePair() { await designs.OpenAsync("tile-names"); await designs.OpenAsync("tile-names", "compact"); Assert.Equal(2, Doc.Designs.Count); }
[Fact] public async Task SaveToRowPinsBothCurrentVersions() { /* row.TemplateId == full.TemplateId, TemplateVersion == full.TemplateVersion, TileCompact == (compact.TemplateId, compact.TemplateVersion) */ }
[Fact] public async Task SaveToRowRefusesABrokenContractAndRemovesTheInstalledVersion() {
    // draft scratch without a "name" field
    var result = await designs.SaveToRowAsync("tile-names");
    Assert.False(result.Ok); Assert.StartsWith("Tile names: the plate needs a text variable called name", result.Message);
    Assert.Contains(Sent, c => c.Action == "graphics.template.remove");     // the just-installed version is gone
    Assert.Equal(before, Doc);                                              // nothing stored
}
[Fact] public async Task SaveToRowRefusesOverBudget() { /* PlateAdmissionBytes 3_000_000 / 2_000_000 → refusal text starts "Tile names: these plates would need 75.4 MiB" */ }
[Fact] public async Task SaveToRowSendsNoProgramCommand() { /* no sent body has "target":"program", no graphics.group.trigger, no graphics.instance.trigger */ }
[Fact] public async Task SaveWhileOnAirSaysShowAgain() { /* a plate on Program → message == GraphicsOperateWords.TileNamesLookShowAgain */ }
[Fact] public async Task DeleteRefusesADesignPinnedAsTheTileNamesCompact() =>
    Assert.Equal("This design is in the playlist. Used by: Tile names.", (await service.DeleteAsync(compactId)).Message);
[Fact] public async Task EnsureInstalledReinstallsTheTileNamesCompactDesign() { /* new epoch, empty catalog → graphics.template.install sent for both full and compact design versions */ }
[Fact] public void EvictionKeepsTheCompactPin() { /* GraphicsDesignEviction never removes the TileCompact version */ }
[Fact] public async Task DesignerSaveToPlaylistNeverRepinsTheTileNamesRow() { /* workflow.SaveToPlaylistAsync on a linked design → Ok == false, row unchanged, message names "Save to Tile names" */ }
```
- [ ] **Step 2: Run** `--filter "FullyQualifiedName~GraphicsTileNamesDesignsTests|FullyQualifiedName~GraphicsDesignServiceTests"`. Expected: the new tests FAIL.
- [ ] **Step 3: Implement.** `DuplicateAsync` drops `TileName`, so a duplicate is a free design. `DeleteAsync` of a linked design that the row does not pin clears the partner's link in the same write.
- [ ] **Step 4: Run the filter above plus `GraphicsDesign`, `GraphicsTileNames` and `GraphicsPlayoutTileNames`; confirm everything passes.**
- [ ] **Step 5: Commit** the files above with message `Tile names (W3): open, switch and save the linked full and compact designs`, ending with the trailer.

### Task 3.5: Designed plates on air; "Start from a look"; docs

Model tier: opus. Reviewer: opus.

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.Update.cs` (`TileLookChangedOnAir`, lines 51-58)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.TileNames.cs` (Ensure sends `tile` from the pinned pair; `ArmTiedRowsAsync` creates plates on the pinned pair)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsTileNamesLook.cs` (`Signature` includes `TileCompact`; new `FromLook`)
- Modify: `docs/reference/graphics-playout.md` (section "Tile names row": a new paragraph "Designing tile names (W3)")
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsPlayoutTileNamesTests.cs`, `GraphicsTileNamesLookTests.cs`

**Interfaces:**
- Consumes: Task 3.1 `Templates`, Task 3.4 pins.
- Produces:
  - `TileLookChangedOnAir` is also true when `instance.TemplateVersion` differs from the pair's version for that template, or when `tile.CompactTemplateVersion != pair.CompactVersion`. A new design version is a look change: Show again.
  - `GraphicsTileNamesLook.FromLook(GraphicsPlaylistRow row, NativeGraphicsTemplate packFull) : GraphicsPlaylistRow` sets the pack's full template and `TileCompact = null`, and keeps colours, placement, size and motion.
  - `GraphicsTileNamesLook.StartFromLookNote = "Picking a look replaces the designed plates on this row. Your designs stay under Your designs."`

- [ ] **Step 1: Write the failing tests.**
```csharp
[Fact] public async Task HiddenPlatesAreRecreatedOnTheDesignedPairAfterSave() { /* not on air: remove + create with templateId = full design, tile.compactTemplateId/Version = compact design */ }
[Fact] public async Task ANewDesignVersionOnAirIsALookChangeAndUpdateIsRefusedWithShowAgain() {
    // plate drawn with design v3; row now pins v4
    Assert.True(playout.RowDesignChangedOnAir("tile-names"));
    Assert.Equal(GraphicsOperateWords.TileNamesLookShowAgain, (await playout.UpdateRowOnAirAsync("tile-names")).Reason);
    Assert.DoesNotContain(Sent, c => c.Body.Contains("\"target\":\"program\"")); }
[Fact] public async Task PaletteChangeOnADesignedPlateStillGoesOutOnUpdate() { /* BrandOverrides edited → amber, Update sends graphics.instance.update target program with palette */ }
[Fact] public async Task ACompactDesignVersionChangeOnAirIsALookChange() { /* tile.CompactTemplateVersion 2 vs pair 3 → TileLookChangedOnAir */ }
[Fact] public void FromLookClearsTheCompactPinAndKeepsTheStyle() { /* TileCompact null; Placement, BrandOverrides, Motion unchanged; TemplateId = pack full */ }
[Fact] public void SignatureChangesWhenOnlyTheCompactPinChanges() { }
[Fact] public async Task ShowAfterHideCreatesPlatesInTheNewDesign() { /* Hide, Show → creates carry the v4 full and compact */ }
```
- [ ] **Step 2: Run** `--filter "FullyQualifiedName~GraphicsPlayoutTileNamesTests|FullyQualifiedName~GraphicsTileNamesLookTests"`. Expected: the new tests FAIL.
- [ ] **Step 3: Implement.** Write the docs paragraph: "Design tile names…" entry points, the two linked designs, the contract and budget refusals (quote the copy from Task 3.3), the on-air rule (a new design waits for Hide and Show; colours and text follow Update), and Start from a look.
- [ ] **Step 4: Run the filter above plus `GraphicsTileNames`, `GraphicsEditRoundTrip` and `GraphicsDesign`; confirm everything passes.**
- [ ] **Step 5: Commit** with message `Tile names (W3): designed plates on air follow the Update rule; Start from a look`, ending with the trailer.

### Task 3.6: The show graphics file carries the pinned designs and their link

Model tier: sonnet. Reviewer: sonnet.

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowExport.cs` (lines 82-83: collect refs with `row.TemplateRefs()`)
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsShowPackage.cs` (the package design record gains `TileName`, written only when set)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShowImportPlanner.cs` (`Remap` maps `TileCompact` through the design map; the partner id is remapped through the same old-to-new design id map; a link whose partner is skipped or not in the package is dropped with a note)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsShowPackageWriterTests.cs`, `GraphicsShowPackageReaderTests.cs`, and the existing import planner test file (`grep -l GraphicsShowImportPlanner native-shell/CoreVideoPro.MediaCore.Tests`)

**Interfaces:** Consumes Task 3.1. Produces nothing new for later tasks.

- [ ] **Step 1: Write the failing tests.**
```csharp
[Fact] public async Task ExportCarriesBothTileNameDesignsAndTheLink() { /* package has templates/<full>@v and templates/<compact>@v; designs[] has tileName {variant, partnerDesignId} for both */ }
[Fact] public async Task ImportAsNewRemapsTheCompactPinAndThePartnerIds() { /* both designs get new ids; row.TileCompact.TemplateId == new compact id; full.TileName.PartnerDesignId == new compact DesignId */ }
[Fact] public async Task ImportSameContentKeepsTheExistingPairAndPins() { }
[Fact] public async Task ImportSkippingTheCompactDesignDropsTheLinkWithANote() { /* note text: "Tile names: the compact plate design was skipped, so the row uses its look's own compact plate." and row.TileCompact == null */ }
```
- [ ] **Step 2: Run** the three test classes. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run all `GraphicsShow*` tests; confirm they pass.**
- [ ] **Step 5: Commit** with message `Tile names (W3): show graphics files carry the designed plates`, ending with the trailer.

### Task 3.7: Operator entry points, Designer Full/Compact tabs, probe and screenshots

Model tier: sonnet. Reviewer: opus (UI plain path).

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.TileNames.cs` (row menu and Manage button "Design tile names…")
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsBuilderControl.Packs.cs` (look editor: a "Design tile names…" button; the looks heading reads "Start from a look" with `StartFromLookNote`; a pick calls `GraphicsTileNamesLook.FromLook`)
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsDesignerControl.cs` (a tab strip shown only while `GraphicsTileNamesDesigns.CurrentVariant` is not null: "Full plate" / "Compact plate"; in tile mode the save action reads "Save to Tile names" and calls `SaveToRowAsync`; the Designer status line shows refusals)
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsDesigns.cs` (construct and expose `GraphicsTileNamesDesigns TileNamesDesigns`)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsPlayoutActions.cs` and `contracts/control.manifest.json` (a new UI-only action `local.graphics.tileNames.design [variant]` follows the `local.*` pattern; regenerate with `node contracts/generate.mjs`; Mac blocked in `contracts/control.platforms.json`)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsWorkspaceLayoutProbe.cs` (new check `tile-names-designer`)
- Modify: `docs/reference/graphics-playout.md` (entry points and probe name)

**Interfaces:**
- Consumes: Task 3.4 `GraphicsTileNamesDesigns`, Task 3.5 `FromLook`, `StartFromLookNote`.
- Produces: automation ids `TileNamesDesignButton`, `DesignerTileVariantFull`, `DesignerTileVariantCompact` and `DesignerSaveToTileNames`, used by the Task 6.2 probe.

- [ ] **Step 1: Write the failing probe check** `tile-names-designer` in `GraphicsWorkspaceLayoutProbe`, against an isolated document holding a Tile names row on `news-signal-tile-name`:
  1. Invoke `TileNamesDesignButton`. The Designer opens with tab "Full plate" selected, and the document has 2 linked designs.
  2. Select `DesignerTileVariantCompact`. The draft's template id is the compact design.
  3. Edit a layer colour, switch to Full and back. The compact edit is still in the draft (`Scratch != null`).
  4. Press `DesignerSaveToTileNames`. The row has `TemplateId` = full design and `TileCompact` = compact design, and the status reads `"Saved. Tile names use the new design now."`.
  5. Remove the `name` variable and save. The status starts with `"Tile names: the plate needs a text variable called name"`, and the row pins are unchanged.
  6. Pick a pack look in the look editor. `TileCompact` is null and the note `StartFromLookNote` is visible.
  7. Capture `tile-names-designer-full.png`, `tile-names-designer-compact.png` and `tile-names-designer-refusal.png` at 1600x900 and 1360x768. Contrast of the tab text is at least 4.5:1, and all actions fit the page.
- [ ] **Step 2: Build the shell (Release) and run the layout probes into a fresh directory.** Expected: graphics FAILS on `tile-names-designer`.
- [ ] **Step 3: Implement the UI.** Keyed in-place updates; the tab strip is built once and its visibility toggled.
- [ ] **Step 4: Run the WinUI tests (`--filter FullyQualifiedName~GraphicsDesign`, with the WinUI flags) and the layout probes into a new fresh directory.** Expected: all four probes pass. Inspect the six PNGs.
- [ ] **Step 5: Commit** the files above plus the regenerated contract outputs that `node contracts/generate.mjs` lists, with message `Tile names (W3): Design tile names… opens the Designer on the full and compact plates`, ending with the trailer.

---

## W5 Data-bound row thumbnails

### Task 5.1: Core thumbnail cache sized for picture tiles and people

Model tier: opus. Reviewer: opus.

**Files:**
- Modify: `native/src/graphics/GraphicsInstanceThumbnails.h`, `.cpp`
- Modify: `native/src/rpc/JsonRpcServer.cpp` (lines 140-170: the fetch answer bound is unchanged at 16 keys; assert the reply size)
- Modify: `docs/reference/graphics-playout.md` ("Row thumbnails": the new figures)
- Test: `native/tests/GraphicsInstanceThumbnailsTest.cpp`

**Interfaces:**
- Produces:
  - `kMaxWidth = 256`, `kMaxHeight = 144`, `kMaxPngBytes = 32 * 1024`.
  - `kFallbackBoxes = {{256,144},{160,90},{120,68}}`.
  - `kMaxSubjects = 32`, `kMaxCached = 48`. `kMaxPending = 8` and `kMaxFetchKeys = 16` are unchanged.
  - Subject ids are `row-<rowId>` (unchanged) and `person-<rowId>-<12 hex>` (new; the core treats both as opaque strings).
  - Worst fetch reply: 16 × base64(32 KiB) = 699,072 B of pixels, bounded below 768 KiB.

- [ ] **Step 1: Update and add the failing tests.**
  - Rename `PublishesAtMostSixteenSubjectsNewestFirst` to `PublishesAtMostThirtyTwoSubjectsNewestFirst` (submit 33 subjects; the snapshot has 32, and the oldest is gone).
  - `CapIsSixteenKiBAndTheBudgetIsChargedBase…` becomes `CapIsThirtyTwoKiBAndTheBudgetIsChargedBase64Bytes`.
  - `SizeIsBoundedToTheRowBox` expects at most 256x144.
  - `OversizedRenderIsRedrawnSmallerUntilItFits` walks the three new boxes.
  - `WorstCaseSnapshotWithSixteenMaxSizeThumbnailsIsBounded` uses 32 subjects at 256x144.
  - New `FetchReplyOfSixteenMaxSizePicturesStaysUnder768KiB`: serialize the `graphics-template-thumbnail-fetch` success body for 16 ready 32 KiB pictures; `size() < 786432`.
  - New `LibraryThumbnailSizeIsUnchanged` stays green (320x180 library thumbnails).
- [ ] **Step 2: Build and run each test by exact name; confirm the changed ones fail.**
- [ ] **Step 3: Implement the constants and anything that reads them.** The package worker renders at the new box; nothing touches the render thread or coreMutex.
- [ ] **Step 4: Run all 17 `GraphicsInstanceThumbnails.*` tests by exact name, plus `GraphicsBuiltInPacks` thumbnail tests; confirm they pass.** Check the exe size first.
- [ ] **Step 5: Commit** with message `Thumbnails (W5): 256x144 pictures, 32 subjects, 32 KiB cap, bounded fetch reply`, ending with the trailer.

### Task 5.2: Shell thumbnails show what Show would put on air, per row and per person

Model tier: opus. Reviewer: sonnet.

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsRowThumbnails.cs`
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsRowThumbnailsTests.cs`

**Interfaces:**
- Consumes: Task 5.1 limits; Task 3.1 `Templates` (a designed Tile names row thumbnails its full design automatically).
- Produces:
  - `public const int MaxPeople = 16;` while `MaxRows = 16` is unchanged.
  - `public Func<GraphicsPlaylistEntry?>? ProgramSubject { get; set; }`. A Guest row's representative entry is the Program subject's entry when it belongs to that row, else the first routed entry, else the row itself. This is the entry the LT button and `graphics.playIn` without a source use.
  - `public void RequestPeople(IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)> people)` (debounced like `Request`). The subject is `SubjectForPerson(rowId, sourceId) = "person-" + rowId + "-" + sha256(sourceId)[:12]`, and the body is `RequestFor(row, ...)` with that entry as representative. For a Tile names row it is the plate's full template with that person's name and title.
  - `public byte[]? PersonBytes(string rowId, string sourceId)` and `public event Action<string, string>? PersonThumbnailChanged` (rowId, sourceId).
  - `public bool IsSample(string rowId)`: true for a Tile names row thumbnailed with `SampleTileName` because nobody is named. The rail labels it "Sample".
  - `retainSubjects` names row and person subjects together.

- [ ] **Step 1: Write the failing tests.**
```csharp
[Fact] public async Task GuestRowThumbnailsTheProgramSubjectNotTheFirstGuest() { /* entries [ada, grace], ProgramSubject = grace → body fields.name == "Grace Hopper" */ }
[Fact] public async Task PeopleGetTheirOwnSubjectsAndPictures() { /* RequestPeople([(guest, ada),(guest, grace)]) → two bodies with subjectId person-guest-<hash>; after a fetch, PersonBytes(guest, ada) != null and PersonThumbnailChanged raised once each */ }
[Fact] public async Task RowsAndPeopleTogetherNeverExceedTheCoreSubjectCap() { /* 20 rows + 20 people → at most 16 row bodies + 16 person bodies; retainSubjects lists exactly those 32 */ }
[Fact] public async Task ATileNamesRowWithNobodyNamedIsASample() { /* FirstTilePlate null → IsSample true; after a plate exists → false and a new body with the real name */ }
[Fact] public async Task ARenameOfTheProgramSubjectRequestsANewKey() { }
[Fact] public async Task PeopleLeavingProgramArePruned() { /* RequestPeople([]) → the person subjects leave retainSubjects; PersonBytes null; PersonThumbnailChanged raised */ }
```
- [ ] **Step 2: Run** `--filter FullyQualifiedName~GraphicsRowThumbnailsTests`. Expected: the new tests FAIL.
- [ ] **Step 3: Implement.** Reuse one loop and one fetch path. Person and row subjects share `_images` by key, so a person whose picture matches a row's is fetched once.
- [ ] **Step 4: Run all 34 existing tests plus the new ones; confirm they pass.**
- [ ] **Step 5: Commit** with message `Thumbnails (W5): pictures show the Program subject and each person on air`, ending with the trailer.

### Task 5.3: View model feeds people on Program and refreshes on data changes

Model tier: sonnet. Reviewer: sonnet.

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsPlayout.cs` (lines 72-96: set `ProgramSubject = () => ProgramSubjectGuestEntry`; call `RequestPeople` from `RefreshGuestEntries`, `RefreshTileNames` and on Program scene change; raise `GraphicsPersonThumbnailChanged` on the UI thread)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsThumbnailImageCache.cs` (decode at the new size; key by thumbnail key)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsShotThumbnailsTests.cs` (new)

**Interfaces:**
- Consumes: Task 5.2.
- Produces:
  - `StudioViewModel.GraphicsPeopleOnProgram : IReadOnlyList<(string RowId, GraphicsPlaylistEntry Entry)>`. These are the Guest row entries routed in the Program scene (`GuestEntriesRoutedIn(ActiveSceneId)`), plus Tile names plates whose W2 `TileState` is `shown`. The Guest entries come first, at most 16.
  - `event Action<string, string>? GraphicsPersonThumbnailChanged` (rowId, sourceId), always raised on the UI thread.

- [ ] **Step 1: Write the failing tests.** `PeopleOnProgramFollowTheProgramScene` (a cut changes the list; Preview changes do not). `PeopleOnProgramAreRequestedOnceAndPrunedOnCut`. `PersonPictureEventsArriveOnTheUiThread`.
- [ ] **Step 2: Run them with the WinUI flags.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them plus `GraphicsTileNamesChipTests`; confirm they pass.**
- [ ] **Step 5: Commit** with message `Thumbnails (W5): the shell asks for the people on Program`, ending with the trailer.

---

## W4 Graphics rail rethink

Plan for Direction A (spec, "Structure of A"). **Task 4.1 is the owner's pick and is binding.** If the owner picks B (layer stack with live switches), Tasks 4.2 to 4.8 still apply unchanged: they are direction-neutral components (sections, tally, people on this shot, key preview, picture tile, switches, data cards). Tasks 4.9 and 4.10 (assembly and probe) are then re-planned for B before they start. Width rules, keyboard and automation names do not change in either direction.

### Task 4.1: Owner pick between Direction A and B (gate)

Model tier: coordinator (no code). Reviewer: none.

- [ ] **Step 1:** The mockup agent's clickable HTML (A and B, real Studio tokens) is shown to the owner through the pick-one tool, as in memory "Owner rulings 2026-09-19: ask via pick-one tool".
- [ ] **Step 2:** Record the ruling, verbatim with its timestamp, in `.superpowers/sdd/programme-final/all-rulings.md` and in `docs/reference/graphics-playout.md` (a new "Rail rethink (W4)" heading). Spec: "If no pick arrives while other work runs out, build A and record the ruling."
- [ ] **Step 3:** If B is picked, re-plan Tasks 4.9 and 4.10 before dispatching them.
- [ ] **Step 4: Commit** the two docs with message `Rail rethink (W4): owner pick recorded`, ending with the trailer.

### Task 4.2: Sections and tile tally (pure)

Model tier: sonnet. Reviewer: sonnet.

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsRailSections.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsOperateWords.cs` (headers)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsRailSectionsTests.cs`

**Interfaces:**
- Produces:
  - `public enum GraphicsRailSection { ForThisShot, Show, Branding, Data }`.
  - `static GraphicsRailSection GraphicsRailSections.SectionOf(GraphicsPlaylistRow row)`:
    - `TileNames` → `ForThisShot`.
    - `Logo`, `LiveBug`, `Sponsor` → `Branding`.
    - `Feed != null` (Q&A, Headline), `DataBinding != null` (tables, crawls, remote feeds) or `Clock != null` (countdowns keep their transport) → `Data`.
    - Everything else (Guest, Title, names lists, Web page, Caption) → `Show`.
  - `public enum GraphicsTileTallyKind { None, Cued, OnAir, Armed, Held }`.
  - `public sealed record GraphicsTileTally(GraphicsTileTallyKind Kind, bool Changed, string AirTime, string HidesIn, bool Pending, string Refusal)`.
  - `static GraphicsTileTally GraphicsRailSections.TallyOf(GraphicsPlayoutService playout, NativeGraphicsState state, GraphicsPlaylistRow row, DateTimeOffset now)`. Move the predicates the row card uses today into this method; do not copy them. These are the row state in `GraphicsPlayoutControl.Cards.cs`, `TileRowState`, `RowDirtyOnAir`, `IsPending`, `Refusal(rowId)` and `GraphicsAirClock` / `GraphicsRailText` for the times. The card then calls it, so the old rail and the new rail cannot disagree.
  - Words: `ForThisShotHeader = "FOR THIS SHOT"`, `ShowHeader = "SHOW"`, `BrandingHeader = "BRANDING"`, `DataHeader = "DATA"`. Keep `OnAirHeader`, `ShotLayoutsHeader` and `EditHeader`. `ShowGraphicsHeader` stays until Task 4.9 removes its last use.

- [ ] **Step 1: Write the failing tests.** One `[Theory]` row per kind for `SectionOf`. Tally tests: on Program → `OnAir` with `AirTime` `"0:42"`; cued → `Cued`; dirty on air → `Changed`; armed Tile names → `Armed`; held → `Held`; hides-in armed → `HidesIn` `"hides in 5s"`; pending → `Pending`; refusal text verbatim.
- [ ] **Step 2: Run them; expect a compile failure.**
- [ ] **Step 3: Implement, and switch `GraphicsPlayoutControl.Cards.cs` to `TallyOf`.**
- [ ] **Step 4: Run the new tests, `GraphicsRailTextTests` and the WinUI `GraphicsTileNamesChipTests`; then run the layout probes into a fresh directory.** Expected: all pass; the old rail is unchanged.
- [ ] **Step 5: Commit** with message `Rail (W4): one section and tally projection for every rail`, ending with the trailer.

### Task 4.3: The people on this shot (pure, consumes W2)

Model tier: sonnet. Reviewer: sonnet.

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsShotPeople.cs`
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsShotPeopleTests.cs`

**Interfaces:**
- Consumes: W2 `GraphicsTilePerson` (`TileState`); Task 5.3's people list shape.
- Produces:
  - `public sealed record GraphicsShotPerson(string SourceId, string Name, string Title, string Origin, string TileState, bool PlateDrawn, string? GuestRowId, bool LowerThirdOnAir, IReadOnlyList<string> Flags)`.
  - `static IReadOnlyList<GraphicsShotPerson> GraphicsShotPeople.OnProgram(IReadOnlyList<GraphicsTilePerson> tilePeople, IReadOnlyList<GraphicsPlaylistEntry> guestEntriesOnProgram, Func<string, bool> lowerThirdOnAirFor)`. People whose `TileState` is `shown` or `one-up` (on Program) or who have a Guest entry routed on Program, in slot order. A person with no name is listed with `Name = ""`, and the rail offers Fix name.
  - `static string GraphicsShotPeople.Summary(IReadOnlyList<GraphicsShotPerson> people, bool namesOn, bool rowUp)` returns exact copy:
    - no people: `"Nobody on screen to name."`
    - names on and the row drawn: `"{n} named on screen."`
    - names on and the row not up: `"Name people on screen is on for this scene. Tile names are hidden: press Show names."`
    - names off: `"Name people on screen is off for this scene."`

- [ ] **Step 1: Write the failing tests** for each summary string, solo (one person, `shown`), two-up, a person with a Guest entry but no plate (`TileState` `""`), a `lower-third` person (`LowerThirdOnAir` true), and slot order.
- [ ] **Step 2: Run; expect FAIL.** **Step 3: Implement.** **Step 4: Run; expect PASS.**
- [ ] **Step 5: Commit** with message `Rail (W4): the people on this shot`, ending with the trailer.

### Task 4.4: Core live key preview, leased (native)

Model tier: opus. Reviewer: opus.

**Files:**
- Create: `native/src/modules/GraphicsKeyPreview.h` (lease clock and throttle, pure and testable)
- Modify: `native/src/modules/Interfaces.h` (`CompositorRenderPlan::graphicsKeyPreview` bool, beside `graphicsKeyReadback` at line 691)
- Modify: `native/src/core/MediaCore.cpp` (the new command `set-graphics-key-preview-demand {leaseMs}` beside `set-source-preview-demand` at line 1353; the plan flag at line 6200; the snapshot `graphicsKeyPreview {state, width, height}`)
- Modify: `native/src/modules/D3D11CompositorAdapter.cpp` (`renderGraphicsKeyPreview` after `renderGraphicsKeyPass` at line 572: a 480x270 BGRA target cleared to 0,0,0,0, drawing only the layers `graphicsKeyLayerSelected` accepts, with backdrops off as in the key pass; exported through `D3DDecoupledExport` with `Creation::Deferred`, label `graphics-key-preview`)
- Modify: `native/src/core/Protocol.h` (the command type and the fact `graphics-key-preview-shared-texture {sharedHandleHex, width, height, frameNumber, epoch}`)
- Modify: `docs/reference/ndi-graphics-key.md` (a section "Studio key preview") and `docs/reference/shared-texture-export-cost.md` (one line: the preview exporter is Deferred)
- Test: `native/tests/GraphicsKeyPreviewTest.cpp` (new)

**Interfaces:**
- Produces:
  - Command `set-graphics-key-preview-demand {leaseMs: 1..3000}` answered `graphics-key-preview-demand-leased`. With `leaseMs: 0` it releases at once.
  - Snapshot `graphicsKeyPreview: {state: "off"|"starting"|"live"|"unsupported", width: 480, height: 270}`.
  - The fact is published on the same path as the source preview shared textures.
  - The preview renders at most every second Program frame (30 Hz at 60), and only while leased. With nothing on Program it exports one transparent frame, then skips drawing until a graphic is on Program. On Mac and stub backends the state is `unsupported`.

- [ ] **Step 1: Write the failing tests.**
```cpp
TEST(GraphicsKeyPreview, IdleCostsNothing)                    // no lease → plan.graphicsKeyPreview false; no target or exporter allocated (test access counts)
TEST(GraphicsKeyPreview, LeaseExpiresAfterThreeSeconds)       // lease 3000 at t=0; renewals stop; flag true at t=2999 ms, false at t=3001 ms
TEST(GraphicsKeyPreview, LeaseIsCappedAtThreeSeconds)         // leaseMs 60000 → treated as 3000
TEST(GraphicsKeyPreview, RendersEverySecondProgramFrame)      // 60 frames leased → 30 preview renders
TEST(GraphicsKeyPreview, DrawsOnlyGraphicsInstanceLayers)     // uses graphicsKeyLayerSelected: a video layer never selected
TEST(GraphicsKeyPreview, NothingOnAirExportsOneTransparentFrameThenSkips)
TEST(GraphicsKeyPreview, ExporterIsCreatedDeferred)           // D3DDecoupledExportTestAccess: Creation::Deferred
```
- [ ] **Step 2: Build and run each by exact name; expect FAIL.**
- [ ] **Step 3: Implement.** Releasing the target and exporter when a lease expires happens on the next tick, never by creating a device on the render thread. Program pass work and order are unchanged.
- [ ] **Step 4: Run the new tests plus every `GraphicsKey*`, `ProgramFramePreview*` and `D3DDecoupledExport*` test by exact name; confirm they pass.** Then run the render-cost evidence: `python scripts/qa/render-work-cost.py` (or the probe it documents) with the lease on and off over 60 s on the fake engine. Record the render tick p99 delta in the commit message. A delta above 0.5 ms at 1080p60 blocks the task: report it, do not commit.
- [ ] **Step 5: Commit** with message `Rail (W4): leased live graphics key preview from the core`, ending with the trailer.

### Task 4.5: ON AIR section: key preview surface, count, Hide all; the lease

Model tier: sonnet. Reviewer: opus.

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/GraphicsKeyPreviewLease.cs` (renews `set-graphics-key-preview-demand {leaseMs:3000}` once per second while `Active`; sends `leaseMs:0` on stop; stops on core epoch change, `Studio = null`, rail collapsed, Studio tab not active, or shell window minimized)
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailOnAir.cs` (a 16:9 `VideoSurfaceHost` bound to `graphics-key-preview:<epoch>` over a checkerboard, the "N on air · N cued · N armed" count, and Hide all, which is today's Clear all through `GraphicsPlayoutActions.InvokeFromOperatorAsync`, keeping the Ctrl+Shift+F12 confirm; plus the existing ON AIR chips under the picture, from `GraphicsOnAirStripControl`)
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/MediaCoreBridgeService.cs` (raise `GraphicsKeyPreviewTextureReceived`; find the source-preview texture event and mirror it)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsKeyPreviewLeaseTests.cs`

**Interfaces:**
- Consumes: Task 4.4 command, fact and snapshot.
- Produces: `GraphicsRailOnAir` control (`Studio` dependency property), AutomationId `RailKeyPreview`. The honest states are:
  - `unsupported`: `"Live key preview is not available on this computer."`
  - `starting`: `"Starting the key preview…"`
  - nothing on Program: the checkerboard with `"Nothing on air"`.

- [ ] **Step 1: Write the failing tests:** `KeyPreviewLeaseRenewsOncePerSecondWhileActive`, `KeyPreviewLeaseStopsWhenRailCollapsesOrTabLeaves` (each of the four conditions sends `leaseMs:0` once, then nothing), `KeyPreviewLeaseRestartsOnANewEpochOnlyIfStillActive`, `KeyPreviewLeaseNeverRunsOnTheUiThread`.
- [ ] **Step 2: Run with the WinUI flags; expect FAIL.** **Step 3: Implement.** **Step 4: Run; expect PASS.**
- [ ] **Step 5: Commit** with message `Rail (W4): ON AIR shows the live key preview while the rail is visible`, ending with the trailer.

### Task 4.6: The picture tile

Model tier: sonnet. Reviewer: opus (plain path and keyboard).

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailTile.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailLook.cs` (tile tokens: radius 8; a 2 px tally border, red/green/amber from `StudioBrushes`; a name strip at 12/11 px)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ProductionOutputPreferencesStore.cs` (`GraphicsRailLayout.TileColumns(double contentWidth) => Math.Clamp((int)((contentWidth + 8) / 168), 2, 3)`)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsRailTileTests.cs`

**Interfaces:**
- Consumes: Task 4.2 `TallyOf`, Task 5.2 `Bytes` / `IsSample`, `GraphicsThumbnailImageCache`.
- Produces: `sealed class GraphicsRailTile : UserControl` with `Bind(GraphicsPlaylistRow row, GraphicsTileTally tally, byte[]? picture, bool sample)`. Binding writes in place; the tile rebuilds only when the row structure changes. Behaviour:
  - Click or Enter/Space toggles through `GraphicsPlayoutActions.InvokeFromOperatorAsync(studio, root, "graphics.row.toggle", rowId)`.
  - Ctrl+click or Ctrl+F cues (`graphics.toPreview`). A cued tile shows a corner ✕ (`graphics.preview.remove`).
  - The F-key is printed on the tile (existing `GraphicsRailLook.Tile` tag).
  - On air shows the m:ss time on air or "hides in Ns" over the picture. Amber Update is a filled button on the tile when `Changed` (`graphics.row.update`).
  - The ✎ button (or F2 on a focused tile) opens an inline TextBox over the name strip for the row's first typeable field (`GraphicsRowFields.Typeable`). Enter saves through the same save path EDIT uses; Escape cancels. Saving never changes Program; an on-air row turns amber.
  - Menu key or right-click opens the existing row menu builder.
  - Sample badge "Sample". An honest placeholder (WEB / CC / TILES or the empty well) when there is no picture.
  - AutomationId `rail-tile-<rowId>`; Name `"{row.Name}, {state words}, {hotkey}"`.

- [ ] **Step 1: Write the failing tests:** `TileColumnsAreTwoAt300ThreeAt560`, `ClickTogglesThroughTheOperatorPath` (fake `GraphicsPlayoutActions.Surface` records `graphics.row.toggle [rowId]`), `CtrlClickCues`, `InlineEditSavesTheFirstTypeableFieldAndNeverSendsProgram`, `EscapeCancelsTheInlineEdit`, `BindKeepsTheSameElementsForAStateOnlyChange` (reference equality of the children after a tally change), `AutomationNameCarriesStateAndHotkey`.
- [ ] **Step 2: Run with the WinUI flags; expect FAIL.** **Step 3: Implement.** **Step 4: Run; expect PASS.**
- [ ] **Step 5: Commit** with message `Rail (W4): the picture tile`, ending with the trailer.

### Task 4.7: FOR THIS SHOT section

Model tier: sonnet. Reviewer: sonnet.

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailShot.cs`
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsRailShotTests.cs`

**Interfaces:**
- Consumes: Task 4.3 `GraphicsShotPeople`, Task 5.3 `GraphicsPeopleOnProgram` / `GraphicsPersonThumbnailChanged` / `PersonBytes`, and W2 `SetSceneNames`.
- Produces: `GraphicsRailShot` (`Studio` dependency property). It shows:
  - One row per person on Program: their person thumbnail; their name and title; "Show name" (`graphics.playIn [guestRowId, sourceId]` through the operator path), which becomes Hide when their lower third is on air. A person with no name gets "Fix name…", which uses the existing `TileNameFixField` dialog.
  - The `Summary` line.
  - A ToggleSwitch "Name people on screen" (AutomationId `RailShotNamesSwitch`) bound to the Program scene's tie, which calls `SetSceneNames(ActiveSceneId, on)`.
  - A note under the switch: `"Changes apply from the next cut into {scene}."`
  - "Show names" / "Hide names" toggling the Tile names row (`graphics.row.toggle`).
  - Rows are keyed by source id and written in place (as in `GraphicsPlayoutControl.TilePeople.cs`).

- [ ] **Step 1: Write the failing tests:** `ShowNameShowsThatPersonsLowerThirdThroughTheOperatorPath`, `TheSwitchEditsTheProgramScenesTieAndNeverProgram` (no Program-targeted command sent), `RowsAreKeyedAndFocusSurvivesARefresh`, `NobodyOnScreenShowsTheSummaryOnly`.
- [ ] **Step 2: Run with the WinUI flags; expect FAIL.** **Step 3: Implement.** **Step 4: Run; expect PASS.**
- [ ] **Step 5: Commit** with message `Rail (W4): FOR THIS SHOT names the people on Program in one click`, ending with the trailer.

### Task 4.8: BRANDING switches and DATA cards

Model tier: sonnet. Reviewer: sonnet.

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailBranding.cs`. One ToggleSwitch per Branding row, labelled with the row name and its F-key. The switch reflects the core state only (on = `TallyOf.Kind is OnAir or Held`), never an optimistic local value. Toggling sends `graphics.row.toggle`, and a refusal snaps the switch back and shows the reason.
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailData.cs`. A card per Data row, reusing the existing data UI by moving it, not copying it: the Q&A approval queue with its waiting count from `GraphicsPlayoutControl` (Q&A row); Load / Publish data and the crawl transport from `GraphicsPlayoutControl.Data.cs` and `.Feeds.cs`; the countdown transport; each card's Show/Hide and amber Update.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsRailBrandingTests.cs`

**Interfaces:** Consumes Task 4.2. Produces both controls (`Studio` dependency property).

- [ ] **Step 1: Write the failing tests:** `SwitchFollowsCoreStateNotTheClick` (a click with no state change leaves the switch off), `RefusalSnapsTheSwitchBackAndShowsTheReason`, `QaCardShowsTheWaitingCount`.
- [ ] **Step 2: Run; expect FAIL.** **Step 3: Implement.** **Step 4: Run; expect PASS.**
- [ ] **Step 5: Commit** with message `Rail (W4): branding switches and data cards`, ending with the trailer.

### Task 4.9: Rail assembly (Direction A) and the step key

Model tier: opus. Reviewer: opus. Re-plan this task first if Task 4.1 picked B.

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailControl.cs`. The scroller holds, top to bottom: `GraphicsRailOnAir`, `GraphicsRailShot` (shown when the show has a Tile names row or a Guest row), SHOW (a `GraphicsRailTile` grid with `TileColumns` columns), BRANDING and DATA (collapsed when empty), SHOT LAYOUTS (the existing cards), and EDIT. EDIT is collapsed until a tile's ✎ selects a row. It keeps today's quick fields and More in Manage. Keep the 44 px tally column, the grip, the clamp, the blocked state, the footer and every probe hook. `SectionHeadersForProbe` returns the new order.
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.cs`. Rail mode stops drawing the row list; Manage mode is unchanged.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsHotkeyRouter.cs` (the step key)
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ProductionOutputPreferencesStore.cs` (`GraphicsRailStepKeyEnabled`, default false, an additive preference)
- Modify: `contracts/control.manifest.json` (new `graphics.show.next`: "Show next graphic", the step behaviour; Mac blocked in `control.platforms.json`), then run `node contracts/generate.mjs` and update the mac-shell-tests counts the generator reports
- Modify: `docs/reference/graphics-playout.md` (replace the rail description in "The operator model" with the new sections; keep the vocabulary, colours and keys) and the `CLAUDE.md` reference-table row for graphics-playout.md (section names only)
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsRailStepTests.cs`

**Interfaces:**
- Consumes: Tasks 4.2 to 4.8.
- Produces:
  - `graphics.show.next` / Ctrl+Space (only when `GraphicsRailStepKeyEnabled`; the rail title menu item "Step through Show with Ctrl+Space"). Each press is an explicit operator action. It hides the last stepped tile if it is still on Program, then shows the next SHOW tile in order. After the last tile it hides that tile and the footer reads `"End of the Show list."`. A refusal stops the step at that tile.
  - Probe section order: `ON AIR, FOR THIS SHOT, SHOW, BRANDING, DATA, SHOT LAYOUTS, EDIT`, with empty BRANDING, DATA and EDIT omitted.

- [ ] **Step 1: Write the failing tests:** `StepShowsTheFirstTileThenHidesItAndShowsTheNext`, `StepAtTheEndHidesTheLastAndSaysSo`, `StepIsOffByDefault`, `StepNeverActsWhileTheCoreIsReconnecting`.
- [ ] **Step 2: Run with the WinUI flags; expect FAIL.**
- [ ] **Step 3: Implement the assembly and the step key.** F1..F12, Ctrl+F, Shift+F1..F11, Ctrl+Shift+F12 and the Menu key are unchanged, and Shift+F10 is never a menu.
- [ ] **Step 4: Run the WinUI tests (graphics filter) and `node contracts/control-manifest.test.mjs`; confirm they pass.**
- [ ] **Step 5: Commit** with message `Rail (W4): the Studio graphics rail works with pictures (Direction A)`, ending with the trailer.

### Task 4.10: Studio layout probe for the new rail

Model tier: sonnet. Reviewer: opus (inspect captures).

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioWorkspaceLayoutProbe.cs` (`CheckGraphicsRailAsync`, from line 197)
- Modify: `docs/reference/studio-layout-fit.md` (the new captures)

**Interfaces:** Consumes Task 4.9.

- [ ] **Step 1: Rewrite and add the checks.** Keep the seeded rows at lines 209-225 and add a Tile names row, a table row and a Sponsor row. Required checks, each a `checks.Add` line plus a failure on violation:
  - `rail-section-order`: the order from Task 4.9.
  - `rail-tiles-fit-300`, `rail-tiles-fit-380`, `rail-tiles-fit-560`: every tile, its F-key tag, ✎ and tally border sit inside the rail, with 2, 2 and 3 columns; no horizontal scroll.
  - `rail-tile-tally`: on-air border `#E5433F`, cued `#22C86E`, changed `#E8A41F`.
  - `rail-focus-survives-state-refresh`: a focused tile keeps focus across `Observe(State(2))`.
  - `rail-key-preview-states`: each of the unsupported / starting / nothing-on-air words.
  - `rail-for-this-shot`: the summary and the switch for the probe's Program scene.
  - `rail-branding-switch-follows-core`.
  - `rail-contrast`: every text at least 4.5:1 on its own background, picture overlays included.
  - Keep the existing checks: `rail-collapse-keeps-tally`, `rail-greys-out-while-core-reconnecting`, `rail-removed-row-keeps-on-air-chip-with-hide`, `rail-releases-view-model-when-cleared`, the `rail-tile-names-*` checks and `source-menu-tile-names`.
  - Captures `rail/rail-a-300.png`, `rail-a-380.png`, `rail-a-560.png`, `rail-a-1360x768.png`, `rail-a-1904x1000.png` and `rail-a-collapsed.png`.
- [ ] **Step 2: Build the shell (Release) and run the layout probes into a fresh directory.** Fix product or probe until all four probes pass. A probe timeout is never widened to pass.
- [ ] **Step 3: Inspect every capture.** Report anything that reads as "the same list, tidier", the spec anti-goal, as a finding to the coordinator.
- [ ] **Step 4: Commit** with message `Rail (W4): layout probe and captures for the picture rail`, ending with the trailer.

---

## W6 Acceptance automation

### Task 6.1: Headless graphics acceptance probe: harness and plain path per kind

Model tier: opus. Reviewer: opus.

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/GraphicsAcceptanceProbe.cs` (+ `.Kinds.cs`)
- Modify: `native-shell/CoreVideoPro.WinUI/Program.cs` (`--verify-graphics-acceptance <native.exe> <report.json>`, `args.Length == 3`, `InitializeOptions.None`, verification log directory, `VerificationIsolation.Apply`, modelled on `--verify-designer-preview`)
- Create: `scripts/qa/graphics-acceptance.ps1` (`-NativeExe`, `-ReportDirectory`, fresh directory only, 600 s deadline, exit 1 on any failed case)
- Modify: `docs/reference/graphics-playout.md` ("Acceptance": what the probe proves and what stays the owner's)

**Interfaces:**
- Produces:
  - `GraphicsAcceptanceProbe.RunAsync(string nativePath, string reportPath)`. It starts its own core through `MediaCoreSupervisor` with `COREVIDEO_ZOOM_ENGINE_PATH` = `corevideo-zoom-engine-fake.exe` beside the native exe. It refuses with "Synthetic engine required; this probe must never join real Zoom" when that file is missing. The other environment variables are `COREVIDEO_FAKE_ENGINE_PARTICIPANTS=10`, `COREVIDEO_FAKE_NO_CHURN=1`, `COREVIDEO_FAKE_ENGINE_RES=2`, `COREVIDEO_ISOLATE_MONITORS=1` and `COREVIDEO_GRAPHICS_PACKS_DIR`.
  - It builds a `StudioViewModel` over `StudioStartupBootstrap.Create(new InMemoryProductionOutputPreferencesStore(), bridge, startInteractiveServices: false)` and drives everything through the control surface the HTTP `/invoke` route uses (`StudioControlSurface`; find its invoke method).
  - Report: `{passed, core, fakeEngine, cases:[{id, passed, detail}], unverified:[...]}`.
  - `Case(string id, Func<Task<string?>> run)`, where a null return means pass, plus `WaitForState(Func<NativeGraphicsState, bool>, TimeSpan)`.
- Kinds (14): Guest (follows Sources), Title, Logo, LIVE bug, Sponsor (with image), Names list, Countdown, Web page, Caption, Q&A question, Headline, Tile names, Data table, Data crawl.
- Plain path per kind, each step a case `"{kind}:{step}"`:
  - `open`: the row opens in its editor (builder or Designer) through the same entry Edit uses.
  - `edit-save`: a field edit saves, and the row keeps its kind, id, hotkey, slot and ties.
  - `show`: Program has the row (`ProgramRevision > 0`, `Visibility` not hidden) with the edited text in `ProgramFields`.
  - `edit-on-air`: the row is amber (`RowDirtyOnAir`) and Program text is unchanged.
  - `update`: Program text is new. Sampled every 50 ms for 1 s, `Visibility` is never `building-in` (no replayed entrance).
  - `hide`: off Program.
  - Web page and Caption use their own non-instance checks: the browser route present or absent, the caption cue sent.
  - A step that cannot be judged headlessly goes into `unverified` with the reason; it is never a pass.

- [ ] **Step 1: Write the harness and the 14 × 6 cases.** Build the shell (Release) and the native core (`npm run build:native-dev`). Run `powershell -NoProfile -File scripts/qa/graphics-acceptance.ps1 -NativeExe native/build-dev/corevideo-native.exe -ReportDirectory artifacts/test-results/gfx-acceptance-<stamp>`.
- [ ] **Step 2: Record every failing case.** A failure in product code goes to the coordinator as a defect: an issue plus a BACKLOG row, or a fix task, by the coordinator's choice. Never weaken an assertion to pass.
- [ ] **Step 3: Rerun until every case passes or is a coordinator-acknowledged defect.** Confirm that no file under `%LOCALAPPDATA%\CoreVideoPro` changed: hash the tree before and after, as in `7fcff1d`.
- [ ] **Step 4: Commit** the probe, `Program.cs`, the script and the docs with message `Acceptance (W6): headless plain path for every graphic kind against its own core`, ending with the trailer.

### Task 6.2: Names scenarios: solo, multi-up, designed plates, hand-over, no double names

Model tier: opus. Reviewer: opus.

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/GraphicsAcceptanceProbe.Names.cs`

**Interfaces:** Consumes Task 6.1's harness, W2 (tile states), Task 3.4 (`GraphicsTileNamesDesigns`).

Cases (ids are exact):
- `names:solo-full`: a solo scene with one fake participant routed and Show Tile names gives one plate with `Tile.Drawn`, `State == "shown"` and `Variant == "full"`.
- `names:two-up-full`: two drawn `full` plates.
- `names:nine-up-full` and `names:twelve-up-compact`, as the 9-up/12-up rule.
- `names:cut-takes-names`: a Take to a scene with nobody routed makes the row armed (`RowArmed`), with no drawn plate.
- `names:speaker-handover`: an Active speaker route change makes the old plate fade and the new one drawn within 1 s, with no Take.
- `names:lower-third-suspends`: a Guest lower third on Program while "Lower third hides tile names" is on suspends the group.
- `names:designed-plates`: `GraphicsTileNamesDesigns.OpenAsync` then `SaveToRowAsync` while hidden. The next Show draws plates whose `TemplateId` is the full design and whose `Tile.CompactTemplateId` is the compact design.
- `names:designed-on-air-show-again`: save a new design version while drawn. Update is refused with `TileNamesLookShowAgain`, and Program `TemplateVersion` is unchanged.
- `names:rename-waits-for-update`: a Fix name on a drawn plate turns the row amber with Program text unchanged; after Update the new name is on Program.

- [ ] **Step 1: Write the cases. Step 2: Run the script into a fresh directory. Step 3: Handle failures as in Task 6.1. Step 4: Commit** with message `Acceptance (W6): automatic names, designed plates and hand-overs against the fake engine`, ending with the trailer.

### Task 6.3: Fade to black with graphics on air (probe) and CI wiring

Model tier: sonnet. Reviewer: opus.

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/GraphicsAcceptanceProbe.Ftb.cs`
- Modify: `.github/workflows/ci.yml` (run `scripts/qa/graphics-acceptance.ps1` after the layout regression step in the Windows job, with a 10-minute step timeout). Pushing a workflow change needs the token's workflow scope: the coordinator pushes it in W7.

Cases:
- `ftb:graphics-under-black`: with a Title and Tile names on Program, `transport.ftb.set true`. Within 500 ms the snapshot has `programBlackout == true` and `programBlackoutOpacity == 1`. Both graphics still have `ProgramRevision > 0` (they stay on air under the black, which is the FTB design).
- `ftb:preview-not-blacked`: a cued graphic stays `CueRevision > 0`, and Preview has no blackout.
- `ftb:release-keeps-graphics`: FTB off restores Program with the same revisions and no re-entrance.
- `ftb:ndi-key-faded`: with `transport.ndi.set true` and `transport.ndi.graphicsKey.set true`, the `ndi-graphics` sender reports a faded key during FTB (read the sender status field the FTB commit 9e2a4324 added). The pixels are proven in Task 6.5.

- [ ] **Step 1: Write the cases. Step 2: Run into a fresh directory. Step 3: Add the CI step. Step 4: Commit** with message `Acceptance (W6): Fade to black covers graphics; probe runs in CI`, ending with the trailer.

### Task 6.4: NDI receiver and the FTB and key judgments (QA scripts)

Model tier: opus. Reviewer: sonnet.

**Files:**
- Create: `scripts/qa/ndi-receive.py`. It uses ctypes against the installed NDI runtime (the pattern in `scripts/qa/ndi-find.py`): `NDIlib_recv_create_v3` with BGRA, `NDIlib_recv_capture_v3`. It writes one raw BGRA frame per receive into a rolling file `<out>/<source>.bgra` plus `<source>.ndjson` (`{index, timecode, timestamp, width, height}`), with `--seconds`, `--source` and `--out`.
- Create: `scripts/qa/graphics-ftb-verdict.py`. It judges `--intervals intervals.json` (FTB steady windows and graphic-on windows in output timeline seconds) against:
  - (a) each decoded Program output (recording, stream, vcam capture, NDI Program): inside FTB-steady windows, every pixel outside the top and bottom 32 px counter rows is at most limited-range black + 2 (Y ≤ 18), so no graphic shows over the black;
  - (b) the NDI key: inside FTB-steady windows alpha is 0 everywhere; inside graphic-on, non-FTB windows some alpha is > 0 in the graphic's bounds; outside both, alpha is 0.
  It writes `ftb-verdict.json` with PASS / FAIL / NOT JUDGED per output.
- Create: `scripts/qa/test_graphics_ftb_verdict.py`

**Interfaces:**
- Produces: CLI `python scripts/qa/graphics-ftb-verdict.py --intervals <json> --program <name>=<path> ... --ndi-key <path> --out <dir>`. Exit code 0 means PASS, 1 FAIL, 2 NOT JUDGED.

- [ ] **Step 1: Write the failing tests** on synthetic frames: `test_black_with_counter_rows_passes`, `test_lower_third_over_black_fails_with_its_frame_index`, `test_key_alpha_during_ftb_fails`, `test_missing_output_is_not_judged`.
- [ ] **Step 2: Run** `python -m pytest scripts/qa/test_graphics_ftb_verdict.py -q`. Expected: FAIL.
- [ ] **Step 3: Implement both scripts.** **Step 4: Run; expect PASS.**
- [ ] **Step 5: Commit** with message `Acceptance (W6): NDI capture and Fade-to-black verdicts`, ending with the trailer.

### Task 6.5: Outputs drill `-GraphicsFtb`: graphic on air and FTB, judged per frame on every output

Model tier: opus. Reviewer: opus.

**Files:**
- Modify: `scripts/qa/outputs-drill.ps1` (param `[switch]$GraphicsFtb`) and `scripts/qa/outputs-drill-lib.ps1`
- Modify: `scripts/qa/outputs-drill-judge.py` (calls `graphics-ftb-verdict.py`; the overall PASS also needs ftb-verdict PASS when `-GraphicsFtb`)
- Modify: `scripts/qa/outputs-drill.test.ps1`, `scripts/qa/test_outputs_drill.py`
- Modify: `docs/qa/outputs-drill.md` (a `-GraphicsFtb` section) and `docs/reference/graphics-playout.md` "Acceptance" (the owner-only list: a real show with real guests, the stutter check, the soak)

**Interfaces:** Consumes Task 6.4.
- `-GraphicsFtb` behaviour:
  - Before launch it writes `<Out>\graphics\drill-show.json`: a Title row on `news-signal-lower-third` (or the pack's lower third in the catalog) with the text "Outputs drill", plus a Tile names row. Asset root `<Out>\graphics\assets`. It sets `COREVIDEO_GRAPHICS_DOCUMENT_PATH` and `COREVIDEO_GRAPHICS_ASSET_ROOT` for the launch only, so the owner's graphics document is never read or written.
  - It enables `transport.ndi.set true` and `transport.ndi.graphicsKey.set true`, and starts `ndi-receive.py` for the Program and key sources.
  - Timeline after settle: +10 s `graphics.row.toggle [drill-title]`; +40 s `transport.ftb.set true`; hold 30 s; +70 s `transport.ftb.set false`; +100 s hide the graphic.
  - Each action's wall time and the snapshot's frame number go to `intervals.json`, and the FTB-steady window starts 300 ms after `programBlackoutOpacity` reads 1.
  - The NDI Program output joins the per-frame identity judgment (counter rows) like the stream.
  - Safety rules are unchanged: refuse if the app is running, restore preferences byte for byte, never ConvertTo-Json a Get-Content line, launch detached.

- [ ] **Step 1: Write the failing tests:** `GraphicsFtb sets the graphics env only for the launch`, `GraphicsFtb timeline writes intervals.json with frame numbers`, `judge fails overall when ftb-verdict fails`, `NDI Program is judged per frame`.
- [ ] **Step 2: Run** `powershell -NoProfile -File scripts/qa/outputs-drill.test.ps1` and `python -m pytest scripts/qa/test_outputs_drill.py -q`. Expected: FAIL.
- [ ] **Step 3: Implement.** **Step 4: Run both; expect PASS.** Do not run the drill live: that is Task 7.2, owner-gated.
- [ ] **Step 5: Commit** with message `Acceptance (W6): outputs drill judges a graphic on air and Fade to black on every output`, ending with the trailer.

---

## W7 Release

### Task 7.1: Whole-branch review and CI green

Model tier: coordinator plus one opus reviewer (whole branch). Reviewer: n/a.

- [ ] **Step 1:** Fresh opus review of `git diff main...feat/graphics-operate` limited to the W3 to W6 commits, against the spec's goals and anti-goals and this plan's Review Focus. Fix waves dispatch as normal tasks.
- [ ] **Step 2:** The coordinator pushes `feat/graphics-operate` to PR #1285. The workflow change in Task 6.3 needs the token's workflow scope.
- [ ] **Step 3:** CI green. The Mac drill flake is pre-existing on main, so reruns are allowed. Tolerances and timeouts are never loosened to pass; a timeout raised for a slower hosted runner is a recorded ruling with its cost.
- [ ] **Step 4:** Add `docs/BACKLOG.md` rows: Mac parity for the picture rail, Mac designed tile names, Mac key preview.

### Task 7.2: Local installer and the owner-gated live drills

Model tier: coordinator. Reviewer: n/a.

- [ ] **Step 1:** Follow `docs/reference/beta-release-runbook.md` steps 1 to 4 at the branch head. Use a fresh detached worktree with `native-core/zoom-runtime/windows` copied in, then `npm run build:native-dev`, the native tests, a clean self-contained publish, the `.pri` about 2.36 MB check plus `--verify-runtime`, `package-alpha.ps1`, `package-alpha-installer.ps1`, and `Test-AlphaPackage.ps1` / `Test-AlphaInstaller.ps1`. The ID is `beta-YYYY-MM-DD-<sha7>`, a local test installer only.
- [ ] **Step 2:** With the owner's explicit go and the owner's app closed by the owner, run the outputs drill detached: a 60 s smoke, then 1800 s with `-NoWebcam -MediaClip D:\CoreVideo-QA\media\drill-motion-2400s.mp4 -GraphicsFtb -CameraReceiver <built receiver>`. Keep the rail expanded during the gate run so the key preview lease is live. Every output must PASS per frame, and ftb-verdict must PASS.
- [ ] **Step 3:** Publish a handoff page (installer hash, the acceptance probe report, the drill verdict, the owner checklist covering the real show with real guests, the stutter check and the soak, and open items).

### Task 7.3: Owner acceptance, soak, merge, v1.3.0

Model tier: coordinator. Reviewer: n/a.

- [ ] **Step 1:** Owner acceptance and soak on the test installer. Defects found go back through W3 to W6 tasks.
- [ ] **Step 2:** Merge PR #1285 on the owner's go. `package.json` and `CHANGELOG.md` already read 1.3.0: verify, and move any `[Unreleased]` W3 to W6 notes into `[1.3.0]` with the date of the merge.
- [ ] **Step 3:** Build and package `v1.3.0` from the merged commit (runbook "Stable releases"). Run the `Beta package qualification` workflow with the tag and SHA, then `gh release create v1.3.0 --latest --target <sha>`. Cancel the signed `release.yml` run the `v*` tag starts, and say why in the notes.
