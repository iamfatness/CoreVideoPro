# Retire OHG (#1424) and Settings button (#1427) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** An always-visible Settings button opens the one settings window, which now also holds Health and support. The OHG show engine, its host, UI, contract entries, Companion variables, CI and packaging payload are removed, while the native Mukana Q&A, the persisted `ohg.question` / `ohg.headline` rows and the four `ohg.gfx.*` actions keep working.

**Architecture:** Two PRs from one branch sequence.
- PR 1 (Tasks 1-2) adds the Settings button, the session section memory and the Health section in `ProductionSettingsWindow`.
- PR 2 (Tasks 3-10) works in this order:
  - first it adds a startup step that moves the owner's OHG files into a dated backup folder;
  - then it disconnects the engine from the app and the control contract;
  - it makes `ohg.gfx.*` static actions;
  - it deletes the OHG UI, the .NET host, the TypeScript engine and the Companion OHG fields;
  - last, packaging keeps the pinned Node only for the Daktronics scoreboard adapter.
- Every task leaves the build and every test suite green.

**Tech Stack:**
- WinUI 3 / .NET 9 (CommunityToolkit MVVM), xUnit (`CoreVideoPro.MediaCore.Tests`, `CoreVideoPro.Control.Tests`, `CoreVideoPro.WinUI.Tests`);
- the control contract (`contracts/`, `npm run contract:check`);
- Swift (Mac contract tests, CI only);
- TypeScript / vitest (Companion module);
- PowerShell packaging scripts;
- GitHub Actions.

**Spec:** `docs/superpowers/specs/2026-12-12-ohg-retire-settings-design.md`

## Global Constraints

- **Persisted ids never change:** `GraphicsPlaylistRow.QuestionFeed = "ohg.question"` and `HeadlineFeed = "ohg.headline"` (`GraphicsPlaylist.cs:45`). The same holds for the row fields `Feed` and `Questions`.
- **Action ids kept exactly:** `ohg.gfx.question.in`, `ohg.gfx.question.out`, `ohg.gfx.headline.in`, `ohg.gfx.headline.out`. After Task 5 they are static registry actions with no parameters.
- `UsesQuestionFeed` is true only when a Mukana source is connected (or a probe override is set). It is never tied to OHG.
- **Retirement files** (only these, only directly in `CoreVideoAppData.Root`): `ohg-show-config.json`, `ohg-show-config.json.tmp`, `ohg-show-config.effective.json`, `ohg-show-state.json`, `show-engine.log`.
- **Backup folder:** `<root>\retired-ohg\<yyyy-MM-dd-HHmmss>` (suffix `-2`, `-3`… if taken).
- Retirement never throws and never overwrites. Every failure is a `launch.log` line, and the launch continues.
- **Settings shortcut:** Ctrl+, (`VirtualKey` 188, `KeyboardAcceleratorTextOverride="Ctrl+,"`). Tooltip `Settings (Ctrl+,)`, automation name `Settings`.
- **Settings sections:**
  - section keys: `output`, `streaming`, `audio`, `recording`, `multiviewer`, `ffmpeg`, `health`;
  - unknown or empty → `output`;
  - the first-open default is `output`;
  - the last-used section is session-only.
- **Operator copy (exact):** menu and section title "Health and support"; toggle "Share anonymous health data" (moved unchanged).
- **Layout fit sizes:** 1904x1000, 1600x900, 1424x860, 1360x768 at 100 % scale (`StudioWorkspaceLayoutProbe.cs:47`).
- Mac rows for new actions: `"mac": "blocked", "blockedOn": "GFX"`. The Mac N/A example becomes `view.setMode`.
- **Pinned Node** (`scripts/alpha/node-runtime.json`, v24.13.0) stays in the release package for `daktronics-scoreboard.mjs` only (spec §8 Q1, recommended answer). The runtime manifest becomes `corevideo-node-runtime.json` with `entry` = `daktronics-scoreboard.mjs`.
- No native (`native/`) code changes.
- XAML follows `docs/reference/winui-crash-class-0xc000027b.md`.
- Docs change in the same task as the code.
- QA uses headless probes and isolated profiles only. Never `%LOCALAPPDATA%\CoreVideoPro` of the owner. Never a running CoreVideo.

**Test command shorthands** (run from the repo root):
- `MC` = `dotnet test native-shell/CoreVideoPro.MediaCore.Tests/CoreVideoPro.MediaCore.Tests.csproj`
- `CT` = `dotnet test native-shell/CoreVideoPro.Control.Tests/CoreVideoPro.Control.Tests.csproj`
- `WT` = `dotnet test native-shell/CoreVideoPro.WinUI.Tests/CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true`
- `BUILD` = `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64`
- `LAYOUT` = `powershell -ExecutionPolicy Bypass -File scripts/test-studio-layout.ps1 -ReportDirectory artifacts/test-results/studio-layout-<new-stamp>`. It needs a new directory every run. It runs the studio, graphics, comms and operator-settings probes.

## Review Focus

1. **An old preferences file with `"OhgShowEnabled": true`** must load with every other setting intact, and the next save must drop the key. Test: Task 6, `ProductionPreferencesOhgCompatibilityTests`.
2. **A saved show** with a Q&A row (with a local queue), a Headline row and an on-air history must load and save byte-identically after the engine is gone. It must also export and import through `.cvpgraphics` with both feeds kept. Test: Task 4, `GraphicsFeedRowsSurviveRetirementTests`.
3. **Companion or OSC sending `ohg.gfx.question.in`** with no engine and the static-only catalog must reach the surface. It must not answer "Unknown action", and it must work from a LAN OSC sender. Test: Task 5, `OhgGfxStaticActionTests`.
4. **A locked OHG file** (for example `show-engine.log` held open) must be named in the result, while the other files still move, and the next run must move it. Test: Task 3, `Run_LockedFileIsLeftAndNamed_OthersMove`.
5. **At 1360x768** the Settings button must not push Media or Health out of the tab row, and it must stay visible while the tab row scrolls. Test: Task 2, the layout probe check `settings-button-fits`.

---

## PR 1: Settings button

### Task 1: Settings window section memory and the Health and support section

**Files:**
- Create:
  - `native-shell/CoreVideoPro.WinUI/ViewModels/ProductionSettingsSections.cs`
- Modify:
  - `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.cs:4894-4924` (`OpenProductionSettings`, `OpenProductionSettingsSection`, close handler)
  - `native-shell/CoreVideoPro.WinUI/Views/ProductionSettingsWindow.xaml` (menu `:57-93`, add `HealthMenuButton` + `HealthPanel`)
  - `native-shell/CoreVideoPro.WinUI/Views/ProductionSettingsWindow.xaml.cs` (`ShowSection` `:48-64`, `ShowPanel` `:494-503`, add `SectionShown` event)
  - `native-shell/CoreVideoPro.WinUI/Views/SettingsPage.xaml` (remove the Health expander `:169-172` and the "Diagnostics & telemetry" card `:184-224`; the "Optional workspaces" card stays until Task 6)
  - `native-shell/CoreVideoPro.WinUI/Views/SettingsPage.xaml.cs` (remove `OpenHealth` `:10-14`)
  - `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.SceneNaming.cs:9-13` (`OnOpenHealth`)
  - `native-shell/CoreVideoPro.WinUI/Services/OperatorSettingsProbe.cs:65-72` (remove the health expander checks; the page no longer has them)
  - `native-shell/CoreVideoPro.WinUI/Services/SceneWorkspaceIntegrationProbe.cs:297-298` (check Health in the window instead)
