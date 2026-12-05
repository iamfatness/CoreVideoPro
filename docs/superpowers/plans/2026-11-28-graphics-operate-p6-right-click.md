# Graphics Operate P6: Right-click and Jump-to-edit Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Every on-screen object in Studio, Sources, Scenes, Graphics and Audio gets a context menu, and every menu has an "Edit…" item. Edit… lands on that exact object, already selected and scrolled into view, in the surface that edits it. Back returns to Studio unchanged. Companion and the API can make the same jumps.

**Architecture:**
- **Shell-only.** The core needs no change.
- **One link format.** `EditLink` (in `CoreVideoPro.Control`) parses and formats `edit://<kind>/<id>`. It is pure and is tested in Control.Tests.
- **One navigation service.** `EditNavigationService` (WinUI) switches the tab and mode, then asks the target surface to "select and reveal this id". It holds one return point for Back. It reaches StudioViewModel only through `IEditNavigationHost`, so WinUI.Tests can drive it with a fake host.
- **One menu item model.** P1 Task 13's `GraphicsMenuItem` record and its `BuildItems(...)` builder pattern are reused. P6 appends optional fields to the record. One `ContextMenuRenderer` turns items into a `MenuFlyout`, and one `ContextMenuDispatcher` runs the chosen item. Each object kind gets a pure builder: `SourceMenuBuilder`, `SceneMenuBuilder`, `MonitorMenuBuilder`, `AudioStripMenuBuilder`, `ShotLayoutMenuBuilder`.
- **Control actions:** `ui.edit.open(target)` and `ui.edit.back()`, added through `ControlActionRegistry` and `StudioControlSurface`, with regenerated contracts.

**Tech Stack:** C# / .NET 9, WinUI 3, xUnit (Control.Tests, WinUI.Tests), the compiled-XAML probe chain under `--verify-operator-settings` (run by `scripts/test-studio-layout.ps1`), and the contract generator.

**Spec:** `docs/superpowers/specs/2026-11-28-graphics-operate-design.md` section 6.6, with the P6 acceptance in section 7. Execution: `2026-11-28-graphics-operate-execution.md`, slices 6.1 (Tasks 1–6), 6.2 (Tasks 7–11) and 6.3 (Tasks 12–15). Task 16 holds the docs.

**Precondition:** P1 is merged into `feat/graphics-operate`. Task 1 Step 0 checks for it.

## Global Constraints

- **Read first:** `CLAUDE.md`, `docs/reference/winui-crash-class-0xc000027b.md`, `docs/reference/studioviewmodel-strangler.md` (new VM code goes in partials, never `StudioViewModel.cs`), `docs/reference/scenes.md` and `docs/reference/studio-layout-fit.md`.
- **Naming trap (code fact):** the nav button labelled **Sources** selects `StudioTab.Inputs` (`SourcesInputsPage` → `SourcesWorkspaceControl`). `StudioTab.Sources` is the **Scenes** builder (`SourcesPage`). `StudioTabPlumbing.ParseTab` maps both "sources" and "scenes" to it.
- **Link kinds and ids:**
  - `edit://source/<id>`: the canonical unified source id (`zoom:<pid>`, `capture:<id>`, `media:<id>`, the format of `ShowInputSlotViewModel.SourceId`), or `input-<n>` for a Show Input slot (1–16).
  - `edit://scene/<sceneId>`
  - `edit://graphic-row/<rowId>`
  - `edit://design/<designId>`
  - `edit://audio/<channelId>`: an `AudioParticipantRow.Id`. A `zoom:<pid>` id is also accepted and resolves to `<pid>`.
- **Landing surfaces:**

  | Kind | Tab and mode | Revealed |
  |---|---|---|
  | source | `StudioTab.Inputs` | row selected, inspector open (`SourcesWorkspaceState.Inspect`), scrolled into view, focused |
  | scene | `StudioTab.Sources` (Scenes) | scene cued to Preview, `ScenePicker` scrolled to it and focused |
  | graphic-row | `StudioTab.Overlays`, `GraphicsMode = manage` | row selected in the Manage list with its inspector, focused |
  | design | `StudioTab.Overlays`, Design → Designer | `OpenGraphicsDesignInDesignerAsync`; its refusal text is passed through |
  | audio | `StudioTab.Audio`, `SetAudioTabMode("show")` | `SelectParticipantCommand(channel)`, channel button scrolled into view and focused |

