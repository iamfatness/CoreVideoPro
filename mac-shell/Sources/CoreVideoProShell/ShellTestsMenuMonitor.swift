// C18a Lane 5: the Program / Preview menus (the layer under the pointer), the pointer menu host's pure
// policy, the Source and Audio menu-bar menus, and the every-surface sweep. Menus are pure values; nothing
// here asserts a SwiftUI view.

import AppKit
import Foundation

extension ShellTests {

    @MainActor
    static var menuMonitorCases: [(String, () -> Void)] {
        [
            ("menu-monitor/hit-test-geometry", testMonitorHitGeometry),
            ("menu-monitor/hit-test-pop-out-aspect", testMonitorHitPopoutAspect),
            ("menu-monitor/scene-sources", testMonitorSceneSources),
            ("menu-monitor/rule-layers-have-no-source", testMonitorRuleLayers),
            ("menu-monitor/builder-states", testMonitorMenuStates),
            ("menu-monitor/pop-out-dims-what-needs-the-console", testMonitorPopoutDims),
            ("menu-monitor/promises-are-rechecked-at-the-click", testMonitorPromises),
            ("menu-monitor/pointer-policy", testPointerPolicy),
            ("menu-monitor/pointer-host-builds-at-the-click", testPointerHostMenu),
            ("menu-monitor/actions", testMonitorActions),
            ("menu-monitor/stale-promise-does-nothing", testMonitorStalePromises),
            ("menu-monitor/pop-out-never-asks-the-confirm", testMonitorPopoutNeverConfirms),
            ("menu-monitor/host-wiring", testPointerHostWiring),
        ]
    }

    // ── fixtures ─────────────────────────────────────────────────────────────

    /// The real scene fixture with Dana (zoom 101) on Input 1 and Camera A on Input 2, through the real mutator.
    @MainActor
    static func monitorModel() -> AppModel {
        let model = sceneEditModel()          // Program s2 (two-up, no layers), Preview s1 (one layer on slot 2)
        model.openSourceGradeWindow = { _ in }
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        model.assignSlot(2, kind: "capture", sourceId: "cam-a", name: "Camera A")
        return model
    }

    private static func near(_ a: Double?, _ b: Double) -> Bool { a.map { abs($0 - b) < 1e-9 } ?? false }

    /// An item by position, or an empty placeholder (so a short menu fails a check instead of trapping).
    private static func at(_ items: [MenuItemModel], _ index: Int) -> MenuItemModel {
        items.indices.contains(index) ? items[index] : MenuItemModel(title: "<missing \(index)>")
    }

    private static func shownTitles(_ items: [MenuItemModel]) -> [String] { items.map(\.shownTitle) }

    private static func flatMonitor(_ items: [MenuItemModel]) -> [MenuItemModel] {
        items.flatMap { [$0] + flatMonitor($0.children ?? []) }
    }

    // ── Task 14 ──────────────────────────────────────────────────────────────