- Test:
  - `native-shell/CoreVideoPro.WinUI.Tests/ProductionSettingsSectionsTests.cs`
  - `native-shell/CoreVideoPro.WinUI.Tests/SettingsSurfaceContentTests.cs`

**Interfaces:**
- Produces:
  - `internal static class ProductionSettingsSections { internal const string Default = "output"; internal static IReadOnlyList<string> Keys { get; } internal static string Normalize(string? key); }`
    - Accepted aliases: `stream`→`streaming`, `record`→`recording`, `multiview`→`multiviewer`.
  - `ProductionSettingsWindow.SectionShown : EventHandler<string>`, raised by `ShowSection` with the normalized key.
  - `StudioViewModel.OpenProductionSettingsCommand` opens the last-used section: if the window is open, `Activate()` only; else it opens on `_lastProductionSettingsSection`.
  - `StudioViewModel.OpenProductionSettingsSectionCommand(string? section)` is unchanged in shape.
  - `StudioViewModel.LastProductionSettingsSection : string`, internal get, updated from `SectionShown`.

- [ ] **Step 1: Write the failing tests**

`ProductionSettingsSectionsTests`:
```csharp
[Theory]
[InlineData(null, "output")] [InlineData("", "output")] [InlineData("  Health ", "health")]
[InlineData("stream", "streaming")] [InlineData("record", "recording")] [InlineData("multiview", "multiviewer")]
[InlineData("ohg", "output")] [InlineData("nonsense", "output")]
public void Normalize_MapsAliasesAndFallsBackToOutput(string? key, string expected) =>
    Assert.Equal(expected, ProductionSettingsSections.Normalize(key));

[Fact] public void Keys_AreTheMenuInOrder() =>
    Assert.Equal(new[] { "output", "streaming", "audio", "recording", "multiviewer", "ffmpeg", "health" }, ProductionSettingsSections.Keys);
```

`SettingsSurfaceContentTests` (XAML-text tests; copy the `ReadView` helper from `OperatorUiTelemetryPlacementTests.cs:175`):
- `Window_HasHealthAndSupportSection`:
  - the window XAML contains `x:Name="HealthMenuButton"`, `Content="Health and support"`, `x:Name="HealthPanel"`, `<views:DiagnosticsView`, `Header="Share anonymous health data"`, `ViewModel.Settings.TelemetryEnabled` and `ViewModel.Settings.PreviewTelemetryCommand`;
  - the code-behind contains `"health" => HealthPanel` and `HealthPanel.Visibility`.
- `ZoomPage_NoLongerHostsHealthOrTelemetry`: `SettingsPage.xaml` does not contain `HealthSection`, `DiagnosticsView` or `Share anonymous health data`.
- `HealthButtons_OpenTheSettingsWindowOnHealth`: `StudioWorkspace.SceneNaming.cs` contains `OpenProductionSettingsSectionCommand.Execute("health")` and does not contain `SelectTabCommand.Execute("settings")`.

- [ ] **Step 2: Run them and confirm they fail**

Run: `WT --filter "FullyQualifiedName~ProductionSettingsSectionsTests|FullyQualifiedName~SettingsSurfaceContentTests"`
Expected: FAIL (type `ProductionSettingsSections` missing; XAML assertions fail).

- [ ] **Step 3: Implement**

`ProductionSettingsSections.Normalize`: trim and lower-case, apply the aliases, return the key if it is in `Keys`, else `Default`.

`ProductionSettingsWindow`:
- `ShowSection` uses `Normalize`, switches on the key and raises `SectionShown`.
- Until Task 6, an OHG pre-check runs *before* `Normalize`: `if (string.Equals(section?.Trim(), "ohg", StringComparison.OrdinalIgnoreCase)) { ShowPanel(OhgPanel); return; }`. It does not raise `SectionShown`, so OHG is never remembered as the last section. This keeps `OnOhgClicked` and `StudioViewModel.OpenOhgSettings` (`StudioViewModel.Ohg.cs:44`) working.
- Update `OhgSettingsSectionContentTests.Window_HasAnOhgMenuButtonAndPanel` (`:16-28`) so that it asserts the pre-check text in place of `"ohg" => OhgPanel`.
- Add `HealthMenuButton` (Click → `ShowSection("health")`) after FFmpeg.
- `HealthPanel` is a `Grid` with these rows:
  - the title "Health and support" (Auto);
  - a bordered "Diagnostics & telemetry" card (Auto), holding the moved toggle, consent copy, config status, the "Preview what's sent" button and the preview `Border`, re-bound through `ViewModel.Settings.*` (`SettingsViewModel` is `StudioViewModel.Settings`);
  - `<views:DiagnosticsView ViewModel="{x:Bind ViewModel}"/>` (star row, no fixed height).
- The `BoolToVisibilityConverter` resource moves with the preview border (or use `x:Bind` with a static `VisibleWhen` like `:889`).

`StudioViewModel`:
- `_lastProductionSettingsSection = ProductionSettingsSections.Default`.
- Subscribe `SectionShown` when the window is created and unsubscribe in `OnProductionSettingsWindowClosed`.
- `OpenProductionSettings()` behaves as the Interfaces block says.

`OnOpenHealth` → `ViewModel?.OpenProductionSettingsSectionCommand.Execute("health")`.

