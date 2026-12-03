// C18a Lane 1: menu model, Program safety rule, renderers, Edit… and Back, scene menu.
// Menus are pure values; nothing here asserts a SwiftUI view.

import AppKit
import Foundation

extension ShellTests {

    @MainActor
    static var menuSceneCases: [(String, () -> Void)] {
        [
            ("menu-scene/model-shown-title", testMenuShownTitle),
            ("menu-scene/safety-rule", testMenuSafetyRule),
            ("menu-scene/nsmenu-mirrors-model", testNSMenuMirrorsModel),
            ("menu-scene/edit-link-grammar", testEditLinkGrammar),
            ("menu-scene/confirm-request-replace-cancel", testConfirmLifecycle),
            ("menu-scene/confirm-does-not-own-space", testConfirmLeavesSpaceToTake),
            ("menu-scene/nav-scene-jump-and-back", testNavSceneJumpAndBack),
            ("menu-scene/nav-back-leaves-newer-preview", testNavBackLeavesNewerPreview),
            ("menu-scene/nav-refusals-move-nothing", testNavRefusals),
            ("menu-scene/nav-chain-keeps-first", testNavChainKeepsFirst),
            ("menu-scene/nav-audio-popout-and-tab", testNavAudio),
            ("menu-scene/nav-dropped-on-leaving", testNavDropped),
            ("menu-scene/nav-model-source-reveal", testNavModelSourceReveal),
            ("menu-scene/nav-sends-no-take", testNavSendsNoTake),
            ("menu-scene/builder-states", testSceneMenuStates),
            ("menu-scene/actions-match-buttons", testSceneActionsMatchButtons),
            ("menu-scene/take-cues-then-takes-once", testSceneTakeCuesThenTakes),
            ("menu-scene/take-failure-lines", testSceneTakeFailureLines),
            ("menu-scene/confirm-rechecks-at-confirm", testSceneRemoveRechecks),
        ]
    }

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
        if let item = menu.items.first, let action = item.action { _ = item.target?.perform(action, with: item) }   // NSApp does not exist in the headless harness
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

    // ── Edit navigator ───────────────────────────────────────────────────────

    /// Records every host call in order. Start: tab Studio, surface SHOW, Program s2 "Panel",
    /// Preview s1, scenes s1 s2 s3, slot 1 holds zoom:101, channels ["101"].
    @MainActor private final class FakeEditHost: EditNavigationHost {
        var calls: [String] = []
        var tab: StudioTab = .studio
        var surface = "SHOW"
        var preview = "s1"
        var program = "s2"
        var mixerOpen = false
        var activeTab: StudioTab { get { tab } set { tab = newValue; calls.append("tab:\(newValue.navLabel)") } }
        var audioSurface: String { get { surface } set { surface = newValue; calls.append("surface:\(newValue)") } }
        var previewSceneId: String { preview }
        var programSceneId: String { program }
        func cueScene(_ id: String) { preview = id; calls.append("cue:\(id)") }
        func sceneExists(_ id: String) -> Bool { ["s1", "s2", "s3"].contains(id) }
        func sceneName(_ id: String) -> String { id == "s2" ? "Panel" : id }
        func slotHolding(_ sourceId: String) -> Int? { sourceId == "zoom:101" ? 1 : nil }
        func audioChannel(_ id: String) -> String? { id == "101" ? "101" : nil }
        func revealSource(slot: Int) { calls.append("source:\(slot)") }
        func revealAudio(channel: String) { calls.append("audio:\(channel)") }
        var mixerPopoutOpen: Bool { mixerOpen }
        func bringMixerForward() { calls.append("mixer-forward") }
        func bringConsoleForward() { calls.append("console-forward") }
        func setStatus(_ text: String) { calls.append("status:\(text)") }
    }

    @MainActor private static func testNavSceneJumpAndBack() {
        let host = FakeEditHost(); let nav = EditNavigator(host: host)
        expect(nav.open(EditLink(kind: .scene, id: "s3")) == nil, "the jump is accepted")
        expectEqual(host.calls, ["tab:Scenes", "cue:s3"], "tab first, then cue")
        expectEqual(nav.returnPoint, EditReturnPoint(tab: .studio, audioSurface: "SHOW", previewSceneId: "s1", sceneCuedByEdit: "s3"), "return point")
        expectEqual(nav.backLabel, "Back to Studio", "label")
        expect(nav.canGoBack, "can go back")
        expect(nav.back() == nil, "back is accepted")
        expectEqual(host.calls, ["tab:Scenes", "cue:s3", "tab:Studio", "cue:s1"], "back restores the tab and the Preview")
        expect(nav.returnPoint == nil && nav.backLabel == "", "return point cleared")
        let host2 = FakeEditHost(); let nav2 = EditNavigator(host: host2)
        _ = nav2.open(EditLink(kind: .scene, id: "s1"))
        expectEqual(host2.calls, ["tab:Scenes"], "a scene already on Preview is not cued")
        _ = nav2.back()
        expectEqual(host2.calls, ["tab:Scenes", "tab:Studio"], "and Back cues nothing")
    }

