# Graphics Operate P1: Studio Graphics Rail Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Give operators one always-visible Studio rail to run every graphic. It has ON AIR, SHOW GRAPHICS, SHOT LAYOUTS and EDIT sections, one vocabulary, F-key toggles and per-row Update on air. The legacy lower-third path is retired, and every action is reachable from the API, OSC and Companion.

**Architecture:**
- **Shell-only.** The core already supports everything P1 needs. `graphics-instance-update` with `target:"program"` and `fields` updates an on-air instance without replaying it (`native/src/graphics/GraphicsInstances.cpp:644-711`). Automation's `update` uses the same path.
- **Logic** lives in MediaCore services (`GraphicsPlayoutService` and new small helpers) with unit tests.
- **UI** lives in WinUI controls covered by the existing layout probes.
- **Control actions** go through `ControlActionRegistry` and `StudioControlSurface`, then regenerated contracts.

**Tech Stack:** C# / .NET 9, WinUI 3, xUnit (MediaCore.Tests, Control.Tests, WinUI.Tests), the WinUI probes (`--verify-graphics-workspace`, `--verify-studio-layout`), TypeScript and vitest for the Companion module.

**Spec:** `docs/superpowers/specs/2026-11-28-graphics-operate-design.md`, sections 6.1 and 6.6 (graphics menus only). Slots (P2), scene ties (P3), tile names (P4), export/import (P5) and app-wide menus (P6) get their own plans.

## Global Constraints

- **Vocabulary, UI only, API ids unchanged:**
  - Cue = send to Preview.
  - Remove cue (✕) = remove from Preview.
  - Show = put on Program. Hide = take off Program.
  - Update (rail) / Update on air (menus) = push edits to an on-air graphic.
  - Clear all… = everything off.
  - Section headers: ON AIR, SHOW GRAPHICS, SHOT LAYOUTS, EDIT.
