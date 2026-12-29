# Context menus, Edit… jumps and `edit://` links (P6)

Owner brief 2026-11-28 (spec 6.6): right-click anything the operator can edit and jump to where it is edited, then come
back to Studio exactly as it was. One shared menu model, one navigation service, one safety check. Graphics-row detail:
[graphics-playout.md](graphics-playout.md#context-menus); scene and monitor detail: [scenes.md](scenes.md).

## `edit://` links

`edit://<kind>/<id>`, id percent-encoded. `EditLink` (`CoreVideoPro.Control`) parses and formats; the raw link is capped at 1024
characters and the decoded id at 256 (the core's source-id bound); anything else is a refusal, never an exception.

| Kind | Id | Lands on |
|---|---|---|
| `source` | source id (`zoom:<p>`, `capture:<d>`, `input-N`, slot) | Sources tab, filter cleared, row selected, inspector open, scrolled and focused |
| `scene` | scene id | Scenes tab (the Studio nav entry for it is labelled Scenes), the scene cued to Preview unless it already is, row scrolled and focused |
| `graphic-row` | row id | Graphics, Manage mode, row selected, inspector following, focus on the row card (never its ▲/▼ or ✕ buttons) |
| `design` | design id | Graphics, Design mode, that design open in the Designer (`OpenGraphicsDesignInDesignerAsync`) |
| `audio` | channel id | Audio tab, channel selected and scrolled into view (the tab page, not the pop-out mixer) |

Unknown ids are refused with a status line and nothing changes: the tab does not move and Back stays as it was.
Jumping never changes Program, and it never changes the Magic Scene automation mode silently (rule 6 below).

## Navigation and Back

`EditNavigationService` (`studio.EditNavigation`) keeps **one** return point: tab, Graphics mode, Audio mode, focus origin, and
the Preview scene it cued (`SceneCuedByEdit`). Rules:

1. A return point is captured only when leaving a tab that is not the target and none is held. Chained jumps keep the first.
2. Back restores tab and modes, then focus to the origin control if it is still loaded, else the active scene button.
3. Back re-cues the saved Preview scene only when the edit cued a scene, Preview still shows what the edit cued and the saved
   scene still exists. If the operator cued something else meanwhile, Back leaves Preview alone.
4. The return point is dropped when the operator navigates to a tab that is neither origin nor target.
5. A surface that is not loaded yet gets one pending id, revealed after its first layout; a newer link replaces it.
6. **Automation (final review I3, coordinator ruling 2026-11-28).** Cueing a scene for editing goes through the rail's
   `SelectScene`, which pauses Magic Scene Set & Forget. Left running, automation would re-cue Preview and Take over the edit.
   The pause is never silent. The status line reads "Automation paused for editing. Back resumes Set & Forget." When there is
   no return point it ends "Turn Set & Forget back on in Automation." instead. It is written after the cue, so "queued on
   preview" does not overwrite it. The return point records `ResumeAutomation`. Back turns Set & Forget back on exactly when it
   re-cues the saved Preview, and says "Set & Forget resumed.". If the operator chose a Preview after the jump, Back leaves both
   alone and says "Automation stays paused: Preview changed after the edit…". Manual mode is never touched. Release builds
   construct the coordinator with scene automation unavailable, so this applies only where Set & Forget can run at all.

The Studio nav shows **Back to <tab>** (`EditBackButton`, also **Alt+Left**). Below 1500 px (1400 before #1427) of nav width the label is hidden and
the arrow, tooltip and automation name remain; the fit is probed at 1904, 1600, 1424 and 1360
([studio-layout-fit.md](studio-layout-fit.md#edit-back-button-p6)). Edit… from a multiview tile or monitor passes the tile as
the focus origin; from the pop-out multiview it first brings the main window forward.

## Control actions

`ui.edit.open` (`target` = an `edit://` link) and `ui.edit.back`, in the registry block "Operator UI", handled by
`StudioControlSurface`. Windows only: the Mac manifest rows are blocked (STU). Open refuses unknown or unparseable links with
the reasons above; Back is refused when there is no return point.

## Menus as built

All menus are data (`GraphicsMenuItem`: text, action id, enabled, reason, separator, access key, children, optional
`Args`, `IsChecked`, `Confirm`) built by a pure `*MenuBuilder`, rendered by `ContextMenuRenderer`, run by
`ContextMenuDispatcher`. Right-click and the Menu key open them. **Shift+F10 never opens any context menu anywhere in the
main window** (coordinator ruling 2026-11-28, final review I2):

- The main window's root content, `StudioWorkspace`, intercepts Shift+F10 in a tunnelling `PreviewKeyDown`
  (`StudioWorkspace.ShiftF10.cs`). This runs before any focused element sees the key and before any keyboard `ContextRequested`.
- Exactly Shift+F10 (no Ctrl, Alt or Windows key) is marked handled. When no text input has focus, it runs shot layout 10
  through the graphics hotkey router and operator path; otherwise it does nothing.
- It also arms `ContextMenuKeys.SuppressIfShiftF10` for 600 ms.
- There is no Shift+F10 `KeyboardAccelerator`, so the layout fires once.
- Second line of defence: every context menu's Opening consults the suppression.
  - `ContextMenuRenderer.Render` empties any flyout that is its target's `ContextFlyout`. That covers every built menu, including
    the XAML-declared ones on the scene rail button, the Scenes list row and the Audio channel button and strip.
  - The static XAML menus (the Scene background ComboBox) use
    `OnStaticContextMenuOpening`, which hides them on the next dispatcher turn.
- The older per-owner swallow, `ContextMenuKeys.IsShiftKeyboardRequest`, stays.
- Pop-out windows (multiview, mixer) are separate windows. The multiview buttons keep their own swallow.

| Surface | Items | Builder |
|---|---|---|
| Graphics row card (rail and Graphics → Manage) | Show/Hide (direction-guarded), Cue, Update on air, Edit text…, Edit design…, Design tile names… (Tile names row only, `ui.graphics.tileNames.design`; opens the Designer, W3), Hotkey ▸, Slot ▸ (Automatic, each slot but Tile names, Stack instead; `graphics.playlist.slot.set`), Duplicate (disabled for Web page and Caption), Remove… (confirms; disabled on air) | `GraphicsRowMenuBuilder`: the same items and guards in both forms. In Manage, Edit text… selects the row for the inspector |
| On-air chip | Hide, Update, Edit text…, Edit design…, Stop auto-hide | `GraphicsRowMenuBuilder.BuildChipItems` |
| Shot layout card (rail and Manage) | Cue, Cue and Take, Edit layout…, Remove… | `ShotLayoutMenuBuilder` (shares `GraphicsLayoutCueGuard` with the card buttons) |
| Overlay layer; Audio Add insert / Add processing | layer actions; insert and VST lists | `OverlayLayerMenuBuilder`, `AudioPage` |
| Source row (Sources list) | Edit source…, Send to Preview, Rename, Grade…, Audio…, ISO record, Remove from scene | `SourceMenuBuilder` |
| Multiview tile (source) | Send to Preview (one-up), Edit source…, Audio…, Rename, Grade…, ISO record | `MultiviewTileMenuBuilder` |
| Scene button / Scenes list | Cue to Preview, Take, Edit scene…, Rename, Duplicate, Move up, Move down (disabled at the ends with "Already first" / "Already last"; Alt+Up / Alt+Down on the row does the same, #1610), Remove… (disabled with the policy reason), tied graphics | `SceneMenuBuilder` |
| Program / Preview monitor | Take, Fade to black, Edit current scene…, Graphics on Program ▸ ("Hide <name> from Program"), the source under the pointer, Sources in this scene ▸; on the **Preview** monitor each layer's submenu ends with **Fit ▸** (Fill / Fit / Fit + blur / Stretch, the current one checked; `local.layer.fit` → `StudioViewModel.SetPreviewLayerFitMode`, a Preview edit the Take carries, #1383, [source-fit-modes.md](source-fit-modes.md)) | `MonitorMenuBuilder`, `SceneHitTest` |
| Audio strip / channel button | Edit processing…, Mute (Program audio), Solo (Program audio), Route ▸ | `AudioStripMenuBuilder` |

**Source ids (final review I1).** Every source menu addresses the canonical source id (`zoom:<p>`, `capture:<d>`, `media:<a>`,
…). That is the id `edit://source/` and Send to Preview understand.

- A scene layer's id comes from `EditTargetResolver.SourceIdForRoute`, through `MonitorMenuActions.CanonicalSourceId`. A camera
  added from Live sources is `capture:<d>`, a fixed participant is `zoom:<p>`, and a Show Input layer uses its slot's source.
- Sometimes no real source resolves: an unassigned Sources row, an empty multiview tile, an empty slot layer, or a role,
  spotlight, active-speaker or screen-share layer. Then Edit source… and Send to Preview are disabled with "No source assigned"
  or "Follows a role or live rule". They never act on a made-up `input-N` or route id.
- Audio… without a mixer channel reads "Audio for this source isn't on the mixer yet". Capture devices are not mapped to
  mixer channels yet.

The monitor hit-test maps the pointer through the aspect-fit content rect, so letterbox bars or an ambiguous point give no
source items. A Menu key press on a multiview monitor tile hit-tests the tile centre (`ShowMultiviewHost` passes it), so its
"source under the pointer" entry is whatever sits at the centre. Sources in this scene ▸ always lists every source.

### Scene ties menus (P3)

- Row menu (rail, Manage): **Tie to scene ▸** with *All scenes* (checked when untied) and one item per scene (checked when the row's
  Only ties contain it). On an All except row, or a row that cannot be tied, the scene items are disabled and carry the reason.
  Action ids go through `graphics.playlist.ties.set`.
- Row menu **Export…** (access key E): opens the Export dialog for that graphic (Choose graphics, the row ticked). **Tie to scene ▸**'s access key moved from E to I so the two do not clash (P5).
- Scene button menu: **Graphics tied to this scene ▸** lists rows tied only to that scene; choosing one opens it in Graphics,
  Manage (`edit://`). Absent when no row is tied.
- Keyboard: the Menu key opens the row menu; focus stays on the row after the strip refreshes.

### Rulings

- **Snapshot is omitted.** There is no still-capture path in the shell or core. Backlog row: Program snapshot.
- **Send to Preview is merged with Solo** for multiview tiles (one-up).
- **Fix name (for tile names)... and Hide / Show tile name** are on the Source menu since P4 (`local.source.fixTileName`, `graphics.tileNames.person.set`; disabled with "No Tile names row" or "Not a person with a tile name"). Tied rows and further edits are still deferred.
- Take and Fade to black keep their labels (the spec names Take as a labelled change).

## Safety

`ContextMenuSafety.Violations` is the allow-list check, run in unit tests over about 800 enumerated menu contexts
(`ContextMenuSweepTests`) and by the probe `no-unlabelled-menu-action-changes-program`. An item that changes Program must say
so in its text: video and graphics ids (Take, Fade to black, Show/Hide, Clear all, Cue and Take, ...) against fixed labels, and
audio (`local.audio.mute`, `local.audio.solo`, `local.audio.route` to master, pgm-l or pgm-r) must contain "(Program audio)".
Every disabled item must carry a reason, rendered into its text ("Remove… — On air: hide it first") and into
`AutomationProperties.HelpText`, because WinUI shows no tooltip on a disabled item. Every enabled Remove confirms. Menu clicks
go through `ContextMenuDispatcher.RunGuardedAsync`, which catches every exception, logs it to `launch.log` and reports to the
status line (never a modal and never an unhandled `async void` throw).

Keyboard: every item gets an access key (`ContextMenuKeys.AssignAccessKeys`, unique per level); no menu adds a
`KeyboardAccelerator`. Escape closes and returns focus to the owner.

## Adding a menu

1. Write a pure `FooMenuBuilder.BuildItems(FooMenuContext)` returning `GraphicsMenuItem`s. Put any Program-changing action's
   label in the text, give every disabled item a reason, and set `Confirm` on destructive items.
2. Render it with `ContextMenuRenderer.Attach` (rebuilt on Opening) and run clicks with `ContextMenuDispatcher.InvokeAsync`.
   Edit… items use the `ui.edit.open` id with an `edit://` link and the owner as `focusOrigin`.
3. If the target surface can be revealed, implement `IEditRevealSurface`; register on Loaded, unregister on Unloaded.
4. Add the context to `ContextMenuSweepTests` and a case to the probe `every-menu-opens-from-its-focused-owner`.

## Probes

`--verify-studio-layout` (via `scripts/test-studio-layout.ps1`) runs `EditNavigationProbe`. It does not inject keys: the Menu
key and Escape are checked through the same handlers by seam, and real presses are owner acceptance.

Shift+F10 has two probe checks:

- `shift-f10-always-cues-layout-10` runs the root handler body (`ProcessShiftF10`) with the scene button focused.
- `shift-f10-opens-no-xaml-declared-menu` works on three owners: the scene rail button, a Scenes list row (focused through its
  `ListViewItem`) and an Audio channel button. For each one it first opens the menu normally, to prove it has items. Then it
  runs the root handler and asks the owner's XAML-declared `ContextFlyout` to open with `ShowAt`. That is what a keyboard
  `ContextRequested` would do if the platform raised one anyway. Nothing may open. A `ShowAt` can be dropped while the control
  menu is still closing. `Opening` then never runs, and the control open's items stay behind, which used to read as "opened"
  (`open False, items 4` on CI). So the check re-sends only that `ShowAt`, each time inside a fresh press, until `Opening` has
  run once, for at most 5 s. Then the menu must be closed and empty. Once the press is over, the menu must open normally again.

The `PreviewKeyDown` wiring itself is exercised only by a real key press (owner acceptance). Also probed:
`manage-row-has-the-row-menu`, `edit-graphic-row-focuses-the-card-not-a-reorder-or-remove-button`,
`unassigned-source-row-disables-edit-and-preview` and `empty-multiview-tile-disables-edit-and-preview`. Every `--verify-*` run
redirects the owner's preference files so a probe never modifies them: `COREVIDEO_SOURCES_WORKSPACE_PREFS_PATH` and
`COREVIDEO_STUDIO_LAYOUT_PREFS_PATH` (plus the per-probe graphics document override).

**Opening a menu in a probe (#1646).** Every probe opens menus and flyouts through `Services/ProbeMenus`
(`OpenContextMenuAsync`, `ItemAsync`, `OpenFlyoutAsync`, `CloseAsync`), never a bare `ShowAt` followed by one wait. A single
`ShowAt` can be dropped: a previous popup is still closing, a list recycled the owner between lookups, or the owner is not
loaded yet. CI hit this as "menu did not open after 'Cue'" (#1646) and as the scene reorder probe timeout (#1624).
`ProbeMenus` takes a function that finds the owner, looks it up again on every attempt, re-shows the menu once a second for
at most 8 s, and then fails with the attempts, the time and what it last saw (owner loaded, menu open, items). The only
`ShowAt` outside `ProbeMenus` is the Shift+F10 check above, which proves a menu does not open. It re-sends a dropped
`ShowAt` until `Opening` has run.

**A scene's button on the Studio rail (#1704).** The rail (`SceneRailRepeater`) is a virtualizing `ItemsRepeater`. A row
scrolled out of view is recycled, and its button stays in the visual tree with its last scene id until the repeater gives it
a new row. A plain tree search for `CommandParameter == sceneId` can return that pooled button, and its menu is then built
for whichever scene the repeater gives it next. On a PC whose rail realized rows 0-5 only, the on-air scene (row 6) had no
realized row. The scene naming probe read row 5's menu and reported the on-air scene's Remove… as enabled. The product's
refusal was correct, and an operator cannot open a pooled row. Probes find rail buttons through `Services/ProbeRail.SceneButton`:
it realizes the scene's row with `GetOrCreateElement`, scrolls it into view, and returns the button only while the repeater
still maps that row to the scene's index. The scene naming, edit navigation and Studio probes use it. Once a menu is open,
each of them checks that the owner, looked up again, still owns that menu, and retries up to 3 times. A failure prints the
rail's `sceneId@index` map (`ProbeRail.Describe`, -1 for a pooled button). In the edit navigation probe the ownership
check covers every owner `OpenOwnerMenu` opens.

**Every other probe wait (#1661).** The probes' wait helpers (`Eventually`, `Settles` and the inline stopwatch loops in the
operator-settings, Studio, Graphics, Account, Comms, Settings-nav, Sources, Scene Builder, scene naming, scene order and
source-grade probes) all go through `Services/ProbeWaits`:

- `UntilAsync` waits up to 20 s by default (30 s for the grade probe) and throws `ProbeTimeoutException`, which is an
  `InvalidOperationException`. The message gives the probe file and line, the step or the condition's source text, the time
  waited, what it saw, and how many times it re-triggered.
- `SettlesAsync` is the bool form, for a caller that writes its own failure line. It waits 8 s by default.
- `FocusAsync` gives an element focus and asks again once a second until the element really holds it.

Only a dropped trigger is re-triggered: a focus request or a layout pass. The product behaviour under test is never
re-triggered, such as focus returning to an owner after a menu closes, or a navigation result. Those waits only wait longer
and report. #1661 was the old single-shot Sources row menu wait on a branch from before #1651.

The timing and pixel probes keep their own tight loops (`DesignerPreviewProbe`, `SourceInspectVideoProbe`,
`GraphicsAcceptanceProbe`, `AudioMeterStressProbe`), because they measure time.

## Unverified until the owner checks

Real Menu key and Escape presses; Shift+F10 on a real keyboard with a scene rail button, a Scenes list row and an Audio
channel button focused (I2); the Scenes list Menu key (its flyout sits on the template root while focus is on the
`ListViewItem`); F-keys pressed while a menu is open; Alt+Left; opening a real design from `edit://design`; the
pop-out multiview menu and its Edit… jump; Mute, Solo and Route on a live core; Back focus return at 1280 px and 1425–1499 px.