    @MainActor private static func testNavBackLeavesNewerPreview() {
        let host = FakeEditHost(); let nav = EditNavigator(host: host)
        _ = nav.open(EditLink(kind: .scene, id: "s3"))
        host.preview = "s1"                                   // the operator cued something else
        host.calls = []
        _ = nav.back()
        expectEqual(host.calls, ["tab:Studio"], "Back restores the tab and adds no cue")
    }

    @MainActor private static func testNavRefusals() {
        let graphics = "Graphics editing links open when the graphics rail arrives."
        let cases: [(EditLink?, String)] = [
            (EditLink(kind: .scene, id: "gone"), "No scene 'gone'."),
            (EditLink(kind: .scene, id: "s2"), "Panel is on Program. Program is never edited directly."),
            (EditLink(kind: .source, id: "zoom:999"), "No Show Input holds 'zoom:999'."),
            (EditLink(kind: .audio, id: "x"), "No audio channel 'x'."),
            (EditLink(kind: .graphicRow, id: "r"), graphics),
            (EditLink(kind: .design, id: "d"), graphics),
            (nil, "Nothing to go back to."),
        ]
        for (link, text) in cases {
            let host = FakeEditHost(); let nav = EditNavigator(host: host)
            let refusal = link.map { nav.open($0) } ?? nav.back()
            expectEqual(refusal, text, "refusal text")
            expect(!host.calls.contains { $0.hasPrefix("tab:") }, "\(text): no tab moved")
            expect(nav.returnPoint == nil, "\(text): no return point")
            expectEqual(host.calls.last, "status:" + text, "\(text): the text is the last status")
        }
    }

    @MainActor private static func testNavChainKeepsFirst() {
        let host = FakeEditHost(); let nav = EditNavigator(host: host)
        _ = nav.open(EditLink(kind: .source, id: "zoom:101"))
        expectEqual(host.calls, ["tab:Sources", "source:1"], "source jump")
        _ = nav.open(EditLink(kind: .scene, id: "s3"))
        expectEqual(nav.returnPoint?.tab, .studio, "the first return point is kept")
        _ = nav.back()
        expectEqual(host.tab, .studio, "Back lands on Studio")
    }

    @MainActor private static func testNavAudio() {
        let popped = FakeEditHost(); popped.mixerOpen = true; let navP = EditNavigator(host: popped)
        _ = navP.open(EditLink(kind: .audio, id: "101"))
        expectEqual(popped.calls, ["audio:101", "mixer-forward"], "the open mixer takes it")
        expect(popped.tab == .studio && navP.returnPoint == nil, "no tab change and no return point")
        let host = FakeEditHost(); host.surface = "ROUTING"; let nav = EditNavigator(host: host)
        _ = nav.open(EditLink(kind: .audio, id: "101"))
        expectEqual(host.calls, ["surface:SHOW", "tab:Audio", "audio:101"], "SHOW surface, tab, reveal")
        host.calls = []
        _ = nav.back()
        expectEqual(host.calls, ["surface:ROUTING", "tab:Studio"], "Back restores the surface, then the tab")
        let fromPop = FakeEditHost(); let navF = EditNavigator(host: fromPop)
        _ = navF.open(EditLink(kind: .audio, id: "101"), fromPopout: true)
        let console = fromPop.calls.firstIndex(of: "console-forward"), tab = fromPop.calls.firstIndex(of: "tab:Audio")
        expect(console != nil && tab != nil && console! < tab!, "the console comes forward before the tab moves")
    }

    @MainActor private static func testNavDropped() {
        let host = FakeEditHost(); let nav = EditNavigator(host: host)
        _ = nav.open(EditLink(kind: .scene, id: "s3"))
        nav.tabChanged(to: .media)
        expect(nav.returnPoint == nil, "an unrelated tab drops the return point")
        host.tab = .studio; host.preview = "s1"                // the operator went back by hand
        _ = nav.open(EditLink(kind: .scene, id: "s3"))
        nav.tabChanged(to: .scenes); expect(nav.returnPoint != nil, "the target tab keeps it")
        nav.tabChanged(to: .studio); expect(nav.returnPoint != nil, "the return tab keeps it")
    }

