// C18a Lane 5: the Program / Preview menus (the layer under the pointer), the pointer menu host's pure
// policy, the Source and Audio menu-bar menus, and the every-surface sweep. Menus are pure values; nothing
// here asserts a SwiftUI view.

import AppKit
import CoreFoundation
import Foundation

extension ShellTests {

    @MainActor
    static var menuMonitorCases: [(String, () -> Void)] {
        [
            ("menu-monitor/operator-timer-continues-while-tracking", testOperatorTimerContinuesWhileTracking),
            ("menu-monitor/preview-surface-replacement", testPreviewSurfaceReplacement),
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
            ("menu-monitor/menu-bar-source-audio", testMenuBarSourceAudio),
            ("menu-monitor/menu-bar-source-audio-installed", testMenuBarSourceAudioInstalled),
            ("menu-monitor/safety-every-surface", testSafetyEverySurface),
            ("menu-monitor/every-action-is-dispatched", testEveryActionDispatched),
            ("menu-monitor/sweep-fix-edit-refusal-shows-where-the-operator-is", testEditRefusalWhereOperatorIs),
            ("menu-monitor/r1-picture-rect-geometry", testR1PictureRect),
            ("menu-monitor/r1-chrome-and-surface-share-one-container", testR1OneContainer),
            ("menu-monitor/r1-stale-remove-never-seeds-program", testR1StaleRemoveNeverSeedsProgram),
            ("menu-monitor/r1-menu-bar-names-its-target", testR1MenuBarNamesTarget),
            ("menu-monitor/r1-transport-ftb-promise", testR1TransportFtbPromise),
            ("menu-monitor/r1-remove-action-carries-the-layer-id", testR1RemoveCarriesLayerId),
            ("menu-monitor/r1-blank-layer-never-wins-the-hit", testR1BlankLayerNeverWins),
            ("menu-monitor/r1-stale-refusal-logs-ids", testR1StaleRefusalLogsIds),
            ("menu-monitor/r2-pop-out-clock-on-the-picture", testR2ClockOnPicture),
            ("menu-monitor/r2-rename-and-grade-follow-the-source", testR2RenameGradeFollowSource),
        ]
    }

    @MainActor
    private static func testOperatorTimerContinuesWhileTracking() {
        // A headless shell test has no open menu to register AppKit's tracking mode.
        let trackingMode = RunLoop.Mode.eventTracking
        CFRunLoopAddCommonMode(CFRunLoopGetMain(), CFRunLoopMode(trackingMode.rawValue as CFString))
        let ticks = Box<Int>()
        ticks.value = 0
        let timer = Timer.scheduledForOperatorUpdates(withTimeInterval: 0.01) { _ in
            ticks.value = (ticks.value ?? 0) + 1
        }
        defer { timer.invalidate() }
        let deadline = Date().addingTimeInterval(0.25)
        while (ticks.value ?? 0) == 0 && Date() < deadline {
            _ = RunLoop.main.run(mode: trackingMode, before: deadline)
        }
        expect((ticks.value ?? 0) > 0, "operator updates keep running while AppKit tracks a menu")
    }