    private static func testMonitorHitGeometry() {
        // The picture is the canvas aspect-fit inside the cell: a wider cell is pillarboxed, a taller one letterboxed.
        let wide = SceneHitTest.contentPoint(nx: 0.5, ny: 0.5, viewAspect: 2.0)
        expect(near(wide?.x, 0.5) && near(wide?.y, 0.5), "centre maps to centre")
        expect(SceneHitTest.contentPoint(nx: 0.02, ny: 0.5, viewAspect: 2.0) == nil, "in the side bar: no picture")
        let edge = SceneHitTest.contentPoint(nx: (1 - (16.0 / 9.0) / 2.0) / 2, ny: 0, viewAspect: 2.0)
        expect(near(edge?.x, 0), "the picture's left edge is x 0")
        expect(SceneHitTest.contentPoint(nx: 0.5, ny: 0.02, viewAspect: 1.0) == nil, "letterboxed top bar")
        let tall = SceneHitTest.contentPoint(nx: 0.25, ny: 0.5, viewAspect: 1.0)
        expect(near(tall?.x, 0.25) && near(tall?.y, 0.5), "a letterboxed cell keeps x and centres y")
        expect(SceneHitTest.contentPoint(nx: 0.5, ny: 0.5, viewAspect: 0) == nil, "bad aspect")
        expect(SceneHitTest.contentPoint(nx: 0.5, ny: 0.5, viewAspect: .nan) == nil, "not a number")
        expect(SceneHitTest.contentPoint(nx: 1.2, ny: 0.5, viewAspect: 16.0 / 9.0) == nil, "outside the cell")
        // A 9:16 canvas in a 16:9 cell is pillarboxed hard.
        expect(SceneHitTest.contentPoint(nx: 0.2, ny: 0.5, viewAspect: 16.0 / 9.0, canvasAspect: 9.0 / 16.0) == nil,
               "a vertical canvas leaves wide bars")

        // Layers in the order the compositor draws them (first drawn = bottom); the topmost containing the point wins.
        let full = MonitorRect(x: 0, y: 0, w: 1, h: 1), pip = MonitorRect(x: 0.68, y: 0.68, w: 0.28, h: 0.28)
        expectEqual(SceneHitTest.topmostIndex(rects: [full, pip], occluders: [], x: 0.2, y: 0.2), 0, "only the full-frame layer")
        expectEqual(SceneHitTest.topmostIndex(rects: [full, pip], occluders: [], x: 0.8, y: 0.8), 1,
                    "overlapping layers: the one drawn on top")
        expectEqual(SceneHitTest.topmostIndex(rects: [pip, full], occluders: [], x: 0.8, y: 0.8), 1,
                    "the same two the other way round: still the topmost, not the smaller")
        expectEqual(SceneHitTest.topmostIndex(rects: [pip], occluders: [], x: 0.2, y: 0.2), nil, "empty space: no layer")
        expectEqual(SceneHitTest.topmostIndex(rects: [full, nil], occluders: [], x: 0.8, y: 0.8), 0,
                    "a layer that is not drawn is never hit")
        expectEqual(SceneHitTest.topmostIndex(rects: [full, pip], occluders: [MonitorRect(x: 0.75, y: 0.75, w: 0.1, h: 0.1)],
                                              x: 0.8, y: 0.8), nil,
                    "something drawn above every layer (the logo bug): no layer is named")
    }

    @MainActor
    private static func testMonitorHitPopoutAspect() {
        // The same picture point, through the multiview's PVW cell and the pop-out's differently sized panes.
        let model = monitorModel()
        let target = (x: 0.35, y: 0.5)                  // inside s1's only layer (0.1, 0.2, 0.5, 0.6)
        func viewPoint(_ aspect: Double) -> (x: Double, y: Double) {
            // Inverse of the fit, for building fixtures only.
            let canvas = 16.0 / 9.0
            if aspect > canvas { let pw = canvas / aspect; return ((1 - pw) / 2 + target.x * pw, target.y) }
            let ph = aspect / canvas
            return (target.x, (1 - ph) / 2 + target.y * ph)
        }
        for (name, aspect) in [("multiview cell 480x270", 480.0 / 270.0), ("pop-out pane 900x506", 900.0 / 506.25),
                               ("pop-out stretched wide 1000x450", 1000.0 / 450.0), ("narrow pane 400x400", 1.0)] {
            let c = MonitorMenu.context(model, isProgram: false, point: viewPoint(aspect), viewAspect: aspect)
            expectEqual(c.hit?.layerId, "s1-layer-0", "\(name): the same layer under the pointer")
        }
        let bar = MonitorMenu.context(model, isProgram: false, point: (x: 0.01, y: 0.5), viewAspect: 1000.0 / 450.0)
        expect(bar.hit == nil, "a point in the pop-out's pillarbox bar names nothing")
    }