    // ── Navigator wired to the model ─────────────────────────────────────────

    @MainActor private static func testNavModelSourceReveal() {
        let model = sceneEditModel()
        model.assignSlot(3, kind: "zoom", sourceId: "101", name: "Dana")
        model.sourcesWorkspace.query = "zzz"
        model.sourcesWorkspace.category = "Cameras"
        model.openEdit(EditLink(kind: .source, id: "zoom:101"), window: "main")
        expectEqual(model.selectedTab, .sources, "lands on Sources")
        expectEqual(model.sourcesWorkspace.selectedSlotId, 3, "the slot is selected")
        expect(model.sourcesWorkspace.columns.inspectorOpen, "the inspector opens")
        expectEqual(model.sourcesWorkspace.query, "", "a hiding filter is cleared")
        expectEqual(model.sourcesWorkspace.category, "All sources", "and so is the category")
        expectEqual(model.editNavigator.backLabel, "Back to Studio", "Back label")
        model.goBack()
        expectEqual(model.selectedTab, .studio, "Back returns to Studio")
        model.openEdit(EditLink(kind: .source, id: "zoom:999"), window: "main")
        expectEqual(model.studioCommandStatus, "No Show Input holds 'zoom:999'.", "refusal text")
        expectEqual(model.selectedTab, .studio, "the tab did not move")
        model.openEdit(EditLink(kind: .source, id: "zoom:101"), window: "main")
        model.selectedTab = .media
        expect(model.editNavigator.returnPoint == nil, "choosing another tab by hand drops the return point")
        // A visible row keeps the operator's filter.
        let kept = sceneEditModel()
        kept.assignSlot(3, kind: "zoom", sourceId: "101", name: "Dana")
        kept.sourcesWorkspace.query = "dana"
        kept.openEdit(EditLink(kind: .source, id: "zoom:101"), window: "main")
        expectEqual(kept.sourcesWorkspace.query, "dana", "a filter that still shows the row is left alone")
    }

    @MainActor private static func testNavSendsNoTake() {
        let core = FakeTakeCore(); let model = takeModel(core)
        model.openEdit(EditLink(kind: .scene, id: "s3"), window: "main")
        spin(until: { false }, limit: 0.3)
        expectEqual(model.previewSceneId, "s3", "Preview is the jumped scene")
        expectEqual(model.selectedTab, .scenes, "Scenes tab")
        model.goBack()
        spin(until: { false }, limit: 0.3)
        expectEqual(model.previewSceneId, "s1", "Back restores Preview")
        expectEqual(model.selectedTab, .studio, "and the tab")
        expectEqual(model.programSceneId, "s2", "Program never changed")
        var commandCount = 0
        for index in core.bodies.indices {
            for command in (core.bodies[index]["commands"] as? [[String: Any]]) ?? [] {
                commandCount += 1
                let type = command["type"] as? String ?? ""
                expect(type != "begin-take-transition", "no Take transition was sent")
                if type == "load-scene-graph" { expectEqual(command["sceneId"] as? String ?? "", "s2", "only Program's graph loads") }
            }
        }
        expect(commandCount > 0, "the cues did sync (the check above is not vacuous)")
    }

    // ── Scene menu builder ───────────────────────────────────────────────────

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

    // ── Scene actions and the dispatcher ─────────────────────────────────────

    @MainActor private static func sceneItem(_ model: AppModel, _ id: String, _ title: String) -> MenuItemModel {
        SceneMenu.items(SceneMenu.context(model, sceneId: id)).first { $0.title == title }!
    }