    @MainActor
    private static func testPreviewSurfaceReplacement() {
        let model = monitorModel()
        model.handleEventForTesting(["type": "preview-shared-texture",
                                     "iosurfaceId": NSNumber(value: 101)])
        expectEqual(model.previewSurfaceId, 101, "legacy Preview event supplies the surface")
        model.handleEventForTesting(["type": "preview-shared-texture",
                                     "texture": ["iosurfaceId": NSNumber(value: 102),
                                                 "width": 1280, "height": 720]])
        expectEqual(model.previewSurfaceId, 102, "native replacement uses the nested texture")
        model.handleEventForTesting(["type": "preview-shared-texture", "texture": ["width": 1280]])
        expectEqual(model.previewSurfaceId, 102, "an event without a surface keeps the current Preview")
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
        // #1335/#1340: the on-air scene is never seeded (it would change Program's route ids); off air it seeds exactly.
        model.ensureLayers(for: "s2")
        expect(model.scenes[1].layers.isEmpty, "ensureLayers never seeds the Program scene")
        let offAir = monitorModel()
        offAir.programSceneId = "s1"
        offAir.ensureLayers(for: "s2")
        expectEqual(offAir.scenes[1].layers, seeded, "ensureLayers seeds exactly seedLayers")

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
            // A screen-share layer gives its own reason (C03 review round 1); role and unknown targets the rule one.
            let reason = entry.layerId == "s3-share" ? SourceMenu.shareLayerReason : SourceMenu.ruleLayerReason
            expectEqual(SourceMenu.items(entry.context).first?.shownTitle, "Edit source… — \(reason)",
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
        // Retina: the host converts the event to view POINTS (`convert(_:from:)`) and divides by bounds in points, so
        // the backing scale never enters (pointer-host-builds-at-the-click drives that path with a real event).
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
        expectEqual(fresh.pendingConfirm?.action, .sourceRemoveFromScene(sceneId: "s1", layerIndex: 0, layerId: "s1-layer-0"),
                    "at its current position, carrying its id")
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

    // ── Task 16 ──────────────────────────────────────────────────────────────

    @MainActor
    private static func testMenuBarSourceAudio() {
        let model = monitorModel()
        model.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
        // Nothing chosen: the same items, dimmed with the reason, acting on nothing (review round 1, I3).
        expectEqual(MenuBarModel.source(model).map(\.shownTitle),
                    ["Edit source…", "Send to Preview", "Rename", "Grade…", "Audio…", "ISO record"].map { "\($0) — Select a source first" },
                    "no source selected")
        expect(MenuBarModel.source(model).allSatisfy { !$0.enabled && $0.action == nil }, "dimmed, no action")
        expectEqual(MenuBarModel.audio(model).map(\.shownTitle),
                    ["Edit processing…", "Mute (Program audio)", "Solo (Program audio)", "Lip Sync…", "Route"]
                        .map { "\($0) — Select an audio channel first" }, "no channel selected")
        expect(MenuBarModel.audio(model).allSatisfy { !$0.enabled && $0.action == nil }, "dimmed, no action")
        // Never the first-strip fallback: the menu acts only on a strip the operator chose.
        expect(model.effectiveAudioStrip != nil, "precondition: the console's fallback strip exists")
        expect(MenuBarModel.audio(model).allSatisfy { $0.action == nil }, "the fallback strip is not the menu's")

        model.sourcesWorkspace.selectedSlotId = 1
        model.selectAudioStrip("101")
        func actions(_ items: [MenuItemModel]) -> [MenuAction?] { flatMonitor(items).map(\.action) }
        expectEqual(actions(Array(MenuBarModel.source(model).dropFirst(2))),
                    actions(SourceMenu.items(SourceMenu.context(model, slot: model.slots[0]))),
                    "Source menu: the source row's actions for the selected input, after its name")
        guard let strip = AudioStripMenu.context(model, stripId: "101") else { return expect(false, "strip context") }
        expectEqual(actions(Array(MenuBarModel.audio(model).dropFirst(2))), actions(AudioStripMenu.items(strip)),
                    "Audio menu: the strip menu's actions for the selected channel, after its name")
        model.strips = []
        expect(MenuBarModel.audio(model).allSatisfy { $0.action == nil && $0.reason == MenuBarModel.selectAudioChannelFirst },
               "a strip that went away")
        model.sourcesWorkspace.selectedSlotId = 99
        expect(MenuBarModel.source(model).allSatisfy { $0.action == nil && $0.reason == MenuBarModel.selectSourceFirst },
               "a slot that does not exist")
        let all = MenuBarModel.all(model)
        expectEqual(all.count, 6, "View, Transport, Scene, Source, Audio, Window")
        guard all.count == 6 else { return }
        expectEqual(all[3], MenuBarModel.source(model), "Source is the fourth"); expectEqual(all[4], MenuBarModel.audio(model), "Audio the fifth")
    }

    private static func testMenuBarSourceAudioInstalled() {
        let commands = sourceFile("MenuBarCommands.swift") ?? ""
        expect(commands.contains("CommandMenu(\"Source\")") && commands.contains("MenuBarModel.source(model)"), "Source menu installed")
        expect(commands.contains("CommandMenu(\"Audio\")") && commands.contains("MenuBarModel.audio(model)"), "Audio menu installed")
        expectEqual(commands.components(separatedBy: "model.performMenuBar($0)").count - 1, 5,
                    "every installed menu goes through performMenuBar (the one key gate)")
    }

    /// One row of the every-surface table: a menu item as a surface offers it, with the rules it is held to.
    struct SweepRow {
        let surface: String
        let window: String
        let tab: StudioTab
        let origin: MenuOrigin
        let item: MenuItemModel
    }

    @MainActor
    static func sweepModel() -> AppModel {
        let model = monitorModel()                     // Program s2, Preview s1, idle s3; Dana on 1, Camera A on 2
        model.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: ""),
                        AudioStrip(id: "capture:cam-a", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
        model.selectOrRouteSend(source: "101", bus: "master")
        model.multiviewTiles = [
            MultiviewTile(id: "pgm", label: "PROGRAM", role: "pgm", tally: "pgm", activeSpeaker: false, x: 0, y: 0, w: 0.5, h: 0.5),
            MultiviewTile(id: "pvw", label: "PREVIEW", role: "pvw", tally: "pvw", activeSpeaker: false, x: 0.5, y: 0, w: 0.5, h: 0.5),
            MultiviewTile(id: "zoom:101", label: "Dana", role: "source", tally: "none", activeSpeaker: false, x: 0, y: 0.5, w: 0.25, h: 0.25),
            MultiviewTile(id: "capture:cam-a", label: "Camera A", role: "source", tally: "none", activeSpeaker: false,
                          x: 0.25, y: 0.5, w: 0.25, h: 0.25),
        ]
        model.sourcesWorkspace.selectedSlotId = 1
        model.selectAudioStrip("101")
        return model
    }

    /// Every menu on the Mac, built from the model the way each surface builds it (the window and tab it is in).
    @MainActor
    static func sweepRows(_ model: AppModel) -> [SweepRow] {
        var rows: [SweepRow] = []
        func add(_ surface: String, _ window: String, _ tab: StudioTab, _ origin: MenuOrigin, _ items: [MenuItemModel]) {
            func walk(_ items: [MenuItemModel]) {
                for item in items where !item.isSeparator {
                    if let children = item.children { walk(children) } else { rows.append(SweepRow(surface: surface, window: window, tab: tab, origin: origin, item: item)) }
                }
            }
            walk(items)
        }
        for scene in model.railScenes {
            add("Scene rail row", "main", .studio, .contextMenu, SceneMenu.items(SceneMenu.context(model, sceneId: scene.id)))
        }
        for slot in model.slots {
            add("Sources row", "main", .sources, .contextMenu, SourceMenu.items(SourceMenu.context(model, slot: slot)))
        }
        for tile in model.multiviewTiles where tile.role == "source" {
            add("Multiview source tile", "main", .studio, .contextMenu, SourceMenu.tileItems(SourceMenu.context(model, tile: tile)))
            add("Multiview pop-out source tile", PopoutWindow.multiview, .studio, .contextMenu,
                SourceMenu.tileItems(SourceMenu.context(model, tile: tile, window: PopoutWindow.multiview)))
        }
        // The monitors, with the pointer on a layer (s1's only layer for Preview; s2's first cell for Program).
        for (surface, window) in [("PGM / PVW cell", "main"), ("Multiview pop-out PGM / PVW cell", PopoutWindow.multiview),
                                  ("Program / Preview pop-out", PopoutWindow.busMonitor)] {
            add(surface + " (Program)", window, .studio, .contextMenu,
                MonitorMenu.items(MonitorMenu.context(model, isProgram: true, point: (x: 0.2, y: 0.5), viewAspect: 16.0 / 9.0, window: window)))
            add(surface + " (Preview)", window, .studio, .contextMenu,
                MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.35, y: 0.5), viewAspect: 16.0 / 9.0, window: window)))
        }
        for strip in model.strips {
            guard let context = AudioStripMenu.context(model, stripId: strip.id) else { continue }
            add("Audio chip / strip", "main", .audio, .contextMenu, AudioStripMenu.items(context))
            add("Audio Mixer pop-out strip", PopoutWindow.audioMixer, .audio, .contextMenu, AudioStripMenu.items(context))
        }
        let bar = MenuBarModel.all(model)
        for (index, name) in ["View", "Transport", "Scene", "Source", "Audio", "Window (model only)"].enumerated() {
            add("Menu bar > " + name, "main", .sources, .menuBar, bar.indices.contains(index) ? bar[index] : [])
        }
        return rows
    }

    static func sweepCaseName(_ action: MenuAction) -> String {
        String(String(describing: action).prefix { $0 != "(" })
    }

    private static func refusalLineName(_ line: MenuNoticeLine) -> String {
        switch line {
        case .footer: return "console footer"
        case .studioStatus: return "Studio status line"
        case .gradeNotice: return "grade notice (Sources)"
        case .sceneEditMessage: return "scene message (rail / Scenes)"
        }
    }

    /// The table for the report: one line per surface and action, deduplicated.
    @MainActor
    static func sweepTable(_ rows: [SweepRow]) -> String {
        var seen = Set<String>()
        var lines = ["| Surface | Item | Action | Enabled in the fixture | Confirm | Changes on air | Key rule | Refusal shows on |",
                     "|---|---|---|---|---|---|---|---|"]
        for row in rows {
            guard let action = row.item.action else {
                let line = "| \(row.surface) | \(row.item.shownTitle) | none (sentence) | no | no | no | n/a | n/a |"
                if seen.insert(line).inserted { lines.append(line) }
                continue
            }
            let rule = MenuActionRules.rule(action)
            let enabled = row.item.enabled ? "yes" : "no: " + (row.item.reason ?? "")
            let key: String
            switch rule.key {
            case .studioConsole: key = "Studio tab, console window, not typing"
            case .console: key = "console window, not typing"
            case .notWhileTyping: key = "not while typing"
            case .never: key = "no key equivalent"
            case .open: key = "none"
            }
            let refusal = refusalLineName(MenuNotice.line(action: action, origin: row.origin, window: row.window, tab: row.tab))
            let confirm = row.item.confirm ? (row.window == "main" ? "yes (in-window)" : "dimmed: no host") : "no"
            let line = "| \(row.surface) | \(row.item.title) | \(sweepCaseName(action)) | \(enabled) | \(confirm) | "
                + "\(rule.changesOnAir ? (rule.changesProgram ? "Program" : (rule.changesProgramAudio ? "Program audio" : "yes")) : "no") | "
                + "\(key)\(rule.refusesRepeat ? "; held key never repeats" : "") | \(refusal) |"
            if seen.insert(line).inserted { lines.append(line) }
        }
        return lines.joined(separator: "\n")
    }

    @MainActor
    private static func testSafetyEverySurface() {
        let model = sweepModel()
        let rows = sweepRows(model) + shareSweepRows()      // + the share lane's Scene menu item and strip button
        expect(rows.count > 150, "every surface contributed (\(rows.count) items)")
        let surfaces = Set(rows.map(\.surface))
        for name in ["Scene rail row", "Sources row", "Multiview source tile", "Multiview pop-out source tile",
                     "PGM / PVW cell (Program)", "PGM / PVW cell (Preview)", "Program / Preview pop-out (Program)",
                     "Audio chip / strip", "Audio Mixer pop-out strip", "Menu bar > Source", "Menu bar > Audio"] {
            expect(surfaces.contains(name), "surface \(name)")
        }
        expectEqual(MenuSafety.violations(rows.map(\.item)), [], "no item changes Program or Program audio without saying so")
        for row in rows {
            guard let action = row.item.action else { continue }
            let rule = MenuActionRules.rule(action)
            expectEqual(row.item.confirm, rule.confirms, "\(row.surface) / \(row.item.title): confirm follows the one classification")
            if row.item.confirm {
                switch action {
                case .sceneRemove, .sourceRemoveFromScene: break
                default: expect(false, "\(row.surface) / \(row.item.title): only removals confirm")
                }
            }
            if row.window != "main", row.item.confirm {
                // Dimmed there: with the console-only reason, or with a more specific one it already had (on air).
                expect(!row.item.enabled, "\(row.surface) / \(row.item.title): a pop-out never offers what needs the confirm")
            }
            if !row.item.enabled { expect(!(row.item.reason ?? "").isEmpty, "\(row.surface) / \(row.item.title): dimmed with a reason") }
            // Remove from scene… names its layer by id and what it showed, never by position alone.
            if case .sourceRemoveFromScene = action, row.surface.contains("PGM") || row.surface.contains("pop-out") {
                if case .layer? = row.item.promise {} else { expect(false, "\(row.surface): Remove from scene… promises its layer") }
            }
            // A monitor's Take, Fade to black and Edit layout here promise what they showed.
            if row.surface.contains("PGM") || row.surface.contains("Program / Preview pop-out") {
                switch action {
                case .take, .fadeToBlack, .editLayoutHere: expect(row.item.promise != nil, "\(row.surface) / \(row.item.title): promise")
                default: break
                }
            }
        }
        // Nothing a menu shows cues or Takes unless its title says so.
        for row in rows {
            guard let action = row.item.action else { continue }
            switch action {
            case .take, .sceneTake: expect(row.item.title == "Take", "\(row.surface): only an item titled Take takes")
            case .sceneCue: expect(row.item.title == "Cue to Preview", "\(row.surface): only Cue to Preview cues a scene")
            case .shareCue: expect(row.item.title == "Cue screen share scene" || row.item.title.hasPrefix("Cue "),
                                   "\(row.surface): the share cue says it cues")
            case .sourcePreview: expect(row.item.title.hasPrefix("Send to Preview"), "\(row.surface): only Send to Preview cues a source")
            default: break
            }
        }
        // Shortcuts: only on the menu bar, and no two alike.
        let shortcuts = rows.compactMap { row in row.item.shortcut.map { (row.surface, $0) } }
        expect(shortcuts.allSatisfy { $0.0.hasPrefix("Menu bar") }, "no right-click menu declares a key")
        var keys = Set<String>()
        for (_, shortcut) in shortcuts {
            let key = "\(shortcut.key)|\(shortcut.command)|\(shortcut.shift)"
            expect(keys.insert(key).inserted, "shortcut \(shortcut.key) is used once")
        }
        // Where each refusal is shown: a surface the operator can see, never a line its window does not draw.
        for row in rows {
            guard let action = row.item.action else { continue }
            let line = MenuNotice.line(action: action, origin: row.origin, window: row.window, tab: row.tab)
            if row.window != "main" { expectEqual(line, .footer, "\(row.surface): a pop-out's refusal goes to the console footer") }
            if row.origin == .menuBar, case .sceneRemove = action {} else if row.origin == .menuBar {
                expectEqual(line, .footer, "\(row.surface): the menu bar's refusals go to the footer every tab draws")
            }
        }
        let table = sweepTable(rows)
        if let out = ProcessInfo.processInfo.environment["COREVIDEO_MENU_SWEEP_OUT"] {
            try? table.write(toFile: out, atomically: true, encoding: .utf8)
        }
        expect(table.contains("| Program / Preview pop-out (Preview) | Remove from scene… | sourceRemoveFromScene | no: Do this from the console window"),
               "the table shows the pop-out rule")
    }

    @MainActor
    private static func testEveryActionDispatched() {
        // Every distinct action the menus offer, driven once through the dispatcher on a live model.
        let offered = Set((sweepRows(sweepModel()) + shareSweepRows()).compactMap { $0.item.action.map(sweepCaseName) })
        var driven = Set<String>()
        func drive(_ name: String, _ check: () -> Bool) {
            driven.insert(name)
            expect(check(), "\(name): the dispatcher did what the item says")
        }
        func fresh() -> (AppModel, FakeTakeCore) {
            let core = FakeTakeCore()
            let model = takeModel(core)
            model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
            model.assignSlot(2, kind: "capture", sourceId: "cam-a", name: "Camera A")
            model.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
            model.selectedTab = .studio
            return (model, core)
        }
        var (m, core) = fresh()
        drive("edit") { m.dispatchMenu(.edit(EditLink(kind: .source, id: "zoom:101")), window: "main"); return m.selectedTab == .sources }
        drive("back") { m.dispatchMenu(.back, window: "main"); return m.selectedTab == .studio }
        drive("sceneCue") { m.dispatchMenu(.sceneCue("s3"), window: "main"); return m.previewSceneId == "s3" }
        drive("shareCue") {
            let s = shareMonitorModel(sharing: "8")
            s.scenes.append(SceneDef(id: "x", name: "Cam", layout: "single", layers: [SceneLayer(id: "x-0")]))
            s.previewSceneId = "x"; s.programSceneId = "x"
            s.dispatchMenu(.shareCue(sceneId: "p"), window: "main", origin: .menuBar)
            return s.previewSceneId == "p" && s.programSceneId == "x"
        }
        drive("sceneRename") { m.dispatchMenu(.sceneRename("s3"), window: "main"); return m.sceneRenameRequest == "s3" }
        drive("sceneDuplicate") { let n = m.scenes.count; m.dispatchMenu(.sceneDuplicate("s3"), window: "main"); return m.scenes.count == n + 1 }
        drive("sceneRemove") {
            m.previewSceneId = "s1"
            m.dispatchMenu(.sceneRemove("s3"), window: "main"); return !m.scenes.contains { $0.id == "s3" }
        }
        drive("sourceRemoveFromScene") {
            let n = m.scenes[0].layers.count
            m.dispatchMenu(.sourceRemoveFromScene(sceneId: "s1", layerIndex: 0), window: "main"); return m.scenes[0].layers.count == n - 1
        }
        drive("sourcePreview") { m.dispatchMenu(.sourcePreview(slot: 1, sourceKey: "zoom:101"), window: "main")
            return AppModel.isSoloScene(m.previewSceneId) && m.soloCueByScene[m.previewSceneId]?.id == 1 }
        drive("sourceRename") { m.dispatchMenu(.sourceRename(slot: 2), window: "main"); return m.sourceRenameRequest == 2 }
        var graded: String?
        m.openSourceGradeWindow = { graded = $0 }
        drive("sourceGrade") { m.dispatchMenu(.sourceGrade(slot: 1), window: "main"); return graded != nil }
        drive("sourceIso") { m.dispatchMenu(.sourceIso(slot: 1, sourceKey: "zoom:101", on: true), window: "main")
            return m.isoSelectedSourceIds.contains("zoom:101") }
        // (The scene syncs above rebuild the strips from the core's answer: put the one strip back.)
        m.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
        func strip() -> AudioStrip? { m.strips.first { $0.id == "101" } }
        drive("audioMute") { m.dispatchMenu(.audioMute("101", on: true), window: "main"); return strip()?.muted == true }
        drive("audioSolo") { m.dispatchMenu(.audioSolo("101", on: true), window: "main"); return strip()?.solo == true }
        drive("audioRoute") { m.dispatchMenu(.audioRoute(channel: "101", bus: "aux-1", on: true), window: "main")
            return m.sendGain(source: "101", bus: "aux-1") != nil }
        drive("audioLipSync") {
            m.selectedAudioStripId = nil
            m.studioCommandStatus = ""
            m.dispatchMenu(.audioLipSync("101"), window: "main")
            // Either the popover opened on that strip, or its own refusal is shown where the operator is.
            return m.selectedAudioStripId == "101" || !m.studioCommandStatus.isEmpty
        }
        drive("multiviewLayout") { m.dispatchMenu(.multiviewLayout("grid"), window: "main"); return m.multiviewLayoutMode == "grid" }
        drive("selectTab") { m.dispatchMenu(.selectTab(.audio), window: "main"); return m.selectedTab == .audio }
        var opened: String?
        m.openWindowById = { opened = $0 }
        drive("openWindow") { m.dispatchMenu(.openWindow(PopoutWindow.audioMixer), window: "main"); return opened == PopoutWindow.audioMixer }
        drive("recording") { m.dispatchMenu(.recording(on: true), window: "main"); return m.recordingDesired }

        (m, core) = fresh()
        drive("sceneTake") {
            let sent = core.bodies.count
            m.dispatchMenu(.sceneTake("s3"), window: "main")
            // Wait for BOTH halves: Program swaps locally before the fake core (on its own task) records the body.
            spin(until: { m.programSceneId == "s3" && core.bodies.count > sent }, limit: 3)
            return m.programSceneId == "s3" && core.bodies.count > sent
        }
        drive("streaming") {
            let sent = core.bodies.count
            m.dispatchMenu(.streaming(on: true), window: "main")
            spin(until: { core.bodies.count > sent || m.streamingDesired }, limit: 1)
            // With no destination set up, the one start path refuses with its own warning; either way it ran.
            return m.streamingDesired || core.bodies.count > sent || m.warnings.first?.hasPrefix("stream:") == true
        }

        (m, core) = fresh()
        var takes = 0
        m.takeForTesting = { takes += 1 }
        drive("take") { m.dispatchMenu(.take, window: "main"); return takes == 1 }
        drive("editLayoutHere") { m.dispatchMenu(.editLayoutHere, window: "main"); return m.studioLayoutEditing }
        drive("fadeToBlack") { m.dispatchMenu(.fadeToBlack, window: "main")
            spin(until: { m.takeStatus == AppModel.ftbUnsupported }, limit: 3); return m.takeStatus == AppModel.ftbUnsupported }
        for name in offered { expect(driven.contains(name), "\(name) is offered by a menu and was driven through the dispatcher") }
        let dispatch = functionBody(named: "func dispatchMenu(", in: "MenuDispatch.swift") ?? ""
        expect(!dispatch.contains("default:"), "the dispatcher has no default arm")
        expect(!dispatch.contains("no menu builds it yet"), "Edit layout here is no longer inert")
    }

    /// Found by the sweep: Edit…'s refusal was written only to the Studio status line (the navigator's host status),
    /// which no other tab and no pop-out draws, so Edit source… refused on the Sources tab said nothing visible.
    @MainActor
    private static func testEditRefusalWhereOperatorIs() {
        let model = monitorModel()
        model.selectedTab = .sources
        model.dispatchMenu(.edit(EditLink(kind: .source, id: "zoom:999")), window: "main")
        expectEqual(model.takeStatus, "No Show Input holds 'zoom:999'.", "Sources tab: on the footer the tab draws")
        expectEqual(model.selectedTab, .sources, "and nothing moved")

        model.takeStatus = ""
        model.selectedTab = .audio
        model.dispatchMenu(.edit(EditLink(kind: .scene, id: "s2")), window: "main", origin: .menuBar)
        expectEqual(model.takeStatus, "Panel is on Program. Program is never edited directly.", "menu bar: on the footer")

        model.takeStatus = ""
        model.selectedTab = .studio
        model.dispatchMenu(.edit(EditLink(kind: .scene, id: "s2")), window: PopoutWindow.busMonitor)
        expectEqual(model.takeStatus, "Panel is on Program. Program is never edited directly.", "a pop-out: on the console footer")

        model.takeStatus = ""
        model.studioCommandStatus = ""
        model.dispatchMenu(.edit(EditLink(kind: .scene, id: "s2")), window: "main")
        expectEqual(model.studioCommandStatus, "Panel is on Program. Program is never edited directly.", "Studio: its status line")
        expectEqual(model.takeStatus, "", "said once")
    }

    // ── Review round 1 ───────────────────────────────────────────────────────

    private static func nearRect(_ r: CGRect, _ x: Double, _ y: Double, _ w: Double, _ h: Double) -> Bool {
        abs(r.minX - x) < 1e-6 && abs(r.minY - y) < 1e-6 && abs(r.width - w) < 1e-6 && abs(r.height - h) < 1e-6
    }

    /// I1: the picture is the 16:9 multiview canvas aspect-fit in the area; chrome and the menu host are laid out on it.
    @MainActor
    private static func testR1PictureRect() {
        // The reviewer's case: a 1600 x 700 pt area. The picture is 1244.44 pt wide with 177.78 pt bars each side.
        let area = CGSize(width: 1600, height: 700)
        let picture = MultiviewGeometry.pictureRect(container: area)
        expect(nearRect(picture, 1600.0 / 2 - 700 * 8.0 / 9.0, 0, 700 * 16.0 / 9.0, 700), "wider area: pillarboxed (\(picture))")
        let pgm = MultiviewTile(id: "pgm", label: "", role: "pgm", tally: "pgm", activeSpeaker: false, x: 0.5, y: 0, w: 0.5, h: 0.5)
        let cell = MultiviewGeometry.tileFrame(pgm, in: picture)
        expect(nearRect(cell, 800, 0, 700 * 8.0 / 9.0, 350), "the PGM cell sits on the picture: x 800 to 1422.2 (\(cell))")
        // A right-click at x 1123.6: on the RIGHT cell of the two-up scene on Program (content x 0.52; that cell starts
        // at 0.51). The stretched layout put this point at content x 0.377 and named the LEFT cell.
        let model = monitorModel()                        // Program s2: two-up preset, Dana left, Camera A right
        let click = CGPoint(x: 800 + 0.52 * cell.width, y: 175)
        expect(cell.contains(click), "the click is on the PGM cell")
        let local = PointerMenuPolicy.normalised(x: click.x - cell.minX, yFromBottom: cell.maxY - click.y,
                                                 width: cell.width, height: cell.height)
        let hit = MonitorMenu.context(model, isProgram: true, point: local,
                                      viewAspect: PointerMenuPolicy.viewAspect(width: cell.width, height: cell.height)).hit
        expectEqual(hit?.layerId, "s2-layer-1", "names the layer really under the pointer")
        // What the old stretched box did with the same click, kept as the regression it was.
        let stretched = CGRect(x: 800, y: 0, width: 800, height: 350)
        let oldLocal = PointerMenuPolicy.normalised(x: click.x - stretched.minX, yFromBottom: stretched.maxY - click.y,
                                                    width: stretched.width, height: stretched.height)
        let oldHit = MonitorMenu.context(model, isProgram: true, point: oldLocal, viewAspect: 800.0 / 350.0).hit
        expectEqual(oldHit?.layerId, "s2-layer-0", "fixture: the stretched box named the wrong layer")
        // A click in the real side bar is on no cell at all: no menu.
        expect(!cell.contains(CGPoint(x: 1450, y: 175)) && !picture.contains(CGPoint(x: 1450, y: 175)), "the bar holds nothing")
        // A taller area: letterboxed.
        let tall = MultiviewGeometry.pictureRect(container: CGSize(width: 800, height: 900))
        expect(nearRect(tall, 0, 225, 800, 450), "taller area: letterboxed (\(tall))")
        expect(nearRect(MultiviewGeometry.pictureRect(container: CGSize(width: 1920, height: 1080)), 0, 0, 1920, 1080), "exact fit")
        expectEqual(MultiviewGeometry.pictureRect(container: .zero), .zero, "nothing laid out yet")
        expectEqual(MultiviewGeometry.canvasAspect, 1920.0 / 1080.0, "the multiview canvas the Mac configures")
        let configured = sourceFile("AppModel.swift") ?? ""
        expect(configured.contains("\"canvasWidth\": 1920, \"canvasHeight\": 1080"), "AppModel still configures a 1920x1080 multiview")
        // The pop-out pane is its own 16:9 fit: its host bounds ARE the picture, at any window aspect.
        for pane in [CGSize(width: 900, height: 506.25), CGSize(width: 1000, height: 450), CGSize(width: 400, height: 400)] {
            let fitted = MultiviewGeometry.pictureRect(container: pane)
            expect(abs(fitted.width / fitted.height - 16.0 / 9.0) < 1e-9, "pop-out pane \(pane): a 16:9 picture")
        }
    }

    private static func testR1OneContainer() {
        let canvas = functionBody(named: "struct MultiviewerCanvas: View {", in: "ShellApp.swift") ?? ""
        guard let start = canvas.range(of: "MultiviewGeometry.pictureRect("),
              let end = canvas.range(of: ".coordinateSpace(name: \"multiview\")") else {
            return expect(false, "the canvas lays out one picture container")
        }
        let container = String(canvas[start.upperBound..<end.lowerBound])
        expect(container.contains("SurfaceView(surfaceId: model.multiviewSurfaceId)"), "the surface is inside it")
        expect(container.contains("ForEach(model.multiviewTiles)"), "the tile chrome is inside it")
        expect(container.contains("MonitorPointerMenu("), "the menu host is inside it")
        expect(container.contains("MultiviewGeometry.tileFrame("), "tiles are placed from the picture rect")
        expectEqual(canvas.components(separatedBy: "SurfaceView(").count - 1, 1, "still ONE surface")
        let popout = functionBody(named: "struct BusMonitorPopout: View {", in: "ShellApp.swift") ?? ""
        if let fit = popout.range(of: ".aspectRatio(16.0 / 9.0, contentMode: .fit)"), let host = popout.range(of: "MonitorPointerMenu(") {
            expect(fit.lowerBound < host.lowerBound, "the pop-out's host sits on its 16:9 picture")
        } else { expect(false, "pop-out pane fit and host") }
        expect(!canvas.contains("the bus cells get theirs in a later lane"), "the stale comment is gone")
    }

    /// I2: a stale Remove from scene… for a scene that went on air, or during a Take, refuses BEFORE seeding.
    @MainActor
    private static func testR1StaleRemoveNeverSeedsProgram() {
        func payload(_ m: AppModel, _ id: String) -> Data {
            (try? JSONSerialization.data(withJSONObject: m.buildRoutes(for: id, isProgram: true), options: [.sortedKeys])) ?? Data()
        }
        let model = monitorModel()
        model.selectedTab = .studio
        model.previewSceneId = "s3"                       // an unseeded pip preset on Preview
        let remove = flatMonitor(MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.2, y: 0.2),
                                                                       viewAspect: 16.0 / 9.0)))
            .first { $0.title == "Remove from scene…" && $0.enabled }
        guard let remove else { return expect(false, "Remove from scene… on s3") }
        model.programSceneId = "s3"                       // Taken from elsewhere while the menu was open
        let before = payload(model, "s3")
        model.performMenu(remove, window: "main")
        expect(model.pendingConfirm == nil, "no confirm for the on-air scene")
        expect(model.scenes[2].layers.isEmpty, "the on-air preset was not seeded")
        expectEqual(payload(model, "s3"), before, "Program's route payload is byte-identical")
        expectEqual(model.studioCommandStatus, SourceMenu.sceneOnProgramReason, "the existing refusal, where the operator is")

        // A Take in flight: refused the same way, nothing seeded.
        let core = FakeTakeCore()
        let live = takeModel(core)
        live.selectedTab = .studio
        live.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        // The menu names idle s3 (unseeded); the Take in flight is s1 (Preview) going to Program.
        let liveRemove = SceneSources.entries(live, sceneId: "s3").first.flatMap { SourceMenu.items($0.context).last }
            .flatMap { $0.title == "Remove from scene…" && $0.enabled ? $0 : nil }
        guard let liveRemove else { return expect(false, "Remove from scene… on s3 (live)") }
        core.hold = true
        let box = runTake(live, wait: false)
        spin(until: { live.takeInFlight }, limit: 2)
        live.performMenu(liveRemove, window: "main")
        expect(live.pendingConfirm == nil, "no confirm during a Take")
        expect(live.scenes.first { $0.id == "s3" }?.layers.isEmpty == true, "nothing seeded during a Take")
        expectEqual(live.studioCommandStatus, AppModel.takeRunningRemoveRefusal, "the existing refusal")
        core.hold = false
        spin(until: { box.result != nil }, limit: 3)

        // No menu path seeds before the on-air check.
        let perform = functionBody(named: "func performMenu(", in: "MenuDispatch.swift") ?? ""
        // #1335/#1340: the Program check is the one scene-mutation decision (removeSourceRefusal → sceneMutationRefusal).
        if let check = perform.range(of: "removeSourceRefusal"), let seed = perform.range(of: "ensureLayers") {
            expect(check.lowerBound < seed.lowerBound, "performMenu checks Program before it seeds")
        } else { expect(false, "performMenu checks Program and seeds") }
        let sentence = functionBody(named: "static func sentence(for action: MenuAction", in: "MenuDispatch.swift") ?? ""
        expect(!sentence.contains("ensureLayers"), "building a confirm sentence never seeds")
    }

    /// I3: the menu bar's Source and Audio menus say what they act on.
    @MainActor
    private static func testR1MenuBarNamesTarget() {
        let model = monitorModel()
        model.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
        model.sourcesWorkspace.selectedSlotId = 1
        model.selectAudioStrip("101")
        let source = MenuBarModel.source(model)
        expectEqual(source.first?.shownTitle, "Source: Input 1 · Dana", "a dimmed header names the input")
        expect(source.first?.enabled == false && source.first?.action == nil, "the header does nothing")
        expect(source.count > 1 && source[1].isSeparator, "then a separator")
        for item in flatMonitor(Array(source.dropFirst(2))) where item.action != nil {
            expectEqual(item.accessibilityLabel, "\(item.title), Input 1 · Dana", "\(item.title): VoiceOver hears the target")
        }
        let audio = MenuBarModel.audio(model)
        expectEqual(audio.first?.shownTitle, "Audio channel: Dana", "a dimmed header names the channel")
        let mute = flatMonitor(audio).first { if case .audioMute? = $0.action { return true } else { return false } }
        expectEqual(mute?.accessibilityLabel, "Mute (Program audio), Dana", "Mute names whom it mutes")
        let master = flatMonitor(audio).first { $0.title == "MASTER (Program audio)" }
        expectEqual(master?.accessibilityLabel, "MASTER (Program audio), Dana", "routes too")
        expectEqual(MenuSafety.violations(source + audio), [], "still honest about Program")
        let rendering = sourceFile("ContextMenuRendering.swift") ?? ""
        expect(rendering.contains(".accessibilityLabel(") && rendering.contains("setAccessibilityLabel"),
               "both renderers apply the label")
    }

    /// I4: Transport > Fade to black promises the state its tick showed, by click and by key.
    @MainActor
    private static func testR1TransportFtbPromise() {
        let core = FakeTakeCore()
        let model = takeModel(core)
        model.selectedTab = .studio
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        guard let stale = MenuBarModel.transport(model).first(where: { $0.action == .fadeToBlack }) else { return expect(false, "FTB") }
        expectEqual(stale.promise, .toggled(false), "built off black")
        model.applySnapshotForTesting(["programBlackout": true])
        expect(model.programBlackout, "fixture: something faded Program to black meanwhile")
        let sent = core.bodies.count
        model.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: false, characters: "") }
        model.performMenuBar(stale)
        expectEqual(core.bodies.count, sent, "the stale click does not restore the picture")
        expectEqual(model.takeStatus, AppModel.menuPromiseChanged, "it says so on the footer")
        model.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: true, characters: "b", command: true, shift: true) }
        model.performMenuBar(stale)
        expectEqual(core.bodies.count, sent, "nor its key equivalent")
        guard let fresh = MenuBarModel.transport(model).first(where: { $0.action == .fadeToBlack }) else { return }
        expect(fresh.checked && fresh.promise == .toggled(true), "the rebuilt item shows the new state")
        model.performMenuBar(fresh)
        spin(until: { core.bodies.count > sent }, limit: 3)
        expect(core.bodies.count > sent, "the key equivalent of the current item acts")
    }

    /// Minor: the Remove action carries the layer's id; the index is re-resolved from it.
    @MainActor
    private static func testR1RemoveCarriesLayerId() {
        let model = monitorModel()
        model.selectedTab = .studio
        let remove = flatMonitor(MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: (x: 0.35, y: 0.5),
                                                                       viewAspect: 16.0 / 9.0)))
            .first { $0.title == "Remove from scene…" }
        expectEqual(remove?.action, .sourceRemoveFromScene(sceneId: "s1", layerIndex: 0, layerId: "s1-layer-0"), "the id rides the action")
        let row = SourceMenu.items(SourceMenu.context(model, slot: model.slots[1], sceneId: "s1", layerIndex: 0)).last
        expectEqual(row?.action, .sourceRemoveFromScene(sceneId: "s1", layerIndex: 0, layerId: "s1-layer-0"),
                    "the row builder names the layer by id too")
        // The id wins over a stale index: the layer at index 0 is now another one.
        model.scenes[0].layers.insert(SceneLayer(id: "s1-new", target: .activeSpeaker, x: 0, y: 0, width: 1, height: 1), at: 0)
        model.dispatchMenu(.sourceRemoveFromScene(sceneId: "s1", layerIndex: 0, layerId: "s1-layer-0"), window: "main")
        expectEqual(model.scenes[0].layers.map(\.id), ["s1-new"], "the named layer went, not the one now at index 0")
        model.dispatchMenu(.sourceRemoveFromScene(sceneId: "s1", layerIndex: 0, layerId: "s1-gone"), window: "main")
        expectEqual(model.scenes[0].layers.map(\.id), ["s1-new"], "a layer that is gone removes nothing, whatever the index")
    }

    /// Minor: a layer that renders nothing never wins the hit over a visible one beneath it; it is still listed.
    @MainActor
    private static func testR1BlankLayerNeverWins() {
        let blanks: [(String, SceneLayer)] = [
            ("unassigned slot", SceneLayer(id: "b", target: .slot(9), x: 0, y: 0, width: 1, height: 1)),
            ("screen share", SceneLayer(id: "b", target: .screenShare, x: 0, y: 0, width: 1, height: 1)),
            ("role with no holder", SceneLayer(id: "b", target: .role("host"), x: 0, y: 0, width: 1, height: 1)),
            ("unsupported", SceneLayer(id: "b", target: .unsupported("future"), x: 0, y: 0, width: 1, height: 1)),
            ("opacity 0", SceneLayer(id: "b", target: .slot(1), x: 0, y: 0, width: 1, height: 1, opacity: 0)),
        ]
        for (name, blank) in blanks {
            let model = monitorModel()
            model.scenes[0].layers.append(blank)               // drawn ABOVE s1-layer-0
            let c = MonitorMenu.context(model, isProgram: false, point: (x: 0.35, y: 0.5), viewAspect: 16.0 / 9.0)
            expectEqual(c.hit?.layerId, "s1-layer-0", "\(name): the visible layer beneath wins")
            expect(c.sources.contains { $0.layerId == "b" }, "\(name): still listed, to be fixed or removed")
        }
        let model = monitorModel()
        model.scenes[0].layers.append(SceneLayer(id: "top", target: .slot(1), x: 0, y: 0, width: 1, height: 1))
        expectEqual(MonitorMenu.context(model, isProgram: false, point: (x: 0.35, y: 0.5), viewAspect: 16.0 / 9.0).hit?.layerId,
                    "top", "a visible layer on top still wins")
    }

    /// Minor: a "That changed" refusal logs one line, with ids only.
    @MainActor
    private static func testR1StaleRefusalLogsIds() {
        let model = monitorModel()
        model.selectedTab = .studio
        var takes = 0
        model.takeForTesting = { takes += 1 }
        let take = at(MonitorMenu.items(MonitorMenu.context(model, isProgram: false, point: nil, viewAspect: 16.0 / 9.0)), 0)
        model.previewSceneId = "s3"
        let before = ShellLog.harnessLines.count
        model.performMenu(take, window: "main")
        let lines = Array(ShellLog.harnessLines.suffix(from: min(before, ShellLog.harnessLines.count)))
        let stale = lines.filter { $0.contains("menu: refused, changed since the menu opened") }
        expectEqual(stale.count, 1, "one line")
        expect(stale.first?.contains("scene=s1") == true, "with the scene id (\(stale.first ?? ""))")
        expect(!lines.joined().contains("Dana") && !lines.joined().contains("Camera A"), "never a guest name")
        expectEqual(takes, 0, "and nothing was taken")
    }

    // ── Review round 2 ───────────────────────────────────────────────────────

    /// The pop-out's clock badge is chrome too: it sits on the picture, not in a bar of a wide area.
    private static func testR2ClockOnPicture() {
        let canvas = functionBody(named: "struct MultiviewerCanvas: View {", in: "ShellApp.swift") ?? ""
        guard let start = canvas.range(of: "MultiviewGeometry.pictureRect("),
              let end = canvas.range(of: ".coordinateSpace(name: \"multiview\")") else { return expect(false, "one container") }
        let container = String(canvas[start.upperBound..<end.lowerBound])
        expect(container.contains("MultiviewClockBadge("), "the clock is inside the picture container")
        expectEqual(canvas.components(separatedBy: "MultiviewClockBadge(").count - 1, 1, "and only there")
    }

    /// Rename and Grade… act on a slot: they promise the source the slot held when the menu was built, and a slot
    /// re-seated meanwhile is refused like Send to Preview and ISO record (same sentence, same line).
    @MainActor
    private static func testR2RenameGradeFollowSource() {
        let model = monitorModel()
        model.selectedTab = .studio
        model.sourcesWorkspace.selectedSlotId = 1
        var graded: [String] = []
        model.openSourceGradeWindow = { graded.append($0) }
        let bar = MenuBarModel.source(model)
        guard let rename = bar.first(where: { $0.action == .sourceRename(slot: 1) }),
              let grade = bar.first(where: { $0.action == .sourceGrade(slot: 1) }) else { return expect(false, "Rename and Grade…") }
        expectEqual(rename.promise, .source(slot: 1, sourceKey: "zoom:101"), "Rename promises the source")
        expectEqual(grade.promise, .source(slot: 1, sourceKey: "zoom:101"), "Grade… promises the source")
        for builder in [SourceMenu.items(SourceMenu.context(model, slot: model.slots[0])),
                        SourceMenu.tileItems(SourceMenu.context(model, slot: model.slots[0]))] {
            expect(builder.filter { $0.promise == .source(slot: 1, sourceKey: "zoom:101") }.count == 2, "every source surface carries it")
        }
        // Input 1 is re-seated with another guest while the menu is open.
        model.assignSlot(1, kind: "zoom", sourceId: "202", name: "Eli")
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        model.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: false, characters: "") }
        model.performMenuBar(rename)
        expectEqual(model.sourceRenameRequest, nil, "Rename does not open for the new occupant")
        expectEqual(model.takeStatus, SourceMenu.sourceChangedReason(slot: 1), "the same refusal as Send to Preview, on the footer")
        model.takeStatus = ""
        model.performMenuBar(grade)
        expect(graded.isEmpty, "Grade… does not open for the new occupant")
        expectEqual(model.takeStatus, SourceMenu.sourceChangedReason(slot: 1), "refused the same way")
        // From a right-click on Studio, the Studio line.
        model.studioCommandStatus = ""
        model.performMenu(rename, window: "main")
        expectEqual(model.studioCommandStatus, SourceMenu.sourceChangedReason(slot: 1), "routed by the one refusal function")
        // The source still there: both act.
        let fresh = MenuBarModel.source(model)
        model.performMenuBar(fresh.first { $0.action == .sourceRename(slot: 1) } ?? .separator)
        expectEqual(model.sourceRenameRequest, 1, "a current Rename opens")
        model.performMenuBar(fresh.first { $0.action == .sourceGrade(slot: 1) } ?? .separator)
        expectEqual(graded.count, 1, "a current Grade… opens")
    }
}