    @MainActor
    private static func testMonitorSceneSources() {
        let model = monitorModel()
        let s1 = SceneSources.entries(model, sceneId: "s1")
        expectEqual(s1.count, 1, "s1: one layer")
        expectEqual(s1.first?.context.sourceId, "capture:cam-a", "s1's layer shows Camera A, by its canonical id")
        expectEqual(s1.first?.layerId, "s1-layer-0", "by its layer id")
        expectEqual(s1.first?.rect, MonitorRect(x: 0.1, y: 0.2, w: 0.5, h: 0.6), "with its rect")
        expectEqual(s1.first?.context.sceneId, "s1", "removable from s1")
        expectEqual(s1.first?.title, model.layerSourceName(model.scenes[0].layers[0]), "named by the one naming function")

        // s2 is a preset with no layers, on Program: the cells it shows, in draw order; reading never seeds.
        let s2 = SceneSources.entries(model, sceneId: "s2")
        expectEqual(s2.map(\.context.sourceId), ["zoom:101", "capture:cam-a"], "s2: slot order, as buildRoutes fills it")
        expectEqual(s2.map(\.layerId), ["s2-layer-0", "s2-layer-1"], "the ids the editor would seed")
        expect(s2.allSatisfy { $0.context.sceneOnProgram }, "s2 is on Program")
        expect(model.scenes[1].layers.isEmpty, "reading never seeds")
        let seeded = AppModel.seedLayers(sceneId: "s2", layout: "two-up",
                                         inShow: model.slots.filter { $0.kind != "unassigned" && $0.inShow && !$0.offline })
        model.ensureLayers(for: "s2")
        expectEqual(model.scenes[1].layers, seeded, "ensureLayers seeds exactly seedLayers")

        // A one-up cue: the source captured at cue time, full frame, not removable (no scene layer).
        model.previewMultiviewSlot(1)
        let solo = SceneSources.entries(model, sceneId: model.previewSceneId)
        expectEqual(solo.map(\.context.sourceId), ["zoom:101"], "one-up: its cued source")
        expectEqual(solo.first?.rect, MonitorRect(x: 0, y: 0, w: 1, h: 1), "full frame")
        expect(solo.first?.context.sceneId == nil && solo.first?.layerId == nil, "not removable")

        // A Tiles scene: the wall owns it; no layer sources.
        model.newTilesScene()
        expectEqual(SceneSources.entries(model, sceneId: model.previewSceneId).count, 0, "Tiles: none")

        // An overlay still is still a layer: named by its asset, never offered as a Show Input.
        let asset = MediaAsset(id: "logo", name: "Logo", kind: "image", relativePath: "logo.png", filePath: "/tmp/logo.png",
                               naturalWidth: 100, naturalHeight: 100)
        model.mediaAssets = [asset]
        model.scenes[0].layers.append(SceneLayer(id: "s1-overlay", target: .activeSpeaker, x: 0.8, y: 0.8, width: 0.1,
                                                 height: 0.1, mediaAssetId: "logo"))
        let withOverlay = SceneSources.entries(model, sceneId: "s1")
        expectEqual(withOverlay.map(\.title), [model.layerSourceName(model.scenes[0].layers[0]), "Logo"], "the overlay is listed")
        guard withOverlay.count == 2 else { return expect(false, "two entries with the overlay") }
        let overlayItems = SourceMenu.items(withOverlay[1].context).map(\.shownTitle)
        expectEqual(overlayItems.first, "Edit source… — Not on a Show Input", "an overlay is not a Show Input")
        expectEqual(overlayItems.last, "Remove from scene…", "but it can be removed from the scene")
        // An overlay whose still left the bin is not drawn (buildRoutes sends nothing): listed, never hit.
        model.mediaAssets = []
        expect(SceneSources.entries(model, sceneId: "s1").last?.drawn == false, "a missing still is not drawn")
    }