    @MainActor private static func testSceneActionsMatchButtons() {
        let model = sceneEditModel()
        model.performMenu(.on("Cue to Preview", .sceneCue("s3")))
        expectEqual(model.previewSceneId, "s3", "Cue sets Preview")
        expectEqual(model.programSceneId, "s2", "and leaves Program alone")
        model.performMenu(sceneItem(model, "s1", "Duplicate"))
        expectEqual(model.scenes.count, 4, "Duplicate adds a scene")
        expectEqual(model.scenes.last?.name, "Intro copy", "named like the button names it")
        expectEqual(model.previewSceneId, model.scenes.last?.id, "and cues the copy")
        let before = model.scenes
        model.performMenu(sceneItem(model, "s1", "Rename"))
        expectEqual(model.sceneRenameRequest, "s1", "Rename asks the rail for its sheet")
        expectEqual(model.scenes.map { $0.id + $0.name }, before.map { $0.id + $0.name }, "no scene changed")
        let syncs = model.sceneSyncRequestCount, preview = model.previewSceneId
        let dimmed = sceneItem(model, "s2", "Take")
        expect(!dimmed.enabled, "Take on the Program scene is dimmed")
        model.performMenu(dimmed)
        expectEqual(model.sceneSyncRequestCount, syncs, "a dimmed item sends nothing")
        expectEqual(model.previewSceneId, preview, "and changes nothing")
        model.performMenu(MenuItemModel(title: "No action"))
        expectEqual(model.sceneSyncRequestCount, syncs, "an item without an action does nothing")
    }

    @MainActor private static func testSceneTakeCuesThenTakes() {
        let core = FakeTakeCore(); let model = takeModel(core)
        model.performMenu(.on("Take", .sceneTake("s3")))
        spin(until: { model.programSceneId == "s3" }, limit: 3)
        spin(until: { false }, limit: 0.3)
        let takeBodies = core.bodies.indices.filter { core.types($0).contains("begin-take-transition") }
        expectEqual(takeBodies.count, 1, "exactly one request carries the Take transition")
        if let index = takeBodies.first { expectEqual(core.types(index).first ?? "", "begin-take-transition", "and it leads, as a plain Take does") }
        expectEqual(model.programSceneId, "s3", "Program is the cued scene")
        expectEqual(model.previewSceneId, "s2", "Preview is the previous Program")
    }

    @MainActor private static func testSceneTakeFailureLines() {
        func run(_ model: AppModel, _ id: String) -> String? {
            var out: String??
            Task { @MainActor in out = .some(await model.takeScene(id)) }
            spin(until: { out != nil }, limit: 3)
            return out ?? "no answer"
        }
        let refCore = FakeTakeCore(); refCore.failure = "boom"
        var reported = ""
        if case .failed(let text)? = runTake(takeModel(refCore)).result { reported = text }
        let core = FakeTakeCore(); core.failure = "boom"; let model = takeModel(core)
        expectEqual(run(model, "s3"), reported, "a failed Take returns the text take() reports")
        expect(!reported.isEmpty, "(and that text is real)")
        expectEqual(model.programSceneId, "s2", "Program is still the old scene")
        expectEqual(model.studioCommandStatus, reported, "and the status line shows it")
        let busyCore = FakeTakeCore(); busyCore.hold = true; let busy = takeModel(busyCore)
        _ = runTake(busy, wait: false)
        spin(until: { busy.takeInFlight }, limit: 3)
        expectEqual(run(busy, "s3"), "Take is not available right now.", "a Take in flight")
        busyCore.hold = false
        spin(until: { !busy.takeInFlight }, limit: 3)
        let unknown = takeModel(FakeTakeCore()); let preview = unknown.previewSceneId
        expectEqual(run(unknown, "nope"), "That scene could not be queued on Preview, so nothing was taken.", "an unknown id")
        expectEqual(unknown.previewSceneId, preview, "never reaches Preview")
        expectEqual(unknown.programSceneId, "s2", "and Program is untouched")
    }

    @MainActor private static func testSceneRemoveRechecks() {
        let core = FakeTakeCore(); let model = takeModel(core)
        model.performMenu(sceneItem(model, "s3", "Remove…"))
        expectEqual(model.pendingConfirm?.sentence, "Remove the scene Closing?", "the confirm sentence")
        expectEqual(model.pendingConfirm?.anchor, "scene:s3", "anchored at the row")
        expectEqual(model.scenes.count, 3, "nothing is removed by asking")
        model.performMenu(.on("Take", .sceneTake("s3")))                // the show changes before the click
        spin(until: { model.programSceneId == "s3" }, limit: 3)
        model.confirmPending()
        expectEqual(model.scenes.count, 3, "confirm refuses to remove the on-air scene")
        expectEqual(model.studioCommandStatus, "The on-air scene cannot be removed", "with the model's refusal")
        let fresh = takeModel(FakeTakeCore())
        fresh.performMenu(sceneItem(fresh, "s3", "Remove…"))
        fresh.confirmPending()
        expectEqual(fresh.scenes.map(\.id), ["s1", "s2"], "control: a confirmed Remove removes the scene")
        expectEqual(fresh.sceneEditMessage, "Closing removed", "and says so")
    }
}
