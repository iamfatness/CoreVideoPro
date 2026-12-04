// Integration of the Zoom screen-share lane (C03, feat/mac-zoom-share-shell) with menus Lane 5 (C18a,
// feat/mac-menus-program-preview): the interactions neither lane could test on its own branch.

import AppKit
import Foundation

extension ShellTests {
    @MainActor
    static var shareMenusIntCases: [(String, () -> Void)] {
        [
            ("share-menus-int/a-share-layer-in-the-monitor-hit-test", testShareLayerInMonitorHitTest),
            ("share-menus-int/a-blank-fallback-route-is-not-a-layer", testBlankRouteIsNotALayer),
            ("share-menus-int/a-monitor-remove-uses-the-layer-sentence", testMonitorRemoveUsesLayerSentence),
            ("share-menus-int/b-share-cues-never-touch-program", testShareCuesNeverTouchProgram),
            ("share-menus-int/b-restoring-the-starter-never-touches-program", testStarterRestoreNeverTouchesProgram),
            ("share-menus-int/c-one-classification-covers-the-share-cue", testOneClassificationCoversShareCue),
            ("share-menus-int/c-share-cue-is-by-key-safe", testShareCueIsByKeySafe),
            ("share-menus-int/c-footer-refusals-never-overwrite-a-failure", testFooterRefusalsNeverOverwriteFailure),
            ("share-menus-int/d-rail-and-strip-never-push-the-picture", testRailAndStripNeverPushThePicture),
            ("share-menus-int/e-the-table-holds-the-share-surfaces", testTableHoldsShareSurfaces),
            ("share-menus-int/r1-director-resolves-against-scenes-that-exist", testR1DirectorResolvesAgainstExistingScenes),
            ("share-menus-int/r1-preview-never-holds-an-unknown-scene", testR1PreviewNeverHoldsUnknownScene),
            ("share-menus-int/r1-menu-bar-labels-keep-the-dim-reason", testR1MenuBarLabelsKeepDimReason),
            ("share-menus-int/r1-strip-goes-through-the-one-dispatcher", testR1StripGoesThroughDispatcher),
            ("share-menus-int/r1-strip-and-rail-presentation", testR1StripAndRailPresentation),
            ("share-menus-int/r1-hold-is-unknown-while-the-core-is-down", testR1HoldUnknownWhileCoreDown),
            ("share-menus-int/r1-rail-says-a-blank-share-layer-on-air", testR1RailSaysBlankShareLayer),
            ("share-menus-int/r1-bus-reasons-computed-once-per-change", testR1BusReasonsComputedOnce),
            ("share-menus-int/r1-share-cue-refused-during-a-take", testR1ShareCueRefusedDuringTake),
            ("share-menus-int/r1-share-sentences", testR1ShareSentences),
        ]
    }

    // ── fixtures ─────────────────────────────────────────────────────────────

