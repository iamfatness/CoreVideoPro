# Mac C18a: Right-click Menus, Edit… and Back, Menu Bar — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** On the Mac, an operator can right-click a scene, a source row, a multiview tile, the Program or Preview picture or an audio strip and get the Windows 1.3 actions with dimmed items explained; jump to the editor for that object and come Back; and reach the same commands from the menu bar.

**Architecture:** Shell-only, and no new core command. Every menu is a pure value (`[MenuItemModel]`) built from model state by a pure builder; one dispatcher on `AppModel` turns a `MenuAction` into a call to an action that already exists. Views only attach the model. Edit… and Back are one small navigator with a single return point. Remove actions go through one non-blocking, in-window confirm.

**Tech Stack:** SwiftUI + AppKit (`mac-shell`, harness `COREVIDEO_SHELL_TESTS=1` on the release binary, not XCTest); one contracts JSON edit with its generator; one Companion test edit.

**Spec:** `.superpowers/sdd/parity-inventory/specs/C18-context-menus.md`, part **C18a only**. Owner decisions: `.superpowers/sdd/parity-inventory/DECISIONS.md` (decisions 1, 5, 6; "C18 context menus spec: APPROVED"; Parity principle). Routing rubric: `ROUTING.md` in the same folder.

Verified read-only against `origin/main` 14afc30f (after #1301 merged), Windows 1.3 at `origin/feat/graphics-operate` 7ae94b18 (PR #1285, still open) and `origin/feat/mac-role-route-targets` a6f46c73 (PR #1302, open). Nothing was built or run. `M/` = `mac-shell/Sources/CoreVideoProShell/`, `W/` = `native-shell/CoreVideoPro.WinUI/` **on the 1.3 branch**, `CT/` = `native-shell/CoreVideoPro.Control/` on the 1.3 branch. Line numbers are for `origin/main` 14afc30f unless a branch is named.

## Scope

**In (C18a):** menu model, safety check, renderers; scene, source row, multiview tile, Program / Preview and audio strip menus; Edit… and Back for scenes, sources and audio; the menu bar (View, Transport, Scene, Source, Audio, Window); Multiview layout in the monitor and View menus; `view.setMode` marked not applicable.

**Deferred, do not build:**
- C18b (after #1285 is on main and the Mac C8 rail exists): graphic row, on-air chip and shot layout menus; "Graphics on Program", "Graphics tied to this scene", "Name people on screen", "Fix name", "Hide tile name"; `edit://graphic-row/…` and `edit://design/…` landing; a Graphics menu in the menu bar; shared menu vectors with Windows.
- C18c: remote `ui.edit.open` / `ui.edit.back`.
- File and Edit menu content (C12 shows, C6 Undo). This plan leaves both menus as SwiftUI provides them.
- Rail collapse, a draggable split (owner: layout-mode menu only).
- Menus on Tiles wall members (a Tiles scene sends no routes, `M/AppModel.swift:3686`; needs C7).
- The Set & Forget pause rule (rule 6): Mac scene automation is off (`M/AppModel.swift:670`).
- Back restoring keyboard focus to the control the jump started from (Windows rule 2).

## Global Constraints

- **No `native/`, no Windows change, no new wire command, nothing new persisted, no new remote action.** A task that finds it needs one stops and reports.
- **Verify before you build on it.** Every "existing code" claim below carries a file and line on `origin/main`. Anything marked **(unverified)** must be checked by the implementer first and the result written in the PR. A fixture must use values the product really produces: build models with the real fixtures (`sceneEditModel()` `M/ShellTests.swift:1966`, `takeModel(FakeTakeCore())` `:2990`) and the real mutators (`assignSlot(_:kind:sourceId:name:)` `M/AppModel.swift:2656`), never hand-set derived state.
- **Models that exist today** (main moved on 2026-12-03): 16 Show Input slots (`M/AppModel.swift:2460`, `ShowInputAssignmentLaw.slotCount`); `SceneLayer` has `slotId: Int?` where nil means "follow the active speaker" (`:117`); guest lip sync is merged (`guestLipSyncPopoverOpen` `:6889`); audio-only clips are merged (#1301). **PR #1302 (open) changes `SceneLayer` to carry `target: LayerTarget` (`.activeSpeaker`, `.slot`, `.screenShare`, `.role`) and keeps `slotId` as a computed property that is nil for every non-slot target, and keeps `SceneLayer(id:slotId:…)`.** So this plan reads only `layer.slotId` and `layer.mediaAssetId`; that compiles and is correct before and after #1302. PR #1303 (audition, open) touches `M/ShellApp.swift` `MediaPane` only; no menu targets it.
- **Repo rules that bind menus** (`CLAUDE.md`):
  - Never invent a source: an unassigned slot, an empty tile or a layer that follows a rule gets dimmed items with the reason, never an `input-N` or a guessed id. Menus act on the canonical id (`zoom:<pid>`, `capture:<id>`, `media:<a>`, `ShowInputSlot.sourceKey`, `M/ShowInputPersistence.swift:17`).
  - A route with no source renders blank: "Remove from scene…" removes the layer and binds nothing in its place.
  - The fader law: "Route" only calls the existing send functions (`selectOrRouteSend` `M/AppModel.swift:5229`, `removeSend` `:5250`); it never creates a path around a strip.
  - The A1's mute is only set by the A1: the Mute item toggles and ticks `AudioStrip.muted`; it never reads or writes `sourceMuted` (`M/AppModel.swift:152`).
  - One-shot commands per core generation: this plan sends none. Menu state is rebuilt from the model each time a menu opens, and the return point and the pending confirm are shell-only, so a core respawn needs no re-arm. Say so in each PR.
- **Menus are testable without the GUI.** Each menu is `[MenuItemModel]` from a pure builder over a context struct; tests assert titles, order, enabled, reason, tick and action, and the commands the dispatcher sends. No test asserts a SwiftUI view. A view may only: build the context, call the builder, hand the items to a renderer.
- **Dimmed, with the reason** (owner). A dimmed item's shown title is `"<title> — <reason>"` (em dash, spaces). `NSMenuItem.subtitle` is macOS 14.4 and must not be used. No tooltips on menu items.
- **Deployment target.** `mac-shell/Package.swift:6` still says `.macOS(.v13)`; the owner's 14.2 minimum is not applied on main yet. Use no API newer than macOS 13 (no `onKeyPress`, no `NSMenuItem.subtitle`).
- **Confirms never block the show** (owner). Only "Remove…" and "Remove from scene…" confirm. The confirm is drawn **inside the window it was asked in** (an overlay), never a SwiftUI `.popover`, sheet or alert: a popover is its own key window, and the Take key monitor ignores every window but the console (`M/TransportKeys.swift:111`), so Space would stop Taking. Program-changing items (Take, Fade to black, Mute, Solo, routing to Program buses) do not confirm; they carry the Windows label instead (`W/Views/ContextMenuSafety.cs:18-22`).
- **Copy.** Windows strings are verbatim with the source file cited in a comment. New Mac sentences are listed in "Operator text" below and need the owner's read before merge. Submenu titles drop Windows' trailing " ▸" (macOS draws its own arrow).
- **Never write a doc comment or string that contains a quoted `type` key followed by a command name.** The Swift contract scan reads it as a command. Describe commands in words.
- **Shell tests:** a `[(String, () -> Void)]` case list in an `extension ShellTests`, `expect` / `expectEqual` / `spin(until:limit:)`. Run from `mac-shell`: `swift build -c release && COREVIDEO_SHELL_TESTS=1 COREVIDEO_SHELL_TESTS_FILTER=<prefix> .build/release/CoreVideoProShell`. Before each commit: the full suite (no filter), `COREVIDEO_SHELL_SELFCHECK=1 .build/release/CoreVideoProShell`, and `bash scripts/lint-mac-design.sh` from the repo root.
- **Before each lane's PR:** native ContractParity on the stub build (`scripts/test-native.sh` or the repo's stub recipe, filter `ContractParity*`), `node contracts/generate.mjs --check`, `node scripts/stamp-version.mjs --check`.

## Lanes

No stacked PRs. Each lane is one worktree, one PR, its own new test file and case list. The only shared test edit is appending one name to the case-list line in `M/ShellTests.swift` (`:4136`, currently ending `+ c16aSyncCases`); expect a one-line conflict there and resolve by keeping both names.

| Lane | Tasks | Test file / case list | Shared files it edits (struct) | Starts after |
|---|---|---|---|---|
| 0 Contracts | 1 | none (Companion + generator) | `contracts/control.platforms.json` | any time |
| 1 Foundation + scenes | 2-7 | `M/ShellTestsMenuScene.swift` / `menuSceneCases` | `M/ShellApp.swift` (`RootView`, pop-out roots, `HeaderBar`, `SceneRail`, `SceneRow`), `M/AppModel.swift` (`selectedTab` didSet), `M/AudioConsole.swift` (`AudioPane` surface state), `M/SceneCanvas.swift` (`ScenesPane` Delete) | any time |
| 2 Sources + tiles | 8-9 | `M/ShellTestsMenuSource.swift` / `menuSourceCases` | `M/SourcesTable.swift` (row), `M/ShellApp.swift` (`MultiviewerCanvas` tile loop, source tiles) | Lane 1 merged |
| 3 Audio | 10-11 | `M/ShellTestsMenuAudio.swift` / `menuAudioCases` | `M/AudioConsole.swift` (chips, strip) | Lane 1 merged |
| 4 Menu bar | 12-13 | `M/ShellTestsMenuBar.swift` / `menuBarCases` | `M/ShellApp.swift` (`.commands` block `:113`) | Lane 1 merged |
| 5 Monitors + closing | 14-17 | `M/ShellTestsMenuMonitor.swift` / `menuMonitorCases` | `M/ShellApp.swift` (`MultiviewerCanvas` bus cells, `BusMonitorPopout`), `M/AppModel.swift` (`ensureLayers` extraction), `M/MenuBarCommands.swift` (from Lane 4) | Lanes 2, 3, 4 merged |

Why this order: Lanes 2-5 use Lane 1's types, so they cannot start before it merges (this is a dependency, not a stack: each branches from main). **Lanes 2, 3 and 4 run in parallel.** They all edit `M/ShellApp.swift` or `M/AudioConsole.swift`, but in different named structs; each keeps its edit to the listed struct and rebases on main before its PR. **Lane 5 must be last**: it edits the same `ForEach(model.multiviewTiles)` loop as Lane 2 (`M/ShellApp.swift:850`), reuses the source builder inside the monitor menu, and adds the Source and Audio menus to Lane 4's file. Lane 1 also touches `M/AudioConsole.swift`; Lane 3 starts after it. `M/SceneCanvas.swift` is in the C06 lane too: Lane 1's edit there is one line (`:52`).

17 tasks in 6 lanes.

## Keyboard shortcuts

New shortcuts, each checked against the app's existing keys and macOS:

| Key | Does | Existing use in the app | macOS | Verdict |
|---|---|---|---|---|
| Cmd+1 … Cmd+9 | Switch tab (fixed numbers: 1 Studio, 2 Zoom, 3 Sources, 4 Scenes, 5 Routing, 6 Graphics, 7 Audio, 8 Comms, 9 Media) | None. Comms uses **bare** digits on the Comms tab only (`M/CommsKeys.swift:38`); graphics keys are F-keys | None (Mission Control uses Ctrl+digit) | Free. Cmd+8 does nothing while the Comms tab is hidden (`CommsGate`), so numbers never shift. Health and Settings get no number |
| Cmd+[ | Back | None | App-level convention for Back; not system-reserved | Free. On some non-US layouts `[` needs Option, which makes this hard to type; the Back button and View > Back remain |
| Cmd+Return | Take (shown on Transport > Take) | **Already Take** in the key monitor, Studio tab, console window, no text focus (`M/TransportKeys.swift:51`) | None | **Conflict to manage:** the monitor consumes the key before the menu sees it, so on Studio it fires once. Everywhere else the menu item would fire it, which is new. Task 12's gate keeps the key to today's rule |
| Cmd+Shift+B | Fade to black (shown on Transport) | **Already FTB** in the key monitor (`M/TransportKeys.swift:54`) | None | Same as Cmd+Return |
| Return / Esc | Confirm / cancel the Remove confirm | Default / cancel buttons in sheets | Standard | Free; the confirm is in-window so nothing else holds these while it shows |

Not bound, on purpose: bare Space (stays with the key monitor; a menu shortcut on Space would fire while typing); Record and Stream (no key in the spec); pop-out windows (no key). Reserved by other approved specs and left alone: Cmd+Z / Cmd+Shift+Z (C6), Cmd+U, Cmd+F-keys and Option+Space (C8), Option+0 (lip-sync popover, `M/GuestAvSync.swift:279`). System keys untouched: Cmd+Q, Cmd+W, Cmd+M, Cmd+H, Cmd+`, Cmd+Tab, Cmd+Space, Ctrl+Cmd+F (full screen), Ctrl+F2 (menu bar focus, the sighted keyboard route to every menu), Cmd+, (unused today; see open questions).

## Operator text (for the owner to read)

**Menu titles, Windows verbatim:** Cue to Preview · Take · Edit scene… · Rename · Duplicate · Remove… · Edit source… · Send to Preview · Send to Preview (one-up) · Grade… · Audio… · ISO record · Remove from scene… · Fade to black · Edit current scene… · Sources in this scene · Edit processing… · Mute (Program audio) · Solo (Program audio) · Route · `<bus> (Program audio)` for MASTER, PGM L, PGM R.

**Menu titles, new on the Mac:** Multiview layout (P/P top · P/P large · P/P side · Grid, the Settings names, `M/SettingsPane.swift:85`) · Edit layout here · Lip Sync… · Back · Start Recording / Stop Recording · Start Stream / Stop Stream · Multiviewer · Program / Preview · Audio Mixer · Program Look. Menu bar titles: View, Transport, Scene, Source, Audio, Window.

**Dimmed reasons, Windows verbatim:** Already on Preview · Already on Program · Take unavailable · No sources · No buses · No source assigned · Follows a role or live rule · Not on a Show Input · Assign a source first · Audio for this source isn't on the mixer yet · This source has no ISO · On air: the scene is on Program.

**Dimmed reasons from the Mac model (existing text):** The on-air scene cannot be removed · The last scene cannot be removed (`M/AppModel.swift:3846-3847`) · the lip-sync controller's own explanation sentences (`M/GuestAvSync.swift:85`).

**Dimmed reasons, new on the Mac:**
- "On Program. Cue another scene to edit this one." (Edit scene… / Edit current scene… for the scene on Program)
- "Manual one-up has no layout to edit." (Edit current scene… / Edit layout here when Preview holds a one-up cue)
- "No scene on Preview." (Edit layout here with nothing editable on Preview)
- "Select a scene first." · "Select a source first." · "Select an audio channel first." (menu bar, nothing selected)
- "Nothing to go back to." (View > Back; Windows status text reused as the reason)

**Confirm sentences, new:** "Remove the scene <name>?" · "Remove <source> from <scene>?" Buttons: Remove, Cancel.

**Status lines, Windows verbatim:** "That scene could not be queued on Preview, so nothing was taken." · "Take is not available right now." · "Take was not confirmed by the media core." (`W/Services/SceneMenuActions.cs:44-47`) · "No scene '<id>'." · "No Show Input holds '<id>'." · "No audio channel '<id>'." · "Nothing to go back to." (`W/Services/EditNavigationService.cs:145-153,210`).

**Status lines, new:** "<name> is on Program. Program is never edited directly." · "Graphics editing links open when the graphics rail arrives." · Back button: "Back to <tab>".

## Review Focus

1. **A menu was built, then the show changed before the click.** A scene's "Remove…" confirm is showing and that scene is Taken to Program. Confirm must refuse with the model's refusal and remove nothing. Test: Task 7 `menu-scene/confirm-rechecks-at-confirm`.
2. **Cmd+Return fires twice, or in a new place.** On Studio the key monitor and the menu item both see it; on Sources with a name field focused only the menu does. Exactly one Take on Studio, none while typing, none from another tab. Tests: Task 12 `menu-bar/key-gate`, Task 13 `menu-bar/take-fires-once`.
3. **Space while a confirm is showing.** Space must still Take. Test: Task 3 `menu-scene/confirm-does-not-own-space`.
4. **A layer that follows the active speaker, a role or a share.** Its menu must never offer Edit source… or Send to Preview for whoever happens to be in it. Tests: Task 14 `menu-monitor/rule-layers-have-no-source`, Task 8 `menu-source/states`.
5. **Back after the operator cued something else.** Back restores the tab and leaves Preview alone; neither Edit… nor Back ever sends a Take. Tests: Task 4 `menu-scene/nav-back-leaves-newer-preview`, Task 5 `menu-scene/nav-sends-no-take`.
6. **Mute from a menu on a guest who is muted in Zoom.** The tick shows the A1's mute only, and one click toggles it once. Test: Task 10 `menu-audio/states`.

---

## Lane 0: contracts

### Task 1: `view.setMode` is not applicable on the Mac

**Files:**
- Modify: `contracts/control.platforms.json` (`:49` the action row, `:139` the `viewMode` field row)
- Modify: `companion-module-corevideopro/src/mac.test.ts:22`
- Regenerate: `M/ControlManifest.generated.swift` (lines 194 and 605 change) and anything else `node contracts/generate.mjs` writes

**Route:** implementer haiku — two JSON rows, one string and a generator run; reviewer sonnet — a contract edit that Companion reads.

**Interfaces:**
- Produces: both rows read `"mac": "notApplicable", "reason": "the Mac console has no view modes (owner decision 5)"`, the shape already used at `contracts/control.platforms.json:29,124,154,155`. The `blockedOn` key is removed from both rows.
- Unchanged: `contracts/control.manifest.json`; the Mac still does not publish `viewMode`.

- [ ] **Step 1: Failing check.** Edit `mac.test.ts:22` to `viewMode: 'view.setMode is not applicable on the Mac (owner decision 5)',` and run `node contracts/generate.mjs --check`. Expected: passes (nothing regenerated yet). Then edit the two JSON rows and run `--check` again. Expected: **fails**, naming `ControlManifest.generated.swift` as stale.
- [ ] **Step 2: Regenerate.** `node contracts/generate.mjs`; confirm the diff of `M/ControlManifest.generated.swift` is only the two `view.setMode` / `viewMode` entries moving from `.blocked(workstream: "STU", …)` to the not-applicable case.
- [ ] **Step 3: Run.** `node contracts/generate.mjs --check`, `node scripts/stamp-version.mjs --check`, Companion tests (`npm test` in `companion-module-corevideopro`), the Mac shell suite (control parity cases count blocked rows: if one asserts a count, update it and say so), native ContractParity on the stub build.
- [ ] **Step 4: Commit** `fix(contracts): view.setMode and viewMode are not applicable on macOS (owner decision 5)`.

---

## Lane 1: foundation, Edit… and Back, scene menu

### Task 2: Menu model, safety check, renderers

**Files:**
- Create: `M/ContextMenuModel.swift` (types, safety), `M/ContextMenuRendering.swift` (two renderers)
- Create: `M/ShellTestsMenuScene.swift` (`menuSceneCases`); Modify: `M/ShellTests.swift` (append `+ menuSceneCases`)

**Route:** implementer sonnet — small pure types with every case listed, the safety rule is a port of `W/Views/ContextMenuSafety.cs`; reviewer sonnet — pure and fully test-specified.

**Interfaces:**
- Produces:
  - `enum EditTargetKind: String { case source, scene, graphicRow = "graphic-row", design, audio }` and `struct EditLink: Equatable { let kind: EditTargetKind; let id: String; static let maxLinkLength = 1024; static let maxIdLength = 256; func format() -> String; static func parse(_ text: String?) -> Result<EditLink, EditLinkError> }` with `EditLinkError.message` = `"Edit link must look like edit://<source|scene|graphic-row|design|audio>/<id>."` or `"Edit link has no id."` (port of `CT/EditLink.cs`).
  - `enum MenuAction: Equatable { case edit(EditLink); case sceneCue(String), sceneTake(String), sceneRename(String), sceneDuplicate(String), sceneRemove(String); case sourcePreview(slot: Int), sourceRename(slot: Int), sourceGrade(slot: Int), sourceIso(slot: Int), sourceRemoveFromScene(sceneId: String, layerIndex: Int); case audioMute(String), audioSolo(String), audioRoute(channel: String, bus: String, on: Bool), audioLipSync(String); case take, fadeToBlack, editLayoutHere, multiviewLayout(String); case selectTab(StudioTab), back, toggleRecording, toggleStreaming, openWindow(String) }`
  - `struct MenuShortcut: Equatable { let key: String; let command: Bool; let shift: Bool }`
  - `struct MenuItemModel: Equatable { var title: String; var action: MenuAction?; var enabled: Bool; var reason: String?; var checked: Bool; var isSeparator: Bool; var confirm: Bool; var children: [MenuItemModel]?; var shortcut: MenuShortcut?; var shownTitle: String }` plus `static func on(_ title: String, _ action: MenuAction) -> MenuItemModel`, `static func off(_ title: String, _ action: MenuAction?, _ reason: String) -> MenuItemModel`, `static let separator`, `static func submenu(_ title: String, _ children: [MenuItemModel], emptyReason: String) -> MenuItemModel`.
  - `enum MenuSafety { static let programLabels = ["Take", "Cue and Take", "Fade to black", "Show", "Hide", "Update", "Update on air"]; static let programAudioSuffix = "(Program audio)"; static let programAudioBusIds: Set<String> = ["master", "pgm-l", "pgm-r"]; static func violations(_ items: [MenuItemModel]) -> [String] }`. Program-changing actions: `.take`, `.fadeToBlack`, `.sceneTake`. Program-audio actions: `.audioMute`, `.audioSolo`, and `.audioRoute` whose bus is in `programAudioBusIds`. Recurses into `children`.
  - `enum MenuRenderer { static func nsMenu(_ items: [MenuItemModel], perform: @escaping (MenuItemModel) -> Void) -> NSMenu }` (AppKit; `autoenablesItems = false`; state `.on` for `checked`; submenus for `children`) and `struct MenuItemsView: View { let items: [MenuItemModel]; let perform: (MenuItemModel) -> Void }` for SwiftUI `.contextMenu { }` and `.commands` (Button / Toggle-style tick / Menu / Divider, `.disabled(!enabled)`).

Two renderers, one model: rows, tiles and strips use SwiftUI `.contextMenu` (VoiceOver's "show menu" works on the element and nothing sits on top of the row's click and drag); only the monitors need the pointer and use `nsMenu` (Task 15).

- [ ] **Step 1: Failing tests**

```swift
("menu-scene/model-shown-title", testMenuShownTitle),
("menu-scene/safety-rule", testMenuSafetyRule),
("menu-scene/nsmenu-mirrors-model", testNSMenuMirrorsModel),
("menu-scene/edit-link-grammar", testEditLinkGrammar),

private static func testMenuShownTitle() {
    expectEqual(MenuItemModel.on("Take", .take).shownTitle, "Take", "enabled: title only")
    let off = MenuItemModel.off("Take", .take, "Already on Program")
    expectEqual(off.shownTitle, "Take — Already on Program", "dimmed: title, em dash, reason")
    expect(!off.enabled && off.reason == "Already on Program", "dimmed and explained")
    let empty = MenuItemModel.submenu("Route", [], emptyReason: "No buses")
    expect(!empty.enabled && empty.shownTitle == "Route — No buses", "an empty submenu is dimmed with its reason")
}

private static func testMenuSafetyRule() {
    expectEqual(MenuSafety.violations([.on("Take", .take), .on("Fade to black", .fadeToBlack),
        .on("Mute (Program audio)", .audioMute("101")),
        .on("MASTER (Program audio)", .audioRoute(channel: "101", bus: "master", on: true)),
        .on("AUX 1", .audioRoute(channel: "101", bus: "aux-1", on: true))]), [], "labelled items pass")
    expectEqual(MenuSafety.violations([.on("Go live", .sceneTake("s1"))]), ["Go live"], "a Take without the label")
    expectEqual(MenuSafety.violations([.on("Mute", .audioMute("101"))]), ["Mute"], "Mute without the suffix")
    expectEqual(MenuSafety.violations([.submenu("Route", [.on("PGM L", .audioRoute(channel: "101", bus: "pgm-l", on: true))],
        emptyReason: "No buses")]), ["PGM L"], "children are checked")
}

@MainActor private static func testNSMenuMirrorsModel() {
    var performed: [String] = []
    let items: [MenuItemModel] = [.on("Cue to Preview", .sceneCue("s1")), .off("Take", .sceneTake("s2"), "Already on Program"),
        .separator, .submenu("Route", [.on("AUX 1", .audioRoute(channel: "a", bus: "aux-1", on: true))], emptyReason: "No buses")]
    let menu = MenuRenderer.nsMenu(items) { performed.append($0.title) }
    expectEqual(menu.items.map(\.title), ["Cue to Preview", "Take — Already on Program", "", "Route"], "titles")
    expectEqual(menu.items.map(\.isEnabled), [true, false, false, true], "enabled")
    expect(menu.items[2].isSeparatorItem && menu.items[3].submenu?.items.first?.title == "AUX 1", "separator and submenu")
    if let item = menu.items.first, let action = item.action { _ = NSApp.sendAction(action, to: item.target, from: item) }
    expectEqual(performed, ["Cue to Preview"], "an enabled item performs its model")
}

private static func testEditLinkGrammar() {
    expectEqual(EditLink(kind: .source, id: "zoom:101").format(), "edit://source/zoom%3A101", "escaped id")
    expectEqual(try? EditLink.parse("edit://graphic-row/r 1".replacingOccurrences(of: " ", with: "%20")).get(),
                EditLink(kind: .graphicRow, id: "r 1"), "all five kinds parse")
    for bad in [nil, "edit://scene", "edit://nope/x", "http://scene/x", "edit://scene/" + String(repeating: "a", count: 257),
                String(repeating: "e", count: 1025)] { expect((try? EditLink.parse(bad).get()) == nil, "refused") }
    if case .failure(let error) = EditLink.parse("edit://scene/%20") { expectEqual(error.message, "Edit link has no id.", "blank id") }
    else { expect(false, "a blank id is refused") }
}
```

- [ ] **Step 2: Run red** (filter `menu-scene`; compile failure). **Step 3: Implement** the two files.
- [ ] **Step 4: Run green; full suite; self-check; lint.**
- [ ] **Step 5: Commit** `feat(mac-menus): menu model, Program safety rule, renderers, edit link grammar`.

### Task 3: The non-blocking confirm

**Files:**
- Create: `M/MenuConfirm.swift`
- Modify: `M/ShellApp.swift` (`RootView` `:276` and the Multiviewer, Program / Preview and Audio Mixer window roots `:131-178`: add `.confirmHost(window:)`), `M/AppModel.swift` (`selectedTab` didSet `:585`: one call, `cancelConfirm()` when the tab changed)
- Test: `M/ShellTestsMenuScene.swift`

**Route:** implementer sonnet — a small state type and one overlay view; reviewer opus — it gates destructive actions and must not take the Take key.

**Interfaces:**
- Produces:
  - `struct PendingConfirm: Equatable { let anchor: String  /* "scene:<id>" or "layer:<sceneId>:<index>" */; let window: String  /* "main" or a PopoutWindow id */; let sentence: String; let action: MenuAction }`
  - `AppModel`: `@Published private(set) var pendingConfirm: PendingConfirm?`, `func requestConfirm(_ pending: PendingConfirm)`, `func cancelConfirm()`, `func confirmPending()` (clears the pending value first, then calls `dispatchMenu(_:window:)` from Task 5/7; in this task it calls a test seam `menuDispatchForTesting: ((MenuAction) -> Void)?`).
  - `extension View { func confirmHost(window: String) -> some View; func confirmAnchor(_ key: String) -> some View }` and `struct ConfirmBubble: View` (sentence, `Remove` as `.keyboardShortcut(.defaultAction)`, `Cancel` as `.cancelAction`).
- Rules: the bubble is an overlay inside the host window whose key matches `pending.window`; it sits at the anchored row when a view registered that anchor (anchor preference), else centred under the header. A second request replaces the first. `selectedTab` changing cancels it. It never becomes a separate window and takes no keyboard focus on appearing.

- [ ] **Step 1: Failing tests**

```swift
("menu-scene/confirm-request-replace-cancel", testConfirmLifecycle),
("menu-scene/confirm-does-not-own-space", testConfirmLeavesSpaceToTake),

@MainActor private static func testConfirmLifecycle() {
    let model = sceneEditModel(); var sent: [MenuAction] = []
    model.menuDispatchForTesting = { sent.append($0) }
    let a = PendingConfirm(anchor: "scene:s1", window: "main", sentence: "Remove the scene Intro?", action: .sceneRemove("s1"))
    model.requestConfirm(a); expectEqual(model.pendingConfirm, a, "pending")
    let b = PendingConfirm(anchor: "scene:s3", window: "main", sentence: "Remove the scene Closing?", action: .sceneRemove("s3"))
    model.requestConfirm(b); expectEqual(model.pendingConfirm, b, "a second request replaces the first")
    model.cancelConfirm(); expect(model.pendingConfirm == nil && sent.isEmpty, "cancel sends nothing")
    model.requestConfirm(a); model.confirmPending()
    expect(model.pendingConfirm == nil, "cleared"); expectEqual(sent, [.sceneRemove("s1")], "confirm dispatches once")
    model.confirmPending(); expectEqual(sent.count, 1, "confirm with nothing pending does nothing")
    model.requestConfirm(a); model.selectedTab = .audio; expect(model.pendingConfirm == nil, "leaving the tab cancels")
}

@MainActor private static func testConfirmLeavesSpaceToTake() {
    let model = takeModel(FakeTakeCore()); var takes = 0
    model.requestConfirm(PendingConfirm(anchor: "scene:s3", window: "main", sentence: "Remove the scene Closing?", action: .sceneRemove("s3")))
    let space = TransportKeyEvent(kind: .space, modifiers: [], isRepeat: false, isStudioTab: true, isTextEntryFocus: false)
    expect(model.handleTransportKey(space, takeOverride: { takes += 1 }), "Space is consumed by transport")
    expectEqual(takes, 1, "Space still Takes while a confirm is showing")
    expect(model.pendingConfirm != nil, "and the confirm is still there")
}
```

- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; lint.** `COREVIDEO_SHELL_TAB_SNAPSHOT` of Studio with a pending confirm on a rail row; attach it.
- [ ] **Step 5: Commit** `feat(mac-menus): in-window Remove confirm that never takes the Take key`.

### Task 4: Edit navigator (pure, over a host)

**Files:**
- Create: `M/EditNavigation.swift`
- Test: `M/ShellTestsMenuScene.swift`

**Route:** implementer sonnet — a port of `W/Services/EditNavigationService.cs` with the rules listed and a fake host; reviewer sonnet — it cannot change Program by construction (the host protocol has no Take).

**Interfaces:**
- Consumes: `EditLink` (Task 2), `StudioTab` (`M/AppModel.swift:11`, `navLabel` `:42`).
- Produces:
  - `@MainActor protocol EditNavigationHost: AnyObject { var activeTab: StudioTab { get set }; var audioSurface: String { get set }; var previewSceneId: String { get }; var programSceneId: String { get }; func cueScene(_ id: String); func sceneExists(_ id: String) -> Bool; func sceneName(_ id: String) -> String; func slotHolding(_ sourceId: String) -> Int?; func audioChannel(_ id: String) -> String?; func revealSource(slot: Int); func revealAudio(channel: String); var mixerPopoutOpen: Bool { get }; func bringMixerForward(); func bringConsoleForward(); func setStatus(_ text: String) }`
  - `struct EditReturnPoint: Equatable { let tab: StudioTab; let audioSurface: String; let previewSceneId: String; var sceneCuedByEdit: String?; var resumeAutomation = false }` (`resumeAutomation` is kept and always false: rule 6 is not carried.)
  - `@MainActor final class EditNavigator: ObservableObject { init(host: EditNavigationHost); @Published private(set) var returnPoint: EditReturnPoint?; var canGoBack: Bool; var backLabel: String  /* "Back to <navLabel>" or "" */; static func landingTab(_ kind: EditTargetKind) -> StudioTab?; @discardableResult func open(_ link: EditLink, fromPopout: Bool = false) -> String?  /* nil = done, else the refusal, also sent to setStatus */; @discardableResult func back() -> String?; func tabChanged(to tab: StudioTab) }`

Rules (Windows rules 1, 3, 4, 5, ported; each is a test line below):
- Landing: source → `.sources`, scene → `.scenes`, audio → `.audio`; graphic-row and design → refused with "Graphics editing links open when the graphics rail arrives."
- Refusals move nothing and keep the return point: unknown scene "No scene '<id>'."; no slot "No Show Input holds '<id>'."; no channel "No audio channel '<id>'."; **a scene that is on Program** "<name> is on Program. Program is never edited directly." (Mac rule: the Scenes tab edits Preview only and never Program, `M/AppModel.swift:3860-3871`. Windows cues the on-air scene to Preview instead.)
- A return point is captured only when the tab will change **and** none is held (chained jumps keep the first).
- Scene: after the tab moves, cue the scene unless Preview already shows it; record `sceneCuedByEdit` only when Preview was still what the return point saved or what an earlier jump cued.
- Audio with `mixerPopoutOpen`: `revealAudio`, `bringMixerForward()`, **no tab change and no return point** (owner). Otherwise set `audioSurface = "SHOW"`, move to `.audio`, `revealAudio`.
- `fromPopout`: `bringConsoleForward()` before a tab change.
- `back()`: no return point → "Nothing to go back to."; else restore `audioSurface` and tab, then re-cue the saved Preview only when `sceneCuedByEdit != nil`, Preview still equals it, the saved scene differs and still exists; clear.
- `tabChanged(to:)` while not self-navigating: a tab that is neither the return tab nor the jump's target clears the return point.

- [ ] **Step 1: Failing tests** (a `FakeEditHost` records calls in order, e.g. `["tab:Scenes", "cue:s3"]`; start state: tab Studio, surface "SHOW", Program "s2", Preview "s1", scenes s1 s2 s3, slot 1 holds "zoom:101", channels ["101"])

```swift
("menu-scene/nav-scene-jump-and-back", testNavSceneJumpAndBack),
("menu-scene/nav-back-leaves-newer-preview", testNavBackLeavesNewerPreview),
("menu-scene/nav-refusals-move-nothing", testNavRefusals),
("menu-scene/nav-chain-keeps-first", testNavChainKeepsFirst),
("menu-scene/nav-audio-popout-and-tab", testNavAudio),
("menu-scene/nav-dropped-on-leaving", testNavDropped),
```

Assertions, one line each:
  - `nav-scene-jump-and-back`: `open(.scene "s3")` → nil; calls `["tab:Scenes", "cue:s3"]`; `returnPoint == EditReturnPoint(tab: .studio, audioSurface: "SHOW", previewSceneId: "s1", sceneCuedByEdit: "s3")`; `backLabel == "Back to Studio"`. `back()` → nil; calls gain `["tab:Studio", "cue:s1"]`; `returnPoint == nil`. A jump to the scene already on Preview (`"s1"`) cues nothing and `back()` cues nothing.
  - `nav-back-leaves-newer-preview`: `open(.scene "s3")`, then the host's Preview becomes `"s1"` again by the operator (set directly); `back()` restores the tab and adds **no** `cue:`.
  - `nav-refusals-move-nothing`: `open(.scene "gone")` → `"No scene 'gone'."`; `open(.scene "s2")` → `"Panel is on Program. Program is never edited directly."`; `open(.source "zoom:999")` → `"No Show Input holds 'zoom:999'."`; `open(.audio "x")` → `"No audio channel 'x'."`; `open(.graphicRow "r")` and `open(.design "d")` → the graphics sentence; `back()` with none → `"Nothing to go back to."`. After each: no `tab:` call, `returnPoint == nil`, the text is the last `status:` call.
  - `nav-chain-keeps-first`: `open(.source "zoom:101")` (calls `["tab:Sources", "source:1"]`) then `open(.scene "s3")`; `returnPoint?.tab == .studio`; `back()` lands on Studio.
  - `nav-audio-popout-and-tab`: with `mixerPopoutOpen = true`: `open(.audio "101")` → calls `["audio:101", "mixer-forward"]`, tab unchanged, `returnPoint == nil`. With it false and surface "ROUTING": calls `["surface:SHOW", "tab:Audio", "audio:101"]`; `back()` → `["surface:ROUTING", "tab:Studio"]`. With `fromPopout: true`: `"console-forward"` comes before `"tab:Audio"`.
  - `nav-dropped-on-leaving`: after `open(.scene "s3")`, `tabChanged(to: .media)` → `returnPoint == nil`; `tabChanged(to: .scenes)` or `(to: .studio)` keeps it.
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-menus): edit navigator with one return point (Windows Back rules)`.

### Task 5: Wire the navigator into the console; Back button

**Files:**
- Create: `M/EditNavigationHost.swift` (`extension AppModel: EditNavigationHost`, `BackButton`)
- Modify: `M/AppModel.swift` (`selectedTab` didSet `:585`: call `editNavigator.tabChanged(to:)`; add `@Published var audioSurface = "SHOW"` and `@Published var audioPopoutSurface = "SHOW"`), `M/AudioConsole.swift` (`AudioPane` `:22`: read and write the model's value for its window instead of `@State surface`; `COREVIDEO_SHELL_AUDIO_SURFACE` still seeds it in the harness), `M/ShellApp.swift` (`HeaderBar` `:469`: `BackButton` before the brand badge)
- Test: `M/ShellTestsMenuScene.swift`

**Route:** implementer sonnet — a thin adapter over existing model calls; reviewer opus — it cues Preview and moves the console, and must send no Take.

**Interfaces:**
- Consumes: `EditNavigator` (Task 4); `sourcesWorkspace.inspect(_:)` (`M/SourcesWorkspace.swift:160`), `selectAudioStrip` (`M/AppModel.swift:5043`), `selectPreviewScene` (`:4087`), `studioCommandStatus` (`:3854`), `MainWindowTracker.bringForward()` (`M/ShellApp.swift:326`) and `openMain`.
- Produces: `AppModel.editNavigator: EditNavigator`; `func openEdit(_ link: EditLink, window: String)` (`fromPopout = window != "main"`); `func goBack()`; test seams `mixerPopoutOpenForTesting: (() -> Bool)?`, `bringMixerForwardForTesting: (() -> Void)?`.
- Host mapping: `slotHolding(id)` = the slot whose `sourceKey == id` (never an unassigned slot). `audioChannel(id)` = `id` when `strips` has that id. `revealSource(slot:)` = `sourcesWorkspace.inspect(slot)` and, when the row would be hidden by the filter, `query = ""` and `category = "All sources"` (`M/SourcesWorkspace.swift:155-156`). `revealAudio` = `selectAudioStrip`. `mixerPopoutOpen` = a visible window whose identifier is `PopoutWindow.audioMixer` **(unverified: confirm how SwiftUI names that `NSWindow`; if it cannot be found reliably, track open/close from the pop-out root's `onAppear` / `onDisappear`)**. `setStatus` writes `studioCommandStatus`.
- `BackButton`: shown only while `canGoBack`, title `backLabel`, chevron glyph, accessibility label = `backLabel`, calls `goBack()`.

- [ ] **Step 1: Failing tests**

```swift
("menu-scene/nav-model-source-reveal", testNavModelSourceReveal),
("menu-scene/nav-sends-no-take", testNavSendsNoTake),
```
  - `nav-model-source-reveal`: `sceneEditModel()`; `assignSlot(3, kind: "zoom", sourceId: "101", name: "Dana")`; set `sourcesWorkspace.query = "zzz"`; `openEdit(EditLink(kind: .source, id: "zoom:101"), window: "main")` → `selectedTab == .sources`, `sourcesWorkspace.selectedSlotId == 3`, `sourcesWorkspace.columns.inspectorOpen`, `sourcesWorkspace.query == ""`, `editNavigator.backLabel == "Back to Studio"`. `goBack()` → `selectedTab == .studio`. `openEdit(.source "zoom:999")` → `studioCommandStatus == "No Show Input holds 'zoom:999'."` and the tab does not move. Selecting a tab by hand (`selectedTab = .media`) after a jump clears `editNavigator.returnPoint`.
  - `nav-sends-no-take`: `takeModel(core)`; `openEdit(.scene "s3", window: "main")`, `spin` 0.3 s, `goBack()`, `spin` 0.3 s. Across every command in `core.bodies`: no command of the Take transition type and no scene-graph load whose scene id differs from `"s2"` (Program never changes); `model.programSceneId == "s2"` throughout; `previewSceneId` is `"s3"` after the jump and `"s1"` after Back.
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite** (the audio surface cases in `M/ShellTestsAudio*.swift` must still pass; if one reads `AudioPane.initialSurface`, keep that function). Lint. `COREVIDEO_SHELL_TAB_SNAPSHOT` of the header with Back showing.
- [ ] **Step 5: Commit** `feat(mac-menus): Edit… lands on the right tab; Back button in the header`.

### Task 6: Scene menu builder

**Files:**
- Create: `M/SceneMenu.swift`
- Test: `M/ShellTestsMenuScene.swift`

**Route:** implementer sonnet — a port of `W/Views/SceneMenuBuilder.cs` with exact strings; reviewer sonnet — pure.

**Interfaces:**
- Produces:
  - `struct SceneMenuContext: Equatable { let sceneId: String; let name: String; let onProgram: Bool; let onPreview: Bool; let removalRefusal: String? }`
  - `enum SceneMenu { static func items(_ c: SceneMenuContext) -> [MenuItemModel]; static func context(_ model: AppModel, sceneId: String) -> SceneMenuContext; static let onProgramEditReason = "On Program. Cue another scene to edit this one." }` with `removalRefusal = model.sceneRemovalRefusal(sceneId)` (`M/AppModel.swift:3885`).
- Order and words: `Cue to Preview` (dimmed "Already on Preview" when on Preview), `Take` (`.sceneTake`, dimmed "Already on Program"), `Edit scene…` (`.edit(scene link)`; **dimmed with `onProgramEditReason` when on Program**, the Mac difference), `Rename`, `Duplicate`, separator, `Remove…` (`confirm = true`; dimmed with the model's refusal).

- [ ] **Step 1: Failing test**

```swift
("menu-scene/builder-states", testSceneMenuStates),

@MainActor private static func testSceneMenuStates() {
    let model = sceneEditModel()                                   // Program s2 "Panel", Preview s1 "Intro", idle s3
    func shown(_ id: String) -> [String] { SceneMenu.items(SceneMenu.context(model, sceneId: id)).map(\.shownTitle) }
    expectEqual(shown("s3"), ["Cue to Preview", "Take", "Edit scene…", "Rename", "Duplicate", "", "Remove…"], "idle scene")
    expectEqual(shown("s1"), ["Cue to Preview — Already on Preview", "Take", "Edit scene…", "Rename", "Duplicate", "", "Remove…"], "Preview scene")
    expectEqual(shown("s2"), ["Cue to Preview", "Take — Already on Program",
        "Edit scene… — On Program. Cue another scene to edit this one.", "Rename", "Duplicate", "",
        "Remove… — The on-air scene cannot be removed"], "Program scene: the model's real refusal")
    let idle = SceneMenu.items(SceneMenu.context(model, sceneId: "s3"))
    expectEqual(idle.map(\.action), [.sceneCue("s3"), .sceneTake("s3"), .edit(EditLink(kind: .scene, id: "s3")),
        .sceneRename("s3"), .sceneDuplicate("s3"), nil, .sceneRemove("s3")], "actions")
    expect(idle.last?.confirm == true && idle.dropLast().allSatisfy { !$0.confirm }, "only Remove… confirms")
    model.scenes = [model.scenes[1]]                               // one scene left, and it is on Program
    expect(shown("s2").last == "Remove… — The on-air scene cannot be removed", "on-air wins over last-scene")
    for id in ["s1", "s2", "s3"] { expectEqual(MenuSafety.violations(SceneMenu.items(SceneMenu.context(sceneEditModel(), sceneId: id))), [], "safety") }
}
```

- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-menus): scene menu builder (Windows items, dimmed with reasons)`.

### Task 7: Scene actions, dispatcher, rail and Scenes tab

**Files:**
- Create: `M/MenuDispatch.swift` (`extension AppModel`)
- Modify: `M/ShellApp.swift` (`SceneRow` `:1265`: replace the two-button `.contextMenu` with `MenuItemsView` over `SceneMenu.items`, add `.confirmAnchor("scene:<id>")`; `SceneRail` `:1039`: the rename sheet opens from `model.sceneRenameRequest`), `M/SceneCanvas.swift` (`ScenesPane` `:52`: Delete goes through `performMenu` with the scene's `Remove…` item, so it confirms too)
- Test: `M/ShellTestsMenuScene.swift`

**Route:** implementer sonnet — wiring listed actions to existing calls; reviewer opus — `sceneTake` puts a scene on Program and `sceneRemove` deletes one.

**Interfaces:**
- Consumes: `selectPreviewScene` (`M/AppModel.swift:4087`), `canTake` (`:4138`), `take()` (`:4160`), `duplicateScene` (`:3910`), `deleteScene` (`:3960`), `SceneRenameSheet` (`M/StudioSceneEditing.swift:312`), `openEdit` (Task 5), `requestConfirm` (Task 3).
- Produces:
  - `AppModel.performMenu(_ item: MenuItemModel, window: String = "main", anchor: String? = nil)`: a dimmed item or one without an action does nothing; `item.confirm` → `requestConfirm(PendingConfirm(anchor: anchor ?? MenuConfirmCopy.anchor(for: action), window:, sentence: MenuConfirmCopy.sentence(for: action, model: self), action:))`; else `dispatchMenu(action, window:)`.
  - `AppModel.dispatchMenu(_ action: MenuAction, window: String)`: the one switch over `MenuAction`. This task implements `.edit`, `.back`, and the five scene cases; every other case is added by the lane that owns it (until then it sets `studioCommandStatus` to nothing and returns; no case is silently dropped once its lane lands, and Task 16 asserts that).
  - `@Published var sceneRenameRequest: String?`.
  - `enum MenuConfirmCopy { static func sentence(for: MenuAction, model: AppModel) -> String; static func anchor(for: MenuAction) -> String }`: scene → `"Remove the scene <name>?"`, anchor `"scene:<id>"`.
  - `func takeScene(_ sceneId: String) async -> String?` returning the status it set, a port of `W/Services/SceneMenuActions.cs:40-48`: cue; if Preview is not that scene → "That scene could not be queued on Preview, so nothing was taken."; if `!canTake` → "Take is not available right now."; `await take()`; on `.failed(text)` → `text`, or "Take was not confirmed by the media core." when empty. Statuses go to `studioCommandStatus`.
- `.sceneRemove` calls `deleteScene` and, when it returns a refusal, writes it to `studioCommandStatus` (the refusal is re-checked at confirm time, not trusted from when the menu opened).

- [ ] **Step 1: Failing tests**

```swift
("menu-scene/actions-match-buttons", testSceneActionsMatchButtons),
("menu-scene/take-cues-then-takes-once", testSceneTakeCuesThenTakes),
("menu-scene/take-failure-lines", testSceneTakeFailureLines),
("menu-scene/confirm-rechecks-at-confirm", testSceneRemoveRechecks),
```
  - `actions-match-buttons`: on `sceneEditModel()`: `performMenu(.on("Cue to Preview", .sceneCue("s3")))` → `previewSceneId == "s3"`, Program unchanged. `performMenu` of the Duplicate item for "s1" → 4 scenes, the new one named `"Intro copy"` and on Preview (same as `duplicateScene`). `performMenu` of Rename → `sceneRenameRequest == "s1"`, no scene changed. `performMenu` of a dimmed item (`Take — Already on Program` for "s2") → nothing changes and `sceneSyncRequestCount` is unchanged.
  - `take-cues-then-takes-once`: `takeModel(core)`; `performMenu(.on("Take", .sceneTake("s3")))`; `spin(until: { model.programSceneId == "s3" }, limit: 3)`; exactly one request body carries the Take transition command (compare with `core.types()` of a plain `runTake`, which leads with it, `M/ShellTests.swift:3016`); Program is "s3", Preview is "s2".
  - `take-failure-lines`: with `core.failure = "boom"`: `await takeScene("s3")` returns the same text `take()` reports and Program is still "s2". With a model whose `canTake` is false because a Take is in flight (`core.hold = true`, start one Take, then `takeScene("s3")`): `"Take is not available right now."`. With an unknown id: `"That scene could not be queued on Preview, so nothing was taken."` **(unverified: `selectPreviewScene` sets any id it is given, `M/AppModel.swift:4090`; guard with `scenes.contains` in `takeScene` so an unknown id never reaches Preview, and assert Preview is unchanged.)**
  - `confirm-rechecks-at-confirm`: `takeModel(core)`; `performMenu` of the `Remove…` item for "s3" → `pendingConfirm?.sentence == "Remove the scene Closing?"`, 3 scenes still. Then make "s3" Program (`performMenu` Take on "s3", wait). `confirmPending()` → 3 scenes still, `studioCommandStatus == "The on-air scene cannot be removed"`. Control leg: on a fresh model, request then confirm removes "s3" and `sceneEditMessage == "Closing removed"`.
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; self-check; lint.** Existing rail cases that relied on Remove being hidden (`railCanRemoveScene`, `M/StudioSceneEditing.swift:191`) must be updated to "dimmed with the reason"; list each changed case in the PR.
- [ ] **Step 5: Lane gates** (ContractParity stub, `generate.mjs --check`, `stamp-version.mjs --check`). **Step 6: Commit** `feat(mac-menus): scene right-click menu with Take, Edit…, and confirmed Remove`.

---

## Lane 2: source rows and multiview tiles

### Task 8: Source and tile menu builders

**Files:**
- Create: `M/SourceMenu.swift`
- Create: `M/ShellTestsMenuSource.swift` (`menuSourceCases`); Modify: `M/ShellTests.swift` (append `+ menuSourceCases`)

**Route:** implementer sonnet — a port of `W/Views/SourceMenuBuilder.cs` and `MultiviewTileMenuBuilder.cs` with exact strings and states; reviewer sonnet — pure.

**Interfaces:**
- Produces:
  - `struct SourceMenuContext: Equatable { var sourceId: String?; var name: String; var slot: Int?; var assigned: Bool; var isoAvailable: Bool; var isoOn: Bool; var audioChannel: String?; var sceneId: String?; var layerIndex: Int?; var sceneOnProgram = false; var noSourceReason: String? }`
  - `enum SourceMenu { static func items(_ c: SourceMenuContext) -> [MenuItemModel]; static func tileItems(_ c: SourceMenuContext) -> [MenuItemModel]; static func context(_ model: AppModel, slot: ShowInputSlot, sceneId: String? = nil, layerIndex: Int? = nil) -> SourceMenuContext; static func context(_ model: AppModel, tile: MultiviewTile) -> SourceMenuContext }` and the reason constants with the Windows words.
- Context from a slot: `sourceId = slot.sourceKey` (nil when unassigned); `assigned = slot.kind != "unassigned"`; `isoOn = isoSelectedSourceIds.contains(sourceKey)` (what `toggleSlotIso` flips, `M/AppModel.swift:2689`); `isoAvailable = slot.kind == "zoom" || slot.kind == "capture"` **(unverified for media slots: check `M/RecordingIsoSelection.swift` eligibility and match it)**; `audioChannel` = the strip id for the source when `strips` has it: a Zoom slot's `sourceId` (bare participant id), `"capture:<id>"` for capture (`M/AppModel.swift:141`), `"media"` for a media slot; else nil. From a tile: `slotForSourceId(tile.id)` (`:4036`) then the slot context; a tile no slot holds gives `sourceId = tile.id`, `slot = nil`.
- `items` order: `Edit source…`, `Send to Preview`, `Rename`, `Grade…`, `Audio…`, `ISO record` (ticked when on), then, only with a `sceneId`, separator and `Remove from scene…` (`confirm = true`). `tileItems` order: `Send to Preview (one-up)`, `Edit source…`, `Audio…`, separator, `Rename`, `Grade…`, `ISO record`.
- Dimming: no `sourceId` → Edit source… and Send to Preview dimmed with `noSourceReason ?? "No source assigned"`. No slot → Send to Preview, Rename, Grade…, ISO record dimmed "Not on a Show Input" (Mac: the one-up cue needs a slot, `previewMultiviewSlot` `:4042`). Slot but unassigned → Rename and Grade… "Assign a source first". No channel → Audio… "Audio for this source isn't on the mixer yet". `!isoAvailable` → "This source has no ISO" (checked before the slot rule, as Windows). `sceneOnProgram` → Remove from scene… "On air: the scene is on Program".

- [ ] **Step 1: Failing test**

```swift
("menu-source/states", testSourceMenuStates),
("menu-source/tile-order", testTileMenuOrder),

@MainActor private static func testSourceMenuStates() {
    let model = sceneEditModel()
    model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
    model.assignSlot(2, kind: "capture", sourceId: "cam-a", name: "Camera A")
    model.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
    func shown(_ c: SourceMenuContext) -> [String] { SourceMenu.items(c).map(\.shownTitle) }
    let dana = SourceMenu.context(model, slot: model.slots[0])
    expectEqual(dana.sourceId, "zoom:101", "canonical id, never input-N"); expectEqual(dana.audioChannel, "101", "its strip")
    expectEqual(shown(dana), ["Edit source…", "Send to Preview", "Rename", "Grade…", "Audio…", "ISO record"], "assigned Zoom guest")
    expectEqual(SourceMenu.items(dana).map(\.action), [.edit(EditLink(kind: .source, id: "zoom:101")), .sourcePreview(slot: 1),
        .sourceRename(slot: 1), .sourceGrade(slot: 1), .edit(EditLink(kind: .audio, id: "101")), .sourceIso(slot: 1)], "actions")
    let camera = SourceMenu.context(model, slot: model.slots[1])
    expectEqual(shown(camera)[4], "Audio… — Audio for this source isn't on the mixer yet", "no strip yet")
    let empty = SourceMenu.context(model, slot: model.slots[2])
    expectEqual(shown(empty), ["Edit source… — No source assigned", "Send to Preview — No source assigned",
        "Rename — Assign a source first", "Grade… — Assign a source first",
        "Audio… — Audio for this source isn't on the mixer yet", "ISO record — This source has no ISO"], "unassigned input 3")
    model.toggleSlotIso(1)
    expect(SourceMenu.items(SourceMenu.context(model, slot: model.slots[0])).last?.checked == true, "ISO tick follows the selection")
    let inScene = SourceMenu.context(model, slot: model.slots[0], sceneId: "s1", layerIndex: 0)
    expectEqual(Array(shown(inScene).suffix(2)), ["", "Remove from scene…"], "scene items")
    expect(SourceMenu.items(inScene).last?.confirm == true, "Remove from scene… confirms")
    var onAir = inScene; onAir.sceneOnProgram = true
    expectEqual(shown(onAir).last, "Remove from scene… — On air: the scene is on Program", "Windows refusal")
    var rule = SourceMenuContext(sourceId: nil, name: "Active speaker", slot: nil, assigned: false, isoAvailable: false, isoOn: false,
                                 audioChannel: nil, noSourceReason: "Follows a role or live rule")
    expectEqual(Array(shown(rule).prefix(2)), ["Edit source… — Follows a role or live rule", "Send to Preview — Follows a role or live rule"], "rule layer")
    rule.sourceId = "zoom:777"; rule.noSourceReason = nil
    expectEqual(shown(rule)[1], "Send to Preview — Not on a Show Input", "a source no slot holds")
}

@MainActor private static func testTileMenuOrder() {
    let model = sceneEditModel(); model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
    let tile = MultiviewTile(id: "zoom:101", label: "Dana", role: "source", tally: "none", activeSpeaker: false, x: 0, y: 0.5, w: 0.25, h: 0.25)
    let items = SourceMenu.tileItems(SourceMenu.context(model, tile: tile))
    expectEqual(items.map(\.title), ["Send to Preview (one-up)", "Edit source…", "Audio…", "", "Rename", "Grade…", "ISO record"], "tile order")
    expectEqual(items.first?.action, .sourcePreview(slot: 1), "same action as a click on the tile")
    expectEqual(MenuSafety.violations(items), [], "safety")
}
```

- [ ] **Step 2: Run red** (filter `menu-source`). **Step 3: Implement. Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-menus): source row and multiview tile menu builders`.

### Task 9: Source actions; attach to the Sources table and the tiles

**Files:**
- Modify: `M/MenuDispatch.swift` (the five source cases; `MenuConfirmCopy` for `sourceRemoveFromScene`), `M/SourceMenu.swift` (`SourceRenameBubble`), `M/SourcesTable.swift` (row, beside the tap at `:269`: `.contextMenu` with `SourceMenu.items`), `M/ShellApp.swift` (`MultiviewerCanvas` tile loop `:850`, source tiles only: `.contextMenu` with `SourceMenu.tileItems`; pass `window:` as `"main"` or `PopoutWindow.multiview` from `isPopout`)
- Test: `M/ShellTestsMenuSource.swift`

**Route:** implementer sonnet — bindings to existing calls from a precise list; reviewer opus — Send to Preview and ISO change live state and a wrong binding acts on the wrong guest.

**Interfaces:**
- Consumes: `previewMultiviewSlot` (`M/AppModel.swift:4042`), `toggleSlotIso` (`:2689`), `setSlotName` (`M/SourceInspector.swift:80`), `openGradeWorkspace(slotId:openWindow:)` (`M/GradeEntryPoints.swift:30`), `removeLayer` (`M/AppModel.swift:3811`), `ensureLayers` (`:3775`).
- Produces:
  - `AppModel.openSourceGradeWindow: ((String) -> Void)?` (set once from a view that has `openWindow`, as `MainWindowTracker.openMain` is, `M/ShellApp.swift:357`); `.sourceGrade(slot)` calls `openGradeWorkspace(slotId:)` with it and takes **no** return point.
  - `@Published var sourceRenameRequest: Int?` and `SourceRenameBubble` (in-window, same host as the confirm; a text field, Return applies `setSlotName`, Esc cancels).
  - `func removeSourceFromScene(sceneId: String, layerIndex: Int) -> String?`: refuses "On air: the scene is on Program" when `sceneId == programSceneId`; otherwise `ensureLayers(for:)`, then removes the layer **at that index by its id** and syncs. Nothing is put in its place. Confirm sentence: `"Remove <source> from <scene>?"`, anchor `"layer:<sceneId>:<index>"`.

- [ ] **Step 1: Failing tests**
  - `menu-source/actions-match-buttons`: model as Task 8. `.sourcePreview(slot: 1)` → `previewSceneId` is a one-up scene (`AppModel.isSoloScene`) and its route binds participant "101" (same as `previewMultiviewSlot(1)`). `.sourceIso(slot: 1)` twice → `isoSelectedSourceIds` contains then lacks `"zoom:101"`. `.sourceRename(slot: 1)` → `sourceRenameRequest == 1`; then `setSlotName(slotId: 1, "Host")` → `slots[0].name == "Host"`. `.sourceGrade(slot: 1)` → the injected `openSourceGradeWindow` was called once and `editNavigator.returnPoint == nil`. `.sourcePreview(slot: 3)` (unassigned) → Preview unchanged.
  - `menu-source/remove-from-scene`: `sceneEditModel()` (s1 has one layer bound to slot 2, on Preview); add a second layer with `addLayer(to: "s1")`. `performMenu` of the `Remove from scene…` item for layer 0 → `pendingConfirm?.sentence` starts `"Remove "` and ends `" from Intro?"`, 2 layers still. `confirmPending()` → 1 layer, and it is the one that was at index 1. For "s2" (on Program): `removeSourceFromScene(sceneId: "s2", layerIndex: 0)` returns `"On air: the scene is on Program"` and `scenes[1].layers` is unchanged. For a preset scene ("s3", no layers, `pip` has 2 cells): removing index 1 leaves exactly 1 layer with the first cell's rect.
  - `menu-source/sends-nothing-new`: on `takeModel(core)`, run Send to Preview from the menu and from `previewMultiviewSlot(1)` on two fresh models; the two command-type lists in `core.bodies` are equal.
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; self-check; lint.** `COREVIDEO_SHELL_TAB_SNAPSHOT` of Sources. Check by reading that the tile's tap and drag gestures (`M/ShellApp.swift:860-880`) are untouched.
- [ ] **Step 5: Lane gates. Step 6: Commit** `feat(mac-menus): right-click a source row or a multiview tile`.

---

## Lane 3: audio strips

### Task 10: Audio strip menu builder

**Files:**
- Create: `M/AudioStripMenu.swift`
- Create: `M/ShellTestsMenuAudio.swift` (`menuAudioCases`); Modify: `M/ShellTests.swift` (append `+ menuAudioCases`)

**Route:** implementer sonnet — a port of `W/Views/AudioStripMenuBuilder.cs` with exact strings; reviewer sonnet — pure.

**Interfaces:**
- Produces: `struct AudioStripMenuContext: Equatable { let channelId: String; let muted: Bool; let solo: Bool; let buses: [(id: String, label: String, routed: Bool)]; let lipSyncReason: String? }` (hand-written `==`), `enum AudioStripMenu { static func items(_ c: AudioStripMenuContext) -> [MenuItemModel]; static func context(_ model: AppModel, stripId: String) -> AudioStripMenuContext? }`.
- Context: `muted = strip.muted`, `solo = strip.solo` (never `sourceMuted`); `buses` = `model.buses` in order (`M/AppModel.swift:4942`, ids from `M/AudioBuses.swift:26`), `routed = sendGain(source:bus:) != nil`; `lipSyncReason` = nil when this strip is a Zoom guest the controller could adjust once selected, else the controller's explanation sentence (`M/GuestAvSync.swift:73,85`) **(unverified: `canAdjust` reads the selected strip; compute the reason for `stripId` without changing the selection, by the same three conditions)**. Nil context for an id with no strip.
- Order: `Edit processing…` (`.edit(audio link)`), `Mute (Program audio)` (ticked), `Solo (Program audio)` (ticked), `Lip Sync…` (Mac item, C16a hook; dimmed with `lipSyncReason`), `Route` submenu: one item per bus, ticked when routed, action `.audioRoute(channel:, bus:, on: !routed)`, title `"<label> (Program audio)"` for `master`, `pgm-l`, `pgm-r`, else the label; no buses → dimmed "No buses".

- [ ] **Step 1: Failing test**

```swift
("menu-audio/states", testAudioMenuStates),

@MainActor private static func testAudioMenuStates() {
    let model = sceneEditModel()
    var strip = AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")
    strip.sourceMuted = true                                       // muted in Zoom: display only (#481)
    model.strips = [strip]
    model.selectOrRouteSend(source: "101", bus: "master")
    guard let c = AudioStripMenu.context(model, stripId: "101") else { return expect(false, "context") }
    let items = AudioStripMenu.items(c)
    expectEqual(items.map(\.title), ["Edit processing…", "Mute (Program audio)", "Solo (Program audio)", "Lip Sync…", "Route"], "order")
    expect(!items[1].checked, "a Zoom-side mute never ticks the A1's Mute")
    expectEqual(items[0].action, .edit(EditLink(kind: .audio, id: "101")), "edit link")
    let route = items[4].children ?? []
    expectEqual(Array(route.prefix(3).map(\.title)), ["MASTER (Program audio)", "PGM L (Program audio)", "PGM R (Program audio)"], "Program buses say so")
    expectEqual(route.first { $0.title == "AUX 1" }?.action, .audioRoute(channel: "101", bus: "aux-1", on: true), "unrouted bus routes")
    expect(route[0].checked && route[0].action == .audioRoute(channel: "101", bus: "master", on: false), "routed bus is ticked and un-routes")
    expect(!items[3].enabled && items[3].reason == "Join a Zoom meeting before adjusting a source.", "lip sync explains itself")
    expectEqual(MenuSafety.violations(items), [], "safety")
    expect(AudioStripMenu.context(model, stripId: "nope") == nil, "no strip, no menu")
    model.editStrip("101") { $0.muted = true }
    expect(AudioStripMenu.items(AudioStripMenu.context(model, stripId: "101")!)[1].checked, "the A1's mute ticks it")
}
```

- [ ] **Step 2: Run red** (filter `menu-audio`). **Step 3: Implement. Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-menus): audio strip menu builder`.

### Task 11: Audio actions; attach to chips and strips

**Files:**
- Modify: `M/MenuDispatch.swift` (the four audio cases), `M/AudioConsole.swift` (channel chip `:141` and strip `:255`: `.contextMenu` with `AudioStripMenu.items`; `window:` from `isPopout`)
- Test: `M/ShellTestsMenuAudio.swift`

**Route:** implementer sonnet — four bindings to the calls the buttons already make; reviewer opus — Mute, Solo and Program-bus routing change Program audio.

**Interfaces:**
- Consumes: `editStrip` (`M/AppModel.swift:6309`; the buttons at `M/AudioConsole.swift:196,205` toggle `muted` / `solo` through it), `selectOrRouteSend` (`:5229`), `removeSend` (`:5250`), `selectAudioStrip` (`:5043`), `guestLipSyncPopoverOpen` (`:6889`), `openEdit` (Task 5).
- Produces: `.audioMute(id)` = `editStrip(id) { $0.muted.toggle() }`; `.audioSolo(id)` likewise for `solo`; `.audioRoute(channel, bus, on)` = `selectOrRouteSend` when `on` and not already routed, `removeSend` when off (an already-routed "on" does nothing, so a stale menu cannot double-act); `.audioLipSync(id)` = `selectAudioStrip(id)` then `guestLipSyncPopoverOpen = true`.

- [ ] **Step 1: Failing tests**
  - `menu-audio/actions-match-buttons`: model as Task 10. `.audioMute("101")` once → `strips[0].muted == true`, `sourceMuted` unchanged; again → false. `.audioSolo` likewise. `.audioRoute(channel: "101", bus: "aux-1", on: true)` → `sendGain(source: "101", bus: "aux-1") == 0`; the same action again changes nothing; `on: false` → nil. Routing to `"iso-1"` when another source holds it moves it (the existing exclusive rule in `selectOrRouteSend`). `.audioMute("gone")` changes nothing.
  - `menu-audio/edit-processing-popout-rule`: with `mixerPopoutOpenForTesting = { true }` and a recording `bringMixerForwardForTesting`: `performMenu` of `Edit processing…` → `selectedAudioStripId == "101"`, the mixer was brought forward once, `selectedTab` unchanged, no return point. With `{ false }` → `selectedTab == .audio`, `audioSurface == "SHOW"`, `editNavigator.backLabel == "Back to Studio"`.
  - `menu-audio/lip-sync-hook`: `.audioLipSync("101")` → `selectedAudioStripId == "101"`; `guestLipSyncPopoverOpen` is true only when the controller can adjust (the model already closes it otherwise, `M/AppModel.swift:6910`).
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; self-check; lint.** `COREVIDEO_SHELL_TAB_SNAPSHOT` of Audio > SHOW.
- [ ] **Step 5: Lane gates. Step 6: Commit** `feat(mac-menus): right-click an audio strip or channel chip`.

---

## Lane 4: menu bar

### Task 12: Menu bar model and the key gate

**Files:**
- Create: `M/MenuBarModel.swift`
- Create: `M/ShellTestsMenuBar.swift` (`menuBarCases`); Modify: `M/ShellTests.swift` (append `+ menuBarCases`)

**Route:** implementer sonnet — pure tables and one pure decision; reviewer opus — the gate decides whether a key stroke Takes.

**Interfaces:**
- Produces:
  - `enum MenuBarModel { static func view(_ model: AppModel) -> [MenuItemModel]; static func transport(_ model: AppModel) -> [MenuItemModel]; static func scene(_ model: AppModel) -> [MenuItemModel]; static func window() -> [MenuItemModel]; static let tabNumbers: [(tab: StudioTab, digit: Int)] }`
  - `enum MenuInvocation { case pointer, keyEquivalent }` and `enum MenuKeyGate { static func allows(_ action: MenuAction, invocation: MenuInvocation, tab: StudioTab, consoleIsKeyWindow: Bool, textEntryFocus: Bool, quitPromptVisible: Bool) -> Bool }`
- View: one item per tab in `StudioTab.navigation` order (`M/AppModel.swift:34`) titled `navLabel`, ticked for the current tab, shortcut from `tabNumbers` (Studio 1, Zoom 2, Sources 3, Scenes 4, Routing 5, Graphics 6, Audio 7, Comms 8, Media 9; Health and Settings none; the Comms item is absent while its gate is off); separator; `Back` (Cmd+[, dimmed "Nothing to go back to." without a return point); separator; `Multiview layout` submenu (`P/P top`→`pgmPvwTop`, `P/P large`→`pgmPvwLarge`, `P/P side`→`pgmPvwSide`, `Grid`→`grid`, ticked on `multiviewLayoutMode`, `M/AppModel.swift:1371`). Full screen is SwiftUI's own item.
- Transport: `Take` (Cmd+Return; dimmed "Take unavailable" when `!canTake`), `Fade to black` (Cmd+Shift+B; ticked on `programBlackout` `:4276`), separator, `Start Recording` / `Stop Recording` (on `recordingDesired` `:504`), `Start Stream` / `Stop Stream` (on `streamingDesired` `:695`).
- Scene: `SceneMenu.items` for the scene on Preview when it is a rail scene (`railScenes` `:4014`); otherwise one dimmed item "Select a scene first." (The Mac's selected scene is the Preview scene; there is no separate selection.)
- Window: `Multiviewer`, `Program / Preview`, `Audio Mixer`, `Program Look` → `.openWindow(PopoutWindow.<id>)` (`M/ShellApp.swift:216`). **(unverified: SwiftUI may already list single-instance `Window` scenes in the Window menu; if it does, do not add duplicates and delete `window()`.)**
- Gate: `.pointer` → always true. `.keyEquivalent` for `.take` and `.fadeToBlack` → true only when `tab == .studio && consoleIsKeyWindow && !textEntryFocus && !quitPromptVisible` (today's rule, `M/TransportKeys.swift:44,111`, `M/AppModel.swift:4397`). `.keyEquivalent` for every other action → `!quitPromptVisible`.

- [ ] **Step 1: Failing tests**

```swift
("menu-bar/view-tabs-and-numbers", testMenuBarView),
("menu-bar/transport-states", testMenuBarTransport),
("menu-bar/scene-follows-preview", testMenuBarScene),
("menu-bar/key-gate", testMenuKeyGate),
("menu-bar/safety", testMenuBarSafety),
```
  - `view-tabs-and-numbers`: titles of the tab items equal `StudioTab.navigation.map(\.navLabel)`; shortcuts: Studio "1" … Audio "7", Media "9", Health and Settings nil, all with `command: true, shift: false`; no two items in the whole menu bar share a shortcut; the current tab is the only ticked tab; `Back` is `"Back — Nothing to go back to."` until a jump, then enabled with shortcut `"["`; exactly one layout item is ticked and it is `P/P top` on a fresh model.
  - `transport-states`: on `sceneEditModel()` (Preview ≠ Program): Take enabled with shortcut Return+Cmd; with `previewSceneId = programSceneId`: `"Take — Take unavailable"`. Fade to black shortcut `b`+Cmd+Shift. Titles `"Start Recording"`, `"Start Stream"`; after setting `recordingDesired = true`: `"Stop Recording"`.
  - `scene-follows-preview`: equals `SceneMenu.items(SceneMenu.context(model, sceneId: "s1"))`; with a one-up scene on Preview: one dimmed item `"Select a scene first."`.
  - `key-gate`: Take by key: Studio, console key, no text focus → true; text focus → false; Sources tab → false; a pop-out is key → false; quit prompt → false. Take by pointer in each of those → true. `.selectTab(.audio)` by key with text focus → true; under the quit prompt → false. `.fadeToBlack` follows Take in every row.
  - `safety`: `MenuSafety.violations` over `view + transport + scene + window` is empty.
- [ ] **Step 2: Run red** (filter `menu-bar`). **Step 3: Implement. Step 4: Run green; full suite.**
- [ ] **Step 5: Commit** `feat(mac-menus): menu bar model, tab numbers, Take key gate`.

### Task 13: Install the menu bar

**Files:**
- Create: `M/MenuBarCommands.swift` (`struct ConsoleCommands: Commands`)
- Modify: `M/ShellApp.swift` (`.commands` block `:113`: keep the New Window removal, add `ConsoleCommands(model: model)`), `M/MenuDispatch.swift` (cases `.take`, `.fadeToBlack`, `.selectTab`, `.multiviewLayout`, `.toggleRecording`, `.toggleStreaming`, `.openWindow`; `performMenuBar(_:)`)
- Test: `M/ShellTestsMenuBar.swift`

**Route:** implementer sonnet — a `Commands` struct over a tested model; reviewer opus — a double-fired or stolen key is an on-air Take error.

**Interfaces:**
- Consumes: `MenuBarModel`, `MenuKeyGate` (Task 12), `MenuItemsView` (Task 2), `TransportKeys.isTextEntry` (`M/TransportKeys.swift:66`), `MainWindowTracker.isMain` (`M/ShellApp.swift:316`), `configureMultiviewer(mode:)` (`M/AppModel.swift:1373`), `toggleProgramBlackout` (`:4356`), `toggleRecording` (`:6649`), `toggleStreaming` (`:4893`).
- Produces: `AppModel.performMenuBar(_ item: MenuItemModel, invocation: MenuInvocation? = nil)`: `invocation` defaults to `.keyEquivalent` when `NSApp.currentEvent?.type == .keyDown`, else `.pointer`; asks `MenuKeyGate.allows` with the live tab, key window and first responder; when refused does nothing; else `performMenu(item, window: "main")`. `AppModel.openWindowById: ((String) -> Void)?` set from a view with `openWindow`. Test seam `takeForTesting: (() -> Void)?` used by `.take`.
- Layout: View items go in `CommandGroup(before: .toolbar)` so they join SwiftUI's own View menu (a `CommandMenu("View")` would make a second one). `CommandMenu("Transport")`, `CommandMenu("Scene")`; Window items in `CommandGroup(before: .windowList)`. Shortcuts come from `MenuItemModel.shortcut` through `MenuItemsView`. Source and Audio menus are added by Task 16.
- `.take` = `if canTake { take }`; `.fadeToBlack` = `toggleProgramBlackout()`.

- [ ] **Step 1: Failing tests**
  - `menu-bar/take-fires-once`: `takeModel(core)` on Studio with `takeForTesting` counting. (a) The key monitor path: `handleTransportKey(Cmd+Return event, takeOverride:)` returns true (consumed), so the menu never sees that key: count 1. (b) The menu path for a key the monitor passed on: `performMenuBar(takeItem, invocation: .keyEquivalent)` with the tab set to `.sources` → count stays 1. (c) `performMenuBar(takeItem, invocation: .pointer)` on `.sources` → count 2. (d) On Studio, `performMenuBar(takeItem, invocation: .keyEquivalent)` → count 3 (covers a key that reached the menu because the monitor is not installed).
  - `menu-bar/space-is-never-a-shortcut`: no item anywhere in `MenuBarModel` has a shortcut whose key is a space or lacks `command`; and `TransportKeys.decide` for plain Space with `isTextEntryFocus: true` is `.ignore` (typing a space with the Transport menu installed Takes nothing).
  - `menu-bar/actions`: `.selectTab(.audio)` → `selectedTab == .audio`; `.multiviewLayout("grid")` → `multiviewLayoutMode == "grid"` and the layout command is sent as `configureMultiviewer` sends it (compare `core.bodies` with a direct call on a second model); `.back` after a jump returns; `.openWindow(PopoutWindow.audioMixer)` calls the injected opener with that id; a dimmed item does nothing.
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; self-check; lint.** Launch the built app once and read the menu bar: one View menu, no duplicate Window entries, shortcuts shown; record what was seen in the PR (this is the only check of the installed menus).
- [ ] **Step 5: Lane gates. Step 6: Commit** `feat(mac-menus): View, Transport, Scene and Window menus; Cmd+1-9 and Cmd+[`.

---

## Lane 5: Program / Preview menus and closing

### Task 14: Scene sources, hit test, monitor menu builder

**Files:**
- Create: `M/MonitorMenu.swift`
- Modify: `M/AppModel.swift` (`ensureLayers` `:3775`: extract its seeding into `static func seedLayers(sceneId: String, layout: String, inShow: [ShowInputSlot]) -> [SceneLayer]` and call it; no behaviour change)
- Create: `M/ShellTestsMenuMonitor.swift` (`menuMonitorCases`); Modify: `M/ShellTests.swift` (append `+ menuMonitorCases`)

**Route:** implementer opus — no existing Mac hit test, and the layer-to-source rule has to be right for preset, edited, one-up and Tiles scenes; reviewer sonnet — pure, with the cases listed.

**Interfaces:**
- Produces:
  - `enum SceneHitTest { static let canvasAspect = 16.0 / 9.0; static func contentPoint(nx: Double, ny: Double, viewAspect: Double) -> (x: Double, y: Double)?; static func uniqueIndex(rects: [(x: Double, y: Double, w: Double, h: Double)], x: Double, y: Double) -> Int? }` (ports of `W/Services/SceneHitTest.cs` `ContentPoint` and `UniqueRouteAt`: nil outside the picture, nil when two rects contain the point).
  - `struct SceneSourceEntry: Equatable { let layerIndex: Int; let x, y, w, h: Double; let context: SourceMenuContext }` and `enum SceneSources { static func entries(_ model: AppModel, sceneId: String) -> [SceneSourceEntry] }`.
  - `struct MonitorMenuContext { let isProgram: Bool; let sceneId: String; let sceneName: String; let blackout: Bool; let canTake: Bool; let editReason: String?; let layoutEditReason: String?; let layoutEditing: Bool; let hit: SourceMenuContext?; let sources: [SourceMenuContext]; let layoutMode: String }`, `enum MonitorMenu { static func items(_ c: MonitorMenuContext) -> [MenuItemModel]; static func context(_ model: AppModel, isProgram: Bool, point: (x: Double, y: Double)?, viewAspect: Double) -> MonitorMenuContext; static func layoutItems(mode: String) -> [MenuItemModel] }`.
- `SceneSources.entries`: a Tiles scene → none (`isTilesScene`). A one-up scene → one full-frame entry from `soloCueByScene[sceneId]` (`M/AppModel.swift:4007`), no `sceneId` in its context (not removable). Otherwise the scene's layers, or `seedLayers` when it has none (the same cells `buildRoutes` fills, `:3743-3751`); a layer with `mediaAssetId` is skipped; `layer.slotId` set → the slot's context with `sceneId`, `layerIndex`, `sceneOnProgram`; set but unassigned → that context (it dims itself "No source assigned"); nil → `SourceMenuContext(sourceId: nil, name: "Active speaker", …, noSourceReason: "Follows a role or live rule")`. **After #1302 merges**, the name for a nil `slotId` comes from the layer's target (the role's label, "Screen share", "Active speaker"); the rule and the reason do not change. If #1302 is on main when this task starts, do that now and add its case to the test.
- `MonitorMenu.items` order: `Take` (dimmed "Take unavailable"), `Fade to black` (ticked), `Edit current scene…` (dimmed with `editReason`), `Edit layout here` (Preview only; ticked while editing; dimmed with `layoutEditReason`), separator, the hit source as a submenu titled its name (only when there is a hit), `Sources in this scene` submenu of per-source submenus (dimmed "No sources" when empty), separator, `Multiview layout` submenu.
- `editReason`: the scene is on Program → `SceneMenu.onProgramEditReason`; a one-up scene → "Manual one-up has no layout to edit."; else nil. `layoutEditReason`: `sceneEditTargetId == nil` (`:3865`) → "No scene on Preview." (one-up → the one-up sentence); else nil.

- [ ] **Step 1: Failing tests**

```swift
("menu-monitor/hit-test-geometry", testHitGeometry),
("menu-monitor/scene-sources", testSceneSources),
("menu-monitor/rule-layers-have-no-source", testRuleLayers),
("menu-monitor/builder-states", testMonitorMenuStates),

private static func testHitGeometry() {
    let wide = SceneHitTest.contentPoint(nx: 0.5, ny: 0.5, viewAspect: 2.0)        // pillarboxed
    expect(abs((wide?.x ?? -1) - 0.5) < 1e-9 && abs((wide?.y ?? -1) - 0.5) < 1e-9, "centre maps to centre")
    expect(SceneHitTest.contentPoint(nx: 0.02, ny: 0.5, viewAspect: 2.0) == nil, "in the side bar: no picture")
    let edge = SceneHitTest.contentPoint(nx: (1 - (16.0 / 9.0) / 2.0) / 2, ny: 0, viewAspect: 2.0)
    expect(abs(edge?.x ?? -1) < 1e-9, "the picture's left edge is x 0")
    expect(SceneHitTest.contentPoint(nx: 0.5, ny: 0.02, viewAspect: 1.0) == nil, "letterboxed top bar")
    expect(SceneHitTest.contentPoint(nx: 0.5, ny: 0.5, viewAspect: 0) == nil, "bad aspect")
    let rects = [(x: 0.0, y: 0.0, w: 1.0, h: 1.0), (x: 0.7, y: 0.7, w: 0.28, h: 0.28)]
    expectEqual(SceneHitTest.uniqueIndex(rects: rects, x: 0.2, y: 0.2), 0, "only the full-frame layer")
    expectEqual(SceneHitTest.uniqueIndex(rects: rects, x: 0.8, y: 0.8), nil, "two layers under the pointer: no guess")
    expectEqual(SceneHitTest.uniqueIndex(rects: [rects[1]], x: 0.2, y: 0.2), nil, "empty space")
}
```
  - `scene-sources`: `sceneEditModel()` with `assignSlot(1, zoom "101" "Dana")` and `assignSlot(2, capture "cam-a" "Camera A")`. "s1" (one layer, slot 2): one entry, `context.sourceId == "capture:cam-a"`, `layerIndex 0`, rect `(0.1, 0.2, 0.5, 0.6)`, `sceneId "s1"`. "s2" (`two-up` preset, no layers, on Program): two entries in slot order (`"zoom:101"`, `"capture:cam-a"`) with `sceneOnProgram == true`, and `model.scenes[1].layers.isEmpty` afterwards (reading never seeds). After `previewMultiviewSlot(1)`: the one-up scene has one entry `"zoom:101"` with rect `(0, 0, 1, 1)` and `context.sceneId == nil`. A Tiles scene (`newTilesScene()`): none. A layer with a `mediaAssetId`: skipped.
  - `rule-layers-have-no-source`: "s3" (`pip`, two cells) with one in-show slot: entry 1 has `sourceId == nil`, name `"Active speaker"`, and its `SourceMenu.items` start `"Edit source… — Follows a role or live rule"`, `"Send to Preview — Follows a role or live rule"`; no item in it carries an action naming participant "101".
  - `builder-states`: Preview cell on `sceneEditModel()` with the slots above, pointer at the centre of layer 0's rect: titles `["Take", "Fade to black", "Edit current scene…", "Edit layout here", "", "Camera A", "Sources in this scene", "", "Multiview layout"]`; `Camera A`'s children equal `SourceMenu.items(entry.context)`. Program cell: no `Edit layout here`; `"Edit current scene… — On Program. Cue another scene to edit this one."`. No pointer (menu bar use) or a point in the bars: no hit item. Preview == Program: `"Take — Take unavailable"`. Tiles scene on Preview: `"Sources in this scene — No sources"`. `MenuSafety.violations` empty for each. `layoutItems(mode: "grid")` ticks only `Grid`.
- [ ] **Step 2: Run red** (filter `menu-monitor`). **Step 3: Implement. Step 4: Run green; full suite** (every scene and Take case must pass unchanged after the `seedLayers` extraction).
- [ ] **Step 5: Commit** `feat(mac-menus): Program / Preview menu builder with the source under the pointer`.

### Task 15: Pointer menu host; attach to the bus cells and the bus pop-out

**Files:**
- Modify: `M/ContextMenuRendering.swift` (add `PointerMenuHost`), `M/MenuDispatch.swift` (`.editLayoutHere`), `M/ShellApp.swift` (`MultiviewerCanvas` `:771`: the `pgm` / `pvw` tiles in the loop at `:850` get `PointerMenuHost`; the canvas background gets a `.contextMenu` with `MonitorMenu.layoutItems`; `BusMonitorPopout` `:240`: each bus pane gets `PointerMenuHost`)
- Test: `M/ShellTestsMenuMonitor.swift`

**Route:** implementer opus — AppKit `menu(for:)` inside SwiftUI without stealing the tiles' clicks and drags is the one part with no precise recipe; reviewer sonnet — the decision logic is pure and tested, the rest is checked by hand in Task 17.

**Interfaces:**
- Produces: `struct PointerMenuHost: NSViewRepresentable { let items: (_ point: (x: Double, y: Double), _ viewAspect: Double) -> [MenuItemModel]; let perform: (MenuItemModel) -> Void }`. Its view overrides `menu(for event:)`, converts the event location to a top-left-origin point normalised to its bounds, and returns `MenuRenderer.nsMenu`. `enum PointerMenuPolicy { static func claimsEvent(isRightMouseDown: Bool, isLeftMouseDown: Bool, controlHeld: Bool) -> Bool; static func normalised(x: Double, yFromBottom: Double, width: Double, height: Double) -> (x: Double, y: Double)? }`. `hitTest` returns the view only when `claimsEvent` is true for `NSApp.currentEvent`, so left clicks and drags pass through.
- `.editLayoutHere` = `toggleStudioLayoutEditing()` (`M/StudioSceneEditing.swift:123`).
- Items closure: `MonitorMenu.items(MonitorMenu.context(model, isProgram:, point:, viewAspect:))`; `perform` = `performMenu(item, window:)` with the window the view is in.

- [ ] **Step 1: Failing tests**
  - `menu-monitor/pointer-policy`: `claimsEvent`: right mouse down → true; left down with Control → true; plain left down → false; neither → false. `normalised(x: 50, yFromBottom: 75, width: 200, height: 100)` is `(0.25, 0.25)` (AppKit's origin is bottom-left); zero width or height → nil; a point outside the bounds → nil.
  - `menu-monitor/actions`: `.editLayoutHere` on `sceneEditModel()` → `studioLayoutEditing == true`; with Preview == Program → still false and `studioCommandStatus == AppModel.noPreviewSceneMessage`. `.take` and `.fadeToBlack` performed from a monitor item reach the same calls as Task 13 (count through `takeForTesting`). `performMenu` of a monitor `Remove from scene…` with `window: PopoutWindow.busMonitor` → `pendingConfirm?.window == PopoutWindow.busMonitor`.
- [ ] **Step 2: Run red. Step 3: Implement.**
- [ ] **Step 4: Run green; full suite; self-check; lint.** In the built app, by hand: a left click on a source tile still cues it and a drag still swaps (`M/ShellApp.swift:860-880`); right-click, two-finger click and Control-click each open the menu on the PGM and PVW cells. Record the result.
- [ ] **Step 5: Commit** `feat(mac-menus): right-click Program or Preview, in the multiview and the pop-out`.

### Task 16: Source and Audio menus in the menu bar; every-surface sweep

**Files:**
- Modify: `M/MenuBarModel.swift` (`source(_:)`, `audio(_:)`), `M/MenuBarCommands.swift` (two `CommandMenu`s)
- Test: `M/ShellTestsMenuMonitor.swift`

**Route:** implementer sonnet — two functions that reuse tested builders, plus one sweep test; reviewer opus — the sweep is the Program-safety proof for the whole feature.

**Interfaces:**
- Produces: `MenuBarModel.source(_ model: AppModel) -> [MenuItemModel]` = `SourceMenu.items` for `sourcesWorkspace.selectedSlotId` (`M/SourcesWorkspace.swift:154`), else one dimmed item "Select a source first."; `MenuBarModel.audio(_ model: AppModel)` = `AudioStripMenu.items` for `selectedAudioStripId` when that strip exists (`M/AppModel.swift:5021`; not the first-strip fallback, so the menu never acts on a strip the operator did not choose), else "Select an audio channel first."; `MenuBarModel.all(_ model: AppModel) -> [[MenuItemModel]]`.

- [ ] **Step 1: Failing tests**
  - `menu-monitor/menu-bar-source-audio`: nothing selected → the two dimmed sentences. With slot 1 selected and strip "101" selected → equal to the builders' output.
  - `menu-monitor/safety-every-surface`: build a model with two assigned slots, a strip, and scenes on Program, Preview and idle; collect the scene menu for every rail scene, the source menu for all 16 slots, the tile menu for every tile, the audio menu for every strip, the monitor menu for both buses with a hit, and `MenuBarModel.all`. `MenuSafety.violations` over all of them is `[]`; every item with `confirm == true` has action `.sceneRemove` or `.sourceRemoveFromScene` and nothing else; no two shortcuts collide.
  - `menu-monitor/every-action-is-dispatched`: for each distinct `MenuAction` case appearing in that collection, `dispatchMenu` has a real branch (drive each once on a `takeModel` and assert an observable effect or call seam; no case falls to the default).
- [ ] **Step 2: Run red. Step 3: Implement. Step 4: Run green; full suite; self-check; lint.**
- [ ] **Step 5: Lane gates. Step 6: Commit** `feat(mac-menus): Source and Audio menus; Program-safety sweep across every menu`.

### Task 17: Hands-on pass

**Files:** none (results go in the Lane 5 PR description).

**Route:** owner, or opus driving a written checklist at the Mac with a second display; results reviewed by the controller.

- [ ] Right-click, two-finger click and Control-click on: a rail scene, a Sources row, a source tile, the PGM cell, the PVW cell, an audio chip, an audio strip. Each opens the right menu.
- [ ] The same in the Multiviewer, Program / Preview and Audio Mixer pop-outs on the second display; Edit… from a pop-out brings the console forward.
- [ ] VoiceOver: VO-Shift-M on a rail scene, a Sources row and a strip opens the menu and reads a dimmed item with its reason. Record what it does on the PGM / PVW cells (not expected to work; the menu bar is the route).
- [ ] Remove… on a rail scene: the confirm appears on the row; **Space still Takes while it shows**; Return removes; Esc cancels.
- [ ] Cmd+Return on Studio Takes once; in the Sources name field it Takes nothing; Cmd+1…9 and Cmd+[ work; Cmd+8 does nothing with Comms hidden.
- [ ] With a menu open, press Space: macOS gives the key to the menu. Record what happens; this is a platform limit to tell the owner about, not something to work around.
- [ ] Edit processing… with the mixer pop-out open and closed; Back returns to Studio with the same Preview.

---

## Notes for the controller

- **Spec corrections found while verifying** (each is reflected above):
  1. "Edit scene…" cannot work for the scene on Program: the Mac Scenes tab edits the Preview scene only and never Program (`M/AppModel.swift:3860-3871`, #1196). The spec's example shows it enabled. Here it is dimmed with a reason and the navigator refuses it.
  2. There is no scene list on the Scenes tab (`M/SceneCanvas.swift:13`: a toolbar with Duplicate / Delete for the scene being edited). Scene menus go on the Studio rail only; the toolbar Delete now confirms.
  3. The Remove refusal text is "The on-air scene cannot be removed" / "The last scene cannot be removed" on the Mac (`M/AppModel.swift:3846-3847`), not Windows' "On air: the scene is on Program", which stays the reason for "Remove from scene…".
  4. A SwiftUI popover would break "Space still Takes": the Take key monitor only serves the console window (`M/TransportKeys.swift:111`). The confirm is an in-window bubble.
  5. Two renderers, not one: SwiftUI `.contextMenu` for rows, tiles and strips (VoiceOver, no click interception), AppKit `menu(for:)` only where the pointer position is needed. Reasons sit in the title; no tooltips.
  6. The audio surface (SHOW / ROUTING / SETUP) is view state (`M/AudioConsole.swift:22`), so "Edit processing… lands on SHOW" needs it lifted into the model (Task 5).
  7. A layer's rule cannot be read from the wire route (a role layer resolves to a participant id), so the monitor menu reads the scene's layers, not `buildRoutes` output.
  8. The Windows builders are only on the open #1285 branch; their words may still change before it merges. Re-diff `W/Views/*MenuBuilder.cs` before Lane 2 starts.
  9. `mac-shell/Package.swift` is still macOS 13; the 14.2 decision is not on main. Nothing here needs it.
- **Mac differences decided here, for the owner to see:** Send to Preview needs the source to be on a Show Input (the one-up cue is slot-based). Tab numbers are fixed, so Cmd+8 is idle while Comms is hidden and Health and Settings have no number. Cmd+Return and Cmd+Shift+B keep today's rule (Studio tab, console window, not while typing) even though they now show in the Transport menu; choosing Take with the pointer works from any tab.
- **Coordination:** #1302 (role layers) changes `SceneLayer`; this plan reads only `slotId` and `mediaAssetId`, which survive it. Lane 5 adds role and screen-share names once it is on main. `M/SceneCanvas.swift` is shared with C06 (one-line edit). #1303 touches `MediaPane` only. C8's rail will reuse `MenuItemModel`, `MenuItemsView` and the confirm.
- **Not verified, check during implementation:** how to detect an open Audio Mixer pop-out; whether SwiftUI already lists the pop-outs in the Window menu; ISO eligibility of media slots; whether any control-parity shell test counts blocked contract rows; VoiceOver behaviour on dimmed items.