    @MainActor
    private static func testMonitorRuleLayers() {
        let model = sceneEditModel()
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        // s3 is a pip preset: cell 0 takes the one in-show slot, cell 1 follows the active speaker.
        let s3 = SceneSources.entries(model, sceneId: "s3")
        expectEqual(s3.count, 2, "two cells")
        guard s3.count == 2 else { return }
        let rule = s3[1]
        expect(rule.context.sourceId == nil, "the active-speaker cell names no source")
        expectEqual(rule.title, "Active speaker", "named by layerSourceName")
        let shown = SourceMenu.items(rule.context).map(\.shownTitle)
        expectEqual(Array(shown.prefix(2)), ["Edit source… — Follows a role or live rule", "Send to Preview — Follows a role or live rule"],
                    "never Edit source… or Send to Preview for whoever is in it")
        expect(!flatMonitor(SourceMenu.items(rule.context)).contains { item in
            item.action.map { String(describing: $0).contains("101") } ?? false
        }, "no action names the participant who happens to be speaking")

        // Role, screen-share and unsupported targets: layers too, named the same way, never bound to a source.
        model.ensureLayers(for: "s3")
        model.roster = [RosterParticipant(id: "101", name: "Dana", hasVideo: true, muted: false, talking: false, assigned: true)]
        model.updateLayer(sceneId: "s3", layerId: "s3-layer-1") { $0.target = .role("host") }
        model.scenes[2].layers.append(SceneLayer(id: "s3-share", target: .screenShare, x: 0, y: 0, width: 0.2, height: 0.2))
        model.scenes[2].layers.append(SceneLayer(id: "s3-new", target: .unsupported("future"), x: 0.3, y: 0, width: 0.2, height: 0.2))
        let entries = SceneSources.entries(model, sceneId: "s3")
        expectEqual(entries.map(\.title), model.scenes[2].layers.map(model.layerSourceName), "every layer named by layerSourceName")
        for entry in entries.dropFirst() {
            expect(entry.context.sourceId == nil && entry.context.slot == nil, "\(entry.title): no source, no slot")
            expectEqual(SourceMenu.items(entry.context).first?.shownTitle, "Edit source… — Follows a role or live rule",
                        "\(entry.title): dimmed with the rule reason")
            expectEqual(SourceMenu.items(entry.context).last?.shownTitle, "Remove from scene…", "\(entry.title): still removable")
        }
    }