    /// Program "p": a full-frame share layer under a speaker inset (the Speaker + Slides shape). Preview "v": a
    /// full-frame share layer. Jordan (8) is on the roster; `sharing` names who shares.
    @MainActor
    static func shareMonitorModel(sharing: String?) -> AppModel {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: sharing)
        model.scenes = []
        model.setLayers("p", [SceneLayer(id: "p-share", target: .screenShare),
                              SceneLayer(id: "p-spk", target: .activeSpeaker, x: 0.68, y: 0.68, width: 0.28, height: 0.28)])
        model.setLayers("v", [SceneLayer(id: "v-share", target: .screenShare)])
        model.programSceneId = "p"
        model.previewSceneId = "v"
        model.selectedTab = .studio
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        return model
    }

    @MainActor
    private static func hit(_ model: AppModel, program: Bool, _ x: Double, _ y: Double) -> SceneSourceEntry? {
        MonitorMenu.context(model, isProgram: program, point: (x: x, y: y), viewAspect: 16.0 / 9.0).hit
    }

    /// Program's route payload, byte for byte (sorted keys).
    @MainActor
    static func programWire(_ model: AppModel) -> String {
        let routes = model.buildRoutes(for: model.programSceneId, isProgram: true)
        let data = (try? JSONSerialization.data(withJSONObject: routes, options: [.sortedKeys])) ?? Data()
        return String(decoding: data, as: UTF8.self)
    }

    // ── a. hit test and "Sources in this scene" with share layers ────────────

    @MainActor
    private static func testShareLayerInMonitorHitTest() {
        // Nobody sharing: the share layer is blank. It never wins the hit; it is still listed.
        let model = shareMonitorModel(sharing: nil)
        let idle = SceneSources.entries(model, sceneId: "v")
        expectEqual(idle.map(\.layerId), ["v-share"], "listed under Sources in this scene")
        expectEqual(idle.first?.drawn, false, "nobody sharing: blank")
        expectEqual(idle.first?.title, "Screen share · nobody sharing", "named by the one naming function")
        expect(hit(model, program: false, 0.5, 0.5) == nil, "nobody sharing: the blank share layer never wins the hit")
        expect(hit(model, program: true, 0.2, 0.2) == nil, "nor on Program")
        expectEqual(hit(model, program: true, 0.8, 0.8)?.layerId, "p-spk", "the speaker inset above it still wins")

        // Live share: a visible layer, named with the sharer.
        model.setSharingForTests("8")
        let live = SceneSources.entries(model, sceneId: "v")
        expectEqual(live.first?.drawn, true, "someone sharing: the share layer is visible")
        expectEqual(hit(model, program: false, 0.5, 0.5)?.layerId, "v-share", "it wins the hit on Preview")
        expectEqual(hit(model, program: false, 0.5, 0.5)?.title, "Screen share · Jordan", "named with the sharer")
        expectEqual(hit(model, program: false, 0.5, 0.5)?.title,
                    model.layerSourceName(model.scenes.first { $0.id == "v" }!.layers[0]), "by layerSourceName")
        expectEqual(hit(model, program: true, 0.2, 0.2)?.layerId, "p-share", "and on Program, outside the inset")
        expectEqual(hit(model, program: true, 0.8, 0.8)?.layerId, "p-spk", "the inset drawn on top still wins inside it")

        // The share ends; the core holds the last picture on Program's scene: visible there, named as held.
        model.setSharingForTests(nil)
        model.applySnapshotForTesting(["screenShare": ["holding": true, "heldSceneId": "p", "heldFrameAvailable": true,
                                                       "heldFrameKey": "share:8", "liveFrameKey": ""] as JSONObject])
        let held = hit(model, program: true, 0.2, 0.2)
        expectEqual(held?.layerId, "p-share", "a HELD share on Program is visible: it wins the hit")
        expectEqual(held?.title, "Screen share · held picture", "named as held")
        expect(hit(model, program: false, 0.5, 0.5) == nil, "Preview's share layer is not the held scene: still blank")
        let menu = MonitorMenu.items(MonitorMenu.context(model, isProgram: true, point: (x: 0.2, y: 0.2), viewAspect: 16.0 / 9.0))
        expect(menu.contains { $0.title == "Screen share · held picture" && $0.children != nil }, "the held layer's submenu")
    }

    @MainActor
    private static func testBlankRouteIsNotALayer() {
        let model = shareMonitorModel(sharing: "8")
        // A layout this build does not know, with no layers: buildRoutes sends ONE blank route (nonEmptyRoutes).
        model.scenes.append(SceneDef(id: "u", name: "Future", layout: "hologram"))
        model.previewSceneId = "u"
        expectEqual(model.buildRoutes(for: "u").count, 1, "precondition: the blank fallback route is on the wire")
        expectEqual(SceneSources.entries(model, sceneId: "u").count, 0, "it is not a layer: Sources in this scene is empty")
        let c = MonitorMenu.context(model, isProgram: false, point: (x: 0.5, y: 0.5), viewAspect: 16.0 / 9.0)
        expect(c.hit == nil, "and it never wins the hit")
        let items = MonitorMenu.items(c)
        expect(items.contains { $0.shownTitle == "Sources in this scene — No sources" }, "the menu says No sources")
        expect(!flatShareMenu(items).contains { $0.title.contains("u-0") }, "the route id never reaches a menu")
        // A one-up cue with no source: the same.
        let solo = AppModel.soloSceneA
        model.previewSceneId = solo
        expectEqual(model.buildRoutes(for: solo).count, 1, "precondition: a one-up with no source sends one blank route")
        expectEqual(SceneSources.entries(model, sceneId: solo).count, 0, "a one-up with no source lists nothing")
        expect(hit(model, program: false, 0.5, 0.5) == nil, "and names nothing")
        // An edited canvas whose every layer is a missing still: its layers are listed, the blank route is not.
        model.setLayers("m", [SceneLayer(id: "m-0", mediaAssetId: "gone")])
        expectEqual(model.buildRoutes(for: "m").first?["routeId"] as? String, "m-0", "precondition: one blank route m-0")
        expectEqual(SceneSources.entries(model, sceneId: "m").map(\.layerId), ["m-0"], "the layer, once, by its own id")
    }

    @MainActor
    private static func testMonitorRemoveUsesLayerSentence() {
        let model = shareMonitorModel(sharing: "8")
        let menu = MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.5, y: 0.5), viewAspect: 16.0 / 9.0))
        guard let layerMenu = menu.first(where: { $0.title == "Screen share · Jordan" }),
              let remove = layerMenu.children?.first(where: { $0.title == "Remove from scene…" }) else {
            return expect(false, "the hit layer's Remove from scene…")
        }
        expect(remove.enabled, "off air: Remove is offered")
        model.performMenu(remove, window: "main")
        expectEqual(model.pendingConfirm?.sentence, "Remove the screen share layer from Scene v?",
                    "the monitor confirm reads the share lane's layer-kind sentence")
        expect(!(model.pendingConfirm?.sentence ?? "").contains("Jordan"), "never a guest name")
        model.confirmPending()
        expectEqual(model.scenes.first { $0.id == "v" }?.layers.count, 0, "Return removes that layer")
    }

    private static func flatShareMenu(_ items: [MenuItemModel]) -> [MenuItemModel] {
        items.flatMap { [$0] + flatShareMenu($0.children ?? []) }
    }

    // ── b. no menu path seeds or alters the Program scene ────────────────────

    @MainActor
    private static func testShareCuesNeverTouchProgram() {
        // Program is an unedited preset (no layers): seeding it would change its route ids on air.
        func model() -> AppModel {
            let m = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
            m.scenes = [SceneDef(id: "pgm", name: "Panel", layout: "two-up")]
            m.setLayers("a", [SceneLayer(id: "a-0", target: .activeSpeaker)])
            m.setLayers("s", [SceneLayer(id: "s-0", target: .screenShare)])
            m.programSceneId = "pgm"; m.previewSceneId = "a"
            m.selectedTab = .studio
            m.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
            return m
        }
        for path in ["strip", "menu bar"] {
            let m = model()
            let before = programWire(m)
            if path == "strip" {
                m.cueScreenShareScene(promisedSceneId: m.sharePrompt?.sceneId)
            } else if let item = MenuBarModel.screenShareCue(m).first(where: { !$0.isSeparator }) {
                m.performScreenShareCue(item, invocation: .pointer)
            }
            expectEqual(m.previewSceneId, "s", "\(path): the share scene is cued to Preview")
            expectEqual(m.programSceneId, "pgm", "\(path): never a Take")
            expectEqual(programWire(m), before, "\(path): Program's route payload is byte-identical")
            expect(m.scenes.first { $0.id == "pgm" }?.layers.isEmpty == true, "\(path): the Program preset is not seeded")
        }
        // The share scene IS the Program scene: refused with its existing reason, nothing changes.
        for path in ["strip", "menu bar"] {
            let m = model()
            m.programSceneId = "s"
            let before = programWire(m)
            let layers = m.scenes.first { $0.id == "s" }?.layers
            if path == "strip" {
                expectEqual(m.cueScreenShareScene(promisedSceneId: "s"), "Already on Program", "strip: refused")
            } else {
                m.performMenuBar(.on("Cue Screen Share Scene", .shareCue(sceneId: "s")), invocation: .pointer)
                expectEqual(m.takeStatus, "Already on Program", "menu bar: refused, on the footer")
            }
            expectEqual(m.previewSceneId, "a", "\(path): Preview unchanged")
            expectEqual(programWire(m), before, "\(path): Program's route payload is byte-identical")
            expectEqual(m.scenes.first { $0.id == "s" }?.layers, layers, "\(path): the Program scene's layers are untouched")
        }
    }

    @MainActor
    private static func testStarterRestoreNeverTouchesProgram() {
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
        model.scenes.removeAll { $0.id == "speaker-slides" }
        model.removedStarterSceneIds = ["speaker-slides"]
        guard let program = model.scenes.first(where: { $0.layers.isEmpty && !model.isTilesScene($0.id) }) else {
            return expect(false, "a preset starter for Program")
        }
        model.programSceneId = program.id
        let before = programWire(model)
        _ = model.restoreStarterScenes()
        expect(model.scenes.contains { $0.id == "speaker-slides" }, "Speaker + Slides is restored")
        expectEqual(model.programSceneId, program.id, "Program's scene is unchanged")
        expectEqual(programWire(model), before, "Program's route payload is byte-identical")
        expect(model.scenes.first { $0.id == program.id }?.layers.isEmpty == true, "the Program preset is not seeded")
        // And the restored starter, cued by the share prompt, still leaves Program alone.
        model.previewSceneId = program.id == "fullscreen" ? "two-up" : "fullscreen"
        let cued = model.sharePrompt?.sceneId
        expectEqual(cued, "speaker-slides", "the prompt promises the starter")
        model.cueScreenShareScene(promisedSceneId: cued)
        expectEqual(model.previewSceneId, "speaker-slides", "cued to Preview")
        expectEqual(programWire(model), before, "Program still byte-identical after the cue")
    }

    // ── c. one classification, key safety, refusal routing ───────────────────

    @MainActor
    private static func testOneClassificationCoversShareCue() {
        let rule = MenuActionRules.rule(.shareCue(sceneId: "s"))
        expect(rule.changesOnAir, "moves Preview: on-air class")
        expect(rule.refusesRepeat, "a held key never repeats it")
        expectEqual(rule.key, .notWhileTyping, "never by a key while typing")
        expect(!rule.confirms && !rule.changesProgram, "no confirm; it never changes Program (Preview only)")
        expectEqual(rule, MenuActionRules.rule(.sceneCue("s")), "the same class as the rail's Cue to Preview")
        let dispatch = functionBody(named: "func dispatchMenu(", in: "MenuDispatch.swift") ?? ""
        expect(dispatch.contains("case .shareCue"), "the one dispatcher has the arm")
        expect(!dispatch.contains("default:"), "and no default")
        let rules = functionBody(named: "static func rule(_ action: MenuAction)", in: "ContextMenuModel.swift") ?? ""
        expect(rules.contains(".shareCue") && !rules.contains("default:"), "the one classification names it, no default")
        // The menu bar's share item and the strip both dispatch the one action.
        let model = shareMonitorModel(sharing: "8")
        model.scenes.append(SceneDef(id: "s", name: "Slides", layout: "single", layers: [SceneLayer(id: "s-0", target: .screenShare)]))
        model.previewSceneId = "x"; model.programSceneId = "x"
        expectEqual(MenuBarModel.screenShareCue(model).last?.action, .shareCue(sceneId: model.sharePrompt?.sceneId ?? ""),
                    "menu bar: .shareCue")
        expectEqual(MenuBarModel.shareStripItem(model)?.action, .shareCue(sceneId: model.sharePrompt?.sceneId ?? ""),
                    "strip: .shareCue")
    }

    @MainActor
    private static func testShareCueIsByKeySafe() {
        func model() -> AppModel {
            let m = shareMonitorModel(sharing: "8")
            m.previewSceneId = "x"; m.programSceneId = "x"
            m.scenes.append(SceneDef(id: "x", name: "Cam", layout: "single", layers: [SceneLayer(id: "x-0")]))
            return m
        }
        let m0 = model()
        guard let item = MenuBarModel.screenShareCue(m0).first(where: { !$0.isSeparator }), item.enabled else {
            return expect(false, "precondition: the share cue is live")
        }
        expect(item.shortcut == nil, "no keyboard shortcut")
        let bar = MenuBarModel.all(m0).flatMap { $0 }
        expect(bar.contains { $0.action == item.action && $0.shortcut == nil }, "installed in the menu bar model, keyless")

        // A held key's repeat (whatever key) never fires it.
        var m = model()
        m.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: true, characters: "s", command: true, isRepeat: true) }
        m.performScreenShareCue(item)
        expectEqual(m.previewSceneId, "x", "a held key: nothing cued")
        expectEqual(m.takeStatus, "", "and nothing said (not a new press)")
        // A Command key stroke while a field has focus (typing) never fires it.
        m = model()
        m.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: true)
        m.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: true, characters: "s", command: true) }
        m.performScreenShareCue(item)
        expectEqual(m.previewSceneId, "x", "typing: nothing cued")
        // No current event at all fails closed to the key rule: still refused while typing.
        m.currentMenuEventForTesting = { nil }
        m.performScreenShareCue(item)
        expectEqual(m.previewSceneId, "x", "an unclassifiable invocation while typing: nothing cued")
        // A click acts.
        m = model()
        m.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: false, characters: "") }
        m.performScreenShareCue(item)
        expect(m.previewSceneId != "x", "a click cues")
        expectEqual(m.programSceneId, "x", "never a Take")
    }

    @MainActor
    private static func testFooterRefusalsNeverOverwriteFailure() {
        // The share lane's menu-bar refusal and Lane 5's menu-bar refusal both route through showMenuRefusal (footer).
        let failure = AppModel.takeNotConfirmed
        // Share lane: Scene > Cue Screen Share Scene refused at the click.
        var m = shareMonitorModel(sharing: "8")
        m.scenes.append(SceneDef(id: "x", name: "Cam", layout: "single", layers: [SceneLayer(id: "x-0")]))
        m.previewSceneId = "x"; m.programSceneId = "x"
        let shareItem = MenuBarModel.screenShareCue(m).first { !$0.isSeparator }!
        m.setSharingForTests(nil)
        m.takeStatus = failure
        m.performScreenShareCue(shareItem, invocation: .pointer)
        expectEqual(m.takeStatus, failure, "share cue refusal never overwrites a failure on the footer")
        m.takeStatus = ""
        m.performScreenShareCue(shareItem, invocation: .pointer)
        expectEqual(m.takeStatus, SharePrompt.nobodySharing, "on an empty footer it is shown")
        expectEqual(MenuNotice.line(action: .shareCue(sceneId: "s"), origin: .menuBar, window: "main", tab: .audio), .footer,
                    "menu bar: the footer, on any tab")
        // Lane 5: Source > Rename promised the slot's source; it was re-seated before the click.
        m = monitorModel()
        m.selectedTab = .audio
        m.sourcesWorkspace.selectedSlotId = 1
        m.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        guard let rename = MenuBarModel.source(m).first(where: { $0.title == "Rename" }), rename.promise != nil else {
            return expect(false, "Source > Rename carries its promise")
        }
        m.assignSlot(1, kind: "zoom", sourceId: "202", name: "Lee")
        m.takeStatus = failure
        m.performMenuBar(rename, invocation: .pointer)
        expectEqual(m.takeStatus, failure, "Lane 5's menu-bar refusal never overwrites a failure either")
        m.takeStatus = ""
        m.performMenuBar(rename, invocation: .pointer)
        expect(m.takeStatus.contains("now holds a different source"), "on an empty footer it is shown: \(m.takeStatus)")
        // Both go through the one routing function.
        let cue = functionBody(named: "func cueScreenShareScene(", in: "AppModel.swift") ?? ""
        expect(cue.contains("showMenuRefusal("), "the share cue refuses through showMenuRefusal")
        let perform = functionBody(named: "func performMenu(", in: "MenuDispatch.swift") ?? ""
        expect(perform.contains("showMenuRefusal("), "Lane 5's promise refusals too")
    }

    // ── d. rail lines and strip prompt vs the ONE 16:9 picture ───────────────

    private static func testRailAndStripNeverPushThePicture() {
        let app = sourceFile("ShellApp.swift") ?? ""
        func body(_ type: String) -> String {
            guard let start = app.range(of: "struct \(type): View") else { return "" }
            let tail = app[start.upperBound...]
            let end = tail.range(of: "\n}\n")?.lowerBound ?? tail.endIndex
            return String(tail[..<end])
        }
        let canvas = body("MultiviewerCanvas"), rail = body("SceneRail"), strip = body("ReadinessStrip")
        expectEqual(canvas.components(separatedBy: "SurfaceView(").count - 1, 1, "the multiview has ONE surface")
        expectEqual(canvas.components(separatedBy: "MultiviewGeometry.pictureRect(").count - 1, 1, "ONE picture rect")
        expect(canvas.contains("MultiviewGeometry.pictureRect(container: area.size)"), "computed from the area size only")
        expect(!canvas.contains("busBlankReasons") && !canvas.contains("sharePrompt"),
               "neither the rail lines nor the share prompt are inside the multiview")
        expect(rail.contains("model.busBlankReasons"), "the PGM/PVW lines live in the rail")
        expect(app.contains("SceneRail().frame(width: 205)"), "the rail is fixed width: its lines wrap down, never across")
        expect(strip.contains("model.sharePrompt"), "the strip draws the prompt")
        expect(strip.contains(".frame(height: ReadinessStrip.rowHeight)"),
               "the strip's height is fixed: a prompt appearing or its reason changing never moves the multiview")
        expect(strip.contains("Text(prompt.text)") && strip.contains(".lineLimit(1)"), "the prompt never wraps the strip")
        // The picture rect is a pure function of the area: the same area gives the same rect, whatever else changed.
        let area = CGSize(width: 1600, height: 700)
        expectEqual(MultiviewGeometry.pictureRect(container: area), MultiviewGeometry.pictureRect(container: area), "pure")
    }

    // ── e. the surface × action table includes the share surfaces ────────────

    /// The share surfaces in every state the table should show: the Scene menu item and the strip button, live,
    /// dimmed on Preview and dimmed with nobody sharing.
    @MainActor
    static func shareSweepRows() -> [SweepRow] {
        var rows: [SweepRow] = []
        func add(_ model: AppModel) {
            for item in MenuBarModel.screenShareCue(model) where !item.isSeparator {
                rows.append(SweepRow(surface: "Menu bar > Scene", window: "main", tab: .sources, origin: .menuBar, item: item))
            }
            if let strip = MenuBarModel.shareStripItem(model) {
                rows.append(SweepRow(surface: "Readiness strip (share prompt)", window: "main", tab: .studio,
                                     origin: .contextMenu, item: strip))
            }
        }
        let model = shareMonitorModel(sharing: "8")
        model.scenes.append(SceneDef(id: "x", name: "Cam", layout: "single", layers: [SceneLayer(id: "x-0")]))
        model.previewSceneId = "x"; model.programSceneId = "x"
        add(model)                                  // live
        model.previewSceneId = "p"
        add(model)                                  // the share scene on Preview: dimmed with the reason
        model.setSharingForTests(nil)
        add(model)                                  // nobody sharing: no strip button, the menu item dimmed
        return rows
    }

    @MainActor
    private static func testTableHoldsShareSurfaces() {
        let rows = shareSweepRows()
        expect(rows.contains { $0.surface == "Menu bar > Scene" && $0.item.enabled }, "the live Scene menu item")
        expect(rows.contains { $0.surface == "Readiness strip (share prompt)" && $0.item.enabled }, "the live strip button")
        for row in rows {
            if let action = row.item.action { expectEqual(action, .shareCue(sceneId: "p"), "\(row.surface): the share cue") }
            expect(row.item.shortcut == nil, "\(row.surface): no key")
            expect(!row.item.confirm, "\(row.surface): no confirm")
            if !row.item.enabled { expect(!(row.item.reason ?? "").isEmpty, "\(row.surface): dimmed with a reason") }
        }
        // The strip renders this item and clicks it through performMenu (r1), so the generated row IS the button.
        // Lane 5's table carries them.
        let table = sweepTable(sweepRows(sweepModel()) + rows)
        expect(table.contains("| Menu bar > Scene | Cue screen share scene | shareCue | yes | no | yes | not while typing; held key never repeats | console footer |"),
               "the menu-bar row")
        expect(table.contains("| Readiness strip (share prompt) | Cue Scene p | shareCue | yes | no | yes | not while typing; held key never repeats | Studio status line |"),
               "the strip row")
    }

    // ── whole-feature review round 1 ─────────────────────────────────────────

    @MainActor
    private static func testR1DirectorResolvesAgainstExistingScenes() {
        // The core recommends "speaker-slides" when a share starts (Director.h); the starter exists only after Restore.
        expectEqual(AppModel.resolveDirectorScene("speaker-slides", sceneIds: ["pip", "speaker-slides"]).target,
                    "speaker-slides", "starter present: the starter")
        let absent = AppModel.resolveDirectorScene("speaker-slides", sceneIds: ["fullscreen", "pip"])
        expectEqual(absent.target, "pip", "starter absent: the previous mapping (pip)")
        expect(absent.hold == nil, "and no hold")
        let neither = AppModel.resolveDirectorScene("speaker-slides", sceneIds: ["fullscreen"])
        expect(neither.target == nil, "neither present: cue nothing")
        expectEqual(neither.hold, "Holding — no scene for speaker-slides in this show", "and say why")
        expect(AppModel.resolveDirectorScene("interview", sceneIds: []).target == nil, "any mapped scene that is gone holds")
        expect(AppModel.resolveDirectorScene("", sceneIds: ["pip"]).target == nil, "no recommendation: nothing")
        // The live director and the Magic Scene summary use the resolver, and cue through selectPreviewScene.
        let direct = functionBody(named: "private func evaluateAutoDirect()", in: "AppModel.swift") ?? ""
        expect(direct.contains("resolveDirectorScene(") && !direct.contains("previewSceneId = "),
               "auto-direct resolves against the scenes that exist and never sets Preview directly")
        let extras = sourceFile("AutomationExtras.swift") ?? ""
        expect(extras.contains("resolveDirectorScene("), "the recommended-scene summary uses the same resolver")
        // A model with no Speaker + Slides: the summary names pip, not a missing scene.
        let model = AppModel.forShareTests(roster: [("8", "Jordan")], sharing: "8")
        model.scenes.removeAll { $0.id == "speaker-slides" }
        expectEqual(model.resolvedDirectorTarget(for: "speaker-slides"), "pip", "the model resolves to pip")
    }

    @MainActor
    private static func testR1PreviewNeverHoldsUnknownScene() {
        let model = shareMonitorModel(sharing: "8")
        ShellLog.harnessLines.removeAll()
        expect(!model.selectPreviewScene("speaker-slides"), "an unknown scene id is refused")
        expectEqual(model.previewSceneId, "v", "Preview unchanged")
        expect(ShellLog.harnessLines.contains { $0 == "scene: refused to cue unknown scene=speaker-slides" }, "logged by id")
        expect(model.selectPreviewScene("p") && model.previewSceneId == "p", "a scene that exists is cued")
        expect(model.selectPreviewScene(AppModel.soloSceneA) || !model.sceneExists(AppModel.soloSceneA),
               "a reserved one-up scene follows the same existence rule")
    }

    @MainActor
    private static func testR1MenuBarLabelsKeepDimReason() {
        let model = sweepModel()
        let items = MenuBarModel.audio(model)
        guard let lip = items.first(where: { $0.title == "Lip Sync…" }), !lip.enabled else {
            return expect(false, "precondition: Lip Sync… is dimmed in the fixture")
        }
        expectEqual(lip.accessibilityLabel, "\(lip.shownTitle), \(model.audioSourceLabel("101"))",
                    "VoiceOver reads the dimmed item's reason and its target")
        expect(lip.accessibilityLabel?.contains(lip.reason ?? "<none>") == true, "the reason is in the label")
        let live = items.first { $0.title == "Mute (Program audio)" }
        expectEqual(live?.accessibilityLabel, "Mute (Program audio), \(model.audioSourceLabel("101"))", "a live item: title, target")
    }

    @MainActor
    private static func testR1StripGoesThroughDispatcher() {
        let app = sourceFile("ShellApp.swift") ?? ""
        guard let start = app.range(of: "struct ReadinessStrip: View") else { return expect(false, "the strip") }
        let strip = String(app[start.lowerBound...].prefix(4000))
        expect(strip.contains("MenuBarModel.shareStripItem(model)"), "the strip renders the one item value")
        expect(strip.contains("model.performMenu(item)"), "and clicks it through performMenu (gate, re-check, refusal routing)")
        expect(!strip.contains("cueScreenShareScene("), "never the cue function directly")
        // Behaviour: the strip's item through performMenu cues Preview only; a refusal shows on the Studio line.
        let model = shareMonitorModel(sharing: "8")
        model.scenes.append(SceneDef(id: "x", name: "Cam", layout: "single", layers: [SceneLayer(id: "x-0")]))
        model.previewSceneId = "x"; model.programSceneId = "x"
        guard let item = MenuBarModel.shareStripItem(model) else { return expect(false, "the strip item") }
        model.setSharingForTests(nil)
        model.performMenu(item)
        expectEqual(model.previewSceneId, "x", "re-checked at the click: nobody sharing, nothing cued")
        expectEqual(model.studioCommandStatus, SharePrompt.nobodySharing, "said on the Studio line")
        model.setSharingForTests("8")
        model.performMenu(item)
        expectEqual(model.previewSceneId, "p", "cued to Preview")
        expectEqual(model.programSceneId, "x", "never a Take")
    }

    private static func testR1StripAndRailPresentation() {
        let app = sourceFile("ShellApp.swift") ?? ""
        func body(_ type: String) -> String {
            guard let start = app.range(of: "struct \(type): View") else { return "" }
            let tail = app[start.upperBound...]
            let end = tail.range(of: "\n}\n")?.lowerBound ?? tail.endIndex
            return String(tail[..<end])
        }
        let strip = body("ReadinessStrip"), rail = body("SceneRail")
        let texts = strip.components(separatedBy: "Text(").count - 1
        expect(texts >= 5, "the strip's texts (\(texts))")
        expectEqual(strip.components(separatedBy: ".lineLimit(1)").count - 1, texts, "every Text in the strip is one line")
        expect(strip.contains(".help(message)") && strip.contains(".accessibilityLabel(message)"),
               "the readiness message: full sentence as tooltip and VoiceOver label")
        expect(strip.contains(".help(prompt.text)") && strip.contains(".accessibilityLabel(prompt.text)"), "the prompt too")
        expect(strip.contains(".accessibilityHint(item.reason ?? \"\")"), "a dimmed button's reason is its hint")
        expect(rail.contains("\"Program: \\(reason)\"") && rail.contains("\"Preview: \\(reason)\""),
               "the rail lines read Program: / Preview: for VoiceOver")
    }

    @MainActor
    private static func testR1HoldUnknownWhileCoreDown() {
        let model = shareMonitorModel(sharing: nil)
        let holding: JSONObject = ["screenShare": ["holding": true, "heldSceneId": "p"] as JSONObject]
        model.applySnapshotForTesting(holding)
        expect(model.screenShareHoldsScene("p"), "precondition: holding on Program")
        model.handleBridgeStatus(.exited(code: 9))
        expect(!model.screenShareHoldsScene("p"), "core down: the hold is unknown, never claimed")
        expect(model.screenShareHold == nil, "unknown, not 'released'")
        expectEqual(model.layerSourceName(model.scenes[0].layers[0]), "Screen share · nobody sharing", "the card stops saying held")
        model.applySnapshotForTesting(["meetingState": "idle"])
        expect(model.screenShareHold == nil, "a snapshot without the node keeps it unknown")
        model.applySnapshotForTesting(holding)
        expect(model.screenShareHoldsScene("p"), "after a respawn it recovers from the unconditional node")
        model.handleBridgeStatus(.failed("gone"))
        expect(model.screenShareHold == nil, "a failed core: unknown too")
    }

    @MainActor
    private static func testR1RailSaysBlankShareLayer() {
        let model = shareMonitorModel(sharing: nil)
        let sentence = "Scene p: nobody is sharing a screen, so its screen share layer is blank."
        expectEqual(model.busBlankReasons.program, sentence, "a blank share layer on air is said on the rail")
        expectEqual(model.busBlankReasons.preview, "Scene v: nobody is sharing a screen, so its screen share layer is blank.",
                    "and on Preview")
        model.setSharingForTests("8")
        expect(model.busBlankReasons.program == nil, "someone sharing: nothing to say")
        model.setSharingForTests(nil)
        model.applySnapshotForTesting(["screenShare": ["holding": true, "heldSceneId": "p"] as JSONObject])
        expect(model.busBlankReasons.program == nil, "held picture on Program: not blank")
        expectEqual(model.busBlankReasons.preview, "Scene v: nobody is sharing a screen, so its screen share layer is blank.",
                    "Preview is not the held scene")
    }

    @MainActor
    private static func testR1BusReasonsComputedOnce() {
        let model = shareMonitorModel(sharing: nil)
        let start = model.busBlankReasonComputationsForTesting
        _ = model.busBlankReasons; _ = model.busBlankReasons; _ = model.busBlankReasons
        expectEqual(model.busBlankReasonComputationsForTesting, start + 1, "read three times, computed once")
        model.roster[0].talking.toggle()
        _ = model.busBlankReasons
        expectEqual(model.busBlankReasonComputationsForTesting, start + 1, "a talking flag (meter-rate churn) recomputes nothing")
        model.setSharingForTests("8")
        _ = model.busBlankReasons
        expectEqual(model.busBlankReasonComputationsForTesting, start + 2, "a sharer change recomputes once")
        model.previewSceneId = "p"
        _ = model.busBlankReasons
        expectEqual(model.busBlankReasonComputationsForTesting, start + 3, "a bus change recomputes once")
        let app = sourceFile("ShellApp.swift") ?? ""
        expect(!app.contains("blankSceneReason("), "the view body never builds routes; it reads model.busBlankReasons")
        expect(app.contains("model.busBlankReasons"), "the rail reads the cached reasons")
    }

    @MainActor
    private static func testR1ShareCueRefusedDuringTake() {
        let core = FakeTakeCore()
        let model = takeModel(core)                       // Program s2, Preview s1
        model.roster = [RosterParticipant.forTests(id: "8", name: "Jordan", sharingScreen: true)]
        model.scenes[2].layers = [SceneLayer(id: "s3-share", target: .screenShare)]
        model.selectedTab = .studio
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        core.hold = true
        let box = runTake(model, wait: false)
        spin(until: { model.takeInFlight }, limit: 3)
        expect(model.takeInFlight, "precondition: a Take is in flight")
        let preview = model.previewSceneId
        expectEqual(model.cueScreenShareScene(promisedSceneId: "s3"), AppModel.takeRunning, "strip/menu cue refused")
        expectEqual(model.previewSceneId, preview, "Preview not moved under the Take's rollback")
        model.takeStatus = ""
        model.performMenuBar(.on("Cue screen share scene", .shareCue(sceneId: "s3")), invocation: .pointer)
        expectEqual(model.previewSceneId, preview, "the menu bar path too")
        expectEqual(model.takeStatus, AppModel.takeRunning, "said on the footer")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)
    }

    @MainActor
    private static func testR1ShareSentences() {
        let share = SceneSources.entries(shareMonitorModel(sharing: nil), sceneId: "v").first
        expectEqual(SourceMenu.items(share!.context).first?.shownTitle, "Edit source… — Shows whoever is sharing a screen",
                    "a share layer's dimmed items give the share reason, not the role/live-rule one")
        expectEqual(LayerTarget.resolve(.screenShare, slotNumber: 3, slots: [], roster: [], roles: [:]).warning,
                    "Layer 3: nobody is sharing a screen.", "the card says nobody is sharing")
        let model = shareMonitorModel(sharing: "8")
        expectEqual(MenuBarModel.screenShareCue(model).last?.title, "Cue screen share scene", "sentence case, the scene verb Cue")
        expectEqual(MenuBarModel.selectSourceFirst, "Select a source first", "a short dimmed label: no period")
        expectEqual(MenuBarModel.selectAudioChannelFirst, "Select an audio channel first", "no period")
    }
}