`SceneWorkspaceIntegrationProbe` replaces `:297-298`. It builds `new ProductionSettingsWindow(studio)`, then `AppWindow.MoveAndResize(new RectInt32(-20000,-20000,1180,780))` and `AppWindow.Show(false)` (never `Activate`, which would take focus on the owner's desktop), then `ShowSection("health")`. It waits until a `DiagnosticsView` in `HealthPanel` is loaded, then requires:
- a `Button` with content "Export support bundle";
- a `ToggleSwitch` with header "Share anonymous health data".

It then closes the window, and adds the check `settings-window-health-section`.

- [ ] **Step 4: Run the tests and the build**

Run: `WT --filter "FullyQualifiedName~ProductionSettingsSectionsTests|FullyQualifiedName~SettingsSurfaceContentTests|FullyQualifiedName~OperatorUiTelemetryPlacementTests|FullyQualifiedName~OhgSettingsSectionContentTests"`, then `BUILD`, then `LAYOUT`.
Expected: PASS. The `operator-settings` layout report lists `settings-window-health-section`.

- [ ] **Step 5: Commit**

```bash
git add native-shell/CoreVideoPro.WinUI native-shell/CoreVideoPro.WinUI.Tests
git commit -m "feat(settings): Health and support moves into the settings window; section memory (#1427)"
```

### Task 2: Top-bar Settings button, Ctrl+, and the fit check

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.SettingsButton.cs`
- Modify:
  - `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.xaml:211` (right-hand group: add `SettingsButton` first)
  - `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.xaml.cs` (call `AttachSettingsShortcut()` beside `AttachTransportHotkeys()`)
  - `native-shell/CoreVideoPro.WinUI/Services/StudioWorkspaceLayoutProbe.cs` (`CheckSettingsButtonFitsAsync`, called next to `CheckBackButtonFitsAsync` at `:91`)
  - `docs/reference/studio-layout-fit.md` (new "Settings button (#1427)" section after "Edit Back button")
  - `CHANGELOG.md`
- Test: `native-shell/CoreVideoPro.WinUI.Tests/SettingsSurfaceContentTests.cs` (add)

**Interfaces:**
- Consumes: `StudioViewModel.OpenProductionSettingsCommand` (Task 1).
- Produces:
  - XAML `x:Name="SettingsButton"` and `SettingsButtonLabel`;
  - `StudioWorkspace.AttachSettingsShortcut()`;
  - `internal static bool StudioWorkspace.ShowsSettingsLabel(double clientWidth)` (threshold constant `SettingsLabelMinWidth`, start 1600).

- [ ] **Step 1: Write the failing tests**

- `TopBar_HasAlwaysVisibleSettingsButton`:
  - `StudioWorkspace.xaml` contains `x:Name="SettingsButton"`, `AutomationProperties.Name="Settings"`, `ToolTipService.ToolTip="Settings (Ctrl+,)"` and `Command="{x:Bind ViewModel.OpenProductionSettingsCommand}"`;
  - the index of `x:Name="SettingsButton"` is greater than the index of `Grid.Column="2" Orientation="Horizontal"` (it is in the non-scrolling group, not the tab `ScrollViewer`).
- `SettingsShortcut_IsCtrlComma`: `StudioWorkspace.SettingsButton.cs` contains `(VirtualKey)188`, `VirtualKeyModifiers.Control` and `"Ctrl+,"`.
- `[Theory] SettingsLabel_HidesBelowThreshold(1599 → false, 1600 → true, 1904 → true)` on `StudioWorkspace.ShowsSettingsLabel`. It is static and pure, so it can be called without XAML.

- [ ] **Step 2: Run them and confirm they fail**

Run: `WT --filter FullyQualifiedName~SettingsSurfaceContentTests`
Expected: FAIL.

- [ ] **Step 3: Implement**

The button is a `GhostButton` style with `StackPanel { FontIcon Glyph="&#xE713;" FontSize=13; TextBlock x:Name="SettingsButtonLabel" Text="Settings" }`.

`StudioWorkspace.SettingsButton.cs`:
- `AttachSettingsShortcut()` adds `new KeyboardAccelerator { Key = (VirtualKey)188, Modifiers = VirtualKeyModifiers.Control }` to the page's `KeyboardAccelerators`.
- `Invoked`: `args.Handled = true`, then `ViewModel?.OpenProductionSettingsCommand.Execute(null)` inside `try/catch` with a `LaunchLog` line. It works on every tab and is not gated on text focus.
- Set `SettingsButton.KeyboardAcceleratorTextOverride = "Ctrl+,"`.
- `SizeChanged` → `SettingsButtonLabel.Visibility = ShowsSettingsLabel(ActualWidth) ? Visible : Collapsed`.

`CheckSettingsButtonFitsAsync(page, failures, size, directory, width, height)`:
- Read the tab `ScrollViewer.ScrollableWidth` with `SettingsButton` collapsed (baseline), then visible.
- Fail `settings-button-fits {size}` when any of these holds:
  - the button is not visible or has zero size;
  - it leaves `NavTitleBar`;
  - it overlaps any visible `ButtonBase` in the bar;
  - the scroll grew by more than 1 px over the baseline;
  - the automation name is not "Settings".
- Save `studio-settings-{w}x{h}.png`.
- Add the check `settings-button-fits-at-{w}x{h}`.

If the probe fails at a size, raise `SettingsLabelMinWidth` until it passes. Record the final value in the doc.

Docs:
- `studio-layout-fit.md`: the fit rule, the threshold and the check names.
- `CHANGELOG.md`: "Settings button in the top bar (Ctrl+,) opens all settings; Health and support moved there."

- [ ] **Step 4: Run the tests, the build and the layout probes**

Run: `WT --filter FullyQualifiedName~SettingsSurfaceContentTests`, then `BUILD`, then `LAYOUT`.
Expected: PASS. `studio.json` lists `settings-button-fits-at-1904x1000`, `-1600x900`, `-1424x860` and `-1360x768`, and the existing `back-button-fits-*` checks still pass.

- [ ] **Step 5: Commit and open PR 1**

```bash
git add native-shell docs/reference/studio-layout-fit.md CHANGELOG.md
git commit -m "feat(studio): always-visible Settings button and Ctrl+, (#1427)"
```
Open PR 1 ("Settings button and Health in Settings, #1427"). PR 2 branches from here.

---

## PR 2: Retire OHG

### Task 3: OHG file retirement (MediaCore, not wired yet)

**Files:**
- Create:
  - `native-shell/CoreVideoPro.MediaCore/Services/OhgFileRetirement.cs`
  - `native-shell/CoreVideoPro.MediaCore.Tests/OhgFileRetirementTests.cs`

**Interfaces:**
- Produces:
```csharp
public static class OhgFileRetirement
{
    public static readonly IReadOnlyList<string> FileNames; // the five names in Global Constraints, in that order
    public static OhgRetirementResult Run(string appFolder, DateTimeOffset now);
}
public sealed record OhgRetirementResult(string? BackupFolder, IReadOnlyList<string> Moved, IReadOnlyList<(string File, string Reason)> Failed)
{
    public bool NothingToDo => BackupFolder is null && Failed.Count == 0;
    public IEnumerable<string> LogLines(); // empty when NothingToDo; else one "ohg: retired N old OHG files to <folder>" line
                                            // plus one "ohg: could not retire <file> (<reason>); left in place and ignored" per failure
}
```

- [ ] **Step 1: Write the failing tests** (each uses its own temp folder, deleted in `Dispose`)

- `Run_NoFiles_CreatesNothing`:
  - `NothingToDo` is true;
  - `Directory.Exists(Path.Combine(dir,"retired-ohg"))` is false;
  - `LogLines()` is empty.
- `Run_MovesEveryKnownFile_IntoDatedFolder`:
  - create all five files with distinct content;
  - `now = 2026-12-14T09:15:02Z`;
  - `BackupFolder == <dir>\retired-ohg\2026-12-14-091502`;
  - each file is gone from `dir`, and exists in the backup with the same bytes;
  - `Moved.Count == 5`.
- `Run_LeavesUnrelatedFiles`: `mukana-question-source.json`, `production-output-preferences.json` and `launch.log` are untouched.
- `Run_ExistingBackupName_GetsSuffix`: pre-create `retired-ohg\2026-12-14-091502` with a file in it; the result folder ends `-2`, and the pre-existing file is unchanged.
- `Run_LockedFileIsLeftAndNamed_OthersMove`:
  - hold `show-engine.log` open with `FileShare.None`;
  - `Failed` has exactly that file with a non-empty reason;
  - the other four moved;
  - after releasing the lock, a second `Run` moves it into a new folder.
- `Run_UncreatableBackupFolder_MovesNothingAndDoesNotThrow`: create a *file* named `retired-ohg` in `dir`; every present OHG file is in `Failed`; none moved; no exception.
- `Run_IsIdempotent`: a second run right after a full move returns `NothingToDo`.

- [ ] **Step 2: Run them and confirm they fail**

Run: `MC --filter FullyQualifiedName~OhgFileRetirementTests`
Expected: FAIL (type missing).

- [ ] **Step 3: Implement**

`Run` does the following:
- collects the present `FileNames` under `appFolder`, and returns an empty result if there are none;
- creates a unique backup folder (`Directory.CreateDirectory` on a name that does not exist yet);
- calls `File.Move(src, dst, overwrite: false)` per file, catching `IOException` and `UnauthorizedAccessException` into `Failed`;
- puts any exception from folder creation into `Failed` for every present file.

It never throws. Update the comment in `CoreVideoAppData.cs:7` (it lists "OHG show config").

- [ ] **Step 4: Run the tests and confirm they pass**

Run: `MC --filter FullyQualifiedName~OhgFileRetirementTests`
Expected: PASS (7 tests).

- [ ] **Step 5: Commit**

```bash
git add native-shell/CoreVideoPro.MediaCore native-shell/CoreVideoPro.MediaCore.Tests
git commit -m "feat(ohg): OhgFileRetirement moves old OHG files to a dated backup (#1424)"
```

### Task 4: Disconnect the engine from the app and the contract

**Files:**
- Modify, WinUI:
  - `native-shell/CoreVideoPro.WinUI/MainWindow.xaml.cs`:
    - remove fields `:32-44`;
    - replace `:158-165` with the retirement call and `new StudioControlSurface(ViewModel, _dispatcher)`;
    - remove `:213-493` (standalone config, `StartShowEngine`, `FindNodeOnPath`, feed-row attach and detach), `ApplyShowConfigAsync`, `StopShowEngineAsync` / `StopShowEngineBridgeAsync`, and the call at `:686`;
    - remove `using CoreVideoPro.ShowEngine`.
  - `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`:
    - the constructor becomes `(StudioViewModel viewModel, DispatcherQueue dispatcher)`;
    - remove everything listed in spec §5.5, including `"showEngine.restart"` in `SupportedActionIds`;
    - `GetState()` returns the state without `WithOhg`;
    - `RunFeedActionAsync` keeps the row path and drops the engine forward;
    - `ReportFeedRefusal` sets only `CommandStatus`;
    - `:676` drops `ohgEnabled:`.
  - `native-shell/CoreVideoPro.WinUI/Services/GraphicsPlayoutActions.cs:125` (drop `ohgEnabled:`)
  - `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.GraphicsPlayout.cs:20` and the comment at `:50` (`UsesQuestionFeed`, `ProbeUsesQuestionFeed`)
  - `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailData.cs:159,325-340,423-427` (drop the `OhgShow` listener and the OHG Sync branch; rename the local `ohg` to `feed`)
  - `native-shell/CoreVideoPro.WinUI/Controls/GraphicsRailQuestions.cs:6-22,75` (rename the parameter `ohgConfigured` to `feedConnected`; fix the comments)
  - `native-shell/CoreVideoPro.WinUI/Controls/GraphicsDesignerControl.cs:355` (drop `nameof(StudioViewModel.OhgShow)`)
  - `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.cs:74`, `GraphicsPlayoutControl.Questions.cs:6`, `GraphicsRailData.cs:110` (comments only)
  - `native-shell/CoreVideoPro.WinUI/Services/GraphicsAcceptanceProbe.Mukana.cs:12,23-24`, `.QaLocal.cs:17`, `.QaManage.cs:16` (drop the `OhgShow` guards and the `ShowConfigStore` check)
  - `native-shell/CoreVideoPro.WinUI/Services/StudioWorkspaceLayoutProbe.cs:401-448` and `StudioWorkspaceLayoutProbe.Questions.cs:4,18-40` (use `studio.ProbeUsesQuestionFeed = true` / `null` in place of `ProbeOhgShow()`; delete `ProbeOhgShow` and `ProbeOhgInvoker`)
- Modify, MediaCore:
  - `GraphicsWorkspaceLibrary.Playlist.cs:10-18` (remove the `ohgEnabled` parameter and branch)
  - `MukanaQuestionSource.cs:130-133` (delete `ApplyLegacy`)
  - comments in `GraphicsPlayoutService.Feeds.cs:7,39-53,120,135,187-197`, `GraphicsPlayoutService.Questions.cs:5-6,26-27,39,127,170`, `GraphicsBuilder.RoundTrip.cs:9`, `GraphicsBuilder.cs:108,114`, `GraphicsPlaylist.cs:43,63`
  - `GraphicsBuilder.RoundTrip.cs:29-32`: the `FeedNote` Headline text no longer claims a feed, for example "The Headline row's text is typed here, so it has no names list and does not follow Sources." The Q&A text stays.
- Modify, Control:
  - `ControlActionRegistry.cs:405-407` (remove `showEngine.restart`)
  - `ControlManifest.cs:45` (remove the two `ohg/` fields)
  - `ControlState.cs:161-172` (remove `Ohg`, `OhgFields`, `OhgEngineHealth`, `OhgShadowLastCommand`)
  - `Osc/OscFeedback.cs:75-80,110`
  - `Osc/OscControlRouter.cs:36` (the text becomes `'{actionId}' is not exposed to LAN OSC senders`)
  - comments in `ControlCatalog.cs:7`, `IControlActionProvider.cs:16`
- Contract:
  - `contracts/control.manifest.json` (regenerated)
  - `contracts/control.platforms.json` (remove `:158,188-189`)
  - `contracts/control.fixtures.json` (`:515-532` and `:1760-1776` become `view.setMode` with error `'view.setMode' is not available on macOS (the Mac console has no view modes (owner decision 5)).`; remove `:2027-2033`)
  - `contracts/control-manifest.test.mjs:9,17,27,51` (swap the `ohg/health/engine` fixture for `viewMode` / its N/A row)
- Mac:
  - `mac-shell/Sources/CoreVideoProShell/ControlManifest.generated.swift` (regenerated)
  - `ControlApiTests.swift:146,151-154` (count −1; N/A example → `view.setMode`)
  - `ControlOscServerTests.swift:75-77` (`/cvp/view/setMode`, `view.setMode`)
  - `ControlOscRouter.swift:71` (comment)
- Tests:
  - delete `native-shell/CoreVideoPro.Control.Tests/OhgStateFieldsTests.cs`, `native-shell/CoreVideoPro.WinUI.Tests/StudioControlSurfaceOhgForwardingTests.cs`;
  - delete `HttpControlServerTests.State_SerializesOhgVerbatim` (`HttpControlServerTests.cs:72-~90`);
  - update `MukanaQuestionSourceTests.cs:75` (remove the `ApplyLegacy` case), `GraphicsPlayoutServiceTests.QuestionsAir.cs:230` (rename `WithOhgOnShowAndCueNeverTouchTheLocalQueue` to `WithAFeedConnectedShowAndCueNeverTouchTheLocalQueue`; the body is unchanged), `GraphicsPlayoutServiceTests.Feeds.cs:15,22,339` (rename `DefaultPlaylistWithOhgAddsTheQaQuestionAndHeadlineRows` to `FeedRowsAddTheQaQuestionAndHeadlineRows`; build the rows with `DefaultPlaylistFor(...)` plus `GraphicsWorkspaceLibrary.OhgFeedRows(...)`), `GraphicsRailQuestionsTests.cs:21-133` (parameter rename, rename `OhgOn…` / `OhgOff…` to `FeedConnected…` / `NoFeed…`);
  - create `native-shell/CoreVideoPro.MediaCore.Tests/GraphicsFeedRowsSurviveRetirementTests.cs`, `native-shell/CoreVideoPro.Control.Tests/OhgRetiredContractTests.cs`, `native-shell/CoreVideoPro.WinUI.Tests/OhgDisconnectedSourceTests.cs`.

**Interfaces:**
- Consumes: `OhgFileRetirement.Run` (Task 3).
- Produces:
  - `StudioControlSurface(StudioViewModel, DispatcherQueue)`;
  - `internal bool? StudioViewModel.ProbeUsesQuestionFeed { get; set; }` (the setter raises `nameof(GraphicsPlayoutStatus)`);
  - `internal bool UsesQuestionFeed => ProbeUsesQuestionFeed ?? _mukanaQuestions?.Endpoint is not null`;
  - `GraphicsWorkspaceLibrary.DefaultPlaylistFor(GraphicsShowStarter, NativeGraphicsState)`;
  - `GraphicsRailQuestions.UsesLocalQueue(GraphicsPlaylistRow row, bool feedConnected)`, `BodySignature(row, bool feedConnected, …)`, `GraphicsManageAdd.QuestionTip(bool feedConnected)`.

- [ ] **Step 1: Write the failing tests**

`OhgRetiredContractTests` (CT):
- `Registry_HasNoShowEngineRestart`: `Assert.DoesNotContain(ControlActionRegistry.Actions, a => a.Id == "showEngine.restart")`.
- `StateFields_HaveNoOhgFields`: `Assert.DoesNotContain(ControlManifest.StateFields, f => f.StartsWith("ohg/"))`.
- `OscFeedback_EmitsNoOhgAddresses`: encode a default `ControlState`; no message address contains `/ohg/`.
- `ControlState_JsonHasNoOhgMembers`: `JsonSerializer.Serialize(new ControlState())` does not contain `"ohg`.

`OhgDisconnectedSourceTests` (WT; source-text tests reading `native-shell/CoreVideoPro.WinUI/...`):
- `MainWindow_RetiresOhgFilesBeforeTheControlSurface`:
  - `MainWindow.xaml.cs` contains `OhgFileRetirement.Run(CoreVideoPro.MediaCore.Services.CoreVideoAppData.Root` (or `CoreVideoAppData.Root`);
  - its index is less than the index of `new StudioControlSurface(`;
  - the file contains none of `ShowEngine`, `StartShowEngine`, `ApplyStandaloneQuestionConfig`, `node.exe`.
- `ControlSurface_KeepsFeedActionsAndHasNoBridge`:
  - `StudioControlSurface.cs` contains `GraphicsPlayoutService.FeedAction(actionId)` and `RunFeedActionAsync`;
  - it does not contain `ShowEngineBridge`, `IsBridgeAction`, `showEngine.restart` or `SequentialAsyncQueue`.
- `UsesQuestionFeed_IsMukanaOnly`: `StudioViewModel.GraphicsPlayout.cs` contains `ProbeUsesQuestionFeed ?? _mukanaQuestions?.Endpoint is not null` and does not contain `OhgShow`.

`GraphicsFeedRowsSurviveRetirementTests` (MC):
- `ShowFileWithQaQueueAndHeadline_RoundTripsUnchanged`:
  - build a playlist with `DefaultPlaylistFor(GraphicsShowStarters.All[0], state)` + `OhgFeedRows(...)`;
  - put a `GraphicsQuestionQueue` with 2 items and `currentId` on the Q&A row;
  - save through `GraphicsWorkspaceLibrary`, reload into a new library;
  - assert both rows have `Feed` `"ohg.question"` / `"ohg.headline"`, and the queue items and `currentId` are equal;
  - assert the serialized document bytes are equal before and after the reload.
- `CvpgraphicsExport_KeepsBothFeedRows`: write with `GraphicsShowPackageWriter`, read with `GraphicsShowPackageReader`; both feeds and the queue are present.
- `DefaultPlaylist_HasNoFeedRows`: `DefaultPlaylistFor(starter, state)` has no row with a `Feed`.

- [ ] **Step 2: Run them and confirm they fail**

Run: `CT --filter FullyQualifiedName~OhgRetiredContractTests`; `WT --filter FullyQualifiedName~OhgDisconnectedSourceTests`; `MC --filter FullyQualifiedName~GraphicsFeedRowsSurviveRetirementTests`
Expected: FAIL (the contract still has OHG; MainWindow still starts the engine; `DefaultPlaylistFor` still needs its parameter shape changed).

- [ ] **Step 3: Implement the WinUI, MediaCore and Control changes listed under Files**

In `MainWindow`, at the old `StartShowEngine` site:
```csharp
foreach (var line in OhgFileRetirement.Run(CoreVideoAppData.Root, DateTimeOffset.Now).LogLines()) LaunchLog.Write(line);
```
It is wrapped in `try/catch (Exception ex) { LaunchLog.Write($"ohg: retirement skipped ({ex.Message})"); }` as belt and braces. The catalog passed to the OSC and HTTP servers becomes `ControlCatalog.StaticOnly`.

At this point `CoreVideoPro.WinUI` still references `CoreVideoPro.ShowEngine`, because the OHG view models still compile against it until Task 6.

- [ ] **Step 4: Regenerate the contract and the Mac manifest**

Run: `$env:COREVIDEO_WRITE_CONTROL_CONTRACT='1'; CT; Remove-Item Env:COREVIDEO_WRITE_CONTROL_CONTRACT`
Then edit `control.platforms.json` and `control.fixtures.json` as listed.
Then run: `npm run contract:generate`, `npm run contract:check`, `node --test contracts/control-manifest.test.mjs`.
Expected: PASS. `git diff contracts/control.manifest.json` shows only `showEngine.restart` and the two `ohg/` fields removed.

- [ ] **Step 5: Run every suite**

Run: `MC`, `CT`, `WT`, `BUILD`, `LAYOUT`
Expected: all PASS. The `studio` layout report still contains `qa-row-expander-lists-the-approved-queue-and-approve-does-not-show` and the local-queue checks.

- [ ] **Step 6: Update docs in this task**

`docs/reference/graphics-playout.md`:
- rewrite `:2404-2447` ("Q&A and Headline rows" and "Q&A without the OHG show engine") for "Mukana connected / not connected";
- keep the explicit-action rule `:2437-2445`, minus the engine forward, the OHG tab and the auto re-add;
- **Sync** now refreshes the Mukana source;
- the Headline row is operator-typed;
- deleting a feed row sticks; `ohg.gfx.*.in` adds missing rows;
- line `:26` and `:1748` wording;
- the predicate is now `UsesLocalQueue(row, feedConnected)`.

`CLAUDE.md`: in the graphics-playout row, replace "Q&A without OHG … OHG on unchanged" with "Q&A without a Mukana source … Mukana connected keeps the approval queue".

`contracts/README.md`: one line saying `showEngine.restart` and the `ohg/` state fields were removed (#1424).

- [ ] **Step 7: Commit**

```bash
git add native-shell contracts mac-shell docs/reference/graphics-playout.md CLAUDE.md
git commit -m "refactor(ohg): disconnect the show engine from the app and contract; Q&A follows Mukana only (#1424)"
```

### Task 5: `ohg.gfx.*` become static actions

**Files:**
- Modify:
  - `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs` (add 4 actions in a "Q&A and Headline rows" block after the graphics actions)
  - `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs` (`SupportedActionIds` += the 4 ids)
  - `contracts/control.manifest.json` (regenerated)
  - `contracts/control.platforms.json` (4 rows, `blocked` / `GFX`, in registry order)
  - `mac-shell/Sources/CoreVideoProShell/ControlManifest.generated.swift` (regenerated)
  - `mac-shell/Sources/CoreVideoProShell/ControlApiTests.swift:146` (unavailable count +4)
  - `contracts/README.md` (one line: `ohg.gfx.*` are static since #1424; their names are kept for Companion buttons)
- Test: `native-shell/CoreVideoPro.Control.Tests/OhgGfxStaticActionTests.cs`; `StudioControlSurfaceCoverageTests` (existing, must still pass)

**Interfaces:**
- Produces registry entries, each with `Params = []`:

| Id | Title |
|---|---|
| `ohg.gfx.question.in` | "Show Q&A question" |
| `ohg.gfx.question.out` | "Hide Q&A question" |
| `ohg.gfx.headline.in` | "Show headline" |
| `ohg.gfx.headline.out` | "Hide headline" |

- Descriptions: "Show the Q&A question row on Program. It never approves a question; an empty row is refused." / "Hide the Q&A question row." / "Show the Headline row on Program." / "Hide the Headline row."

- [ ] **Step 1: Write the failing tests**

- `StaticCatalog_ContainsTheFourFeedActions`: for each id, `ControlCatalog.StaticOnly.Contains(id)` is true and `TryBind(id, [], …)` succeeds.
- `Http_InvokeQuestionIn_ReachesSurface`:
  - create `new HttpControlRouter(fakeSurface)` (static-only catalog);
  - POST `{"action":"ohg.gfx.question.in","args":[]}`;
  - the fake surface recorded `ohg.gfx.question.in`, and the response is not 400 "Unknown action".
- `Osc_QuestionIn_FromLan_IsNotRefused`:
  - create an `OscControlRouter` with the static-only catalog;
  - route `/cvp/ohg/gfx/question/in` from `192.168.1.20`;
  - the result is non-null and the surface recorded it (LAN exposure, Global Constraints).
- `PlatformRows_FeedActionsBlockedOnGfx`: parse `contracts/control.platforms.json` (`RepoPaths.Contract`); the four rows have `mac == "blocked"` and `blockedOn == "GFX"`.

- [ ] **Step 2: Run them and confirm they fail**

Run: `CT --filter FullyQualifiedName~OhgGfxStaticActionTests`
Expected: FAIL ("Unknown action").

- [ ] **Step 3: Implement the registry entries and `SupportedActionIds`; add the platform rows**

- [ ] **Step 4: Regenerate the contract and run everything**

Run: `$env:COREVIDEO_WRITE_CONTROL_CONTRACT='1'; CT; Remove-Item Env:COREVIDEO_WRITE_CONTROL_CONTRACT`; then `npm run contract:generate`; `npm run contract:check`; `CT`; `WT --filter "FullyQualifiedName~StudioControlSurfaceCoverageTests"`
Expected: PASS. The manifest diff adds exactly 4 actions with OSC addresses `/cvp/ohg/gfx/question/in` etc.

- [ ] **Step 5: Commit**

```bash
git add native-shell contracts mac-shell
git commit -m "feat(control): ohg.gfx.question/headline.in/out are static native actions (#1424)"
```

### Task 6: Delete the OHG UI, view models and shell services

**Files:**
- Delete, WinUI (all under `native-shell/CoreVideoPro.WinUI/`):
  - `Views/OhgShowPage.xaml(.cs)`, `Views/OhgShowPageLogic.cs`
  - `ViewModels/Ohg*.cs` (BoxViewModel, GalleryCell, LookEditor, PanelistRow, SettingsViewModel, ShowViewModel.*, SlotRow)
  - `ViewModels/StudioViewModel.Ohg.cs`, `StudioViewModel.OhgNavigation.cs`
  - `Services/Ohg*.cs`, `Services/IOhg*.cs`, `Services/StudioViewModelOhgFacade.cs`, `Services/StudioOhgFeedRows.cs`, `Services/BridgeOhgActionInvoker.cs`, `Services/IsadoraConfigImporter.cs`, `Services/SequentialAsyncQueue.cs`
- Delete, WinUI.Tests (all under `native-shell/CoreVideoPro.WinUI.Tests/`): `Ohg*.cs`, `FakeOhgActionInvoker.cs`, `IsadoraConfigImporterTests.cs`, `AdapterConformanceTests.cs`, `SequentialAsyncQueueTests.cs`
- Modify:
  - `Views/ProductionSettingsWindow.xaml` (remove `OhgMenuButton` `:89-93` and `OhgPanel` `:874-1137`)
  - `Views/ProductionSettingsWindow.xaml.cs` (remove `OhgSettings` and its construction `:20-31,41-44`, `OnOhgClicked` and every `Ohg*` handler `:90-~490`, `OhgPanel.Visibility`)
  - `Views/SettingsPage.xaml` (remove the "Optional workspaces" card)
  - `Views/StudioWorkspace.xaml` (remove the OHG Show nav button `:202-208` and the page host at `:~700-705`)
  - `Models/ProductionModels.cs:213` (remove `OhgShow`)
  - `ViewModels/StudioTabPlumbing.cs:18-19,36` (remove `AvailableTab` and the `"ohgshow"` case; update its callers)
  - `ViewModels/StudioViewModel.cs:2158,2194,12070,12288` (remove `IsOhgShowTab`, `OhgShowTabChrome` and the `OhgShowEnabled` save/load)
  - `Services/EditNavigationService.cs:105`
  - `Services/ProductionOutputPreferencesStore.cs:84-86` (delete `OhgShowEnabled`)
  - `Services/OperatorSettingsProbe.cs:73-74`, `Services/SceneWorkspaceIntegrationProbe.cs:289-296` (delete the OHG toggle checks)
  - `CoreVideoPro.WinUI.csproj:41-51` (remove the ShowEngine `ProjectReference` and its comment block)
  - comments in `ViewModels/ObservableCollectionSync.cs:10`, `ObservableCollectionSyncTests.cs:10`, `MediaTransportGestureLedgerTests.cs:110`, `SceneCanvasEditorTeardownTests.cs:16` (they cite deleted OHG tests)
- Test: create `native-shell/CoreVideoPro.WinUI.Tests/ProductionPreferencesOhgCompatibilityTests.cs`; extend `SettingsSurfaceContentTests.cs`

**Interfaces:**
- Consumes: Task 4 (nothing outside these files references the OHG types any more).
- Produces: `StudioTab` without `OhgShow`; `StudioTabPlumbing.ParseTab("ohgshow") == StudioTab.Studio`.

- [ ] **Step 1: Write the failing tests**

`ProductionPreferencesOhgCompatibilityTests`:
- `OldProfileWithOhgShowEnabled_LoadsEverythingElse`:
  - deserialize `{"Version":14,"OhgShowEnabled":true,"StreamRtmpEnabled":false,"ProgramBufferFrames":2,"FfmpegBinDirectory":"C:\\ffmpeg\\bin"}` with `ProductionOutputPreferencesSerializer.Deserialize`;
  - the result is not null, `StreamRtmpEnabled` is false, `ProgramBufferFrames == 2` and `FfmpegBinDirectory` is `C:\ffmpeg\bin`.
- `Resave_DropsTheOhgKey`: `Serialize(Deserialize(that json)!)` does not contain `OhgShowEnabled`.
- `ParseTab_OhgshowFallsBackToStudio`: `StudioTabPlumbing.ParseTab("ohgshow") == StudioTab.Studio`, and `Enum.GetNames<StudioTab>()` does not contain `"OhgShow"`.

`SettingsSurfaceContentTests.NoOhgSurfacesRemain`: none of `ProductionSettingsWindow.xaml`, `.xaml.cs`, `SettingsPage.xaml` or `StudioWorkspace.xaml` contains `Ohg` or `OHG`.

- [ ] **Step 2: Run them and confirm they fail**

Run: `WT --filter "FullyQualifiedName~ProductionPreferencesOhgCompatibilityTests|FullyQualifiedName~SettingsSurfaceContentTests"`
Expected: FAIL (the enum member and the XAML still exist; `Resave` still writes the key).

- [ ] **Step 3: Delete and modify the files listed**

Build after each group. Use `rg -n "Ohg|ShowEngine" native-shell/CoreVideoPro.WinUI native-shell/CoreVideoPro.WinUI.Tests` until only these remain:
- `OhgFileRetirement` / `OhgFeedRows` references;
- the `"ohg.question"` / `"ohg.gfx` strings;
- comments that name the retirement.

- [ ] **Step 4: Run every suite and the probes**

Run: `WT`, `MC`, `CT`, `BUILD`, `LAYOUT`
Expected: all PASS. The probes no longer report any OHG check.

- [ ] **Step 5: Update docs**

- `docs/reference/context-menus-and-edit-links.md:70`: drop the "OHG Show seat, box and gallery buttons".
- `docs/reference/show-input-capacity.md:62`: drop the OHG capacity bullet.

- [ ] **Step 6: Commit**

```bash
git add -A native-shell docs/reference
git commit -m "refactor(ohg): remove the OHG Show tab, settings section, toggle and shell host (#1424)"
```

### Task 7: Delete the engine, its .NET host, scripts, CI job and its docs

**Files:**
- Delete:
  - `show-engine/` (whole workspace)
  - `native-shell/CoreVideoPro.ShowEngine/`, `native-shell/CoreVideoPro.ShowEngine.Tests/`
  - `scripts/validate-show-engine.mjs`, `scripts/validate-show-engine-judge.mjs`, `scripts/validate-show-engine-judge.test.mjs`
  - `docs/reference/ohg-show-engine-host.md` (after Step 1)
- Move to `docs/archive/`:
  - `docs/superpowers/plans/2026-09-07-show-engine-winui-workspace.md`, `…-outcomes.md`
  - `docs/superpowers/specs/2026-08-04-ohg-isadora-actor-reference.md`
- Modify:
  - `native-shell/CoreVideoPro.WinUI.sln:18,20` and their configuration lines (remove the two projects)
  - `package.json` (`workspaces` `:6-8`, scripts `:15-20,49,52`)
  - `package-lock.json` (regenerated)
  - `vitest.config.ts:4`
  - `.github/workflows/ci.yml` (job `show-engine` `:232-277`; `:468` `npm run build:show-engine`)
  - `.github/workflows/beta-candidate.yml:74`
  - `scripts/alpha-preflight.ps1:124`
  - `docs/reference/gotchas.md:~328`
  - `CLAUDE.md` (the "plus an optional fourth…" sentence and the `ohg-show-engine-host.md` row)
  - `README.md:162,169`
  - `docs/architecture-ownership.md:48,54,63`
  - `docs/mac-parity-plan.md:50-67`
  - `docs/qa/outputs-drill.md:31-32`, `scripts/qa/outputs-drill.ps1:38`, `scripts/qa/outputs-drill-lib.ps1:751` (comment text)
  - `native-shell/CoreVideoPro.WinUI/Services/DeviceLossPolicy.cs:63` (comment)
- Test: existing suites; a grep gate in Step 4.

**Interfaces:** none new.

- [ ] **Step 1: Move the native rules before deleting the host doc**

Add these to `docs/reference/gotchas.md`, beside the #480 note at `:328-330`. Copy the text from `ohg-show-engine-host.md:139-151` and generalise it ("any code that writes a scene route", not `OhgRouteSlotWriter`):
- "An empty route renders BLANK (#480)", including the `LayerSourceSelectionPolicy` operator-gesture rule and its `by=operator` / `by=refresh-ignored` log;
- "A route to an unassigned slot must clear `ParticipantId`, role and spotlight".

Confirm that `graphics-playout.md` (Task 4) already holds the explicit-action rule.

- [ ] **Step 2: Delete and modify the files listed. Run `npm install` to regenerate `package-lock.json`**

- [ ] **Step 3: Run the Node and .NET gates**

Run: `npm run test:unit`, `npm run test:scripts`, `npm run contract:check`, `dotnet build native-shell/CoreVideoPro.WinUI.sln -c Release -p:Platform=x64`, `MC`, `CT`, `WT`
Expected: all PASS. The `test:gate` script string no longer names `show-engine`.

- [ ] **Step 4: Leftover grep gate**

Run: `rg -n -i "show-engine|ShowEngine|showEngine" --glob '!docs/archive/**' --glob '!CHANGELOG.md' --glob '!docs/superpowers/**' --glob '!docs/BACKLOG.md' .`
Expected: matches only in:
- `scripts/sync-node-runtime-to-app.ps1`, `package-alpha.ps1`, `package-native*.ps1`, `scripts/alpha/Test-Alpha*.ps1`, `.github/workflows/beta-package-qualification.yml` (Task 8 removes these);
- native historical comments (`native/src/modules/OutputDestinationSupervisor*`).

- [ ] **Step 5: Commit**

```bash
git add -A
git commit -m "chore(ohg): delete the show engine, its .NET host, scripts and CI job; move its native rules to gotchas (#1424)"
```

### Task 8: Packaging keeps Node only for the scoreboard adapter, then the package is verified

**Files:**
- Modify:
  - `scripts/sync-node-runtime-to-app.ps1` (node only: no show-engine checks or copy, no `>= 24` check)
  - `scripts/package-alpha.ps1` (`:43-49`: runtime manifest `corevideo-node-runtime.json`, `entry='daktronics-scoreboard.mjs'`; delete the show-engine payload rule `:160-163`; keep the `node` / `show-engine` publish-contamination check `:31`)
  - `scripts/package-native.ps1:169-170` and `scripts/package-native-msix.ps1:164-167,352` (stop staging node)
  - `scripts/alpha/Test-AlphaPackage.ps1:26-29,48-62` (the required list drops `show-engine/*` and adds `daktronics-scoreboard.mjs`; an archive entry under `show-engine/` throws `Retired show-engine payload: <path>`; the provenance check reads `corevideo-node-runtime.json` and expects `entry == 'daktronics-scoreboard.mjs'`)
  - `scripts/alpha/Test-AlphaNodePackaging.ps1` (its synthetic packages carry the new manifest and no show-engine files; add the case `retired-show-engine` expecting the error `Retired show-engine payload`)
  - `docs/alpha-third-party-inventory.md:99-106` ("Bundled Node runtime (Daktronics scoreboard adapter)")
  - `docs/reference/installer.md` (one line: the package no longer contains `show-engine\`; `node\` serves the scoreboard adapter only)
  - `docs/reference/beta-release-runbook.md` (if it names show-engine staging; grep first)
- Test: `scripts/alpha/Test-AlphaNodePackaging.ps1` (self-test), plus the packaging verification below.

**Interfaces:**
- Consumes: nothing from earlier tasks except that `show-engine/` no longer exists.
- Produces: the package layout `node/node.exe` + `corevideo-node-runtime.json` + `daktronics-scoreboard.mjs`, with no `show-engine/`.

- [ ] **Step 1: Write the failing packaging self-test case**

Add the case `retired-show-engine` to `Test-AlphaNodePackaging.ps1`: a synthetic package that contains `show-engine/dist/host/main.js` must fail `Test-AlphaPackage.ps1` with `Retired show-engine payload`.
Also change the synthetic good package to carry `corevideo-node-runtime.json` with `entry: daktronics-scoreboard.mjs` and the file `daktronics-scoreboard.mjs`.

- [ ] **Step 2: Run it and confirm it fails**

Run: `$pin = Get-Content scripts/alpha/node-runtime.json -Raw | ConvertFrom-Json; Invoke-WebRequest $pin.url -OutFile $env:TEMP\pinned-node.exe; powershell -NoProfile -File scripts/alpha/Test-AlphaNodePackaging.ps1 -NodeExe $env:TEMP\pinned-node.exe`
Expected: FAIL (the good case is missing `show-engine/*`, or `retired-show-engine` passes).

- [ ] **Step 3: Implement the script changes listed**

- [ ] **Step 4: Run it and confirm it passes**

Run: the same command as Step 2.
Expected: every case PASS.

- [ ] **Step 5: Packaging verification (release-blocking; record the output in the PR body)**

1. Build the native core and publish the shell as the beta workflow does (`.github/workflows/beta-candidate.yml:60-100`), into `artifacts/beta-publish`.
2. Run `scripts/package-alpha.ps1 -ReleaseId beta-2026-12-31-verify0 -PublishDirectory artifacts/beta-publish -NativeBuildDirectory native/build-dev -NodeExe $env:TEMP\pinned-node.exe`.
   - Expected: success, and `artifacts/releases/beta-2026-12-31-verify0/CoreVideoPro-Beta/` has `node/node.exe` and `daktronics-scoreboard.mjs`, and no `show-engine/`.
3. Run `scripts/alpha/Test-AlphaPackage.ps1 -Archive <the zip it wrote>`. Expected: PASS.
4. With `$env:COREVIDEO_APP_DATA_DIR = "$env:TEMP\cvp-verify-profile"` (a new empty folder), run `<package>\CoreVideoPro.WinUI.exe --verify-runtime $env:TEMP\cvp-verify-runtime.json`.
   - Expected: exit 0, and a report with `passed: true`.
   - The profile folder has no `retired-ohg` (nothing to retire).
5. Scoreboard smoke:
   - start a local stub that serves `/data` with one Daktronics basketball sample (the fixture shape in `scripts/graphics/daktronics-scoreboard.test.mjs`) and a fake `POST /invoke` listener on a free port;
   - run `<package>\node\node.exe <package>\daktronics-scoreboard.mjs http://127.0.0.1:<p>/data varsity basketball`, pointed at that listener (use the script's existing endpoint override; read the script first and use what it supports);
   - stop it with Ctrl+C after the first post.
   - Expected: the listener received `graphics.scoreboard.set` for `varsity`.
6. Delete `artifacts/releases/beta-2026-12-31-verify0` and the temp profile. Never publish or tag.

- [ ] **Step 6: Commit**

```bash
git add scripts docs
git commit -m "build(ohg): drop the show-engine payload; Node stays for the scoreboard adapter only (#1424)"
```

### Task 9: Companion module drops the OHG fields

**Files:**
- Delete: `companion-module-corevideopro/src/ohgFields.ts`, `companion-module-corevideopro/src/ohgFields.test.ts`
- Modify:
  - `companion-module-corevideopro/src/main.ts:19-117,245-276` (remove the `ohgFields` import, `OHG_TALLY_COLOR`, `ohgFields`, the OHG variables, scalars and tally feedbacks, and `ohgFlag`)
  - `companion-module-corevideopro/src/manifest.test.ts:17,32,41` (use `'input/{slot}/name'` in place of `'ohg/slot/{slot}/tally'`)
- Test: `companion-module-corevideopro/src/manifest.test.ts`; create `companion-module-corevideopro/src/noOhg.test.ts`

**Interfaces:** none new. The `ohg.gfx.*` actions arrive through the existing manifest-driven action list.

- [ ] **Step 1: Write the failing test**

`noOhg.test.ts`:
- read `src/main.ts` as text and expect it not to contain `ohg/`, `ohgFields`, `ohg_health_engine` or `OHG_TALLY_COLOR`;
- load `../../contracts/control.manifest.json` and expect `Actions.map(a => a.Id)` to contain all four `ohg.gfx.*` ids.

- [ ] **Step 2: Run it and confirm it fails**

Run: `npm test --prefix companion-module-corevideopro -- noOhg`
Expected: FAIL.

- [ ] **Step 3: Implement the deletions**

- [ ] **Step 4: Run the module tests and the build**

Run: `npm test --prefix companion-module-corevideopro`, `npm run build --prefix companion-module-corevideopro`, `npm run test:unit`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add -A companion-module-corevideopro
git commit -m "chore(companion): remove the OHG variables and tally feedbacks (#1424)"
```

### Task 10: Final gate, changelog, backlog and follow-ups

**Files:**
- Modify:
  - `CHANGELOG.md`: "OHG show engine retired. Q&A uses your Mukana source or the typed queue. Old OHG files are moved to `retired-ohg` on first launch."
  - `docs/BACKLOG.md`: close #1424 and #1427; remove or close `:47` "dispose the probe OHG view model" and `:700` (#1088).

**Interfaces:** none.

- [ ] **Step 1: Run the whole Windows gate**

Run: `npm run test:gate`, `BUILD`, `LAYOUT`
Expected: all PASS.

- [ ] **Step 2: Leftover grep**

Run: `rg -n "OhgShow|ShowEngine|show-engine|OHG_LAN|ohgEnabled|ApplyLegacy" --glob '!docs/archive/**' --glob '!CHANGELOG.md' --glob '!docs/superpowers/**' --glob '!docs/BACKLOG.md' .`
Expected: no matches, except the native historical comments and `OhgFileRetirement` (which matches none of these patterns).

- [ ] **Step 3: Open the follow-up issues (label `backlog`) and add a row for each to `docs/BACKLOG.md`**

- "Mac: ⌘, opens Settings" (`CommandGroup(replacing: .appSettings)` → `selectedTab = .settings`; spec §5.8).
- "Port daktronics-scoreboard.mjs to PowerShell and drop the bundled Node" (spec §4.3 B), only if the owner answered Q1 with (a).
- "Remove the unused control action provider seam" (spec §7 call 7).

- [ ] **Step 4: Commit and open PR 2**

```bash
git add CHANGELOG.md docs/BACKLOG.md
git commit -m "docs: changelog and backlog for the OHG retirement (#1424)"
```
Open PR 2 ("Retire the OHG show engine, #1424"), with the Task 8 packaging verification output in the body.