    @MainActor
    private static func testMonitorMenuStates() {
        let model = monitorModel()
        let centre = (x: 0.35, y: 0.5)                    // layer 0 of s1, in a 16:9 cell
        let preview = MonitorMenu.context(model, isProgram: false, point: centre, viewAspect: 16.0 / 9.0)
        let items = MonitorMenu.items(preview)
        let hitTitle = model.layerSourceName(model.scenes[0].layers[0])
        expectEqual(items.map(\.title), ["Take", "Fade to black", "Edit current scene…", "Edit layout here", "", hitTitle,
                                         "Sources in this scene", "", "Multiview layout"], "Preview cell, pointer on a layer")
        guard let hit = preview.hit else { return expect(false, "a hit") }
        expectEqual(at(items, 5).children ?? [], SourceMenu.items(hit.context), "the hit submenu is the source menu for that layer")
        expectEqual(at(items, 6).children?.map(\.title), [hitTitle], "Sources in this scene lists s1's one layer")
        expectEqual(at(items, 0).action, .take, "Take is the one Take"); expectEqual(at(items, 1).action, .fadeToBlack, "FTB")
        expectEqual(at(items, 2).action, .edit(EditLink(kind: .scene, id: "s1")), "Edit current scene… edits the Preview scene")
        expectEqual(at(items, 3).action, .editLayoutHere, "Edit layout here")
        expectEqual(MenuSafety.violations(items), [], "honest about Program")

        let program = shownTitles(MonitorMenu.items(MonitorMenu.context(model, isProgram: true, point: nil, viewAspect: 16.0 / 9.0)))
        expect(!program.contains { $0.hasPrefix("Edit layout here") }, "Program: no Edit layout here")
        expect(program.contains("Edit current scene… — On Program. Cue another scene to edit this one."), "Program is never edited")
        expectEqual(program.filter { $0 == "" }.count, 2, "no pointer (VoiceOver, keyboard): no hit item")

        let barItems = MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.02, y: 0.5), viewAspect: 2.0))
        expectEqual(barItems.count, 8, "a point in the bars: no hit item")

        model.previewSceneId = model.programSceneId
        let same = MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: nil, viewAspect: 16.0 / 9.0))
        expectEqual(at(same, 0).shownTitle, "Take — " + AppModel.takePreviewOnProgram, "Preview == Program: Take dimmed with the Transport reason")
        expectEqual(at(same, 2).shownTitle, "Edit current scene… — On Program. Cue another scene to edit this one.", "the Preview cell shows Program")
        expectEqual(at(same, 3).shownTitle, "Edit layout here — No scene on Preview.", "nothing editable on Preview")

        model.previewMultiviewSlot(1)
        let solo = MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: nil, viewAspect: 16.0 / 9.0))
        expectEqual(at(solo, 2).shownTitle, "Edit current scene… — Manual one-up has no layout to edit.", "one-up: no scene to edit")
        expectEqual(at(solo, 3).shownTitle, "Edit layout here — Manual one-up has no layout to edit.", "one-up: no layout")

        model.newTilesScene()
        let tiles = MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: nil, viewAspect: 16.0 / 9.0))
        expect(tiles.contains { $0.shownTitle == "Sources in this scene — No sources" }, "Tiles on Preview: no sources")
        expectEqual(at(tiles, 3).shownTitle, "Edit layout here — " + AppModel.tilesLayersRefusal, "Tiles: the existing refusal")

        let layouts = MonitorMenu.layoutItems(mode: "grid")
        expectEqual(layouts.map(\.title), ["P/P top", "P/P large", "P/P side", "Grid"], "the Settings names")
        expectEqual(layouts.map(\.checked), [false, false, false, true], "only Grid is ticked")
        expectEqual(MenuBarModel.view(model, commsEnabled: false).last?.children?.map(\.title), layouts.map(\.title),
                    "View > Multiview layout is the same list")
    }

    @MainActor
    private static func testMonitorPopoutDims() {
        let model = monitorModel()
        for window in [PopoutWindow.busMonitor, PopoutWindow.multiview] {
            let items = MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.35, y: 0.5),
                                                              viewAspect: 16.0 / 9.0, window: window))
            let all = flatMonitor(items)
            expect(!all.contains { $0.confirm && $0.enabled }, "\(window): nothing that asks the confirm is offered")
            expect(all.contains { $0.shownTitle == "Remove from scene… — Do this from the console window" },
                   "\(window): Remove from scene… is dimmed with the reason")
            expectEqual(at(items, 3).shownTitle, "Edit layout here — Do this from the console window",
                        "\(window): the layout editor lives in the console")
        }
        let main = flatMonitor(MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.35, y: 0.5),
                                                                     viewAspect: 16.0 / 9.0)))
        expect(main.contains { $0.title == "Remove from scene…" && $0.enabled && $0.confirm }, "the console offers it")
    }

    @MainActor
    private static func testMonitorPromises() {
        let model = monitorModel()
        let items = MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.35, y: 0.5), viewAspect: 16.0 / 9.0))
        expectEqual(at(items, 0).promise, .preview(sceneId: "s1", sourceKey: nil), "Take promises the Preview it was built over")
        expectEqual(at(items, 1).promise, .toggled(false), "Fade to black promises the state it showed")
        expectEqual(at(items, 3).promise, .toggled(false), "Edit layout here too")
        let remove = flatMonitor(items).first { $0.title == "Remove from scene…" }
        expectEqual(remove?.promise, .layer(sceneId: "s1", layerId: "s1-layer-0", source: "slot:2"),
                    "Remove promises the layer by id and what it showed (log form: ids only)")
    }

    // ── Task 15 ──────────────────────────────────────────────────────────────

    private static func mouse(_ type: NSEvent.EventType, x: Double = 0, y: Double = 0,
                              flags: NSEvent.ModifierFlags = []) -> NSEvent? {
        NSEvent.mouseEvent(with: type, location: NSPoint(x: x, y: y), modifierFlags: flags, timestamp: 0,
                           windowNumber: 0, context: nil, eventNumber: 0, clickCount: 1, pressure: 1)
    }

    private static func testPointerPolicy() {
        expect(PointerMenuPolicy.claimsEvent(isRightMouseDown: true, isLeftMouseDown: false, controlHeld: false), "right click / two-finger click")
        expect(PointerMenuPolicy.claimsEvent(isRightMouseDown: false, isLeftMouseDown: true, controlHeld: true), "Control-click")
        expect(!PointerMenuPolicy.claimsEvent(isRightMouseDown: false, isLeftMouseDown: true, controlHeld: false),
               "a plain click passes through (cue, double-click, drag)")
        expect(!PointerMenuPolicy.claimsEvent(isRightMouseDown: false, isLeftMouseDown: false, controlHeld: false), "nothing else")
        expect(PointerMenuPolicy.claims(mouse(.rightMouseDown)), "a real right-mouse-down event")
        expect(PointerMenuPolicy.claims(mouse(.leftMouseDown, flags: .control)), "a real Control-click event")
        expect(!PointerMenuPolicy.claims(mouse(.leftMouseDown)), "a real plain click")
        expect(!PointerMenuPolicy.claims(mouse(.leftMouseDragged)), "a drag")
        expect(!PointerMenuPolicy.claims(mouse(.leftMouseUp)), "a release")
        expect(!PointerMenuPolicy.claims(nil), "no event (mouse moved, cursor update)")

        let p = PointerMenuPolicy.normalised(x: 50, yFromBottom: 75, width: 200, height: 100)
        expect(near(p?.x, 0.25) && near(p?.y, 0.25), "AppKit's origin is bottom-left; the point is top-left")
        expect(PointerMenuPolicy.normalised(x: 50, yFromBottom: 75, width: 0, height: 100) == nil, "zero width")
        expect(PointerMenuPolicy.normalised(x: 50, yFromBottom: 75, width: 200, height: 0) == nil, "zero height")
        expect(PointerMenuPolicy.normalised(x: 250, yFromBottom: 75, width: 200, height: 100) == nil, "outside the bounds")
        // Retina: the same physical spot read in backing pixels at 2x lands on the same normalised point as in points.
        let points = PointerMenuPolicy.normalised(x: 120, yFromBottom: 40, width: 480, height: 270)
        let pixels = PointerMenuPolicy.normalised(backingX: 240, backingYFromBottom: 80, backingScale: 2, width: 480, height: 270)
        expect(near(points?.x, 0.25) && near(pixels?.x, 0.25) && near(points?.y, pixels?.y ?? -1), "2x pixels and points agree")
        expect(PointerMenuPolicy.normalised(backingX: 240, backingYFromBottom: 80, backingScale: 0, width: 480, height: 270) == nil,
               "no scale: nothing")
        expect(near(PointerMenuPolicy.viewAspect(width: 480, height: 270), 16.0 / 9.0), "aspect")
        expectEqual(PointerMenuPolicy.viewAspect(width: 480, height: 0), 0, "no aspect for an empty view")
    }

    @MainActor
    private static func testPointerHostMenu() {
        var asked: [(point: (x: Double, y: Double)?, aspect: Double)] = []
        let view = PointerMenuView(frame: NSRect(x: 0, y: 0, width: 200, height: 100))
        view.accessibilityName = "Preview monitor"
        view.items = { point, aspect in
            asked.append((point, aspect))
            return [.on("Take", .take)]
        }
        expect(asked.isEmpty, "nothing is built before the menu opens (no per-frame work)")
        guard let event = mouse(.rightMouseDown, x: 50, y: 75) else { return expect(false, "synthesized event") }
        let menu = view.menu(for: event)
        expectEqual(menu?.items.map(\.title), ["Take"], "the menu is the model's items")
        expectEqual(asked.count, 1, "built once, at the click")
        expect(near(asked.first?.point?.x, 0.25) && near(asked.first?.point?.y, 0.25), "at the pointer, top-left origin")
        expect(near(asked.first?.aspect, 2), "with the view's aspect")
        expectEqual(view.accessibilityLabel(), "Preview monitor", "it has an accessibility name")
        expect(view.isAccessibilityElement(), "and is an accessibility element")
        expect(view.layer == nil, "it adds no layer of its own (no second presentation surface)")
    }

    @MainActor
    private static func testMonitorActions() {
        let model = monitorModel()
        model.selectedTab = .studio
        func monitorItem(_ title: String, program: Bool = false) -> MenuItemModel? {
            MonitorMenu.items(MonitorMenu.context(model, isProgram: program, point: nil, viewAspect: 16.0 / 9.0))
                .first { $0.title == title }
        }
        guard let layout = monitorItem("Edit layout here") else { return expect(false, "Edit layout here") }
        model.performMenu(layout, window: "main")
        expect(model.studioLayoutEditing, "Edit layout here opens the in-place editor on the Preview scene")
        guard let close = monitorItem("Edit layout here") else { return }
        expect(close.checked && close.enabled, "ticked while editing, and it closes it")
        model.performMenu(close, window: "main")
        expect(!model.studioLayoutEditing, "closed")

        model.previewSceneId = model.programSceneId
        model.dispatchMenu(.editLayoutHere, window: "main")
        expect(!model.studioLayoutEditing, "Preview == Program: nothing to edit")
        expectEqual(model.studioCommandStatus, AppModel.noPreviewSceneMessage, "said on the Studio status line")
        model.studioCommandStatus = ""
        model.dispatchMenu(.editLayoutHere, window: PopoutWindow.busMonitor)
        expect(!model.studioLayoutEditing, "never from a pop-out")

        // Take and Fade to black from a monitor reach the one Take and the one fade.
        let core = FakeTakeCore()
        let live = takeModel(core)
        var takes = 0
        live.takeForTesting = { takes += 1 }
        guard let take = MonitorMenu.items(MonitorMenu.context(live, isProgram: true, point: nil, viewAspect: 16.0 / 9.0)).first
        else { return }
        live.performMenu(take, window: "main")
        expectEqual(takes, 1, "Take from the Program cell is the one Take")
        live.performMenu(take, window: PopoutWindow.busMonitor)
        expectEqual(takes, 2, "and from the pop-out (a click, re-checked at the click)")
        guard let ftb = MonitorMenu.items(MonitorMenu.context(live, isProgram: false, point: nil, viewAspect: 16.0 / 9.0))
            .first(where: { $0.action == .fadeToBlack }) else { return }
        let before = core.bodies.count
        live.performMenu(ftb, window: "main")
        // The fake core answers without a blackout observation, so the one fade function stops at its first
        // refusal: reaching that refusal is the proof it went through `setProgramBlackout`, nothing of its own.
        spin(until: { live.takeStatus == AppModel.ftbUnsupported }, limit: 3)
        expectEqual(live.takeStatus, AppModel.ftbUnsupported, "Fade to black from the Preview cell reaches the one fade")
        expectEqual(core.bodies.count, before + 1, "which polled the core once, as the button does")
    }

    @MainActor
    private static func testMonitorStalePromises() {
        let model = monitorModel()
        model.selectedTab = .studio
        var takes = 0
        model.takeForTesting = { takes += 1 }
        func items() -> [MenuItemModel] {
            MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.35, y: 0.5), viewAspect: 16.0 / 9.0))
        }
        // Take promised the Preview it showed: Preview moved before the click, nothing is taken.
        let take = at(items(), 0)
        model.previewSceneId = "s3"
        model.performMenu(take, window: "main")
        expectEqual(takes, 0, "a Take built over s1 never takes s3")
        expectEqual(model.studioCommandStatus, AppModel.menuPromiseChanged, "and says so where the operator is")

        // Edit layout here promised "closed": it was opened meanwhile, the stale item does not close it.
        model.studioCommandStatus = ""
        let open = at(items(), 3)
        model.toggleStudioLayoutEditing()
        expect(model.studioLayoutEditing, "precondition: opened elsewhere")
        model.performMenu(open, window: "main")
        expect(model.studioLayoutEditing, "the stale item does not do the opposite")
        expectEqual(model.studioCommandStatus, AppModel.menuPromiseChanged, "refused, said once")
        model.toggleStudioLayoutEditing()

        // Remove from scene… promised a layer by id AND what it showed. s3 is an unseeded pip preset: cell 1 holds
        // Input 2 when the menu is built; Input 1 leaves before the click, so that cell would follow the speaker.
        // (A fresh model: opening the editor above seeded s3.)
        let stale = monitorModel()
        stale.selectedTab = .studio
        let removeS3 = flatMonitor(SourceMenu.items(SceneSources.entries(stale, sceneId: "s3")[1].context))
            .first { $0.title == "Remove from scene…" }
        guard let removeS3 else { return expect(false, "Remove from scene… on s3's cell 1") }
        expectEqual(removeS3.promise, .layer(sceneId: "s3", layerId: "s3-layer-1", source: "slot:2"), "fixture: the promise")
        stale.unassignSlot(1)
        stale.performMenu(removeS3, window: "main")
        expect(stale.pendingConfirm == nil, "what the layer shows changed: no confirm")
        expectEqual(stale.studioCommandStatus, AppModel.menuPromiseChanged, "refused where the operator is")
        expect(stale.scenes[2].layers.isEmpty, "nothing removed, nothing seeded")

        // The promise holds: the confirm targets the layer by id, at the position it has now.
        let fresh = monitorModel()
        fresh.selectedTab = .studio
        fresh.scenes[0].layers.insert(SceneLayer(id: "s1-under", target: .activeSpeaker, x: 0, y: 0, width: 1, height: 1), at: 0)
        let remove = flatMonitor(MonitorMenu.items(MonitorMenu.context(fresh, isProgram: false, point: (x: 0.35, y: 0.5),
                                                                       viewAspect: 16.0 / 9.0)))
            .first { $0.title == "Remove from scene…" && $0.promise == .layer(sceneId: "s1", layerId: "s1-layer-0", source: "slot:2") }
        guard let remove else { return expect(false, "the hit layer's Remove (the topmost, s1-layer-0)") }
        fresh.scenes[0].layers.remove(at: 0)                // the list shifts under the menu: index 1 becomes 0
        fresh.performMenu(remove, window: "main")
        expectEqual(fresh.pendingConfirm?.target, "s1-layer-0", "the confirm follows the layer id")
        expectEqual(fresh.pendingConfirm?.action, .sourceRemoveFromScene(sceneId: "s1", layerIndex: 0), "at its current position")
        fresh.confirmPending()
        expect(!fresh.scenes[0].layers.contains { $0.id == "s1-layer-0" }, "that layer, and only it, is removed")
    }

    @MainActor
    private static func testMonitorPopoutNeverConfirms() {
        let model = monitorModel()
        // Even an enabled confirm item handed in from a pop-out (a stale build) never opens a confirm there.
        var remove = MenuItemModel.on("Remove from scene…", .sourceRemoveFromScene(sceneId: "s1", layerIndex: 0))
        remove.confirm = true
        for window in [PopoutWindow.busMonitor, PopoutWindow.multiview, PopoutWindow.audioMixer] {
            model.performMenu(remove, window: window)
            expect(model.pendingConfirm == nil, "\(window): no confirm (no host there)")
        }
        expectEqual(model.takeStatus, PopoutMenuRule.consoleOnlyReason, "said on the console footer")
        expectEqual(model.scenes[0].layers.count, 1, "nothing removed")
    }

    private static func testPointerHostWiring() {
        let shell = sourceFile("ShellApp.swift") ?? ""
        let canvas = functionBody(named: "struct MultiviewerCanvas: View {", in: "ShellApp.swift") ?? ""
        expect(canvas.contains("MonitorPointerMenu("), "the multiview's PGM / PVW cells carry the pointer menu")
        expect(canvas.contains("isBus") || canvas.contains("tile.role == \"pgm\""), "only on the bus cells")
        expect(canvas.contains(".onTapGesture") && canvas.contains("DragGesture(minimumDistance: 8"),
               "the source tiles keep their click and drag")
        let popout = functionBody(named: "struct BusMonitorPopout: View {", in: "ShellApp.swift") ?? ""
        expect(popout.contains("MonitorPointerMenu("), "the Program / Preview pop-out panes carry it")
        let monitor = functionBody(named: "struct MonitorPointerMenu: View {", in: "ShellApp.swift") ?? ""
        expect(monitor.contains("PointerMenuHost(") && monitor.contains("model.performMenu($0, window: window)"),
               "one host, every choice through performMenu with its window")
        expect(popout.contains("PopoutWindow.busMonitor"), "with the pop-out's window id")
        expect(shell.contains("MonitorMenu.items(MonitorMenu.context("), "items from the pure builder")
        let host = sourceFile("ContextMenuRendering.swift") ?? ""
        let view = functionBody(named: "final class PointerMenuView: NSView {", in: "ContextMenuRendering.swift") ?? ""
        expect(view.contains("PointerMenuPolicy.claims(NSApp"), "hitTest claims only right / Control clicks")
        expect(!view.contains("Timer") && !view.contains("CADisplayLink") && !view.contains("wantsLayer"),
               "no per-frame work, no layer of its own")
        expect(view.contains("setAccessibilityLabel") || view.contains("accessibilityLabel"), "an accessibility name")
        expect(host.contains("accessibilityPerformShowMenu"), "VoiceOver can open it (VO-Shift-M)")
    }
}