- **Nothing changes Program unless labelled.** A menu item may change Program video or graphics only when its label is one of: Take, Cue and Take, Fade to black, Show, Hide, Update, Update on air. `ContextMenuSafety` (Task 7) enforces this in a test. Audio-mix items (Mute, Solo, Route) are labelled by their own verbs and match the strip's existing buttons.
- **Destructive items** (Remove…, Remove from scene…) come last, after a separator. They confirm through P1's `GraphicsConfirm.ConfirmAsync`, and are disabled with a reason while the object is on air.
- **Disabled items show their reason inline** as `"<Text> — <reason>"`, plus `AutomationProperties.HelpText`. WinUI shows no tooltip on a disabled item.
- **Keyboard:**
  - Menus open from right-click and the Menu key (`ContextFlyout`/`ContextRequested`). **Shift+F10 is never a menu key:** it stays shot layout 10 regardless of focus (coordinator ruling 2026-11-28, superseding this plan's earlier yield rule).
  - Every item has an access key.
  - No menu item gets a `KeyboardAccelerator`, so menus never steal F-keys.
  - Escape closes the menu and focus returns to its owner.
- **WinUI safety:** menus are rebuilt on `Opening`, a transient on-demand build like `OverlayLayerMenuBuilder`. Never rebuild a bound collection.
- **Never rename a control action id.** New ids: `ui.edit.open`, `ui.edit.back`.
- **Anti-goals:**
  - No Program change from an unlabelled item.
  - No new layout stutter: the Back button appears or disappears through Visibility only.
  - No output tolerance change.
- **Acceptance:** the `ui-quality` checklist with probe screenshots. Anything not checked is recorded as unverified. The OS-key paths (a real Shift+F10, Menu key or Escape press) can't be injected in a probe. The owner verifies them in acceptance.

**Shorthand used below:**
- `$WT` = `dotnet test native-shell/CoreVideoPro.WinUI.Tests/CoreVideoPro.WinUI.Tests.csproj -p:WindowsAppSDKBootstrapAutoInitializeOptions_Default=false -p:WindowsAppSDKBootstrapAutoInitializeOptions_None=true`
- `$CT` = `dotnet test native-shell/CoreVideoPro.Control.Tests/CoreVideoPro.Control.Tests.csproj`
- `$BUILD` = `dotnet build native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj -c Release -p:Platform=x64`, expecting `0 Error(s)`
- `$PROBE` = `powershell -File scripts/test-studio-layout.ps1 -ReportDirectory artifacts/test-results/p6-<task>-<n>` (a new directory every run, as the script requires). Expected output: four lines `... layout passed: N checks.` and exit 0.

## Review Focus

1. **Back while Preview changed underneath.** Edit scene… cued scene B over A. The operator then cues C. Back must not re-cue A over C (Task 2).
2. **A link opened while its surface is collapsed or not yet loaded.** The pending id must be consumed when the surface registers, and only once (Task 2, Task 3).
3. **Shift+F10 pressed with any element focused.** It always cues shot layout 10 and never opens a menu; the Menu key opens the focused object's menu (Task 7).
4. **Remove from scene on a scene that is on Program.** The item is disabled with its reason, and Program's routes are untouched (Task 9).
5. **A control-API `ui.edit.open` arriving off the UI thread.** It must be marshalled by `StudioControlSurface.InvokeAsync`'s existing UI enqueue, never by a new path (Task 6).

---

## Phase 6.1: navigation, Back and control actions

### Task 1: `EditLink` parse and format

**Files:**
- Create: `native-shell/CoreVideoPro.Control/EditLink.cs`
- Test: `native-shell/CoreVideoPro.Control.Tests/EditLinkTests.cs`

**Interfaces:**
- Produces:
  - `public enum EditTargetKind { Source, Scene, GraphicRow, Design, Audio }`
  - `public sealed record EditLink(EditTargetKind Kind, string Id)` with:
    - `static string Segment(EditTargetKind kind)`, returning `"source" | "scene" | "graphic-row" | "design" | "audio"`
    - `string Format()`, which returns `"edit://" + Segment(Kind) + "/" + Uri.EscapeDataString(Id)`
    - `static bool TryParse(string? text, out EditLink? link, out string? error)`. It requires the literal prefix `edit://` and a lower-case segment up to the first `/`. The rest, unescaped with `Uri.UnescapeDataString`, is the id; its case is kept and it must be non-empty after trim.
  - Error strings: `"Edit link must look like edit://<source|scene|graphic-row|design|audio>/<id>."` and `"Edit link has no id."`

- [ ] **Step 0: Check the P1 precondition.**
  - Run `git log --oneline -1 && grep -rln "record GraphicsMenuItem" native-shell/CoreVideoPro.WinUI && grep -rn "ConfirmAsync" native-shell/CoreVideoPro.WinUI/Services/GraphicsConfirm.cs && grep -n "Manage" native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.cs | head -3`.
  - Expected: each grep prints a hit.
  - If any is missing, stop and report "P1 not merged".
- [ ] **Step 1: Write failing tests:**
  - `SegmentsMatchTheSpec`: the five strings exactly.
  - `RoundTripsEveryKindIncludingColonsAndSlashesInIds`: ids `"capture:screen:a/b"`, `"zoom:16778240"`, `"custom-3"`; `TryParse(link.Format())` returns an equal record.
  - `AcceptsUnescapedColonIds`: `"edit://source/zoom:123"` gives `(Source, "zoom:123")`.
  - `RejectsWrongSchemeUnknownKindUpperCaseKindAndEmptyId`:
    - `"http://source/x"`, `"edit://clip/x"` and `"edit://Source/x"` give the first error;
    - `"edit://scene/"` and `"edit://scene/%20"` give the second.
- [ ] **Step 2: Run them and see them fail:** `$CT --filter EditLinkTests`. Expected: build error or FAIL (the type doesn't exist).
- [ ] **Step 3: Implement** `EditLink.cs` as specified (about 40 lines, no dependencies).
- [ ] **Step 4: Run them and see them pass:** `$CT --filter EditLinkTests`. Expected: `Passed! - Failed: 0`.
- [ ] **Local gate:** `$CT` → 0 failed.
- [ ] **Step 5: Commit:** `git commit -m "EditLink: parse and format edit:// deep links (P6)"`

### Task 2: `EditNavigationService` with one return point

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Services/EditNavigationService.cs`
- Create: `native-shell/CoreVideoPro.WinUI/Services/EditTargetResolver.cs`
- Create: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.EditNavigation.cs` (partial). It holds the `StudioEditNavigationHost` adapter and the property.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/EditNavigationServiceTests.cs` and `EditTargetResolverTests.cs`

**Interfaces:**
- Produces, in `EditNavigationService.cs`:
  - `public interface IEditRevealSurface { EditTargetKind Kind { get; } Task<string?> RevealAsync(string id); }`. It returns null when revealed, else the refusal text.
  - `public interface IEditNavigationHost` with these members:
    - `StudioTab ActiveTab { get; set; }`
    - `string GraphicsMode { get; set; }`
    - `string AudioTabMode { get; }` and `void SetAudioTabMode(string mode)`
    - `string PreviewSceneId { get; }` and `string ActiveSceneId { get; }`
    - `void CueScene(string sceneId)`, through `SelectSceneCommand`
    - `bool SceneExists(string id)` and `bool RowExists(string id)`
    - `Task<string?> OpenDesignAsync(string designId)`. It returns null when opened, else the reason; an unknown id gives `"No design '<id>'."`.
    - `int? ResolveSourceSlot(string id)` and `string? ResolveAudioChannel(string id)`
    - `void SetStatus(string text)`
    - `event Action<StudioTab>? ActiveTabChanged`
  - `public sealed record EditReturnPoint(StudioTab Tab, string GraphicsMode, string AudioTabMode, string PreviewSceneId, string? SceneCuedByEdit, WeakReference<object>? Focus)`
  - `public sealed partial class EditNavigationService(IEditNavigationHost host) : ObservableObject`, with:
    - `[ObservableProperty] bool _canGoBack` and `[ObservableProperty] string _backLabel = ""` ("Back to Studio", or "Back to <tab label>")
    - `EditReturnPoint? ReturnPoint { get; }`
    - `void Register(IEditRevealSurface surface)` and `void Unregister(IEditRevealSurface surface)`. Registering consumes a pending id of that kind.
    - `Task<ControlInvokeResult> OpenAsync(EditLink link, object? focusOrigin = null)`
    - `ControlInvokeResult Back()`. When there is nothing to return to it fails with `"Nothing to go back to."`.
- Produces, in `EditTargetResolver.cs` (static, pure):
  - `int? SourceSlot(string id, IReadOnlyList<(int Slot, string? SourceId)> inputs)`. `input-<n>` maps to n when 1–16; otherwise the slot whose `SourceId` equals `id`, ordinal.
  - `string? AudioChannel(string id, IReadOnlyList<string> channelIds)`: an exact match first, then `zoom:<pid>` → `<pid>` when present.
  - `string? SourceIdForRoute(SourceRoute route, Func<int, string?> slotSourceId)`. A `CaptureDevice` route gives `capture:<id>`; `ShowInputSlotNumber n` gives `slotSourceId(n) ?? $"input-{n}"`; a `ParticipantId` starting with `media:` is returned as is; any other `ParticipantId` gives `zoom:<pid>`; anything else (role, spotlight) gives null.
- Produces `StudioViewModel.EditNavigation : EditNavigationService` (lazy, built over `new StudioEditNavigationHost(this)`).
- **Rules OpenAsync implements:**
  1. **Validate first.** An unknown scene, row, design, slot or channel is refused with a reason, and nothing changes. The refusals are `"No scene '<id>'."`, `"No graphics row '<id>'."`, `"No Show Input holds '<id>'."` and `"No audio channel '<id>'."`.
  2. If the host is not already on the target tab and there is no return point, capture one from the current state. A second Edit… opened from a target tab keeps the original return point (one level, back to where the operator started).
  3. Set the tab and mode from the landing table. For a scene, call `CueScene(id)` and record `SceneCuedByEdit = id`, unless it is already on Preview.
  4. If a surface of that kind is registered, `await RevealAsync(id)` after `await Task.Yield()`, so the newly visible tab measures first. Otherwise hold the id as pending.
  5. A refusal from the surface is returned and shown with `SetStatus`. The tab stays where it went, and Back stays available.
- **Rules Back implements:**
  - Restore `Tab`, `GraphicsMode` and `AudioTabMode`.
  - Re-cue `PreviewSceneId` only when all three hold: `SceneCuedByEdit` is not null, `host.PreviewSceneId == SceneCuedByEdit`, and `SceneExists(saved)`.
  - Clear the return point. The view restores focus from `ReturnPoint.Focus` (Task 5).
- **Clearing:** an `ActiveTabChanged` the service didn't cause, to a tab that is neither the origin nor the current target, clears the return point.
- **Structural rule:** `IEditNavigationHost` has no Take, Show or Hide member, so the service cannot change Program.

- [ ] **Step 1: Write failing tests** (`FakeHost` and `FakeSurface` inside the test file):
  - `OpenSourceSwitchesToInputsAndRevealsTheIdOnce`: `ActiveTab == Inputs`; the surface received `["zoom:a"]` exactly once; `CanGoBack`; `BackLabel == "Back to Studio"`.
  - `BackRestoresTabGraphicsModeAndAudioModeExactly`: start on Studio with mode `design` and audio `routing`; open an audio link; Back. All three are restored and `CanGoBack == false`.
  - `EditSceneCuesPreviewAndBackRecuesThePreviousPreview`: Preview A, Program P. Open scene B: Preview B. Back: Preview A. `ActiveSceneId == P` throughout.
  - `BackDoesNotRecueWhenPreviewChangedMeanwhile` (Review Focus 1): after opening B, the host cues C; Back leaves Preview C.
  - `UnknownIdsAreRefusedWithReasonAndChangeNothing`: one case per kind; the tab, `ReturnPoint` and `PreviewSceneId` are unchanged, and the error equals the rule text.
  - `OpeningFromTheTargetTabRevealsInPlaceWithoutAReturnPoint`
  - `ASecondEditFromATargetTabKeepsTheOriginalReturnPoint`: Studio → source → audio; Back lands on Studio.
  - `ManualTabChangeElsewhereClearsBack`
  - `PendingIdIsDeliveredOnRegisterAndOnlyOnce` (Review Focus 2)
  - `SurfaceRefusalIsReturnedAndKeepsBack`
  - `EditTargetResolverTests`:
    - `InputNMapsToSlot` (1, 16; 0 and 17 give null)
    - `CanonicalIdFindsItsSlot`
    - `ZoomIdResolvesToTheRawChannel`
    - `RouteSourceIds`: one case per route mode, role giving null
- [ ] **Step 2: Run them and see them fail:** `$WT --filter "FullyQualifiedName~EditNavigationServiceTests|FullyQualifiedName~EditTargetResolverTests"` → FAIL.
- [ ] **Step 3: Implement** the service, the resolver and the host adapter.
  - The adapter maps:
    - `ActiveTab`, `GraphicsMode`, `PreviewSceneId` and `ActiveSceneId` to the VM properties;
    - `CueScene` to `SelectSceneCommand.Execute`;
    - `OpenDesignAsync` to `GraphicsLibrary.Document.Designs` lookup, then `OpenGraphicsDesignInDesignerAsync`, returning `result.Ok ? null : result.Message`;
    - `ResolveSourceSlot` to `EditTargetResolver.SourceSlot` over `ShowInputEditors`;
    - `ResolveAudioChannel` over `AudioParticipantRows.Select(r => r.Id)`;
    - `SetStatus` to `CommandStatus`;
    - `ActiveTabChanged` to the existing `OnActiveTabChanged` hook, with one added line.
  - Adding `_audioTabMode` read access may need a public getter `AudioTabMode`. Add it in the partial.
- [ ] **Step 4: Run them and see them pass** (same filter) → `Failed: 0`.
- [ ] **Local gate:** `$WT` → 0 failed; `$BUILD` → 0 errors.
- [ ] **Step 5: Commit:** `"EditNavigationService: edit:// links, one return point, pending reveal (P6)"`

### Task 3: Reveal on Sources and Scenes

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/SourcesWorkspaceControl.cs`. Implement `IEditRevealSurface` (Kind `Source`): `Register` in `Attach()`, `Unregister` in `Detach()`.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/SourcesPage.xaml.cs`. Implement `IEditRevealSurface` (Kind `Scene`): register in `OnLoaded` (line 52), unregister in `OnUnloaded` (61).
- Create: `native-shell/CoreVideoPro.WinUI/Services/EditNavigationProbe.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/Services/OperatorSettingsProbe.cs:80`. Add `await EditNavigationProbe.CheckAsync(window, checks, Path.GetDirectoryName(Path.GetFullPath(reportPath))!);` after `SceneWorkspaceIntegrationProbe`.

**Interfaces:**
- `SourcesWorkspaceControl.RevealAsync(string id)`:
  1. Find the row whose `Input.SourceId == id`, or slot n for `input-<n>`.
  2. If `!State.Matches(input)`, set `State.Category = "All sources"` and `State.Query = ""`.
  3. Call `State.Inspect(input)` and `UpdateLayout()`.
  4. Call `_rows[slot].StartBringIntoView()` and `_rows[slot].Focus(FocusState.Programmatic)`.
  5. Return null, or `"No Show Input holds '<id>'."`.
- `SourcesPage.RevealAsync(string sceneId)`: the host already cued the scene. Wait for `ScenePicker.SelectedValue == sceneId` (one `DispatcherQueue` tick), then call `ScenePicker.ScrollIntoView(ScenePicker.SelectedItem)` and focus the selected `ListViewItem` through `ContainerFromItem`. Return null, or `"Scene '<id>' did not reach the Scenes list."`.
- `EditNavigationProbe.CheckAsync(Window, List<string> checks, string dir)`. It builds an isolated studio with three synthetic sources, using the setup copied from `SourcesWorkspaceIntegrationProbe.CheckAsync` (lines 26–43), and hosts a compiled `new StudioWorkspace { ViewModel = studio }`.

- [ ] **Step 1: Write the failing probe checks:**
  - `edit-source-opens-sources-with-row-selected-and-inspector-open`: from Studio, `await studio.EditNavigation.OpenAsync(new(Source, "capture:synthetic-camera"))`. Then `ActiveTab == Inputs`, `workspace.State.SelectedInput.SourceId == "capture:synthetic-camera"`, `State.InspectorOpen`, the row is focused and the row's bounds lie inside the table's viewport.
  - `edit-source-clears-a-filter-that-hid-it`: set `State.Query = "zzz"` first; after OpenAsync the row is visible.
  - `edit-scene-opens-scenes-on-that-scene-and-leaves-program`: `ActiveTab == Sources`, `ScenePicker.SelectedValue == id`, and `ActiveSceneId` is unchanged.
  - Save a screenshot of each landing to `dir/p6-edit-source.png` and `dir/p6-edit-scene.png`.
- [ ] **Step 2: Run them and see them fail:** `$BUILD`, then `$PROBE` → the operator-settings line throws with the first new check's message.
- [ ] **Step 3: Implement** both surfaces.
- [ ] **Step 4: Run them and see them pass:** `$BUILD`, then `$PROBE` → four `passed` lines.
- [ ] **Local gate:** `$WT` → 0 failed; `$PROBE` → pass.
- [ ] **Step 5: Commit:** `"Edit links land on Sources rows and Scenes (P6)"`

### Task 4: Reveal on Graphics (rows, designs) and Audio

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.cs`. Implement `IEditRevealSurface` (Kind `GraphicRow`) only when `Mode == GraphicsPlayoutMode.Manage`, registering on Loaded and on the Mode change. `RevealAsync(rowId)` selects the row with the same selection path a row click uses, refreshes the inspector, then calls `StartBringIntoView` and focuses the row.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/AudioPage.xaml`. Name the channel-select repeater (line ~953) `x:Name="ChannelSelectRepeater"`.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/AudioPage.xaml.cs`. Implement `IEditRevealSurface` (Kind `Audio`): `RevealAsync(channel)` runs `ViewModel.SelectParticipantCommand.Execute(channel)`, then `ChannelSelectRepeater.GetOrCreateElement(index)`, `StartBringIntoView()` and `Focus(Programmatic)`. It refuses with `"No audio channel '<id>'."`.
- Modify: `EditNavigationProbe.cs` (checks below).
- Design links need no surface: `OpenDesignAsync` is the reveal, because the Designer opening shows the design.

- [ ] **Step 1: Write the failing probe checks:**
  - `edit-graphic-row-opens-manage-with-row-selected`: `ActiveTab == Overlays`, `GraphicsMode == "manage"`, the selected row id equals the target, and the inspector is visible.
  - `edit-audio-opens-audio-with-channel-selected`. Add one synthetic row to `studio.AudioParticipantRows` (`Id = "synthetic-a"`), then open `edit://audio/zoom:synthetic-a`. Expect `ActiveTab == Audio`, `SelectedParticipantId == "synthetic-a"`, and the channel button focused.
  - `edit-design-unknown-is-refused-and-tab-unchanged`: `ok == false`, error `"No design 'nope'."`, tab still Studio.
    - Opening a real design needs a core. That path is unit-tested through the host adapter and owner-checked; record it as unverified in the probe report.
- [ ] **Step 2: Run them and see them fail** (`$BUILD`, `$PROBE`).
- [ ] **Step 3: Implement.** Inspector visibility follows the existing Manage inspector state; don't add a second one.
- [ ] **Step 4: Run them and see them pass** (`$BUILD`, `$PROBE`).
- [ ] **Local gate:** `$WT`, `$PROBE`.
- [ ] **Step 5: Commit:** `"Edit links land on graphics rows, designs and audio channels (P6)"`

### Task 5: Back affordance

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Views/StudioWorkspace.xaml`. In the nav `StackPanel` (before the "Studio" button, ~line 178), add:
  ```xml
  <Button x:Name="EditBackButton" Style="{StaticResource GhostButton}" Click="OnEditBackClicked"
          Visibility="{x:Bind ViewModel.EditNavigation.CanGoBack, Mode=OneWay}"
          AutomationProperties.Name="{x:Bind ViewModel.EditNavigation.BackLabel, Mode=OneWay}">
      <Button.KeyboardAccelerators><KeyboardAccelerator Key="Left" Modifiers="Menu"/></Button.KeyboardAccelerators>
      <StackPanel Orientation="Horizontal" Spacing="6"><FontIcon Glyph="&#xE72B;" FontSize="12"/>
          <TextBlock Text="{x:Bind ViewModel.EditNavigation.BackLabel, Mode=OneWay}"/></StackPanel>
  </Button>
  ```
- Modify: `StudioWorkspace.xaml.cs`. Add `OnEditBackClicked`. It reads `ReturnPoint.Focus` before calling `Back()`, then, after one dispatcher tick, focuses that element if it is still `IsLoaded`, else the active scene button.
- Modify: `EditNavigationProbe.cs` and `StudioWorkspaceLayoutProbe.cs` (fit).

- [ ] **Step 1: Write the failing probe checks:**
  - `back-restores-studio-unchanged`. Record `ActiveSceneId`, `PreviewSceneId`, `ShowGraphicsPanel`, `GraphicsRailWidth`, the rail `ScrollViewer.VerticalOffset` and the multiview host's `TileRects` reference. Open a source link, invoke `EditBackButton` through `ButtonAutomationPeer`, then compare: all equal, and `ActiveTab == Studio`.
  - `back-returns-focus-to-the-origin`: give `OpenAsync` a scene button as `focusOrigin`; after Back, `FocusManager.GetFocusedElement` is that button.
  - `back-button-hidden-without-a-return-point`
  - `back-button-fits-at-1360x768`: run the existing containment and overlap checks of `docs/reference/studio-layout-fit.md` on the nav bar with the button visible.
- [ ] **Step 2: Run them and see them fail;** **Step 3: Implement;** **Step 4: Run them and see them pass** (`$BUILD`, `$PROBE`). Save `p6-back-visible.png`.
- [ ] **Local gate:** `$WT`, `$PROBE`.
- [ ] **Step 5: Commit:** `"Back to Studio after any Edit… jump, focus restored (P6)"`

### Task 6: Control actions `ui.edit.open` and `ui.edit.back`

**Files:**
- Modify: `native-shell/CoreVideoPro.Control/ControlActionRegistry.cs`. Add a block `// ---- Operator UI ----` after Multiview (~line 306):
  - `new("ui.edit.open", "Open editor", "Jump the operator UI to the editor for one object: edit://source/<id> | scene/<id> | graphic-row/<id> | design/<id> | audio/<channel>. Selects and reveals it; never changes Program. Unknown ids are refused.", new[] { new ControlParam("target", s, true, "edit://<kind>/<id>") })`
  - `new("ui.edit.back", "Back from editor", "Return the operator UI to where the last Edit jump started. Refused when there is nothing to go back to.")`
- Modify: `native-shell/CoreVideoPro.WinUI/Services/StudioControlSurface.cs`.
  - Add both ids to `SupportedActionIds` (line 62).
  - Add the cases next to `view.setMode` (353). They run inside the existing UI enqueue (Review Focus 5):
    ```csharp
    case "ui.edit.open":
        return EditLink.TryParse(Str(args, 0), out var link, out var linkError)
            ? await _vm.EditNavigation.OpenAsync(link!).ConfigureAwait(true)
            : ControlInvokeResult.Fail(linkError!);
    case "ui.edit.back":
        return _vm.EditNavigation.Back();
    ```
- Regenerate:
  1. `$env:COREVIDEO_WRITE_CONTROL_CONTRACT='1'; $CT --filter ControlManifestExportTests; Remove-Item Env:COREVIDEO_WRITE_CONTROL_CONTRACT`
  2. Add rows to `contracts/control.platforms.json`: `{"id": "ui.edit.open", "mac": "blocked", "blockedOn": "STU"}` and `{"id": "ui.edit.back", "mac": "blocked", "blockedOn": "STU"}`.
  3. Add cases to `contracts/control.fixtures.json`, each with `"hosts": ["windows"]`:
     - `ui-edit-open-binds-target`: body `{"action":"ui.edit.open","args":["edit://scene/intro"]}`; expect 200, invocations `[{"action":"ui.edit.open","args":["edit://scene/intro"]}]`.
     - `ui-edit-open-missing-target`: expect 400 `"Action 'ui.edit.open' requires parameter 'target' at position 0."`, invocations `[]`.
  4. `npm run contract:generate`, then `npm run contract:check`; revert EOL-only diffs (`git diff --ignore-cr-at-eol --stat` must list only intended files).
- Test: `native-shell/CoreVideoPro.Control.Tests/ControlActionRegistryTests.cs`

- [ ] **Step 1: Write failing tests:**
  - `RegistryExposesUiEditOpenAndBack`: exact ids, one required string param `target` on open, none on back.
  - The two fixture cases above.
  - The existing coverage test (SupportedActionIds ⊇ registry) fails until the surface lists the ids.
- [ ] **Step 2: Run them and see them fail:** `$CT` → FAIL on the new tests.
- [ ] **Step 3: Implement and regenerate.**
- [ ] **Step 4: Run them and see them pass:**
  - `$CT` → 0 failed;
  - `npm run contract:check` → exit 0, no diff;
  - `cd companion-module-corevideopro && npm test && npm run lint && npm run build` → pass. The module reads actions from the manifest at runtime, so it needs no code change.
- [ ] **Local gate:** C#, contracts, Companion rows.
- [ ] **Step 5: Commit:** `"ui.edit.open / ui.edit.back control actions and contracts (P6)"`

## Phase 6.2: menus for sources, multiview tiles and the scene rail

### Task 7: One menu model, renderer, dispatcher, safety and keys

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Views/GraphicsRowMenuBuilder.cs` (P1). Append optional members to `GraphicsMenuItem`:
  `GraphicsMenuItem(string Text, string? ActionId, bool Enabled, string? DisabledReason, bool Separator, IReadOnlyList<object?>? Args = null, IReadOnlyList<GraphicsMenuItem>? Children = null, bool? IsChecked = null, bool Confirm = false, char? AccessKey = null)`.
  P1 constructions keep compiling. P1's flyout wiring moves to the renderer below, so wording and keys are identical everywhere.
- Create: `native-shell/CoreVideoPro.WinUI/Views/ContextMenuRenderer.cs`
- Create: `native-shell/CoreVideoPro.WinUI/Views/ContextMenuDispatcher.cs`
- Create: `native-shell/CoreVideoPro.WinUI/Views/ContextMenuSafety.cs`
- Create: `native-shell/CoreVideoPro.WinUI/Views/ContextMenuKeys.cs`
- Modify: `StudioWorkspace.xaml.cs`, `OnGraphicsHotkeyInvoked` (P1 version of lines 61–79). It returns before routing when `ContextMenuKeys.YieldsToContextMenu(sender.Key, sender.Modifiers, FocusedHasContextMenu())` is true (Review Focus 3). `FocusedHasContextMenu()` walks `VisualTreeHelper.GetParent` from the focused element up to `this`, looking for a non-null `ContextFlyout`.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/ContextMenuModelTests.cs`

**Interfaces:**
- `ContextMenuKeys`:
  - `static IReadOnlyList<GraphicsMenuItem> AssignAccessKeys(IReadOnlyList<GraphicsMenuItem> items)`. Per menu level, recursively, each non-separator item gets the first letter of its `Text` not already used at that level, case-insensitive. If every letter is taken, it gets the first unused digit.
  - `static bool YieldsToContextMenu(VirtualKey key, VirtualKeyModifiers mods, bool focusedHasMenu) => key == VirtualKey.F10 && mods == VirtualKeyModifiers.Shift && focusedHasMenu;`
- `ContextMenuRenderer.Render(MenuFlyout flyout, IReadOnlyList<GraphicsMenuItem> items, Func<GraphicsMenuItem, Task> invoke)`. It clears the flyout and runs `AssignAccessKeys`.
  - A separator becomes a `MenuFlyoutSeparator`.
  - `Children` becomes a `MenuFlyoutSubItem`.
  - `IsChecked` becomes a `ToggleMenuFlyoutItem`; anything else becomes a `MenuFlyoutItem`.
  - A disabled item gets `Text = $"{Text} — {DisabledReason}"`, `IsEnabled = false` and `AutomationProperties.HelpText = DisabledReason`.
  - It sets `AccessKey`, and never adds `KeyboardAccelerators`.
- `ContextMenuDispatcher.InvokeAsync(StudioViewModel studio, XamlRoot root, GraphicsMenuItem item, IReadOnlyDictionary<string, Func<IReadOnlyList<object?>, Task>> local)`:
  - If `Confirm`, it awaits `GraphicsConfirm.ConfirmAsync(root, item.Text.TrimEnd('…'), "This can't be undone.", "Remove")` and stops on false.
  - `ui.edit.open` and `ui.edit.back` go to `studio.EditNavigation` directly: one service, the same one the control surface calls.
  - An id starting `local.` goes to `local[id]`.
  - Anything else goes to `GraphicsPlayoutActions.InvokeAsync(studio, id, args)`.
  - A refusal is shown in `studio.CommandStatus`, never as a modal.
- `ContextMenuSafety`:
  - `static readonly IReadOnlySet<string> ProgramChangingIds = { "transport.take", "transport.ftb.toggle", "graphics.playIn", "graphics.playOut", "graphics.row.toggle", "graphics.row.update", "graphics.palette.updateOnAir", "graphics.layout.take", "local.scene.take" }`
  - `static readonly IReadOnlyList<string> ProgramLabels = ["Take", "Cue and Take", "Fade to black", "Show", "Hide", "Update", "Update on air"]`
  - `static IEnumerable<string> Violations(IEnumerable<GraphicsMenuItem> items)`: recursive. It yields the text of every item whose `ActionId` is in the set and whose `Text` does not start with a label.

- [ ] **Step 1: Write failing tests:**
  - `AccessKeysAreUniquePerLevelAndCoverEveryItem`: menu "Edit source…, Send to Preview, Rename, Remove…" gives E, S, R, M.
  - `ShiftF10YieldsOnlyWhenTheFocusedObjectHasAMenu`
  - `PlainF10AndCtrlShiftF10NeverYield`
  - `SafetyFlagsAnUnlabelledProgramAction`: `new("Go", "transport.take", true, null, false)` is a violation; `"Take"` is not.
  - `P1RowAndChipMenusHaveNoSafetyViolations`: run `GraphicsRowMenuBuilder.BuildItems` over on/off Program × dirty.
- [ ] **Step 2: Run them and see them fail:** `$WT --filter ContextMenuModelTests`.
- [ ] **Step 3: Implement,** and switch P1's row and chip flyouts to `ContextMenuRenderer` and `ContextMenuDispatcher`.
  - P1's **Edit design…** becomes `ui.edit.open [edit://design/<designId>]` when `GraphicsDesignForRow(row)` is not null, so Back works. Otherwise it keeps P1's builder fallback.
  - P1's **Edit text…** stays in place in the rail (the rail's EDIT section is that row's editor). The same item outside the rail (Task 12's Graphics on air ▸) uses `ui.edit.open [edit://graphic-row/<rowId>]`, selected by a `bool inRail` parameter on the chip builder.
- [ ] **Step 4: Run them and see them pass,** plus P1's `GraphicsRowMenuBuilderTests` (unchanged, still passing) and `GraphicsHotkeyRouterTests`.
- [ ] **Local gate:** `$WT`, `$BUILD`, `$PROBE`. P1's `row-menu-opens-on-shift-f10` still passes.
- [ ] **Step 5: Commit:** `"One context-menu model: renderer, dispatcher, access keys, Program safety (P6)"`

### Task 8: Fold the existing menus into the pattern

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Views/OverlayLayerMenuBuilder.cs`. Add `internal static IReadOnlyList<GraphicsMenuItem> BuildItems(IReadOnlyList<(string Name, string Option)> browsers, IReadOnlyList<(string Name, string Option)> media, IReadOnlyList<(string Label, string Value)> addSourceOptions, IReadOnlyList<(string Label, string Value)> placements)`.
  - It keeps today's order and texts exactly. The leaf items are `local.overlay.add` with `Args = [$"{placement}|{option}"]`.
  - `Populate(MenuFlyout, StudioViewModel?)` keeps its signature and becomes `BuildItems` + `ContextMenuRenderer.Render`, with a local handler that runs `AddOverlayLayerCommand`.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/AudioPage.xaml.cs` `OnAddInsertFlyoutOpening` (326). Build `GraphicsMenuItem`s and render them the same way, keeping the item texts.
- **Not folded (ruling):** `SourcePolicyFlyout`, `SourceLowerThirdFlyout` and the guest-sync `Flyout` are editors, not menus. The Sources quick picker is a picker whose stale-choice guard the Sources probe pins. All four stay as they are. The scene rename menus are replaced in Task 10.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/OverlayLayerMenuBuilderTests.cs`

- [ ] **Step 1: Write failing tests:**
  - `EmptyMediaShowsTheDisabledImportHint`: text `"No media assets - import logos on the Media tab"`, `Enabled == false`.
  - `GroupOrderIsBrowserOverlaysThenAssetsThenShowInputsLiveSourcesRoles`
  - `MediaOptionIsSkippedFromTheGroupedOptions`
  - `LeafArgsArePlacementPipeOption`
- [ ] **Step 2: Run them and see them fail:** `$WT --filter OverlayLayerMenuBuilderTests`;
  **Step 3: Implement;**
  **Step 4: Run them and see them pass,** plus `$PROBE` (Add overlay and Add insert still open with the same items).
- [ ] **Local gate:** `$WT`, `$BUILD`, `$PROBE`.
- [ ] **Step 5: Commit:** `"Overlay and insert menus use the shared menu model (P6)"`

### Task 9: Source menu, on the Sources list

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Views/SourceMenuBuilder.cs`
- Create: `native-shell/CoreVideoPro.WinUI/Services/SourceMenuActions.cs`. It holds the local handlers shared by Tasks 9, 10 and 12: rename, preview, grade, ISO, remove from scene.
- Create: `native-shell/CoreVideoPro.WinUI/Services/SourceGradeLauncher.cs`. It extracts the body of `SourcesWorkspaceControl.Grade` (line 170) into `static void Open(StudioViewModel studio, ShowInputSlotViewModel input)`, and the control calls it.
- Create: `native-shell/CoreVideoPro.WinUI/Controls/MultiviewSurfaceTiles.cs`. It extracts `ShowMultiviewHost.ToSurfaceTile` and `ResolveRoutingId` (lines 588–615) as `static ParticipantSurfaceTile ForSource(string sourceId, string name, int slot)`, and the host calls it.
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/SourcesTableRowControl.cs`. Set `ContextFlyout = new MenuFlyout()` with `Opening` → build from the row's `Input` and render.
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/StudioViewModel.SceneWorkspace.cs`. Add `string? RemovePreviewSceneRoute(string sceneId, string routeId)`:
  - it refuses with `"On air: the scene is on Program"` when `sceneId == ActiveSceneId`;
  - it refuses with `"Cue the scene to Preview first"` when `sceneId != PreviewSceneId`;
  - otherwise it sets `SceneWorkspace.Selected` to the item whose `Route.Id == routeId` and runs `SceneWorkspace.RemoveCommand`. The change rides the Preview draft until Take.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/SourceMenuBuilderTests.cs`

**Interfaces:**
- `public sealed record SourceMenuContext(string SourceId, string Name, int? Slot, bool Assigned, bool NameEditable, bool IsoAvailable, bool IsoOn, string? AudioChannel, string? SceneId = null, string? RouteId = null, bool SceneOnProgram = false)`
- `SourceMenuBuilder.BuildItems(SourceMenuContext c) : IReadOnlyList<GraphicsMenuItem>`. In order:
  1. **Edit source…** → `ui.edit.open [edit://source/<SourceId>]`
  2. **Send to Preview** → `local.source.preview [SourceId, Name, Slot]`. It cues a one-up (`PreviewMultiviewTileCommand` via `MultiviewSurfaceTiles.ForSource`); Program is unchanged.
  3. **Rename** → `local.source.rename [Slot]`. It opens a `ContentDialog` (TextBox `SourceNameField`), then `input.name [slot, name]`. It is disabled with `"Not on a Show Input"` when `Slot` is null, else `"Assign a source first"` when `!NameEditable`.
  4. **Grade…** → `local.source.grade [Slot]`, through `SourceGradeLauncher`. It is disabled with `"Assign a source first"`.
  5. **Audio…** → `ui.edit.open [edit://audio/<AudioChannel>]`. It is disabled with `"No audio channel for this source"` when null.
  6. **ISO record** → `local.source.iso [Slot]` with `IsChecked = IsoOn`; it toggles `IsoEnabled`. It is disabled with `"This source has no ISO"` when `!IsoAvailable`.
  7. Only when `SceneId` is set: a separator, then **Remove from scene…** → `local.source.removeFromScene [SceneId, RouteId]` with `Confirm`. It is disabled with `"On air: the scene is on Program"` when `SceneOnProgram`.
  - **Omitted until their lanes land (ruling):** Fix name and Show/Hide tile name (P4 tile names). Its 4.3 slice adds them to this builder.

- [ ] **Step 1: Write failing tests:**
  - `OrderMatchesTheSpecWithoutTileNameItems`
  - `RemoveFromSceneOnlyInASceneContextAndDisabledWithReasonOnProgram` (Review Focus 4)
  - `UnassignedSourceDisablesRenameGradeWithReasons`
  - `AudioDisabledWithReasonWithoutAChannel`
  - `NoSafetyViolations` (every context permutation)
  - `EditSourceCarriesTheCanonicalLink`
- [ ] **Step 2: Run them and see them fail:** `$WT --filter SourceMenuBuilderTests`.
- [ ] **Step 3: Implement.** Add probe checks to `EditNavigationProbe`:
  - `sources-row-menu-edit-source-reveals-in-place`: on the Inputs tab, invoke Edit source… on row 2 through `MenuFlyoutItemAutomationPeer`. Slot 2 is selected with the inspector open, and `CanGoBack == false` (same tab).
  - `sources-row-menu-send-to-preview-leaves-program`: `ActiveSceneId` is unchanged and Preview is a solo scene.
  - `menus-register-no-keyboard-accelerators`: for every rendered item, `KeyboardAccelerators.Count == 0`.
  - `escape-returns-focus-to-the-row`: focus the row, `ShowAt(row)`, `Hide()`; the focused element is the row.
- [ ] **Step 4: Run them and see them pass** (`$WT`, `$BUILD`, `$PROBE`).
- [ ] **Local gate:** `$WT`, `$PROBE`.
- [ ] **Step 5: Commit:** `"Source context menu on the Sources list (P6)"`

### Task 10: Multiview tile menu

**Files:**
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/ShowMultiviewHost.xaml.cs`.
  - In `EnsureOverlayButton` (line 268), give each pooled button `ContextFlyout = new MenuFlyout()`, created once. Its `Opening` raises `TileContextMenuRequested` with the button's `Tag` tile and the flyout.
  - Pointer right-click passes the pointer position; the Menu key passes the tile centre.
  - Add `public event EventHandler<TileContextMenuEventArgs>? TileContextMenuRequested;` with `public sealed class TileContextMenuEventArgs(MultiviewTile tile, Windows.Foundation.Point pointInTile, MenuFlyout flyout)`. `pointInTile` is normalised 0–1 within the tile.
  - Add an `internal MenuFlyout OpenTileMenuForProbe(int index)` hook that raises the event for overlay button `index` and returns its flyout.
- Modify: `StudioWorkspace.xaml` (line 510). Add `TileContextMenuRequested="OnMultiviewTileMenu"`.
- Modify: `StudioWorkspace.xaml.cs`. In `OnMultiviewTileMenu`, `Role == "source"` builds `MultiviewTileMenuBuilder.BuildItems(ctx)`; `pgm`/`pvw` is handled in Task 12.
- Modify: `native-shell/CoreVideoPro.WinUI/Views/MultiviewPopoutWindow.xaml(.cs)`. Wire the same handler through a shared `StudioMenus.OnMultiviewTileMenu(StudioViewModel, XamlRoot, TileContextMenuEventArgs)`, created in `Services/StudioMenus.cs`. An Edit… from the pop-out calls `App.BringMainWindowToForeground()` first.
- Create: `native-shell/CoreVideoPro.WinUI/Views/MultiviewTileMenuBuilder.cs`
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MultiviewTileMenuBuilderTests.cs`

**Interfaces:**
- `MultiviewTileMenuBuilder.BuildItems(SourceMenuContext c)`:
  1. **Send to Preview (one-up)**. Ruling: the spec lists both "Send to Preview" and "Solo (one-up)". Today's tile click already cues the source as a one-up on Preview (`PreviewMultiviewTile`), so the two would be the same action. They are shown as one item.
  2. **Edit source…**
  3. **Audio…**
  4. A separator, then the remaining source items without duplicates: Rename · Grade… · ISO record.
- The context is built from the tile: `SourceId = tile.SourceId` (or `input-{tile.Slot+1}` when empty), and the slot is `tile.Slot + 1`.

- [ ] **Step 1: Write failing tests:**
  - `TileMenuOrderAndNoDuplicateItems`
  - `EmptySourceIdFallsBackToTheSlotLink`: `edit://source/input-3`.
  - `NoSafetyViolations`
- [ ] **Step 2: Run them and see them fail;**
  **Step 3: Implement;** add probe checks:
  - `multiview-tile-edit-source-opens-sources-with-row-selected` (the spec P6 acceptance, by mouse path). Set `TileRects` on the host to three synthetic source tiles, then `OpenTileMenuForProbe(2)` and invoke Edit source…. The Inputs tab shows slot 3 selected with the inspector open, in one invocation after the menu.
  - `multiview-tile-menu-then-back-restores-studio`
  - Save `p6-tile-menu.png` with the flyout open.
- [ ] **Step 4: Run them and see them pass** (`$WT`, `$BUILD`, `$PROBE`).
- [ ] **Local gate:** `$WT`, `$PROBE`. Run `ShowMultiviewHostPoolingTests` explicitly: buttons are still pooled, with no per-rebuild allocation.
- [ ] **Step 5: Commit:** `"Multiview tile context menu (P6)"`

### Task 11: Scene menu on the rail and the Scenes list

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Views/SceneMenuBuilder.cs`
- Modify: `StudioWorkspace.xaml:345-348`. Replace the inline `MenuFlyout` with `<MenuFlyout Opening="OnSceneMenuOpening"/>`, keeping `Tag="{x:Bind Id}"` on the Button.
- Modify: `StudioWorkspace.SceneNaming.cs`. Add `OnSceneMenuOpening`, which builds from `SceneDisplayItem` and renders. Keep `OnRenameScene` as the `local.scene.rename` handler.
- Modify: `SourcesPage.xaml:95` (the `ScenePicker` item `Grid.ContextFlyout`) and `SourcesPage.SceneNaming.cs` the same way. There, Edit scene… cues in place.
- Modify: `native-shell/CoreVideoPro.WinUI/Services/SceneNamingIntegrationProbe.cs:194`. The item text `"Rename scene"` becomes `"Rename"` (spec wording).
- Test: `native-shell/CoreVideoPro.WinUI.Tests/SceneMenuBuilderTests.cs`

**Interfaces:**
- `public sealed record SceneMenuContext(string SceneId, string Name, bool OnProgram, bool OnPreview, string? RemovalRefusal, IReadOnlyList<(string RowId, string Name)>? TiedRows = null)`. `RemovalRefusal` comes from `SceneCatalogPolicy.RemovalRefusal(id, ActiveSceneId, visibleCount, isInternal)`.
- `SceneMenuBuilder.BuildItems(SceneMenuContext c)`, in order:
  1. **Cue to Preview** → `scene.select [id]`. It is disabled with `"Already on Preview"`.
  2. **Take** → `local.scene.take [id]` (`scene.select`, then `transport.take`). It is disabled with `"Already on Program"`.
  3. **Edit scene…** → `ui.edit.open [edit://scene/<id>]`
  4. **Rename** → `local.scene.rename [id]` (`SceneNamingDialog.RenameAsync`)
  5. **Duplicate** → `local.scene.duplicate [id]` (`DuplicateSceneCommand`)
  6. **Graphics tied to this scene ▸**, only when `TiedRows` is not null. Its children are `"<row name>…"` → `ui.edit.open [edit://graphic-row/<rowId>]`. P3's 3.2 slice supplies `TiedRows`; P6 passes null until then.
  7. A separator, then **Remove…** → `local.scene.remove [id]` (`RemoveSceneCommand`) with `Confirm`. It is disabled with `RemovalRefusal`.

- [ ] **Step 1: Write failing tests:**
  - `SceneMenuOrderMatchesTheSpec`
  - `OnAirSceneRemoveDisabledWithThePolicyText`: `"The on-air scene cannot be removed"`.
  - `TakeLabelledAndDisabledWhenAlreadyOnProgram`
  - `TiedRowsSubmenuOnlyWhenSupplied`
  - `NoSafetyViolations`
- [ ] **Step 2: Run them and see them fail;**
  **Step 3: Implement;** add probe checks:
  - `scene-button-edit-scene-opens-scenes-on-that-scene` (spec acceptance: scene button)
  - `scene-menu-cue-and-rename-leave-program` (`ActiveSceneId` unchanged)
  - `on-air-scene-remove-is-disabled-with-reason`
  - The updated SceneNaming rename check passes.
- [ ] **Step 4: Run them and see them pass** (`$WT`, `$BUILD`, `$PROBE`).
- [ ] **Local gate:** `$WT`, `$PROBE`.
- [ ] **Step 5: Commit:** `"Scene context menu on the Studio rail and the Scenes list (P6)"`

## Phase 6.3: menus for monitors, audio strips and shot layouts

### Task 12: Program and Preview monitor menu

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Views/MonitorMenuBuilder.cs`
- Create: `native-shell/CoreVideoPro.WinUI/Services/SceneHitTest.cs`
- Modify: `StudioMenus.OnMultiviewTileMenu` (Task 10). `Role is "pgm" or "pvw"` builds the monitor menu.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/MonitorMenuBuilderTests.cs` and `SceneHitTestTests.cs`

**Interfaces:**
- `SceneHitTest.RouteAt(IReadOnlyList<SourceRoute> routes, double nx, double ny) : SourceRoute?`. It takes the highest `ZIndex` route that is `Visible`, has a non-null `CanvasRect` containing the point, and is not a Tiles wall (`Id` not starting `"tiles:"`) or a generated tile route.
  - Ruling: Tiles wall members are composed natively and have no shell geometry, so they aren't individually hit-testable.
  - The routes come from `ProgramScene`/`PreviewScene` through `SceneWorkspacePolicy.ThumbnailRects`' route copy plus `SceneCanvasLayoutService.EnsureCanvasRects`.
- `public sealed record MonitorMenuContext(bool IsProgram, string SceneId, bool Blackout, bool CanTake, IReadOnlyList<(string InstanceId, string Label, IReadOnlyList<GraphicsMenuItem> ChipItems)> OnAir, SourceMenuContext? HitSource, IReadOnlyList<SourceMenuContext> SceneSources)`. `ChipItems` come from P1's on-air chip builder in `GraphicsRowMenuBuilder`; check its exact name in the merged P1 code and call it.
- `MonitorMenuBuilder.BuildItems(MonitorMenuContext c)`, in order:
  1. **Take** → `transport.take`. It is disabled with `"Take unavailable"` when `!CanTake`.
  2. **Fade to black** → `transport.ftb.toggle`, `IsChecked = Blackout`.
  3. **Edit current scene…** → `ui.edit.open [edit://scene/<SceneId>]`
  4. **Graphics on air ▸**: each child is `"<Label> ▸"` holding its chip items. It is disabled with `"Nothing on air"` when empty.
  5. A separator, then **`<HitSource.Name> ▸`** (source items with the scene context), present only when the pointer hit a source.
  6. **Sources in this scene ▸**: one submenu per source. It is disabled with `"No sources"`. This keeps keyboard parity with the pointer hit.
  - **Snapshot is omitted (ruling).** Neither the shell nor the core has a still-capture path (searched: no frame-grab command in `native/src` or the shell). The coordinator files a backlog issue for "Program snapshot".

- [ ] **Step 1: Write failing tests:**
  - `MonitorMenuOrderMatchesTheSpecWithoutSnapshot`
  - `HitSourceSubmenuOnlyWhenHit`
  - `GraphicsOnAirDisabledWithReasonWhenEmpty`
  - `NoSafetyViolations`
  - `SceneHitTestTakesTheTopmostVisibleRouteAndSkipsTheWall`
  - `SceneHitTestMissReturnsNull`
- [ ] **Step 2: Run them and see them fail;**
  **Step 3: Implement;** add probe checks:
  - `program-monitor-menu-lists-take-ftb-edit-scene-and-on-air`
  - `program-monitor-menu-actions-other-than-take-and-ftb-leave-program`: invoke Edit current scene… and Back. `ActiveSceneId` and the Program graphics strip are unchanged.
  - `preview-monitor-hit-source-submenu-names-the-routed-source`
  - `program-monitor-on-air-edit-text-opens-manage-on-that-row-and-back-returns` (spec acceptance: graphic row). Give a row a synthetic on-air strip item, then invoke Graphics on air ▸ → row ▸ Edit text…. The Manage list shows the row selected; Back returns to Studio.
- [ ] **Step 4: Run them and see them pass** (`$WT`, `$BUILD`, `$PROBE`).
- [ ] **Local gate:** `$WT`, `$PROBE`.
- [ ] **Step 5: Commit:** `"Program and Preview monitor context menus (P6)"`

### Task 13: Audio strip menu

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Views/AudioStripMenuBuilder.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/ViewModels/AudioRoutingMatrixViewModel.cs`. Add `public bool SetRouted(string sourceId, string busId, bool routed)`.
  - On: `SelectCrosspointCommand.Execute(cell)` when unrouted, which keeps the isolated-bus rule.
  - Off: `SelectedCrosspoint = cell; RemoveSelectedRouteCommand.Execute(null)`.
  - It returns false when the cell is missing.
- Modify: `AudioPage.xaml`. Add `<Border.ContextFlyout><MenuFlyout Opening="OnStripMenuOpening"/></Border.ContextFlyout>` with `Tag="{x:Bind Id}"` on the strip `Border` (line ~1326), and the same on the channel-select Button (line ~958).
- Modify: `AudioPage.xaml.cs`. Add `OnStripMenuOpening`.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/AudioStripMenuBuilderTests.cs`, plus a new case in `RoutingMatrixViewModelTests.cs`.

**Interfaces:**
- `public sealed record AudioStripMenuContext(string ChannelId, bool Muted, bool Solo, IReadOnlyList<(string BusId, string Label, bool Routed)> Buses)`. The matrix row is the one where `EditTargetResolver.AudioChannel(row.SourceId, [ChannelId])` is not null.
- `AudioStripMenuBuilder.BuildItems(c)`:
  1. **Edit processing…** → `ui.edit.open [edit://audio/<ChannelId>]`
  2. **Mute** → `local.audio.mute [id]` (`ToggleMixerMute`), `IsChecked = Muted`
  3. **Solo** → `local.audio.solo [id]` (`ToggleMixerSolo`), `IsChecked = Solo`
  4. **Route ▸**: children are toggles `local.audio.route [id, busId, !Routed]`. It is disabled with `"No buses"`.
- On the Audio tab, Edit processing… reveals in place, with no return point.

- [ ] **Step 1: Write failing tests:**
  - `AudioStripMenuOrderMatchesTheSpec`
  - `RouteChildrenReflectEachBus`
  - `NoSafetyViolations`
  - `SetRoutedRoutesAndUnroutesOneCellAndRespectsIsolatedBuses`
- [ ] **Step 2: Run them and see them fail;**
  **Step 3: Implement;** add probe checks:
  - `audio-strip-edit-processing-reveals-the-channel` (spec acceptance: audio strip)
  - `audio-strip-menu-has-access-keys-on-every-item`
- [ ] **Step 4: Run them and see them pass** (`$WT`, `$BUILD`, `$PROBE`).
- [ ] **Local gate:** `$WT`, `$PROBE`.
- [ ] **Step 5: Commit:** `"Audio strip context menu (P6)"`

### Task 14: Shot layout card menu

**Files:**
- Create: `native-shell/CoreVideoPro.WinUI/Views/ShotLayoutMenuBuilder.cs`
- Modify: `native-shell/CoreVideoPro.WinUI/Controls/GraphicsPlayoutControl.Layouts.cs`.
  - `LayoutButton` (line 268) gets a `ContextFlyout` built on `Opening`.
  - Split `OpenLayoutEditorAsync` (line 292) so it can open on a given `layoutId`: `OpenLayoutEditorAsync(FrameworkElement anchor, StudioViewModel studio, IReadOnlyList<GraphicsPlaylistRow> rows, string? layoutId = null)` preselects that layout.
  - P1 moved cards into the rail; apply the same change to the rail's card control.
- Test: `native-shell/CoreVideoPro.WinUI.Tests/ShotLayoutMenuBuilderTests.cs`

**Interfaces:**
- `public sealed record ShotLayoutMenuContext(string LayoutId, bool Cued, bool TakePending)`
- `ShotLayoutMenuBuilder.BuildItems(c)`:
  1. **Cue** (`GraphicsOperateWords.Cue`) → `graphics.layout.cue [id]`
  2. **Cue and Take** (`GraphicsOperateWords.CueAndTake`) → `graphics.layout.take [id]`
  3. **Edit layout…** → `local.layout.edit [id]`, which opens the editor dialog on that layout (the layout's editor; no deep-link kind is needed).
  4. A separator, then **Remove…** → `graphics.layout.remove [id]` with `Confirm`. It is disabled with `"Take in progress"` while `TakePending`, or `"Cued: cancel it first"` while `Cued`.

- [ ] **Step 1: Write failing tests:**
  - `ShotLayoutMenuOrderMatchesTheSpec`
  - `RemoveDisabledWithReasonWhileCuedOrTaking`
  - `NoSafetyViolations`
- [ ] **Step 2: Run them and see them fail;**
  **Step 3: Implement;** add the probe check `shot-layout-edit-opens-the-editor-on-that-layout` (the dialog's picker `SelectedIndex` is that layout's).
- [ ] **Step 4: Run them and see them pass** (`$WT`, `$BUILD`, `$PROBE`).
- [ ] **Local gate:** `$WT`, `$PROBE`.
- [ ] **Step 5: Commit:** `"Shot layout card context menu (P6)"`

### Task 15: Keyboard and Program sweep across every menu

**Files:**
- Modify: `EditNavigationProbe.cs` (sweep checks).
- Test: `native-shell/CoreVideoPro.WinUI.Tests/ContextMenuSweepTests.cs`

- [ ] **Step 1: Write failing tests:**
  - `EveryBuilderEveryContextHasAccessKeysAndNoSafetyViolations`: one test enumerating all six builders and P1's row and chip builders over their context permutations.
  - Probe `every-menu-opens-from-its-focused-owner`: for the source row, tile button, scene button, monitor cell, audio strip, layout card, graphics row and on-air chip, call `ContextFlyout.ShowAt(owner)` after `Focus`, then `Hide()`; focus returns to the owner.
  - Probe `shift-f10-always-cues-layout-10`: bind a shot layout to Shift+F10 and focus a scene button. The hotkey handler's probe seam `StudioWorkspace.RouteGraphicsHotkeyForProbe(VirtualKey.F10, Shift)` returns `graphics.layout.cue` (never a menu).
  - Probe `no-unlabelled-menu-action-changes-program`. Invoke every enabled item whose id is not in `ProgramChangingIds` and that doesn't open a dialog, on every surface. Afterwards, compare `ActiveSceneId`, Program routes and the Program graphics strip with the snapshot taken before.
- [ ] **Step 2: Run them and see them fail;**
  **Step 3: Implement** the seam (it shares the handler body);
  **Step 4: Run them and see them pass** (`$WT`, `$BUILD`, `$PROBE`).
- [ ] **Local gate:** `$WT`, `$CT`, `$PROBE`, `npm run contract:check`.
- [ ] **Step 5: Commit:** `"Context menus: keyboard, focus and Program-safety sweep (P6)"`

### Task 16: Docs, evidence, release notes

**Files:**
- Create: `docs/reference/context-menus-and-edit-links.md`. It covers:
  - the link format and the landing table;
  - Back rules, including the Preview re-cue condition;
  - the control actions;
  - the menu table as built, the rulings (Snapshot, merged Send to Preview/Solo, P2–P4 items deferred) and Shift+F10 staying on layout 10;
  - the safety allow-list, disabled-reason rendering and adding a new menu.
- Modify: `CLAUDE.md`. Add one reference-table row: "context menus, Edit… jumps, `edit://` links, `ui.edit.*`".
- Modify: `docs/reference/graphics-playout.md`, "Context menus" (P1). Point to the new file for the shared model.
- Modify: `docs/reference/scenes.md`. The scene menu replaces "Rename scene".
- Modify: `CHANGELOG.md` `[Unreleased]` (CRLF on disk; edit as bytes).
- [ ] **Step 1: Run** `$WT`, `$CT`, `npm run contract:check`, the Companion `npm test`, `$BUILD` and `$PROBE` → all pass. Attach the outputs.
- [ ] **Step 2: Fill in the `ui-quality` evidence table.**
  - Screenshots: each landing (source, scene, row, audio), Back visible, the tile menu, the monitor menu, a disabled-with-reason item, and the menus at 1360×768.
  - Unverified until the owner checks: a real Menu key and Escape press; opening a real design; the pop-out multiview menu.
- [ ] **Step 3: Commit:** `"Context menus and edit links: docs and evidence (P6)"`
- [ ] **Step 4: Owner acceptance on an installed build** (spec section 7, P6):
  - right-click a multiview tile → Edit source… → Sources with that source selected and its inspector open;
  - Back returns to Studio unchanged;
  - the same for a scene button, a graphic row and an audio strip, by mouse and by the Menu key;
  - no unlabelled action changes Program.