- **Colours:** green = Preview/cued (`StudioLiveBrush` #22C86E), red = Program/on air (`StudioAirBrush`), amber = pending edits (`StudioProgramBrush` #E8A41F). Amber is never used for Preview again.
- **Hotkeys (owner):** F1–F12 toggle Show/Hide; Ctrl+F-key cues the row; Shift+F1–F11 cue shot layouts (unchanged); Ctrl+Shift+F12 = Clear all, with confirmation. Keys work on the Studio and Graphics tabs only when no text input has focus.
- **Program edits wait for Update (owner):** an edit to an on-air row shows on Preview immediately and changes Program only on Update, which never replays the entrance.
- **Never rename a control action id.** New ids: `graphics.row.toggle`, `graphics.row.update`, `graphics.palette.updateOnAir`, `graphics.layout.cancel`, `graphics.data.publish`.
- **Destructive actions confirm.** Clear all… and any multi-instance hide from a hotkey confirm first. Refusals show inline on the row for 6 s and in the rail footer, never as a modal.
- **Rail defaults:** expanded by default, state persisted. Width is resizable from 300 to 560 px, default 380 (design call), persisted. When collapsed, it leaves a 44 px ON AIR tally column.
- **One path per graphic:** no legacy lower-third keyer. A Q&A, Headline, Web page or Caption row is the only thing that can show its graphic.
- **Anti-goals:**
  - No Program change without an explicit action.
  - No new shell layout stutter (see `docs/reference/operator-stutter-snapshot-apply.md`).
  - No output tolerance change.
- **Acceptance:** `AI-Skills/skills/ui-quality` checklist with real screenshots from the probes. Anything not checked is recorded as unverified.

## Review Focus

1. **The core restarts (epoch change) while graphics are on air.** The rail must grey out with the reason, lose no rows, and rebuild from the new core state. Air-time clocks and Update dirty flags reset (Task 3, Task 6).
2. **An F-key pressed while typing in the EDIT section** must type into the field and not toggle a graphic (Task 7).
3. **A row removed in Manage while its graphic is on air:** the ON AIR chip stays with a Hide button until it is hidden. Nothing orphans on Program (Task 4).
4. **Update while a newer cue is waiting** (`Revision != ProgramRevision`): Update pushes the edited fields to Program only and never promotes the waiting cue (Task 6).
5. **A second F-key press on a names list** hides the visible name; a third press shows the next name (Task 7).

---

## Phase A: the rail (PR 1)

### Task 1: Persist the rail state, expanded by default

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Services/ProductionOutputPreferencesStore.cs`
  - `CurrentVersion` 18 → 19 (line 72);
  - add properties near `GraphicsMode` (line 168);
  - add a migration in `Deserialize` (402–465).
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsMode.cs`. `_showGraphicsPanel` (line 41) becomes persisted; add `GraphicsRailWidth`.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.cs`. Capture at ~12113 and restore at ~12421, next to `GraphicsMode`.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioWorkspaceLayoutProbe.cs:30`. Stop forcing the panel off; assert it is on by default instead.
- Test: the existing preferences test file in `native-shell/CoreVideoPro.WinUI.Tests` (find it with `grep -l ProductionOutputPreferences`).

**Interfaces:**
- Produces:
  - `ProductionOutputPreferences.ShowGraphicsRail : bool?` (null means true)
  - `ProductionOutputPreferences.GraphicsRailWidth : double?` (null means 380, clamped to 300..560)
  - `StudioViewModel.ShowGraphicsPanel` (existing name kept), now persisted
  - `StudioViewModel.GraphicsRailWidth : double`

- [ ] **Step 1: Write failing tests**
  - `PreferencesV18WithoutRailFieldsRestoresRailExpandedAt380`: deserialise a v18 JSON with no rail fields. Expect `ShowGraphicsRail ?? true == true`, the width resolving to 380, and `Version == 19` after migration.
  - `RailWidthClampsTo300And560`: values 120 and 900 restore as 300 and 560.
- [ ] **Step 2: Run the tests and see them fail**
  - Run: `dotnet test native-shell/CoreVideoPro.WinUI.Tests/CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true --filter "FullyQualifiedName~PreferencesV18WithoutRail|FullyQualifiedName~RailWidthClamps"`
  - Expected: FAIL (the properties don't exist).
- [ ] **Step 3: Implement**
  - Add both properties, the v19 migration and the clamp helper `GraphicsRailLayout.ClampWidth(double?) -> double` (in the same file).
  - Make `ShowGraphicsPanel`/`GraphicsRailWidth` setters call `SaveProductionOutputPreferences()`, as `GraphicsMode` does.
  - Restore and capture alongside `GraphicsMode`.
- [ ] **Step 4: Run the tests and see them pass** (same command; expected PASS).
- [ ] **Step 5: Commit:** `git commit -m "Graphics rail state persists, expanded by default (P1)"`

### Task 2: One vocabulary and one colour model

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsOperateWords.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsOnAirStripControl.cs`, the `StudioBrushes` class at the bottom of the file.
- Modify: every `StudioBrushes.Program`-for-Preview use: `GraphicsPlayoutControl.cs:171` (`DotBrush`), `GraphicsPlayoutControl.Layouts.cs`, the CUED chips in `GraphicsOnAirStripControl.cs`. Leave `CvColorField.cs` alone; its use is not about Preview.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsOperateWordsTests.cs`

**Interfaces:**
- Produces `GraphicsOperateWords` (static, `const string`):
  - Actions: `Cue="Cue"`, `RemoveCue="Remove cue"`, `Show="Show"`, `Hide="Hide"`, `Update="Update"`, `UpdateOnAir="Update on air"`, `ClearAll="Clear all…"`.
  - Headers: `OnAirHeader="ON AIR"`, `ShowGraphicsHeader="SHOW GRAPHICS"`, `ShotLayoutsHeader="SHOT LAYOUTS"`, `EditHeader="EDIT"`.
  - Take buttons: `CueAndTake="Cue and Take"`, `Take="Take"`.
  - Notes: `EditsNotOnAir="edits not on air"`, `WillReplace(string label) => $"will replace {label}"` (used from P2; defined now so the copy lives in one place).
- Produces `StudioBrushes.Preview` (`StudioLiveBrush`, fallback #22C86E) and `StudioBrushes.Pending` (`StudioProgramBrush`, fallback #E8A41F). `StudioBrushes.Program` is renamed `Pending` at every call site.

- [ ] **Step 1: Write the failing test** `WordsMatchTheSpecVocabulary`. It asserts every constant above equals its spec string exactly, and asserts that `"Check Take"`, `"Play In"`, `"To Preview"`, `"Play Out"` and `"Clear cue"` appear in no `GraphicsOperateWords` field (reflect over the fields).
- [ ] **Step 2: Run it and see it fail:** `dotnet test native-shell/CoreVideoPro.MediaCore.Tests --filter GraphicsOperateWordsTests` → FAIL.
- [ ] **Step 3: Implement** `GraphicsOperateWords` and the brushes. Replace every literal button label in `GraphicsPlayoutControl*.cs` and `GraphicsOnAirStripControl.cs` with the constants. The take label at `GraphicsPlayoutControl.cs:232` becomes `guarded ? Take : CueAndTake`, so "Check Take" goes.
- [ ] **Step 4: Run the tests and see them pass.** Also run `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64` → 0 errors.
- [ ] **Step 5: Commit:** `"One graphics vocabulary and Preview/Program/Pending colours (P1)"`

### Task 3: Time on air and auto-hide countdown

The core reports neither, so the shell records what it observes and labels it as such (`docs/reference/honest-reporting.md`).

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsAirClock.cs`
- Modify: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.cs`
  - `GraphicsStripItem` (line 16): add fields.
  - `Observe` (262): stamp first observed on-Program time.
  - `ArmAutoOut` (473–502): record the deadline.
  - Core epoch change: clear.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsAirClockTests.cs`

**Interfaces:**
- Produces:
  - `sealed class GraphicsAirClock(Func<DateTime> utcNow)` with `void Observe(IEnumerable<string> onProgramInstanceIds)`, `void Armed(string instanceId, DateTime deadlineUtc)`, `void Reset()`, `TimeSpan? OnAirFor(string instanceId)`, `TimeSpan? HidesIn(string instanceId)`.
  - `GraphicsStripItem` gains `DateTime? OnAirSinceUtc` and `DateTime? AutoOutDeadlineUtc`, appended as optional parameters with default null so existing constructions compile.

- [ ] **Step 1: Write failing tests:**
  - `OnAirTimeStartsAtFirstObservationAndStopsWhenHidden`
  - `HidesInCountsDownToTheArmedDeadlineAndNeverGoesNegative` (returns `TimeSpan.Zero` at and after the deadline)
  - `ResetClearsEverythingOnCoreEpochChange` (Review Focus 1)
  - `AnInstanceShownAgainRestartsItsAirTime`
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement** `GraphicsAirClock`. `GraphicsPlayoutService` owns one, built from its existing `utcNow` constructor parameter. `Observe` feeds it the on-Program ids, `ArmAutoOut` calls `Armed(id, utcNow()+row.PlayOutAfterMs)`, and the epoch-change branch calls `Reset()`. Strip items carry the two values.
- [ ] **Step 4: Run them and see them pass,** plus the full `GraphicsPlayoutServiceTests` (no regressions).
- [ ] **Step 5: Commit:** `"Shell-observed time on air and auto-hide countdown on strip items (P1)"`

### Task 4: GraphicsRailControl in Studio

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailControl.cs`. It hosts four sections in a `ScrollViewer`, plus the collapsed tally column.
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsOnAirStripControl.cs`. Add a `Vertical` mode for the rail's ON AIR section. Each chip shows its label and current text, `OnAirFor` as m:ss, `HidesIn` as "hides in Ns" when armed, and Hide. A cued chip shows Show and ✕ (Remove cue). The amber Update button is wired in Task 6.
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.cs`. Add the dependency property `Mode` with values `Full | Rail | Manage`; `Compact` maps to `Rail` for back-compat in XAML.
  - `Rail` shows: hotkey badge, name, current text, state dot, Cue + Show/Hide, countdown transport (removes the compact loss at line 445), and names-list and Guest expanders.
  - **No thumbnails in P1 (decision).** Spec 6.1 wants core-rendered thumbnails, which needs a new core render-to-image request. That moves to the P2 plan, and the rail reserves no space for it.
  - `Rail` has no inspector column.
- Modify: `GraphicsPlayoutControl.Layouts.cs:283`. A card click **selects**; only the Cue button cues.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.xaml`.
  - Replace the 320 px compact panel (677–702) and the strip above the multiview (504) with `<cvcontrols:GraphicsRailControl>` in `Grid.Column="3"`, width bound to `GraphicsRailWidth`.
  - Add a `GridSplitter`-style drag handle with the width clamped by `GraphicsRailLayout.ClampWidth`.
  - The toolbar toggle (492–500) collapses or expands it.
- Modify: `StudioWorkspace.xaml.cs:88-94`. The ✕ handler collapses instead of hiding.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsWorkspaceLayoutProbe.cs` and `StudioWorkspaceLayoutProbe.cs`. Add the checks listed in Step 1.

**Interfaces:**
- Consumes: `GraphicsOperateWords`, `StudioBrushes.Preview/Air/Pending` (Task 2); `GraphicsStripItem.OnAirSinceUtc/AutoOutDeadlineUtc` (Task 3); `StudioViewModel.ShowGraphicsPanel/GraphicsRailWidth` (Task 1).
- Produces:
  - `GraphicsRailControl` with DP `Studio : StudioViewModel` and `internal` probe hooks: `SelectRowForProbe(string rowKey)`, `SectionHeadersForProbe : IReadOnlyList<string>`, `IsCollapsedForProbe : bool`.
  - `GraphicsPlayoutMode` enum `{ Full, Rail, Manage }` in `GraphicsPlayoutControl.cs`.

- [ ] **Step 1: Write the failing probe checks** in `StudioWorkspaceLayoutProbe`:
  - `rail-visible-on-cold-launch`: the rail is visible and 380 px wide on a fresh profile.
  - `rail-section-order`: the headers are exactly ON AIR, SHOW GRAPHICS, SHOT LAYOUTS, EDIT.
  - `rail-collapse-keeps-tally`: when collapsed, the column is 44 px and still lists on-air instances.
  - `rail-layout-card-click-selects-without-cue`: Preview's scene id is unchanged after the card click.
  - `rail-removed-row-keeps-on-air-chip-with-hide` (Review Focus 3).
  - `rail-fits-at-1280x720-and-3840x2160`: no clipping, using the existing fit checks in `docs/reference/studio-layout-fit.md`.
  - `rail-greys-out-while-core-reconnecting`: with the core health set to Recovering, every rail button is disabled, the footer shows the reason, and the rows are still listed (Review Focus 1).
- [ ] **Step 2: Run the probe and see the checks fail:** `powershell -File scripts/test-studio-layout.ps1`. Expected: the new checks FAIL, existing checks PASS.
- [ ] **Step 3: Implement the rail** and the XAML changes above. Rebuild sections only when a section's own signature changes, following `Refresh`'s signature-diff pattern, so a strip tick doesn't relayout the playlist (stutter anti-goal).
- [ ] **Step 4: Run the probe and see every check pass.** Save the probe screenshots of the rail populated, collapsed, empty and core reconnecting into the PR as `ui-quality` evidence.
- [ ] **Step 5: Commit:** `"Studio graphics rail replaces the compact panel and strip (P1)"`

### Task 5: Graphics tab becomes Design | Manage, with per-row busy, confirmations and inline refusals

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Views/OverlaysPage.xaml` (36–38, 57–65) and `.xaml.cs` (52–57). The toggle becomes **Design | Manage**. Manage hosts `GraphicsPlayoutControl Mode="Manage"`: rows with the inspector, Add, remove and reorder, and no Show/Hide/Cue buttons. Remove the strip from this page.
- Modify: `StudioViewModel.GraphicsMode.cs`. `GraphicsModeManage="manage"` replaces `GraphicsModePlayout`; a restored `"playout"` maps to `"manage"`.
- Modify: `GraphicsPlayoutService.cs`.
  - Add a per-instance pending set next to `_pending` (line 70), and a refusal record.
  - `Busy` stays for compatibility, but UI buttons stop using it.
- Create: `native-shell/CoreVideoPro.WinUI/Services/GraphicsConfirm.cs`, a ContentDialog helper used by Clear all.
- Modify: `GraphicsPlayoutActions.cs`. Clear all from the UI or hotkey goes through `GraphicsConfirm`; API calls do not confirm.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsPlayoutServiceTests.cs`, plus the probes.

**Interfaces:**
- Produces:
  - `GraphicsPlayoutService.IsPending(string instanceId) : bool`
  - `GraphicsPlayoutService.Refusal(string rowId) : string?`, non-null for 6 s after a refused operation on that row.
  - `event Action<string>? RefusalChanged`
  - `GraphicsConfirm.ConfirmAsync(XamlRoot root, string title, string body, string confirm) : Task<bool>`

- [ ] **Step 1: Write failing tests:**
  - `PendingIsPerInstanceSoOtherRowsStayEnabled`
  - `ARefusalIsVisibleOnItsRowForSixSecondsThenClears` (fake clock at 5.9 s and 6.0 s)
  - `RefusalTextIsTheCoreReasonVerbatim`
  - Probe checks: `manage-mode-has-no-show-buttons`, `legacy-playout-mode-restores-as-manage`, `clear-all-asks-first` (the dialog appears, Cancel leaves on-air instances unchanged).
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement** as above. Row buttons use `!service.IsPending(instanceId)`; the rail footer shows the newest refusal.
- [ ] **Step 4: Run them and see them pass:** MediaCore tests plus `scripts/test-studio-layout.ps1`.
- [ ] **Step 5: Commit:** `"Graphics tab Design|Manage; per-row busy, Clear all confirms, inline refusals (P1)"`

## Phase B: Update on air, hotkeys and control parity (PR 2)

### Task 6: Per-row Update on air

**Files:**
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.Update.cs` (partial)
- Modify: `GraphicsPlayoutService.cs:384` comment, and `GraphicsPlayoutControl.cs:617` tooltip → "Edits show on Preview now; press Update to put them on air."
- Modify: `GraphicsOnAirStripControl.cs` (amber Update on dirty chips), `GraphicsRailControl.cs` (EDIT header note uses `EditsNotOnAir`, amber field border)
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsRowUpdateTests.cs`

**Interfaces:**
- Consumes the existing `Run`, `_invoke`, and `NativeGraphicsInstance.ProgramFields/Fields/ProgramPalette/Revision/ProgramRevision`.
- Produces:
  - `bool RowDirtyOnAir(string rowId)`: true when any on-Program instance of the row has `ProgramFields` ≠ the row's resolved fields, or `PaletteStaleOnAir`.
  - `Task<NativeGraphicsOperationResult> UpdateRowOnAirAsync(string rowId, CancellationToken ct = default)`

  For each on-Program instance of the row, it sends `graphics.instance.update {instanceId, expectedRevision: instance.Revision, target:"program", fields, palette}`. This is the same command shape `UpdateOnAirAsync()` uses in `.Palette.cs:52`, with fields added.

- [ ] **Step 1: Write failing tests** with the fake `Invoke`/`Observe` at `GraphicsPlayoutServiceTests.cs:49`:
  - `EditingAnOnAirRowMarksItDirtyAndLeavesProgramFieldsAlone`: asserts no `target:"program"` command was sent.
  - `UpdateSendsProgramTargetWithFieldsAndPaletteAndNoTrigger`: asserts exactly one `graphics.instance.update` with `target=="program"` and no `graphics.instance.trigger` (no replayed entrance).
  - `UpdateWithANewerCueWaitingTouchesProgramOnlyAndKeepsTheCue` (Review Focus 4): the instance has `Revision=7, ProgramRevision=5, CueRevision=7`; after Update the cue is untouched.
  - `UpdateOnAGuestRowUpdatesEveryOnAirGuestInstance`.
  - `DirtyClearsOnceProgramFieldsMatch`.
  - `DirtyResetsOnCoreEpochChange` (Review Focus 1).
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement** the partial class. The amber state is driven by `RowDirtyOnAir`, refreshed on `StripChanged` and on row save.
- [ ] **Step 4: Run them and see them pass,** plus all `GraphicsPlayoutServiceTests` and `GraphicsPaletteTests`.
- [ ] **Step 5: Commit:** `"Per-row Update on air: Program text changes only on Update, no replay (P1)"`

### Task 7: Hotkeys: toggle, Ctrl cues, Ctrl+Shift+F12 clears

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Services/GraphicsHotkeyRouter.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.xaml.cs:49-80`. Register accelerators for F1–F12 × {None, Shift, Control, Control|Shift}. The text-focus guard is unchanged and also covers the EDIT section's inputs.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsHotkeyRouterTests.cs`

**Interfaces:**
- Consumes `graphics.row.toggle` (Task 8).
- Produces this map for `TryRoute`:

  | Key | Route |
  |---|---|
  | F-n | `graphics.row.toggle [rowId]` (Guest: `[rowId, null]`) |
  | Ctrl+F-n | `graphics.toPreview [rowId]` |
  | Shift+F1–F11 | `graphics.layout.cue [layoutId]` (unchanged) |
  | Ctrl+Shift+F12 | `graphics.playOutAll` with `RequiresConfirm=true` |
  | Shift+F12 | null (no longer bound) |

  `Route` gains `bool RequiresConfirm = false`.

- [ ] **Step 1: Write failing tests:**
  - `FKeyRoutesToRowToggle`
  - `CtrlFKeyCuesTheRow`
  - `ShiftFKeysStillCueLayouts`
  - `CtrlShiftF12ClearsAllAndRequiresConfirm`
  - `ShiftF12IsNoLongerBound`
  - `NothingRoutesWhileATextInputHasFocus` (Review Focus 2)
- [ ] **Step 2: Run them and see them fail:** WinUI.Tests filter `GraphicsHotkeyRouterTests`.
- [ ] **Step 3: Implement.** The `RequiresConfirm` route goes through `GraphicsConfirm` (Task 5) before invoking.
- [ ] **Step 4: Run them and see them pass.**
- [ ] **Step 5: Commit:** `"F-keys toggle, Ctrl+F cues, Ctrl+Shift+F12 clears with confirm (P1)"`

### Task 8: New control actions and per-row state

**Files:**
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs`. Add to the playout block (228–262), using the `graphics.playIn` entry shape:
  - `graphics.row.toggle(rowId, sourceId?)`
  - `graphics.row.update(rowId)`
  - `graphics.palette.updateOnAir()`
  - `graphics.layout.cancel()`
  - `graphics.data.publish(rowId)`
- Modify: `native-shell/CoreVideoPro.Control/ControlState.cs:39`. `ControlGraphicsPlaylistRow` gains `bool OnProgram`, `bool OnPreview`, `bool UpdatePending`, appended with defaults.
- Modify: `native-shell/CoreVideoPro.Control/Osc/OscFeedback.cs:51-69`. Add `graphics/row/{id}/updatePending`.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`. Add the supported ids (77–85) and handlers next to `graphics.playIn` (557).
  - `toggle` means Hide when the row's instance is on Program, else Show. A names list hides the visible name; the next toggle shows the next name (Review Focus 5).
  - `update` calls `UpdateRowOnAirAsync`; `palette.updateOnAir` calls `UpdateOnAirAsync`; `layout.cancel` calls `CancelLayoutAsync`.
  - `data.publish` goes through the existing Publish data path in `GraphicsPlayoutControl.Data.cs`.
  - The state fill (~996) sets the new row fields.
- Modify: `GraphicsPlayoutActions.cs` (16–20) constants.
- Regenerate:
  1. Run `ControlManifestExportTests` with `COREVIDEO_WRITE_CONTROL_CONTRACT=1`.
  2. Add `contracts/control.platforms.json` rows (`mac:"blocked", blockedOn:"GFX"`).
  3. Add `contracts/control.fixtures.json` cases.
  4. Run `npm run contract:generate`, then `npm run contract:check`.
  5. Revert EOL-only diffs.
- Test: `native-shell/CoreVideoPro.Control.Tests` (`ControlActionRegistryTests`, `ControlFixtureTests`, `OscControlRoutingTests`).

**Interfaces:**
- Consumes `UpdateRowOnAirAsync`/`RowDirtyOnAir` (Task 6).
- Produces the five ids above, and `ControlGraphicsPlaylistRow(Id, Kind, Name, Hotkey, PlayOutAfterMs, OnProgram, OnPreview, UpdatePending)`.

- [ ] **Step 1: Write failing tests:**
  - `RegistryExposesTheFiveNewGraphicsIds` (exact ids and params)
  - Fixture cases: `row.toggle` shows then hides; `row.update` on a clean row is a no-op success; an unknown `rowId` is refused with the row-not-found reason.
  - OSC `graphics/row/{id}/updatePending` publishes `1` when dirty.
- [ ] **Step 2: Run them and see them fail:** `dotnet test native-shell/CoreVideoPro.Control.Tests`.
- [ ] **Step 3: Implement and regenerate the contracts.**
- [ ] **Step 4: Run Control.Tests and `npm run contract:check`** → PASS and clean.
- [ ] **Step 5: Commit:** `"graphics.row.toggle/update, palette.updateOnAir, layout.cancel, data.publish (P1)"`

### Task 9: Companion per-row presets with tally

**Files:**
- Modify: `companion-module-corevideopro/src/presets.ts`, `feedbacks.ts`, `main.ts:217`. On a state message, rebuild presets and feedback definitions when `graphicsPlaylist` ids, names or hotkeys change.
- Test: `companion-module-corevideopro/src/graphicsPresets.test.ts`

**Interfaces:**
- Consumes `ControlState.graphicsPlaylist[]` rows with `id, name, hotkey, onProgram, onPreview, updatePending` (Task 8), and `graphicsLayouts[]`.
- Produces:
  - `buildGraphicsPresets(state) : CompanionPresetDefinitions`. Per row:
    - **Toggle**, running `graphics.row.toggle`, text = row name plus hotkey, with feedbacks `graphicsRowOnProgram` (red) and `graphicsRowOnPreview` (green);
    - **Cue** (`graphics.toPreview`);
    - **Update** (`graphics.row.update`, feedback `graphicsRowUpdatePending` amber).

    Plus **Clear all** (`graphics.playOutAll`) and one per layout (`graphics.layout.cue`).
  - Parameterised boolean feedbacks: `graphicsRowOnProgram{rowId}`, `graphicsRowOnPreview{rowId}`, `graphicsRowUpdatePending{rowId}`.

- [ ] **Step 1: Write failing vitest cases:**
  - `buildsThreePresetsPerRowPlusClearAllAndLayouts`
  - `rowFeedbackIsTrueOnlyForThatRowsOnProgram`
  - `renamingARowRebuildsItsPresetText`
- [ ] **Step 2: Run them and see them fail:** `cd companion-module-corevideopro && npm test` → FAIL.
- [ ] **Step 3: Implement.** The existing `lowerthird` preset stays, so it doesn't break existing button pages.
- [ ] **Step 4: Run them and see them pass:** `npm test && npm run lint && npm run build`.
- [ ] **Step 5: Commit:** `"Companion: per-row graphics presets with red/green/amber tally (P1)"`

## Phase C: retire the legacy path (PR 3)

### Task 10: Instances are the only lower-third authority, and the legacy drawer goes

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.StudioLowerThird.cs:49`. In `ApplyStudioLowerThirdIntentAsync`, delete the legacy fallbacks (`ShowAssignedStudioLowerThirdAsync`, `ApplyManagedLowerThirdIntentAsync`, `ToggleLegacyProgramLowerThird`) and adopt instances authority unconditionally on core ready.
- Modify: `GraphicsPlayoutService.ApplyLowerThirdIntentAsync` (147–168). Drop the `authorityIsInstances`/`adoptInstancesAuthority` parameters. `graphics.authority.set` keeps its id and accepts only `"instances"`, refusing `"legacy"` with "The legacy lower third was retired in 1.3."
- Modify: `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.xaml` footer (750–~850). The "Lower third" button stays and runs `graphics.lowerThird.toggle`, which toggles the Guest row. Its legacy flyout (position, build, timing, Rebuild) is removed.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/OverlaysPage.xaml`. Remove the `ExistingOverlayDrawer` (17, 78–420) and "Existing overlay controls" (`OnExistingControlsRequested`, `.xaml.cs:91`, and its raiser in `GraphicsWorkspaceControl`). Brand kit goes; its data was migrated to the palette in slice 1.
- Create: `native-shell/CoreVideoPro.WinUI/Services/LegacyOverlayMigration.cs`. Once, guarded by the new preference `LegacyOverlaysMigrated : bool`, convert each enabled `Overlays.Graphics` entry (lower-third, bug or image) into a playlist row of the matching kind (Title, LiveBug or Logo). Log each conversion to `launch.log`.
- Modify: `ControlState.LowerThirdOnAir` fill (`StudioControlSurface.cs:996`) → `GraphicsLowerThirdOnAir` only.
- Test: MediaCore `GraphicsPlayoutServiceTests`, WinUI.Tests `LegacyOverlayMigrationTests.cs`, and the probe (`GraphicsWorkspaceLayoutProbe.cs:223-227` and `255-273` drawer and lower-third checks, rewritten).

**Interfaces:**
- Produces `LegacyOverlayMigration.Migrate(IReadOnlyList<OverlayGraphic> legacy, IReadOnlyList<GraphicsPlaylistRow> rows) : (IReadOnlyList<GraphicsPlaylistRow> rows, IReadOnlyList<string> log)`. It is pure.

- [ ] **Step 1: Write failing tests:**
  - `LowerThirdToggleAlwaysDrivesTheGuestRow`
  - `AuthoritySetLegacyIsRefusedWithTheRetiredReason`
  - `MigrationConvertsEnabledLegacyGraphicsOnceAndLogsEach`
  - `MigrationIsIdempotent`
  - Probe: `issue-1166-hide-leaves-nothing-on-program`. Show and then Hide the Guest row via the footer button; the Program strip is empty and `LowerThirdOnAir` is false.
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run every .NET test project plus both probes** → PASS.
- [ ] **Step 5: Commit:** `"Retire the legacy lower-third keyer and drawer; migrate once (P1, closes #1166)"`

### Task 11: Web page and Caption rows

**Files:**
- Modify: `native-shell/CoreVideoPro.MediaCore/Models/GraphicsPlaylist.cs`
  - `GraphicsPlaylistRow`: kinds `WebPage="webPage"` and `Caption="caption"`.
  - New field `BrowserSourceId : string` (WebPage only).
  - `IsValid` rules: WebPage requires `BrowserSourceId`; Caption requires no template.
- Create: `native-shell/CoreVideoPro.MediaCore/Services/GraphicsPlayoutService.NonInstance.cs` (partial)
  - **Show/Hide for WebPage** goes through an injected `IBrowserOverlayAir` (`SetOnAir(string browserSourceId, bool onAir)`, implemented by `StudioViewModel` over `_onAirBrowserOverlayIds` and `BrowserOverlayProgramService`). The DSK stays a scene route layer.
  - **Show/Hide for Caption** goes through an injected `ICaptionAir` (`Push(string text, string? speaker)`, `Clear()`), which uses the existing `push-caption-cue` path (`MediaCoreCommandBuilder.cs:670`).
  - **Strip items** for these rows use owner `"web"` / `"caption"`, built from the same applied state the sync context sends to the core.
- Modify: `StudioControlSurface.cs:626`. `graphics.caption.set(text, speaker?)` sets the Caption row's fields and, if the row is on air, updates it.
- Modify: `StudioViewModel.cs` browser overlay commands (~14258–14271). The on-air/preview toggles now go through the WebPage row, and session-only state becomes the row's state.
- Test: `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsNonInstanceRowsTests.cs`

**Interfaces:**
- Produces `IBrowserOverlayAir`, `ICaptionAir` (in `GraphicsPlayoutService.NonInstance.cs`), and the kinds above.

- [ ] **Step 1: Write failing tests:**
  - `WebPageRowShowSetsTheBrowserSourceOnAirAndAppearsInTheStrip`
  - `CaptionRowShowPushesTheCaptionAndHideClearsIt`
  - `CaptionSetWhileOnAirUpdatesWithoutAHide`
  - `AWebPageRowWithoutABrowserSourceIsInvalid`
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and see them pass,** plus `BrowserOverlayProgramServiceTests`.
- [ ] **Step 5: Commit:** `"Browser overlays and captions become Web page and Caption rows (P1)"`

### Task 12: Q&A Question and Headline rows (the engine supplies data, the row owns visibility)

**Files:**
- Modify: `show-engine/src/hostCommands.ts:186` (`emitOverlays`). Add a host command `setHeadline({text, visible})` next to `setQuestion`. Change both so `visible` is a **request**, not a render: the host decides.
- Modify: `show-engine/src/overlayDirector.ts` only as far as emitting the headline payload is concerned. The visibility state stays the engine's request.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/OhgHostAdapter.cs`
  - `ApplySetQuestion` (334) stops calling `_facade.SetCaption`. It sets the Q&A row's fields, and when `visible` changes it calls the row's Show/Hide with owner `"auto"`.
  - Add a `"setHeadline"` case the same way.
  - Remove the caption path for questions from `StudioViewModelOhgFacade.cs:112`.
- Modify: `GraphicsWorkspaceLibrary.Playlist.cs` `DefaultPlaylistFor`. Ensure a Q&A Question row (lower-third template from the curated set with `name` → question text, `title` → "from {asker}") and a Headline row exist when OHG is enabled. Kind is `Title`, marked by a new optional `GraphicsPlaylistRow.Feed : string` = `"ohg.question" | "ohg.headline"`.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/OhgShowViewModel.Gfx.cs`. `QuestionIn/Out` and `HeadlineIn/Out` call the rows. The ids `ohg.gfx.*` keep working by routing to the rows.
- Modify: `GraphicsPlayoutControl.cs` (Rail mode). A row with `Feed == "ohg.question"` gets an expander for the Mukana approval queue: approved count, next question, and **Approve** / **Skip**, using the existing OHG actions that `OhgShowViewModel` already invokes (`MukanaSync` and the override set). It never shows a question by itself.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/OhgHostAdapterTests.cs` (new cases), `show-engine` tests (`npm test -w show-engine`), and `OhgConformanceGoldens` (update goldens only for the new `setHeadline` command, nothing else).

**Interfaces:**
- Consumes the row Show/Hide from `GraphicsPlayoutService` (`PlayInAsync` / `PlayOutAsync`).
- Produces the host command `setHeadline {text: string, visible: boolean}` and `GraphicsPlaylistRow.Feed`.

- [ ] **Step 1: Write failing tests:**
  - `SetQuestionVisibleShowsTheQaRowAsAutoAndNeverTouchesCaptions`
  - `SetHeadlineFillsAndShowsTheHeadlineRow`
  - `OperatorHideOfTheQaRowIsNotUndoneByARepeatedEngineIntentWithTheSameQuestion`
  - show-engine: `emitOverlaysSendsSetHeadline`
  - Probe: `qa-row-expander-lists-the-approved-queue-and-approve-does-not-show`
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run WinUI.Tests, show-engine tests and the OHG conformance goldens** → PASS.
- [ ] **Step 5: Commit:** `"Q&A and Headline are rail rows; the show engine supplies data only (P1)"`

## Phase D: graphics right-click menus and docs (PR 4)

### Task 13: Context menus on rows and on-air chips

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Views/GraphicsRowMenuBuilder.cs`, following `OverlayLayerMenuBuilder.Populate(MenuFlyout, StudioViewModel?)`: rebuilt on `Opening`.
- Modify: `GraphicsPlayoutControl.cs` (rows) and `GraphicsOnAirStripControl.cs` (chips). Attach a `ContextFlyout`; the menu opens on right-click and the Menu key (Shift+F10 stays shot layout 10; see the spec, 6.6).
- Test: `native-shell/CoreVideoPro.WinUI.Tests/GraphicsRowMenuBuilderTests.cs` (pure item-model tests through a `BuildItems(...)` seam returning `IReadOnlyList<GraphicsMenuItem>`).

**Interfaces:**
- Produces `GraphicsRowMenuBuilder.BuildItems(GraphicsPlaylistRow row, bool onProgram, bool onPreview, bool dirty) : IReadOnlyList<GraphicsMenuItem>`, where `GraphicsMenuItem(string Text, string? ActionId, bool Enabled, string? DisabledReason, bool Separator)`.
  - **Row items, in order:** Show or Hide · Cue · Update on air (enabled only when dirty) · Edit text… (selects the row in the rail's EDIT section) · Edit design… (`GraphicsDesignWorkflow.DesignForRow`, opens the Designer) · Hotkey ▸ · separator · Duplicate · Remove… (disabled with reason "On air: hide it first" while on Program).
  - **Chip items:** Hide · Update · Edit text… · Edit design… · Stop auto-hide.
  - Slot ▸ and Tie to scene ▸ arrive in P2 and P3.

- [ ] **Step 1: Write failing tests:**
  - `RowMenuOrderMatchesTheSpec`
  - `RemoveIsDisabledWithReasonWhileOnProgram`
  - `UpdateOnAirIsEnabledOnlyWhenDirty`
  - `NoMenuItemChangesProgramUnlessItsLabelSaysShowHideOrUpdate`: reflects over `ActionId` values against an allow-list.
- [ ] **Step 2: Run them and see them fail.**
- [ ] **Step 3: Implement,** and wire the flyouts. Escape closes the menu and returns focus; access keys are set on every item.
- [ ] **Step 4: Run them and see them pass,** plus the probe check `row-menu-opens-on-menu-key`.
- [ ] **Step 5: Commit:** `"Right-click menus on graphics rows and on-air chips (P1)"`

### Task 14: Docs, acceptance evidence, release notes

**Files:**
- Modify: `docs/reference/graphics-playout.md`.
  - Rewrite "The operator model", "Hotkeys", "Show vs Cue", "Where things live" and "Rules to keep" for the rail.
  - Add "Update on air (rows)", "Web page and Caption rows", "Q&A and Headline rows" and "Context menus".
- Modify: `CLAUDE.md`, the graphics-playout row in the reference table (rail, Design|Manage, F-key toggles, legacy retired).
- Modify: `docs/reference/studio-layout-fit.md` for the rail geometry.
- Modify: `CHANGELOG.md` `[Unreleased]` (CRLF on disk; edit as bytes).
- Modify: `docs/BACKLOG.md`. Close #1166.

- [ ] **Step 1: Run** every .NET test project, the native suite (the binary in `native/build-dev`, unchanged but run as a guard), `npm run contract:check`, the Companion `npm test`, and `scripts/test-studio-layout.ps1` → all PASS.
- [ ] **Step 2: Fill in the `ui-quality` evidence table in the PR.** Screenshots of the rail populated, selected, empty, error (refusal), core reconnecting, collapsed, and at 1280×720 and 4K. Keyboard path: F-key toggle, Ctrl+F cue, Menu-key menu, focus after a strip refresh. List unchecked items as unverified.
- [ ] **Step 3: Commit:** `"Graphics rail docs and acceptance evidence (P1)"`
- [ ] **Step 4: Owner acceptance on an installed build** (spec section 7, P1):
  - from a cold launch, the rail is visible;
  - 1 click or 1 F-key shows or hides a row;
  - a typo fix plus Update changes Program with no replay;
  - Companion tally follows within 1 s;
  - the drawer is gone;
  - #1166 doesn't reproduce.

---

## Later projects (each gets its own plan when reached)

- **P2 Slots:** `slot` and `stack` on instance commands, plus core occupancy, a suspended state, replace timing, multi-guest layouts migrated to Tile names, and "will replace" hints.
- **P3 Scene ties:** core `sceneIds` set plus `exceptSceneIds`, exit and entrance on any Program scene change, hidden-until-next-entry, and reconciliation with shot layouts.
- **P4 Smart tile names:** a per-frame tile binding in the compositor (generalising `followTilesNameLine`), tile-name templates in the seven packs plus Mac goldens, junk-name flags, and migration of Name each tile.
- **P5 Export/import:** a `.cvpgraphics` zip, a review screen, a backup, scene mapping, and `graphics.show.export/import`.
- **P6 Right-click everywhere:** a deep-link navigation service (`edit://…`) with Back, and menus on sources, scenes, tiles, monitors and audio.
