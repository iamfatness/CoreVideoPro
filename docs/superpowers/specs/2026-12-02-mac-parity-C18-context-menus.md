# C18 Context menus, jump-to-edit, workspace on the Mac

Date 2026-12-02. Verified read-only against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff
(PR #1285, open). Nothing was built or run.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `W/` = `native-shell/CoreVideoPro.WinUI/`,
`CT/` = `native-shell/CoreVideoPro.Control/`. "1.3" means the branch.

Owner decisions already made (DECISIONS.md 5, 6): Mac right-click menus and Edit/Back now; remote `ui.edit.*`
later; `view.setMode` not applicable. This spec splits the work in three:

- **C18a, build now:** menu model, source / multiview tile / scene / monitor / audio menus, Edit… and Back for
  sources, scenes and audio, the menu bar, the workspace items.
- **C18b, after C8 (#1285 merged and the Mac rail built):** graphic row, on-air chip and shot layout menus, and the
  graphics entries inside the scene, source and monitor menus.
- **C18c, later:** remote `ui.edit.open` / `ui.edit.back`.

## 1. Capabilities to match

| ID | The operator must be able to | Windows | Mac today (main) | Part |
|---|---|---|---|---|
| OPS-60 / STU-6 | Right-click a source row for Edit source…, Send to Preview, Rename, Grade…, Audio…, ISO record, Remove from scene… | 1.3 `W/Views/SourceMenuBuilder.cs` | Missing. The same actions are buttons (`M/SourcesTable.swift:345` Grade) | a |
| OPS-60 / STU-6 | Right-click a multiview source tile: Send to Preview (one-up), Edit source…, Audio…, Rename, Grade…, ISO record | 1.3 `W/Views/MultiviewTileMenuBuilder.cs` | Missing. Click cues, drag swaps (`M/ShellApp.swift:860-880`) | a |
| OPS-60 / STU-6 | Right-click a scene: Cue to Preview, Take, Edit scene…, Rename, Duplicate, Remove… with the refusal reason | 1.3 `W/Views/SceneMenuBuilder.cs`, `W/Services/SceneMenuActions.cs` | Partial. Rail row has Rename and Remove only; Remove is hidden, not explained (`M/ShellApp.swift:1265-1270`) | a |
| OPS-60 / STU-6 | Right-click Program or Preview: Take, Fade to black, Edit current scene…, the source under the pointer, Sources in this scene ▸ | 1.3 `W/Views/MonitorMenuBuilder.cs`, `SceneHitTest` | Missing | a |
| OPS-60 / AUD-30 | Right-click an audio strip or channel chip: Edit processing…, Mute, Solo, Route ▸ | 1.3 `W/Views/AudioStripMenuBuilder.cs` | Missing. Buttons exist (`M/AudioConsole.swift:141,196,205`) | a |
| OPS-60 | Items that change Program say so; disabled items say why | 1.3 `W/Views/ContextMenuSafety.cs` and each builder's reason text | Missing | a |
| OPS-61 | Edit… jumps to the editor; Back restores the tab, modes and the Preview scene | 1.3 `W/Services/EditNavigationService.cs`, `EditTargetResolver.cs`, `CT/EditLink.cs`; Alt+Left (`W/Views/StudioWorkspace.xaml:178-182`) | Missing | a (source, scene, audio), b (graphic row, design) |
| OPS-60 / GFX-52 | Right-click a graphic row, on-air chip or shot layout | 1.3 `W/Views/GraphicsRowMenuBuilder.cs`, `ShotLayoutMenuBuilder.cs` | Missing | b |
| — | Graphics entries in other menus: Graphics on Program ▸ (monitor), Graphics tied to this scene ▸ and Name people on screen (scene), Fix name / Hide tile name (source) | 1.3, same builders | Missing. Need C8 scene ties and C7 tile names | b |
| OPS-28 | Remote: jump the operator UI to an editor and back | 1.3 `CT/ControlActionRegistry.cs:351-353` | Blocked STU (`contracts/control.platforms.json:134-135` on the branch) | c |
| OPS-11 / STU-68 | Remote: set view mode | `CT/ControlActionRegistry.cs:128` | Not applicable (decision 5). Row still reads `blocked` (`control.platforms.json:49`) | a (contract row only) |
| OPS-59 | Resize the Program/Preview against multiview split, remembered | `W/Services/StudioLayoutPreferenceService.cs` | See the finding below | a (nearest thing) |
| OPS-58 | Pop-outs on other displays | `W/Views/*PopoutWindow.xaml` | Have (`M/ShellApp.swift:131-180`). Menus must work inside them | a |
| OPS-64 | Reach commands from the menu bar | None (WinUI has no menu bar) | Default menus only; New Window removed (`M/ShellApp.swift:113-116`) | a |

**Finding on OPS-59.** `StudioLayoutPreferenceService` stores two ratios in `studio-layout.json`, but no product
code on either branch reads it and there is no splitter control in `W/` (grep for the type, the two property names
and `Splitter` outside tests returns only the service and, on 1.3, a test-isolation path). On Windows today this
is a saved preference with no visible control. The Mac Studio is one core-composited multiview
(`M/ShellApp.swift:755-770`), so there is nothing to drag; the proportion is the multiview layout mode
(P/P top, large, side, grid; `M/SettingsPane.swift:85-87`), already saved.

## 2. Operator jobs

1. A guest's tile looks wrong mid-show. Right-click the tile, open that source's settings or grade, fix it, press
   Back and be on Studio with the same Preview as before.
2. A scene needs a quick change before the next segment. Right-click it, Edit scene…, adjust, Back.
3. One guest is too loud. Right-click their strip or tile, Mute or open processing, without hunting through tabs.
4. Working from the keyboard or a second display, reach Take, pop-outs and the selected object's actions from the
   menu bar.

## 3. macOS constraints and opportunities

- **How a menu opens.** Right-click, two-finger click or Control-click. Mac keyboards have no Menu key. VoiceOver
  opens the menu of the focused item with VO-Shift-M. So the keyboard route for sighted operators is the menu bar,
  not a key that opens a context menu.
- **Shift+F10 is not a problem here.** Windows had to stop Shift+F10 opening menus because it is shot layout 10
  (`W/Views/ContextMenuKeys.cs`). No Mac key opens a context menu, so the F-key plan in the C8 spec is unaffected.
- **No access keys.** Mac menus have no underlined letters; typing a letter selects the matching item natively.
  `ContextMenuKeys.AssignAccessKeys` is not ported.
- **Disabled items.** Apple's guidance for context menus is to hide unavailable items rather than dim them, and to
  keep every context-menu action reachable from the menu bar too (HIG "Context menus"; quoted from memory, see
  section 10). Windows shows a disabled item with its reason. Section 9 asks the owner which wins.
- **Reason text.** `NSMenuItem.subtitle` needs macOS 14.4; the minimum is 14.2. Reasons therefore go in the title
  after a dash, or in the item tooltip.
- **Pointer position.** SwiftUI `.contextMenu` does not report where the click landed. The monitor menu needs it
  ("the source under the pointer"), so monitors use an AppKit view that overrides `menu(for:)`.
- **Menu bar.** SwiftUI `.commands` with `CommandMenu` / `CommandGroup`; the app already uses it to remove New
  Window. The transport keys are decided by an `NSEvent` local monitor before the menu sees them
  (`M/TransportKeys.swift`), so menu shortcuts must not fire a second time.
- **Windows as editors.** Per-source grade and Program Look are already separate windows
  (`M/ShellApp.swift:151-170`). Opening a window does not move the console, so no Back is needed for them.
- **Displays.** Each pop-out is a single-instance `Window` that shares the one `AppModel`; macOS gives each its own
  full screen and the Window menu lists them.

## 4. Proposed Mac workflow

**Menus (C18a).** One pure menu description per object, built from model state and drawn as a native `NSMenu`.
Item text, order and refusal words match Windows (section 5). Where each appears:

| Object | Where on the Mac |
|---|---|
| Source row | Sources tab table rows |
| Multiview source tile | Studio multiview and the Multiviewer pop-out (tile overlays, `MultiviewTileChrome`) |
| Scene | Studio scene rail rows and the Scenes tab list |
| Program / Preview | The PGM and PVW cells of the multiview, and the Program / Preview pop-out |
| Audio strip, channel chip | Audio tab and the Audio Mixer pop-out |

Example, a multiview tile:

```
 Send to Preview (one-up)
 Edit source…
 Audio…
 ─────────────
 Rename
 Grade…
 ISO record                          ✓
```

Example, a scene that is on Program:

```
 Cue to Preview
 Take — Already on Program           (dimmed)
 Edit scene…
 Rename
 Duplicate
 ─────────────
 Remove… — On air                    (dimmed, real refusal text from the model)
```

Mac differences, and why:

- **Layout mode in the multiview menu.** Right-clicking empty multiview space, or the PGM/PVW cell, also offers
  Multiview layout ▸ (P/P top, P/P large, P/P side, Grid, ticked). This is the Mac's answer to OPS-59: the split
  is changed where the operator is looking and is already remembered.
- **Grade… opens the grade window** (as the Grade button does today) and takes no return point.
- **Edit layout here.** The Preview cell menu also carries the existing in-place layout edit
  (`toggleStudioLayoutEditing`), a Mac capability Windows does not have.
- **Confirmations do not block the show.** Remove… and Remove from scene… confirm in a small popover on the row
  (Return confirms, Esc cancels). Space still Takes while it is open. Today the Mac rail removes with no question.

**Edit… and Back (C18a).** Edit… switches the console to the tab that edits the object and selects it there:
source to Sources (row selected, inspector open), scene to Scenes (and cued to Preview unless it already is),
audio to Audio (strip selected). One return point is kept, the place the operator started. After a jump the
header shows a Back button and View ▸ Back is enabled:

```
 ┌───────────────────────────────────────────────────────────────┐
 │ ‹ Back to Studio    Studio  Zoom  Sources  Scenes  …      REC  │
 └───────────────────────────────────────────────────────────────┘
```

- **Key: Cmd+[** (Back in Finder, Safari and Xcode), not Alt+Left.
- Back restores the tab and sub-modes, and re-cues the old Preview scene only if Preview still shows what the jump
  cued. A later operator choice always wins. Neither Edit… nor Back can change Program.
- From a pop-out, Edit… brings the main window forward first (`MainWindowOpenerRegistration` exists for this).
- Audio: if the Audio Mixer pop-out is open, Edit processing… selects the strip and brings the mixer forward; the
  console tab does not move and no Back is needed. Windows always uses the tab page. Selection is already shared
  model state (`selectAudioStrip`).
- Errors: an object that no longer exists is refused with the Windows text in the Studio status line, and nothing
  moves.

**Menu bar (C18a).**

```
 CoreVideo Pro   File   Edit   View   Transport   Scene   Source   Audio   Window   Help
```

- **View:** the tabs, Back (Cmd+[), Multiview layout ▸, Enter Full Screen.
- **Transport:** Take (Cmd+Return), Fade to Black (Cmd+Shift+B), Record, Stream. Space remains the main Take key
  but is not a menu shortcut, because a menu shortcut on bare Space would fire while typing.
- **Scene, Source, Audio:** the same items as the context menus, acting on the selected scene, source row or strip.
  This is the keyboard route to every context action.
- **Window:** Multiviewer, Program / Preview, Audio Mixer, Program Look, plus the standard window list.
- File and Edit are filled by C12 (shows) and C6 (Undo); this spec only reserves them.

**Graphics menus (C18b).** Once the C8 rail exists, graphic rows, on-air chips and shot layout cards get the 1.3
menus, the three graphics entries in section 1 are added to the scene, source and monitor menus, and Edit text… /
Edit design… land in Graphics Manage and the Designer. A Graphics menu joins the menu bar.

## 5. Behaviour that must be identical to Windows

- **Program safety rule.** An item that can change Program starts with Take, Cue and Take, Fade to black, Show,
  Hide, Update or Update on air. Mute, Solo and routing to `master`, `pgm-l`, `pgm-r` carry "(Program audio)".
  Source: `ContextMenuSafety.cs`. The Mac applies it to the menu bar too.
- **Item names and order** per the builders, and the refusal words: "No source assigned", "Follows a role or live
  rule", "Not on a Show Input", "Assign a source first", "Audio for this source isn't on the mixer yet", "This
  source has no ISO", "On air: the scene is on Program", "Already on Preview", "Already on Program", "Take
  unavailable", "No sources", "No buses", "Nothing to go back to.", "No scene '<id>'.", "No Show Input holds
  '<id>'.", "No audio channel '<id>'.".
- **Scene Take** means cue that scene, then the ordinary Take, with the two failure lines in `SceneMenuActions.cs`.
- **Source identity.** Menus act on the canonical source id (`zoom:<p>`, `capture:<d>`, `media:<a>`), never an
  invented `input-N`. A role, spotlight, active-speaker or share layer disables Edit source… and Send to Preview.
- **Back rules** 1-5 in `docs/reference/context-menus-and-edit-links.md` on the branch (one return point, chained
  jumps keep the first, dropped on navigating elsewhere).
- **`edit://` link grammar** and its limits (1024 / 256), so C18c is wiring only.
- On-air behaviour, show files and existing remote actions do not change.

Not carried: the Set & Forget pause rule (rule 6). Mac scene automation is off
(`M/AppModel.swift:667`, `sceneAutomationAvailable = false`). The return point keeps the field so the rule can be
switched on with automation.

## 6. What must be built, by layer

- **Shared core, Metal, Mac Zoom engine, packaging:** nothing.
- **Mac shell, C18a.**
  - New: a menu item type and pure builders for source, tile, scene, monitor and audio; one `NSMenu` renderer; a
    safety check equal to `ContextMenuSafety.Violations`; an edit-navigation object with the one return point; a
    Swift `EditLink`; the `.commands` menus.
  - Seams that already exist: `previewMultiviewSlot`, `slotForSourceId`, `selectPreviewScene`, `take()`,
    `renameScene`, `duplicateScene`, `deleteScene` (returns the refusal), `toggleIsoSource`,
    `openGradeWorkspace(slotId:)`, `setProgramBlackout`, `selectAudioStrip`, `editStrip`, `selectOrRouteSend` /
    `removeSend`, `selectedTab`, `SourcesWorkspaceState.selectedSlotId`, `toggleStudioLayoutEditing`,
    `multiviewLayoutMode`.
  - Views touched: `M/ShellApp.swift` (tile overlays, `SceneRow`, `BusMonitorPopout`, `HeaderBar`),
    `M/SourcesTable.swift`, `M/SceneCanvas.swift`, `M/AudioConsole.swift`.
  - Needs writing: a scene hit test for the monitor (pointer to layer through the aspect-fit rect), and Remove
    from scene for one route.
- **Mac shell, C18b:** graphics builders on top of the C8 row model.
- **Contracts and remote control.** C18a: change `view.setMode` to `notApplicable` in `control.platforms.json`
  (the value already exists, used four times) and update the Companion test that cites it
  (`companion-module-corevideopro/src/mac.test.ts:22`). C18c: `ui.edit.*` cases in `M/ControlSurface.swift`,
  rows flipped to supported, the fixtures in `contracts/control.fixtures.json` run against the Mac.
- **Windows:** no change. Optional test-only work: export the menu builders' outputs as shared vectors (section 9).

## 7. How it is verified

- **Menu contents:** unit tests per builder for every state (assigned or not, on Program, on Preview, no ISO, no
  mixer channel, role-driven layer), comparing text, order, enabled, reason and tick with the Windows builders.
- **Safety:** one test runs the safety check over every builder and every menu-bar item; any Program-changing item
  without the label fails.
- **Actions:** each item is invoked against the fake core in `M/ShellTests*.swift` and the sent commands are
  compared with those of the existing button. Navigation items must send nothing that changes Program.
- **Edit and Back:** tests over a fake host for the rules in section 5, including "operator cued something else,
  Back leaves Preview alone", an unknown id, and a jump from a pop-out.
- **Menu bar and Space:** a test that typing a space in a text field with the Transport menu installed sends no
  Take, and that Cmd+Return Takes exactly once.
- **Needs a person at the Mac:** right-click, two-finger click and Control-click on every surface, both pop-outs
  on a second display, VoiceOver opening each menu, confirmation popover with Space still taking.
- Nothing here is on air, so no pixel or audio evidence is needed beyond the existing Take tests.

## 8. Size, dependencies, order

- **C18a: M.** Shell only, every action already exists. The work is five builders, one renderer, the navigation
  object, the menu bar, the monitor hit test and the tests. Depends on nothing. It touches Sources, Scenes and
  Audio views, so it should land after or be coordinated with C6 (scene builder) and C16 (audio) edits to those
  files.
- **C18b: S-M.** Waits for #1285 on main and the Mac C8 rail; tile-names items wait for C7.
- **C18c: S.** Waits for C18a. Unblocks Companion "open editor" buttons on the Mac.
- C18a unblocks C8's rail (its rows reuse the menu type and renderer) and gives C12 and C6 their File and Edit
  menu homes.

## 9. Decisions for the owner

1. **Unavailable items.** (a) Show them dimmed with the reason, as Windows does. (b) Hide them, as Apple advises.
   (c) Dim only the Program-affecting and Remove items, hide the rest. Recommend (a): a live operator needs to know
   why Take or Remove is refused, and the capability "disabled items explained" is otherwise lost.
2. **Back key.** Cmd+[ (recommended, Mac convention), or also Option+Left to match Windows muscle memory.
   Recommend Cmd+[ only; Option+Left moves by word in text fields.
3. **The split (OPS-59).** (a) Multiview layout ▸ in the multiview menu and View menu only. (b) Also let the scene
   rail and room rail be collapsed, remembered. (c) A continuous draggable ratio, which is a shared-core change to
   `configure-multiviewer` and has no working Windows counterpart. Recommend (a).
4. **Edit processing… when the mixer pop-out is open.** Bring the pop-out forward (recommended), or always switch
   the console to the Audio tab as Windows does.
5. **Confirming Remove.** Popover on the row that never blocks Take (recommended), a standard alert sheet, or no
   question as the Mac rail does today.
6. **Tab shortcuts.** Add Cmd+1 … Cmd+9 for the tabs in the View menu (recommended), or list the tabs without keys.
7. **Shared menu vectors.** Export the Windows builders' outputs as fixtures both shells test against (adds
   Windows test work, as accepted for C8), or keep Mac-only tests that copy the strings. Recommend shared vectors
   for the graphics menus in C18b and plain Mac tests for C18a.
8. **Windows split preference.** It is saved but nothing uses it. Ask before filing it as a Windows issue.

## Routing

Per ROUTING.md. The final whole-branch review of each part is fable.

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Plan for C18a (and later C18b, C18c) | Design | fable | fable (independent) | Workflow choices and task split across four shared view files |
| Menu item type, `NSMenu` renderer, safety check | Mac shell | sonnet | sonnet | Small, pure, fully test-specified; the pattern is copied from `ContextMenuSafety.cs` |
| Source, tile, scene and audio builders | Mac shell | sonnet | sonnet | Port of Windows builders with exact strings and states |
| Wiring menu items to actions, incl. scene Take, Fade to black, Mute/Solo, ISO, Remove with the popover | Mac shell | sonnet | opus | Touches on-air state: a wrong binding Takes or mutes on Program |
| Edit navigation object, Swift `EditLink`, Back button and key | Mac shell | sonnet | sonnet | Port of `EditNavigationService` rules with tests listed; cannot change Program by construction |
| Monitor menu with scene hit test (AppKit `menu(for:)`, aspect-fit mapping, pop-outs) | Mac shell | opus | sonnet | No existing Mac hit test; geometry plus AppKit/SwiftUI interop is the one part without a precise recipe |
| Menu bar (`.commands`) and its interplay with the transport key monitor | Mac shell | sonnet | opus | Simple to write, but a double-fired or stolen Space is an on-air Take error |
| Multiview layout ▸ item, optional rail collapse | Mac shell | sonnet | sonnet | Existing setting surfaced in a second place |
| `view.setMode` to `notApplicable`, Companion test, catalog regeneration | Contracts | haiku | sonnet | Mechanical contract edit |
| C18b graphics builders and shared vectors | Mac shell, Windows tests | sonnet | sonnet; opus for Show/Hide/Update bindings | Port with shared vectors; the bindings change Program graphics |
| C18c `ui.edit.*` control cases and fixtures | Remote control | sonnet | sonnet | Thin wiring over the C18a object; no new listener or auth surface |
| Hands-on pass on a Mac with a second display and VoiceOver | Verification | owner or opus-driven checklist | controller | Needs a person or real input devices |

## 10. Not verified

- The Apple guidance on hiding unavailable context-menu items and mirroring them in the menu bar is from memory;
  the HIG page was not fetched.
- VO-Shift-M, and whether an `NSMenuItem` tooltip shows on a dimmed item, were not tested.
- Whether macOS adds "Move to <display>" to the Window menu for these windows.
- No Mac scene hit test was found (`StudioLayoutEditorOverlay`, `M/StudioSceneEditing.swift:224`, was not read to
  see whether its layer rects can be reused for Program).
- Whether the Mac can remove one route from a scene today, and the exact refusal string `deleteScene` returns.
- Whether the Sources tab filter must be cleared for the reveal, as Windows does.
- That #1285's menu text is final; it is an open PR and may change before merge.
- Windows behaviour was read from source, not run.
