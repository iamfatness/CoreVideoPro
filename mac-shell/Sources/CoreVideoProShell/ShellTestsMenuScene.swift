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
            ("menu-scene/review-confirm-host-has-the-model", testConfirmHostHasTheModel),
            ("menu-scene/review-confirm-keys-never-while-typing", testConfirmKeysNeverWhileTyping),
            ("menu-scene/review-mixer-open-needs-a-visible-window", testMixerOpenNeedsAVisibleWindow),
            ("menu-scene/review-scenes-tab-delete-via-model", testScenesTabDeleteViaModel),
            ("menu-scene/review-take-in-flight-leaves-preview", testTakeInFlightLeavesPreview),
            ("menu-scene/review-stale-confirm-cleared", testStaleConfirmCleared),
            ("menu-scene/review-back-clears-on-origin", testBackClearsOnOrigin),
            ("menu-scene/review-row-goes-through-performmenu", testRowGoesThroughPerformMenu),
            ("menu-scene/review-confirm-monitor-wiring", testConfirmMonitorWiring),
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
            .on("Mute (Program audio)", .audioMute("101", on: true)),
            .on("MASTER (Program audio)", .audioRoute(channel: "101", bus: "master", on: true)),
            .on("AUX 1", .audioRoute(channel: "101", bus: "aux-1", on: true))]), [], "labelled items pass")
        expectEqual(MenuSafety.violations([.on("Go live", .sceneTake("s1"))]), ["Go live"], "a Take without the label")
        expectEqual(MenuSafety.violations([.on("Mute", .audioMute("101", on: true))]), ["Mute"], "Mute without the suffix")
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

    /// The protection is structural: the confirm's keys come from their own decision function, which never
    /// answers Space, and the transport key decision does not look at a confirm at all.
    @MainActor private static func testConfirmLeavesSpaceToTake() {
        func space(typing: Bool, studio: Bool = true) -> TransportKeyEvent {
            TransportKeyEvent(kind: .space, modifiers: [], isRepeat: false, isStudioTab: studio, isTextEntryFocus: typing)
        }
        expectEqual(TransportKeys.decide(space(typing: false)), .take, "Space Takes on Studio with no text focus")
        expectEqual(TransportKeys.decide(space(typing: true)), .ignore, "and nothing while typing")
        expectEqual(TransportKeys.decide(space(typing: false, studio: false)), .ignore, "and nothing off Studio")
        let spaceKey = ConfirmKeyEvent(kind: .space, hasModifiers: false, isTextEntryFocus: false)
        expectEqual(ConfirmKeys.decide(spaceKey, hasPending: true, quitPromptShowing: false), .ignore,
                    "the confirm never consumes Space, so a pending confirm cannot stop a Take")
        let model = takeModel(FakeTakeCore()); var takes = 0
        model.requestConfirm(PendingConfirm(anchor: "scene:s3", window: "main", sentence: "Remove the scene Closing?", action: .sceneRemove("s3")))
        expect(model.handleTransportKey(space(typing: false), takeOverride: { takes += 1 }), "the handler consumes Space")
        expectEqual(takes, 1, "and Takes with a confirm showing")
        expect(model.pendingConfirm != nil, "the confirm is still there")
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
        nav.tabChanged(to: .studio); expect(nav.returnPoint == nil, "the operator reaching the return tab by hand clears it")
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
        expectEqual(run(busy, "s3"), "A Take is already running.", "a Take in flight says why")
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
        expect(model.pendingConfirm == nil, "the scene going on air drops the confirm")
        model.confirmPending()
        expectEqual(model.scenes.count, 3, "so confirming removes nothing")
        // Even a stale action that still reaches the dispatcher is refused by the model, not trusted.
        model.dispatchMenu(.sceneRemove("s3"), window: "main")
        expectEqual(model.scenes.count, 3, "the dispatcher re-checks too")
        expectEqual(model.sceneEditMessage, "The on-air scene cannot be removed", "with the model's refusal, on the rail's line")
        expect(!model.studioCommandStatus.contains("cannot be removed"), "shown once (not also on the Studio line)")
        let fresh = takeModel(FakeTakeCore())
        fresh.performMenu(sceneItem(fresh, "s3", "Remove…"))
        fresh.confirmPending()
        expectEqual(fresh.scenes.map(\.id), ["s1", "s2"], "control: a confirmed Remove removes the scene")
        expectEqual(fresh.sceneEditMessage, "Closing removed", "and says so")
    }

    // ── Review round 1 ───────────────────────────────────────────────────────

    /// ConfirmHost reads the model it is handed, never an environment object a pop-out root may lack.
    private static func testConfirmHostHasTheModel() {
        guard let source = sourceFile("ShellApp.swift") else { expect(false, "ShellApp.swift"); return }
        let uses = source.components(separatedBy: "\n").filter { $0.contains(".confirmHost(") }
        expect(!uses.isEmpty, "the console root hosts the confirm")
        expect(uses.allSatisfy { $0.contains("model: model") }, "every host is given its model explicitly")
        expect(uses.allSatisfy { !$0.contains("PopoutWindow") }, "no pop-out window hosts a confirm in Lane 1")
        expect(!(sourceFile("MenuConfirm.swift") ?? "").contains("@EnvironmentObject"), "ConfirmHost has no environment object to miss")
    }

    private static func testConfirmKeysNeverWhileTyping() {
        func decide(_ kind: ConfirmKeyEvent.Kind, mods: Bool = false, typing: Bool = false,
                    pending: Bool = true, quit: Bool = false) -> ConfirmKeyAction {
            ConfirmKeys.decide(ConfirmKeyEvent(kind: kind, hasModifiers: mods, isTextEntryFocus: typing),
                               hasPending: pending, quitPromptShowing: quit)
        }
        expectEqual(decide(.returnKey), .confirm, "Return confirms")
        expectEqual(decide(.escape), .cancel, "Esc cancels")
        expectEqual(decide(.returnKey, typing: true), .ignore, "Return while typing does nothing to the confirm")
        expectEqual(decide(.escape, typing: true), .ignore, "Esc while typing does nothing to the confirm")
        expectEqual(decide(.returnKey, mods: true), .ignore, "Cmd+Return is the Take key, not a confirm")
        expectEqual(decide(.space), .ignore, "Space is never ours")
        expectEqual(decide(.other), .ignore, "other keys are never ours")
        expectEqual(decide(.returnKey, pending: false), .ignore, "nothing pending, nothing to act on")
        expectEqual(decide(.returnKey, quit: true), .ignore, "the quit prompt owns Return while it shows")
        expectEqual(decide(.escape, quit: true), .ignore, "and Esc")
        let source = sourceFile("MenuConfirm.swift") ?? ""
        expect(!source.contains(".keyboardShortcut"), "the bubble has no SwiftUI default or cancel button")
    }

    @MainActor private static func testMixerOpenNeedsAVisibleWindow() {
        func win(_ visible: Bool, _ mini: Bool = false, _ title: String = "Audio Mixer") -> MixerWindowState {
            MixerWindowState(title: title, isVisible: visible, isMiniaturized: mini)
        }
        expect(MixerPopoutPolicy.isOpen(appeared: true, windows: [win(true)]), "a visible mixer window is open")
        expect(!MixerPopoutPolicy.isOpen(appeared: true, windows: [win(true, true)]), "a minimised mixer is not (no disappear event)")
        expect(!MixerPopoutPolicy.isOpen(appeared: true, windows: [win(false)]), "a hidden one is not")
        expect(!MixerPopoutPolicy.isOpen(appeared: true, windows: []), "a flag with no window is not")
        expect(!MixerPopoutPolicy.isOpen(appeared: true, windows: [win(true, false, "Multiviewer")]), "another window is not the mixer")
        expect(!MixerPopoutPolicy.isOpen(appeared: false, windows: [win(true)]), "never appeared, never open")
        let model = sceneEditModel()
        model.mixerPopoutVisible = true
        expect(!model.mixerPopoutOpen, "with no real window found the model takes the tab path")
    }

    @MainActor private static func testScenesTabDeleteViaModel() {
        let model = sceneEditModel()
        model.requestSceneRemove("s3")
        expectEqual(model.pendingConfirm?.sentence, "Remove the scene Closing?", "Delete asks first, like the rail")
        expectEqual(model.scenes.count, 3, "and removes nothing yet")
        model.cancelConfirm()
        let syncs = model.sceneSyncRequestCount
        model.requestSceneRemove("s2")                                  // the on-air scene
        expect(model.pendingConfirm == nil, "the on-air scene asks nothing")
        expectEqual(model.sceneEditMessage, "The on-air scene cannot be removed", "it shows the model's refusal")
        expectEqual(model.scenes.count, 3, "and removes nothing")
        expectEqual(model.sceneSyncRequestCount, syncs, "and sends nothing")
        let before = model.sceneEditMessage
        model.requestSceneRemove("gone")
        expect(model.pendingConfirm == nil && model.sceneEditMessage == before, "an unknown scene does nothing")
        let view = functionBody(named: "struct ScenesPane: View {", in: "SceneCanvas.swift") ?? ""
        expect(view.contains("model.requestSceneRemove(sceneId)"), "the Delete button calls the model")
    }

    @MainActor private static func testTakeInFlightLeavesPreview() {
        let core = FakeTakeCore(); core.hold = true; let model = takeModel(core)
        _ = runTake(model, wait: false)
        spin(until: { model.takeInFlight }, limit: 3)
        let preview = model.previewSceneId, program = model.programSceneId
        var answer: String??
        Task { @MainActor in answer = .some(await model.takeScene("s3")) }
        spin(until: { answer != nil }, limit: 3)
        expectEqual(answer ?? "none", "A Take is already running.", "refused, saying why")
        expectEqual(model.previewSceneId, preview, "Preview was not touched, so the in-flight Take can still roll back")
        expectEqual(model.programSceneId, program, "nor was Program")
        core.hold = false
        spin(until: { !model.takeInFlight }, limit: 3)
    }

    @MainActor private static func testStaleConfirmCleared() {
        let remove3 = PendingConfirm(anchor: "scene:s3", window: "main", sentence: "Remove the scene Closing?", action: .sceneRemove("s3"))
        let scenes = [(id: "s1", name: "Intro"), (id: "s3", name: "Closing")]
        expect(!MenuConfirmCopy.isStale(remove3, scenes: scenes, programSceneId: "s1"), "a live confirm is fresh")
        expect(MenuConfirmCopy.isStale(remove3, scenes: [scenes[0]], programSceneId: "s1"), "its scene removed")
        expect(MenuConfirmCopy.isStale(remove3, scenes: scenes, programSceneId: "s3"), "its scene on air")
        expect(MenuConfirmCopy.isStale(remove3, scenes: [scenes[0], (id: "s3", name: "Outro")], programSceneId: "s1"), "its scene renamed")
        let model = sceneEditModel()
        model.performMenu(sceneItem(model, "s3", "Remove…"))
        _ = model.renameScene("s1", to: "Opening")
        expect(model.pendingConfirm != nil, "another scene's rename leaves it")
        _ = model.renameScene("s3", to: "Outro")
        expect(model.pendingConfirm == nil, "a rename of its own scene drops the stale sentence")
        model.performMenu(sceneItem(model, "s1", "Remove…"))
        model.deleteScene("s1")
        expect(model.pendingConfirm == nil, "a removal drops it")
        let live = sceneEditModel()
        live.performMenu(sceneItem(live, "s3", "Remove…"))
        live.programSceneId = "s3"
        expect(live.pendingConfirm == nil, "going on air drops it")
    }

    @MainActor private static func testBackClearsOnOrigin() {
        let host = FakeEditHost(); let nav = EditNavigator(host: host)
        _ = nav.open(EditLink(kind: .scene, id: "s3"))
        host.tab = .studio                                          // the operator clicks the origin tab
        nav.tabChanged(to: .studio)
        expect(nav.returnPoint == nil && !nav.canGoBack, "Back disappears once the operator is already home")
        let model = sceneEditModel()
        model.assignSlot(3, kind: "zoom", sourceId: "101", name: "Dana")
        model.openEdit(EditLink(kind: .source, id: "zoom:101"), window: "main")
        model.selectedTab = .studio
        expect(model.editNavigator.returnPoint == nil, "the model drops it too")
    }

    @MainActor private static func testRowGoesThroughPerformMenu() {
        let row = functionBody(named: "struct SceneRow: View {", in: "ShellApp.swift") ?? ""
        expect(row.contains("model.performMenu("), "the row sends every item through performMenu")
        expect(!row.contains("dispatchMenu"), "and never straight to the dispatcher")
        let model = sceneEditModel()
        let syncs = model.sceneSyncRequestCount, preview = model.previewSceneId, program = model.programSceneId
        model.performMenu(sceneItem(model, "s3", "Rename"), window: "main", anchor: "scene:s3")
        model.performMenu(sceneItem(model, "s3", "Remove…"), window: "main", anchor: "scene:s3")
        expectEqual(model.previewSceneId, preview, "Rename and Remove… never cue")
        expectEqual(model.programSceneId, program, "and never Take")
        expectEqual(model.sceneSyncRequestCount, syncs, "and send nothing")
        expect(model.pendingConfirm != nil && model.scenes.count == 3, "Remove… only asks")
    }

    /// The monitor is on only for a confirm asked in the console window, and its keys route through ConfirmKeys.decide.
    private static func testConfirmMonitorWiring() {
        func pending(_ window: String?) -> PendingConfirm? {
            window.map { PendingConfirm(anchor: "scene:s3", window: $0, sentence: "x", action: .sceneRemove("s3")) }
        }
        expect(ConfirmKeys.monitorShouldBeActive(pending("main")), "active for a console-window confirm")
        expect(!ConfirmKeys.monitorShouldBeActive(pending(nil)), "off with nothing pending")
        expect(!ConfirmKeys.monitorShouldBeActive(pending(PopoutWindow.audioMixer)), "off for a confirm in another window")
        let model = (sourceFile("AppModel.swift") ?? "")
        guard let start = model.range(of: "private func syncConfirmKeys()"),
              let end = model.range(of: "func dropStaleConfirm()", range: start.upperBound..<model.endIndex) else {
            expect(false, "syncConfirmKeys found"); return
        }
        let body = String(model[start.lowerBound..<end.lowerBound])
        expect(body.contains("ConfirmKeys.monitorShouldBeActive(pendingConfirm)"), "the monitor's on/off comes from the pure decision")
        expect(body.contains("ConfirmKeys.decide("), "the monitor routes every key through ConfirmKeys.decide")
        expect(body.contains("confirmHotkeys.setActive(active)"), "and installs it with that decision")
    }
}
