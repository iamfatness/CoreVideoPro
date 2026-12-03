// C18a Lane 4: the menu bar model, the Take / Fade to black key gate, and the installed commands.
// The bar is built from pure values; nothing here asserts a SwiftUI view.

import AppKit
import Foundation

extension ShellTests {

    @MainActor
    static var menuBarCases: [(String, () -> Void)] {
        [
            ("menu-bar/view-tabs-and-numbers", testMenuBarView),
            ("menu-bar/transport-states", testMenuBarTransport),
            ("menu-bar/scene-follows-preview", testMenuBarScene),
            ("menu-bar/key-gate", testMenuKeyGate),
            ("menu-bar/key-gate-matrix", testMenuKeyGateMatrix),
            ("menu-bar/safety", testMenuBarSafety),
            ("menu-bar/take-fires-once", testMenuBarTakeFiresOnce),
            ("menu-bar/space-is-never-a-shortcut", testMenuBarSpaceNeverShortcut),
            ("menu-bar/actions", testMenuBarActions),
            ("menu-bar/ftb-dims-and-never-queues", testMenuBarFtb),
            ("menu-bar/typing-blocks-tab-keys", testMenuBarTypingBlocksTabKeys),
            ("menu-bar/classifier", testMenuInvocationClassifier),
            ("menu-bar/non-latin-layouts", testMenuBarNonLatinLayouts),
            ("menu-bar/refusal-notice", testMenuBarRefusalNotice),
            ("menu-bar/event-translation", testMenuEventTranslation),
            ("menu-bar/dispatch-uses-live-event", testMenuBarDispatchUsesEvent),
            ("menu-bar/held-key-acts-once", testMenuBarHeldKeyActsOnce),
            ("menu-bar/refusal-notice-rules", testMenuRefusalNoticeRules),
            ("menu-bar/refusal-notice-per-surface", testMenuBarRefusalNoticePerSurface),
            ("menu-bar/wiring", testMenuBarWiring),
        ]
    }

    @MainActor
    private static func barItems(_ model: AppModel, comms: Bool = false) -> [MenuItemModel] {
        MenuBarModel.view(model, commsEnabled: comms) + MenuBarModel.transport(model)
            + MenuBarModel.scene(model) + MenuBarModel.window()
    }

    private static func flat(_ items: [MenuItemModel]) -> [MenuItemModel] {
        items.flatMap { [$0] + flat($0.children ?? []) }
    }

    @MainActor
    private static func testMenuBarView() {
        let model = sceneEditModel()
        let items = MenuBarModel.view(model, commsEnabled: false)
        let tabs = items.filter { if case .selectTab? = $0.action { return true } else { return false } }
        expectEqual(tabs.map(\.title), StudioTab.navigation(commsEnabled: false).map(\.navLabel), "one item per tab, in navigation order")
        let digits: [String: String?] = ["Studio": "1", "Zoom": "2", "Sources": "3", "Scenes": "4", "Routing": "5",
                                         "Graphics": "6", "Audio": "7", "Media": "9", "Health": nil, "Settings": nil]
        for tab in tabs {
            expectEqual(tab.shortcut?.key, digits[tab.title] ?? nil, "\(tab.title) shortcut")
            if tab.shortcut != nil {
                expect(tab.shortcut?.command == true && tab.shortcut?.shift == false, "\(tab.title) is Cmd+digit")
            }
        }
        expect(!tabs.contains { $0.title == "Comms" }, "no Comms item while its gate is off")
        let withComms = MenuBarModel.view(model, commsEnabled: true).first { $0.title == "Comms" }
        expectEqual(withComms?.shortcut?.key, "8", "Comms is 8 once its gate is on, and the other numbers did not shift")
        expectEqual(MenuBarModel.tabNumbers.map(\.digit), Array(1...9), "tab numbers are fixed 1...9")
        expectEqual(tabs.filter(\.checked).map(\.title), ["Studio"], "the current tab is the only ticked tab")
        model.selectedTab = .audio
        expectEqual(MenuBarModel.view(model, commsEnabled: false).filter(\.checked).filter { $0.action == .selectTab(.audio) }.count, 1, "ticks follow the tab")

        let back = items.first { $0.action == .back }
        expectEqual(back?.shownTitle, "Back — Nothing to go back to.", "Back is dimmed with its reason")
        expectEqual(back?.shortcut, MenuShortcut(key: "[", command: true, shift: false), "Back shortcut is shown even when dimmed")
        model.openEdit(EditLink(kind: .scene, id: "s1"), window: "main")
        let after = MenuBarModel.view(model, commsEnabled: false).first { $0.action == .back }
        expect(after?.enabled == true && after?.shownTitle == "Back", "Back enabled after a jump")

        let layout = MenuBarModel.view(sceneEditModel(), commsEnabled: false).first { $0.title == "Multiview layout" }
        expectEqual(layout?.children?.map(\.title), ["P/P top", "P/P large", "P/P side", "Grid"], "layout names")
        expectEqual(layout?.children?.compactMap { $0.action }, [.multiviewLayout("pgmPvwTop"), .multiviewLayout("pgmPvwLarge"),
                                                                 .multiviewLayout("pgmPvwSide"), .multiviewLayout("grid")], "layout modes")
        expectEqual(layout?.children?.filter(\.checked).map(\.title), ["P/P top"], "exactly one layout ticked on a fresh model")

        let all = flat(barItems(sceneEditModel()))
        let shortcuts = all.compactMap { $0.shortcut }.map { "\($0.key)|\($0.command)|\($0.shift)" }
        expectEqual(shortcuts.count, Set(shortcuts).count, "no two items in the menu bar share a shortcut")
    }

    @MainActor
    private static func testMenuBarTransport() {
        let model = sceneEditModel()
        var items = MenuBarModel.transport(model)
        let take = items.first { $0.action == .take }
        expect(take?.title == "Take" && take?.enabled == true, "Take enabled with Preview off Program")
        expectEqual(take?.shortcut, MenuShortcut(key: "\r", command: true, shift: false), "Take is Cmd+Return")
        model.previewSceneId = model.programSceneId
        items = MenuBarModel.transport(model)
        expectEqual(items.first { $0.action == .take }?.shownTitle, "Take — Preview is already on Program.", "says why: Preview is on Program")
        expectEqual(items.first { $0.action == .fadeToBlack }?.shortcut, MenuShortcut(key: "b", command: true, shift: true), "FTB is Cmd+Shift+B")
        expectEqual(items.first { $0.action == .recording(on: true) }?.title, "Start Recording", "record title")
        expectEqual(items.first { $0.action == .streaming(on: true) }?.title, "Start Stream", "stream title")
        model.recordingDesired = true
        model.streamingDesired = true
        items = MenuBarModel.transport(model)
        expectEqual(items.first { $0.action == .recording(on: false) }?.title, "Stop Recording", "stop record")
        expectEqual(items.first { $0.action == .streaming(on: false) }?.title, "Stop Stream", "stop stream")

        let core = FakeTakeCore()
        let live = takeModel(core)
        let ftb = MenuBarModel.transport(live).first { $0.action == .fadeToBlack }
        expect(ftb?.enabled == true && ftb?.reason == nil, "FTB enabled with the engine up")
        expectEqual(MenuBarModel.transport(model).first { $0.action == .fadeToBlack }?.checked, false, "FTB not ticked off air")
    }

    @MainActor
    private static func testMenuBarScene() {
        let model = sceneEditModel()
        func withoutCue(_ items: [MenuItemModel]) -> [MenuItemModel] {
            items.filter { if case .sceneCue? = $0.action { return false } else { return true } }
        }
        expectEqual(MenuBarModel.scene(model), withoutCue(SceneMenu.items(SceneMenu.context(model, sceneId: "s1"))), "the scene on Preview")
        expect(!MenuBarModel.scene(model).contains { if case .sceneCue? = $0.action { return true } else { return false } },
               "no Cue to Preview: the scene is already on Preview, so it could only be dimmed")
        model.previewSceneId = "s3"
        expectEqual(MenuBarModel.scene(model), withoutCue(SceneMenu.items(SceneMenu.context(model, sceneId: "s3"))), "follows Preview")
        model.scenes.append(SceneDef(id: AppModel.soloSceneA, name: "Solo", layout: "single"))
        model.previewSceneId = AppModel.soloSceneA
        let none = MenuBarModel.scene(model)
        expectEqual(none.count, 1, "one item for a one-up cue")
        expect(none.first?.enabled == false && none.first?.shownTitle == "Cue a scene to Preview first.", "dimmed sentence")
    }

    private static func testMenuKeyGate() {
        func gate(_ action: MenuAction, _ inv: MenuInvocation, tab: StudioTab = .studio, console: Bool = true,
                  typing: Bool = false, quit: Bool = false, held: Bool = false) -> Bool {
            MenuKeyGate.allows(action, invocation: inv, isRepeat: held, tab: tab, consoleIsKeyWindow: console, textEntryFocus: typing,
                               quitPromptVisible: quit)
        }
        for action in [MenuAction.take, .fadeToBlack, .recording(on: true), .streaming(on: false), .sceneTake("s1"),
                       .sceneDuplicate("s1"), .sceneRemove("s1"), .back] {
            expect(!gate(action, .keyEquivalent, held: true), "\(action): a held key's repeat never fires it")
            expect(!gate(action, .pointer, held: true), "\(action): nor a repeat read as a selection")
        }
        expect(gate(.selectTab(.audio), .keyEquivalent, held: true), "a held Cmd+7 is navigation, not on-air state")
        expect(!gate(.back, .keyEquivalent, held: true), "a held Cmd+[ does not walk the whole back stack")
        expectEqual(MenuKeyGate.refusal(.take, invocation: .keyEquivalent, isRepeat: true, tab: .sources, consoleIsKeyWindow: false,
                                        textEntryFocus: true, quitPromptVisible: true), .repeatPress, "a repeat is named first")
        expectEqual(MenuKeyGate.refusal(.take, invocation: .keyEquivalent, isRepeat: false, tab: .sources, consoleIsKeyWindow: false,
                                        textEntryFocus: true, quitPromptVisible: false), .notConsole, "then a pop-out being key")
        expectEqual(MenuKeyGate.refusal(.fadeToBlack, invocation: .keyEquivalent, isRepeat: false, tab: .sources, consoleIsKeyWindow: true,
                                        textEntryFocus: true, quitPromptVisible: false), .textEntry, "then typing")
        expectEqual(MenuKeyGate.refusal(.fadeToBlack, invocation: .keyEquivalent, isRepeat: false, tab: .sources, consoleIsKeyWindow: true,
                                        textEntryFocus: false, quitPromptVisible: false), .offStudio, "then another tab")
        for action in [MenuAction.take, .fadeToBlack] {
            expect(gate(action, .keyEquivalent), "\(action): Studio, console key, no typing")
            expect(!gate(action, .keyEquivalent, typing: true), "\(action): typing")
            expect(!gate(action, .keyEquivalent, tab: .sources), "\(action): Sources tab")
            expect(!gate(action, .keyEquivalent, tab: .overlays), "\(action): Graphics tab")
            expect(!gate(action, .keyEquivalent, console: false), "\(action): a pop-out is key")
            expect(!gate(action, .keyEquivalent, quit: true), "\(action): quit prompt")
            expect(gate(action, .pointer, typing: true), "\(action): pointer while typing")
            expect(gate(action, .pointer, tab: .sources), "\(action): pointer on Sources")
            expect(gate(action, .pointer, console: false), "\(action): pointer, pop-out key")
            expect(gate(action, .pointer, quit: true), "\(action): pointer under the quit prompt")
        }
        expect(gate(.selectTab(.audio), .keyEquivalent), "tab key in the console")
        expect(!gate(.selectTab(.audio), .keyEquivalent, quit: true), "tab key under the quit prompt")
        expect(gate(.selectTab(.audio), .pointer, typing: true), "tab by pointer while typing")
    }

    /// Every (action, invocation, held, tab, window, typing, quit prompt) row against the rule written out longhand.
    private static func testMenuKeyGateMatrix() {
        let actions: [MenuAction] = [.take, .fadeToBlack, .selectTab(.audio), .back, .multiviewLayout("grid"),
                                     .recording(on: true), .streaming(on: false), .openWindow(PopoutWindow.audioMixer), .sceneTake("s1")]
        var rows = 0
        for action in actions { for inv in [MenuInvocation.pointer, .keyEquivalent] { for held in [true, false] {
            for tab in [StudioTab.studio, .sources, .overlays, .comms] { for console in [true, false] {
                for typing in [true, false] { for quit in [true, false] {
                    var want: Bool
                    let noRepeat: Bool
                    switch action {
                    case .take, .fadeToBlack, .recording, .streaming, .sceneTake, .back: noRepeat = true
                    default: noRepeat = false
                    }
                    if held && noRepeat { want = false }
                    else if inv == .pointer { want = true }
                    else if quit { want = false }
                    else {
                        switch action {
                        case .take, .fadeToBlack, .sceneTake: want = tab == .studio && console && !typing
                        case .selectTab, .back: want = console && !typing
                        case .recording, .streaming: want = !typing
                        default: want = true
                        }
                    }
                    let got = MenuKeyGate.allows(action, invocation: inv, isRepeat: held, tab: tab, consoleIsKeyWindow: console,
                                                 textEntryFocus: typing, quitPromptVisible: quit)
                    if got != want { expect(false, "gate \(action) \(inv) held=\(held) \(tab) console=\(console) typing=\(typing) quit=\(quit): got \(got)") }
                    rows += 1
                }}
            }}
        }}}
        expectEqual(rows, 9 * 2 * 2 * 4 * 2 * 2 * 2, "every combination was checked")

        // Modifier rows: the monitor decides which stroke is a Take, and only the exact chord.
        func decide(_ kind: TransportKeyEvent.Kind, _ mods: TransportKeyEvent.Modifiers) -> TransportKeyDecision {
            TransportKeys.decide(TransportKeyEvent(kind: kind, modifiers: mods, isRepeat: false, isStudioTab: true, isTextEntryFocus: false))
        }
        expectEqual(decide(.returnKey, [.command]), .alternateTake, "Cmd+Return")
        for mods: TransportKeyEvent.Modifiers in [[], [.shift], [.option], [.control], [.command, .shift], [.command, .option]] {
            expectEqual(decide(.returnKey, mods), .ignore, "Return with \(mods.rawValue) is not a Take")
        }
        expectEqual(decide(.b, [.command, .shift]), .toggleBlackout, "Cmd+Shift+B")
        for mods: TransportKeyEvent.Modifiers in [[], [.command], [.shift], [.option], [.command, .shift, .option]] {
            expectEqual(decide(.b, mods), .ignore, "B with \(mods.rawValue) is not FTB")
        }
    }

    @MainActor
    private static func testMenuBarSafety() {
        expectEqual(MenuSafety.violations(barItems(sceneEditModel())), [], "no item changes Program without saying so")
    }

    @MainActor
    private static func testMenuBarTakeFiresOnce() {
        let core = FakeTakeCore()
        let model = takeModel(core)
        var takes = 0
        model.takeForTesting = { takes += 1 }
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        let item = MenuBarModel.transport(model).first { $0.action == .take }!
        let key = TransportKeyEvent(kind: .returnKey, modifiers: [.command], isRepeat: false, isStudioTab: true, isTextEntryFocus: false)
        expect(model.handleTransportKey(key, takeOverride: { takes += 1 }), "the monitor consumes Cmd+Return on Studio")
        expectEqual(takes, 1, "(a) the key monitor: one Take")
        model.selectedTab = .sources
        model.performMenuBar(item, invocation: .keyEquivalent)
        expectEqual(takes, 1, "(b) a key the monitor passed on does not Take from Sources")
        model.performMenuBar(item, invocation: .pointer)
        expectEqual(takes, 2, "(c) the pointer Takes from any tab")
        model.selectedTab = .studio
        model.performMenuBar(item, invocation: .keyEquivalent)
        expectEqual(takes, 3, "(d) a key that reached the menu on Studio")
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: true)
        model.performMenuBar(item, invocation: .keyEquivalent)
        expectEqual(takes, 3, "(e) never while typing")
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: false, textEntryFocus: false)
        model.performMenuBar(item, invocation: .keyEquivalent)
        expectEqual(takes, 3, "(f) never from a pop-out")
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        model.previewSceneId = model.programSceneId
        let dimmed = MenuBarModel.transport(model).first { $0.action == .take }!
        model.performMenuBar(dimmed, invocation: .pointer)
        expectEqual(takes, 3, "(g) a dimmed Take does nothing, and does not queue")
        model.performMenuBar(item, invocation: .pointer)
        expectEqual(takes, 3, "(h) a stale enabled Take item re-checks canTake")
    }

    @MainActor
    private static func testMenuBarSpaceNeverShortcut() {
        for item in flat(barItems(sceneEditModel(), comms: true)) {
            guard let shortcut = item.shortcut else { continue }
            expect(shortcut.command, "\(item.title) needs Command")
            expect(shortcut.key != " ", "\(item.title) is not Space")
        }
        let typingSpace = TransportKeyEvent(kind: .space, modifiers: [], isRepeat: false, isStudioTab: true, isTextEntryFocus: true)
        expectEqual(TransportKeys.decide(typingSpace), .ignore, "typing a space Takes nothing")
    }

    @MainActor
    private static func testMenuBarActions() {
        let core = FakeTakeCore()
        let model = takeModel(core)
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        func perform(_ action: MenuAction, on m: AppModel, _ title: String = "x") {
            m.performMenuBar(.on(title, action), invocation: .pointer)
        }
        perform(.selectTab(.audio), on: model)
        expectEqual(model.selectedTab, .audio, "selectTab")
        perform(.selectTab(.comms), on: model)
        expectEqual(model.selectedTab, .audio, "Comms does nothing while hidden")

        var sent: [JSONObject] = []
        model.coreCommandCaptureForTesting = { sent.append($0) }
        perform(.multiviewLayout("grid"), on: model)
        expectEqual(model.multiviewLayoutMode, "grid", "layout mode")
        let reference = takeModel(FakeTakeCore())
        var direct: [JSONObject] = []
        reference.coreCommandCaptureForTesting = { direct.append($0) }
        reference.configureMultiviewer(mode: "grid")
        expectEqual(sent.count, 1, "one layout command")
        expectEqual(sent.map { ($0["commands"] as? [JSONObject])?.first?["mode"] as? String },
                    direct.map { ($0["commands"] as? [JSONObject])?.first?["mode"] as? String }, "sent as configureMultiviewer sends it")
        perform(.multiviewLayout("bogus"), on: model)
        expectEqual(model.multiviewLayoutMode, "grid", "an unknown layout is ignored")

        model.selectedTab = .studio
        model.openEdit(EditLink(kind: .scene, id: "s1"), window: "main")
        expectEqual(model.selectedTab, .scenes, "jumped")
        perform(.back, on: model)
        expectEqual(model.selectedTab, .studio, "Back returns")

        var opened: [String] = []
        model.openWindowById = { opened.append($0) }
        perform(.openWindow(PopoutWindow.audioMixer), on: model)
        expectEqual(opened, [PopoutWindow.audioMixer], "the injected opener gets the id")
        let before = (model.selectedTab, opened.count)
        model.performMenuBar(.off("Back", .back, "Nothing to go back to."), invocation: .pointer)
        model.performMenuBar(.off("Win", .openWindow("x"), "no"), invocation: .pointer)
        expect(before.0 == model.selectedTab && before.1 == opened.count, "a dimmed item does nothing")
    }

    @MainActor
    private static func testMenuBarFtb() {
        let off = sceneEditModel()
        let dimmed = MenuBarModel.transport(off).first { $0.action == .fadeToBlack }!
        expect(!dimmed.enabled, "FTB is dimmed with the engine off")
        expectEqual(dimmed.reason, AppModel.ftbOffline, "with the model's own sentence")
        expectEqual(MenuBarModel.transport(off).first { $0.action == .fadeToBlack }?.shownTitle, "Fade to black — \(AppModel.ftbOffline)", "shown title")
        off.performMenuBar(dimmed, invocation: .pointer)
        expectEqual(MenuSafety.violations([dimmed]), [], "label says Fade to black")

        let core = FakeTakeCore()
        let model = takeModel(core)
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        let item = MenuBarModel.transport(model).first { $0.action == .fadeToBlack }!
        expect(item.enabled, "enabled with the engine up")
        core.hold = true
        model.performMenuBar(item, invocation: .keyEquivalent)
        spin(until: { !core.bodies.isEmpty }, limit: 2)
        expectEqual(core.bodies.count, 1, "one request in flight")
        expect(model.fadeToBlackRefusal == AppModel.ftbInFlight, "in flight is reported")
        let busy = MenuBarModel.transport(model).first { $0.action == .fadeToBlack }!
        expect(!busy.enabled, "dimmed while one is in flight")
        model.performMenuBar(item, invocation: .pointer)
        model.performMenuBar(busy, invocation: .pointer)
        spin(until: { false }, limit: 0.25)
        expectEqual(core.bodies.count, 1, "a second press does not queue")
        core.hold = false
        spin(until: { model.fadeToBlackRefusal == nil }, limit: 3)
        model.selectedTab = .sources
        model.performMenuBar(item, invocation: .keyEquivalent)
        spin(until: { false }, limit: 0.25)
        expectEqual(core.bodies.count, 1, "a key from Sources sends nothing")
    }

    @MainActor
    private static func testMenuBarTypingBlocksTabKeys() {
        let model = sceneEditModel()
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: true)
        for item in MenuBarModel.view(model, commsEnabled: false) where item.shortcut != nil {
            model.performMenuBar(item, invocation: .keyEquivalent)
        }
        expectEqual(model.selectedTab, .studio, "Cmd+1-9 do nothing while typing")
        model.selectedTab = .sources
        model.openEdit(EditLink(kind: .scene, id: "s1"), window: "main")
        let back = MenuBarModel.view(model, commsEnabled: false).first { $0.action == .back }!
        model.performMenuBar(back, invocation: .keyEquivalent)
        expectEqual(model.selectedTab, .scenes, "Cmd+[ does nothing while typing")
        model.performMenuBar(back, invocation: .pointer)
        expectEqual(model.selectedTab, .sources, "but the menu item does")
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: false, textEntryFocus: false)
        let audio = MenuBarModel.view(model, commsEnabled: false).first { $0.action == .selectTab(.audio) }!
        model.performMenuBar(audio, invocation: .keyEquivalent)
        expectEqual(model.selectedTab, .sources, "a pop-out's Cmd+7 does not move the console")
    }

    private static func testMenuInvocationClassifier() {
        let take = MenuShortcut(key: "\r", command: true, shift: false)
        func key(_ chars: String, cmd: Bool = false, shift: Bool = false, option: Bool = false) -> MenuEventInfo {
            MenuEventInfo(isKeyDown: true, characters: chars, command: cmd, shift: shift, option: option)
        }
        expectEqual(MenuInvocationClassifier.classify(event: key("\r", cmd: true), shortcut: take), .keyEquivalent, "Cmd+Return is Take's key")
        expectEqual(MenuInvocationClassifier.classify(event: key("\u{3}", cmd: true), shortcut: take), .keyEquivalent, "Cmd+Enter too")
        expectEqual(MenuInvocationClassifier.classify(event: key("\r"), shortcut: take), .selection, "bare Return in keyboard menu navigation")
        expectEqual(MenuInvocationClassifier.classify(event: key("\r", cmd: true, shift: true), shortcut: take), .keyEquivalent, "any Command key-down is a key equivalent (the stricter rule)")
        expectEqual(MenuInvocationClassifier.classify(event: key("\r", cmd: true, option: true), shortcut: take), .keyEquivalent, "Cmd+Option+Return likewise")
        expectEqual(MenuInvocationClassifier.classify(event: key("b", cmd: false), shortcut: take), .selection, "a stale key-down of another key without Command")
        expectEqual(MenuInvocationClassifier.classify(event: MenuEventInfo(isKeyDown: false, characters: ""), shortcut: take), .selection, "a mouse-up")
        expectEqual(MenuInvocationClassifier.classify(event: nil, shortcut: take), .unknown, "no current event")
        expectEqual(MenuInvocationClassifier.classify(event: key("\r", cmd: true), shortcut: nil), .keyEquivalent, "Command decides, not the item")
        expectEqual(MenuInvocationClassifier.classify(event: key("b", cmd: true, shift: true),
                                                      shortcut: MenuShortcut(key: "b", command: true, shift: true)), .keyEquivalent, "Cmd+Shift+B")
        expectEqual(MenuInvocationClassifier.invocation(.unknown, action: .take), .keyEquivalent, "Take fails closed")
        expectEqual(MenuInvocationClassifier.invocation(.unknown, action: .fadeToBlack), .keyEquivalent, "FTB fails closed")
        expectEqual(MenuInvocationClassifier.invocation(.unknown, action: .sceneTake("s1")), .keyEquivalent, "Scene > Take fails closed")
        expectEqual(MenuInvocationClassifier.invocation(.unknown, action: .recording(on: true)), .keyEquivalent, "Start Recording fails closed")
        expectEqual(MenuInvocationClassifier.invocation(.unknown, action: .audioMute("101", on: true)), .keyEquivalent, "every on-air action fails closed")
        expectEqual(MenuInvocationClassifier.invocation(.unknown, action: .selectTab(.audio)), .pointer, "other items follow the click rule")
        expectEqual(MenuInvocationClassifier.invocation(.selection, action: .take), .pointer, "a selection follows the click rules")
    }

    /// A key-down with Command held is a key equivalent whatever its characters are: on Russian, Greek, Hebrew or
    /// Dvorak-QWERTY-Cmd layouts macOS still matches the Latin shortcut but the event's characters differ.
    @MainActor
    private static func testMenuBarNonLatinLayouts() {
        let all = flat(barItems(sceneEditModel(), comms: true)).filter { $0.action != nil }
        for item in all {
            for chars in ["и", "α", "ב", "&", "7"] {
                let event = MenuEventInfo(isKeyDown: true, characters: chars, command: true, shift: item.shortcut?.shift ?? false)
                expectEqual(MenuInvocationClassifier.classify(event: event, shortcut: item.shortcut), .keyEquivalent,
                            "\(item.title) with Command and \(chars)")
            }
        }
        expectEqual(MenuInvocationClassifier.classify(event: MenuEventInfo(isKeyDown: true, characters: " "), shortcut: nil), .selection, "bare Space in menu navigation")

        let core = FakeTakeCore()
        let model = takeModel(core)
        var takes = 0
        model.takeForTesting = { takes += 1 }
        let ftb = MenuBarModel.transport(model).first { $0.action == .fadeToBlack }!
        let take = MenuBarModel.transport(model).first { $0.action == .take }!
        let russianB = MenuEventInfo(isKeyDown: true, characters: "и", command: true, shift: true)
        func fade(tab: StudioTab, console: Bool = true, typing: Bool = false) -> Int {
            model.selectedTab = tab
            model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: console, textEntryFocus: typing)
            model.currentMenuEventForTesting = { russianB }
            let before = core.bodies.count
            model.performMenuBar(ftb)
            spin(until: { core.bodies.count > before }, limit: 0.3)
            return core.bodies.count - before
        }
        expectEqual(fade(tab: .sources), 0, "Cmd+Shift+(non-Latin B) on Sources does not fade")
        expectEqual(fade(tab: .studio, console: false), 0, "nor from a pop-out")
        expectEqual(fade(tab: .studio, typing: true), 0, "nor while a field has focus")
        expectEqual(fade(tab: .studio), 1, "on Studio in the console it fades once through the menu path (the key monitor matches by character and passes it on)")
        model.selectedTab = .sources
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        model.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: true, characters: "\r") }
        model.performMenuBar(take)
        expectEqual(takes, 1, "bare Return on Sources still runs a selected Take")
    }

    /// A refused menu choice is shown where the operator is (the footer status every tab carries) and never left stale.
    @MainActor
    private static func testMenuBarRefusalNotice() {
        let model = takeModel(FakeTakeCore())
        model.takeForTesting = {}
        let ftb = MenuBarModel.transport(model).first { $0.action == .fadeToBlack }!
        model.selectedTab = .sources
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        model.currentMenuEventForTesting = { nil }
        model.performMenuBar(ftb)
        expectEqual(model.takeStatus, "Fade to black was not run. Press it again from the Studio tab.", "uses the action's own name")
        model.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: false, characters: "") }
        model.performMenuBar(MenuBarModel.view(model, commsEnabled: false).first { $0.action == .selectTab(.audio) }!)
        expectEqual(model.takeStatus, "", "the next successful menu action clears it")
        let source = sourceFile("StudioFooter.swift") ?? ""
        expect(source.contains("model.takeStatus"), "the footer shows takeStatus on every tab")
    }

    @MainActor
    private static func testMenuEventTranslation() {
        func keyEvent(_ chars: String, _ flags: NSEvent.ModifierFlags, held: Bool = false) -> NSEvent? {
            NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: flags, timestamp: 0, windowNumber: 0, context: nil,
                             characters: chars, charactersIgnoringModifiers: chars, isARepeat: held, keyCode: 11)
        }
        expectEqual(MenuEventInfo.from(keyEvent("B", [.command, .shift], held: true))?.isRepeat, true, "a held key's repeat is marked")
        expectEqual(MenuEventInfo.from(keyEvent("B", [.command, .shift]))?.isRepeat, false, "a first press is not")
        let cmdShiftB = MenuEventInfo.from(keyEvent("B", [.command, .shift]))
        expectEqual(cmdShiftB, MenuEventInfo(isKeyDown: true, characters: "b", command: true, shift: true), "key-down: lowercased, flags mapped")
        expectEqual(MenuEventInfo.from(keyEvent("\r", [.command])),
                    MenuEventInfo(isKeyDown: true, characters: "\r", command: true), "Cmd+Return")
        expectEqual(MenuEventInfo.from(keyEvent("x", [.option, .control]))?.option, true, "option mapped")
        expectEqual(MenuEventInfo.from(keyEvent("x", [.option, .control]))?.control, true, "control mapped")
        let up = NSEvent.mouseEvent(with: .leftMouseUp, location: .zero, modifierFlags: [.command], timestamp: 0, windowNumber: 0,
                                    context: nil, eventNumber: 0, clickCount: 1, pressure: 0)
        expectEqual(MenuEventInfo.from(up), MenuEventInfo(isKeyDown: false, characters: ""), "a mouse-up reads no characters")
        expect(MenuEventInfo.from(nil) == nil, "no event")
    }

    /// Drives the real entry point with injected current events; no explicit invocation anywhere.
    @MainActor
    private static func testMenuBarDispatchUsesEvent() {
        let model = takeModel(FakeTakeCore())
        var takes = 0
        model.takeForTesting = { takes += 1 }
        let item = MenuBarModel.transport(model).first { $0.action == .take }!
        let cmdReturn = MenuEventInfo(isKeyDown: true, characters: "\r", command: true)
        let bareReturn = MenuEventInfo(isKeyDown: true, characters: "\r")
        let mouseUp = MenuEventInfo(isKeyDown: false, characters: "")
        func fire(_ event: MenuEventInfo?, tab: StudioTab, console: Bool = true, typing: Bool = false) -> Int {
            model.selectedTab = tab
            model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: console, textEntryFocus: typing)
            model.currentMenuEventForTesting = { event }
            let before = takes
            model.performMenuBar(item)
            return takes - before
        }
        expectEqual(fire(cmdReturn, tab: .studio), 1, "Cmd+Return on Studio Takes")
        expectEqual(fire(cmdReturn, tab: .sources), 0, "Cmd+Return on Sources is refused")
        expectEqual(fire(cmdReturn, tab: .studio, typing: true), 0, "Cmd+Return while typing is refused")
        expectEqual(fire(cmdReturn, tab: .studio, console: false), 0, "Cmd+Return from a pop-out is refused")
        expectEqual(fire(bareReturn, tab: .sources), 1, "Return in keyboard menu navigation on Sources Takes (a deliberate selection)")
        expectEqual(fire(bareReturn, tab: .studio, typing: true), 1, "and while a field has focus")
        expectEqual(fire(mouseUp, tab: .sources), 1, "a click Takes from any tab")
        expectEqual(fire(mouseUp, tab: .studio, console: false), 1, "a click from the Window menu of a pop-out")
        expectEqual(fire(nil, tab: .studio), 1, "unknown event on Studio, console, not typing: the strict rule allows it")
        expectEqual(fire(nil, tab: .sources), 0, "unknown event fails closed off Studio")
        expectEqual(model.takeStatus, AppModel.menuSelectionRefused("Take"), "and says so on the footer status line every tab shows")
        model.selectedTab = .studio
        expectEqual(model.takeStatus, "", "a tab change clears it")
        expectEqual(fire(nil, tab: .studio, typing: true), 0, "unknown event while typing fails closed")
        expectEqual(fire(nil, tab: .studio, console: false), 0, "unknown event outside the console fails closed")
        let tab = MenuBarModel.view(model, commsEnabled: false).first { $0.action == .selectTab(.audio) }!
        model.selectedTab = .studio
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: true)
        model.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: true, characters: "7", command: true) }
        model.performMenuBar(tab)
        expectEqual(model.selectedTab, .studio, "Cmd+7 while typing is refused")
        model.currentMenuEventForTesting = { bareReturn }
        model.performMenuBar(tab)
        expectEqual(model.selectedTab, .audio, "choosing Audio by keyboard navigation while a field has focus works")
    }

    /// A HELD key reaches the menu path as a first key-down and then repeats (~every 35-80 ms after the initial
    /// delay). The in-flight guards cover only a command still running, so a repeat arriving after it finished
    /// would Take back or restore the picture. Through the real seam, with the real Take and FTB commands.
    @MainActor
    private static func testMenuBarHeldKeyActsOnce() {
        let core = FakeTakeCore()
        let model = takeModel(core)   // Program s2, Preview s1
        model.selectedTab = .studio
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        let take = MenuBarModel.transport(model).first { $0.action == .take }!
        let ftb = MenuBarModel.transport(model).first { $0.action == .fadeToBlack }!
        func takesSent() -> Int { core.bodies.indices.filter { core.types($0).contains("begin-take-transition") }.count }
        func press(_ item: MenuItemModel, _ event: MenuEventInfo) {
            model.currentMenuEventForTesting = { event }
            model.performMenuBar(item)
            spin(until: { false }, limit: 0.15)
            spin(until: { !model.takeInFlight && model.fadeToBlackRefusal == nil }, limit: 3)
        }
        let cmdReturn = MenuEventInfo(isKeyDown: true, characters: "\r", command: true)
        var held = cmdReturn
        held.isRepeat = true

        press(take, cmdReturn)
        expectEqual(takesSent(), 1, "the first key-down Takes once")
        expect(model.programSceneId == "s1" && model.previewSceneId == "s2", "Program and Preview swapped")
        for _ in 0..<3 { press(take, held) }
        expectEqual(takesSent(), 1, "repeats after the Take completed send nothing")
        expect(model.programSceneId == "s1" && model.previewSceneId == "s2", "and never swap Program back")
        expectEqual(model.takeStatus, TakeStatusText.programUpdated, "a repeat is refused silently")
        press(take, cmdReturn)
        expectEqual(takesSent(), 2, "a second, separate press Takes again")
        expectEqual(model.programSceneId, "s2", "the deliberate second Take swaps back")

        // Non-Latin layout: the key monitor matches "b" by character and passes Cmd+Shift+(и) to the menu.
        let russianB = MenuEventInfo(isKeyDown: true, characters: "и", command: true, shift: true)
        var heldB = russianB
        heldB.isRepeat = true
        let before = core.bodies.count
        press(ftb, russianB)
        expectEqual(core.bodies.count - before, 1, "the first Cmd+Shift+B asks for Fade to black once")
        for _ in 0..<3 { press(ftb, heldB) }
        expectEqual(core.bodies.count - before, 1, "holding it never asks again (no fade-then-restore)")
        press(ftb, russianB)
        expectEqual(core.bodies.count - before, 2, "a second press asks again")

        // A repeat read as a selection (bare Return held) is refused too; a click is never a repeat.
        var heldBare = MenuEventInfo(isKeyDown: true, characters: "\r")
        heldBare.isRepeat = true
        model.selectedTab = .sources
        let sent = takesSent()
        press(take, heldBare)
        expectEqual(takesSent(), sent, "a held bare Return does not Take")
        press(take, MenuEventInfo(isKeyDown: false, characters: ""))
        expectEqual(takesSent(), sent + 1, "a click still Takes from Sources")
    }

    /// Which refusal shows what, case by case (controller ruling, review round 3).
    private static func testMenuRefusalNoticeRules() {
        let takeNotice = TakeStatusText.menuRefused("Take")
        let ftbNotice = TakeStatusText.menuRefused("Fade to black")
        func notice(_ refusal: MenuRefusal, _ cls: MenuInvocationClass = .keyEquivalent,
                    status: String = "", last: String? = nil, for action: MenuAction = .take) -> String? {
            MenuRefusalNotice.text(action: action, refusal: refusal, classification: cls, currentStatus: status, lastNotice: last)
        }
        expectEqual(notice(.offStudio), takeNotice, "a key equivalent on another tab says so")
        expectEqual(notice(.offStudio, for: .fadeToBlack), ftbNotice, "in the action's own name")
        expectEqual(notice(.textEntry), nil, "typing: silent (never interrupt someone typing)")
        expectEqual(notice(.notConsole), nil, "a pop-out is key: silent (the main footer is not visible there)")
        expectEqual(notice(.repeatPress), nil, "a held key's repeat: silent")
        expectEqual(notice(.repeatPress, .unknown), nil, "a repeat is silent even with an unclassifiable event")
        expectEqual(notice(.quitPrompt), nil, "under the quit prompt: silent")
        expectEqual(notice(.offStudio, .unknown), takeNotice, "an unknown event on another tab: press it from Studio")
        for refusal in [MenuRefusal.textEntry, .notConsole, .quitPrompt] {
            expectEqual(notice(refusal, .unknown), TakeStatusText.menuChooseAgain("Take"),
                        "an unknown event elsewhere: choose it again, never \"from the Studio tab\" (\(refusal))")
        }
        expectEqual(notice(.offStudio, for: .sceneTake("s1")), takeNotice, "Scene > Take names itself Take")
        expectEqual(notice(.textEntry, .unknown, for: .recording(on: true)), TakeStatusText.menuChooseAgain("Start Recording"),
                    "Start Recording in its own words")
        expectEqual(notice(.textEntry, for: .selectTab(.audio)), nil, "Cmd+7 while typing: silent")
        expectEqual(notice(.notConsole, .unknown, for: .back), nil, "only Take and Fade to black ever show a notice")

        // Never overwrite a more important message.
        let rollback = "Take was not confirmed; previous local Program restored. Verify live output before retrying. boom"
        let important = [rollback,
                         "Take was not confirmed; newer local edits preserved. Verify live output. boom",
                         "Program selected locally; Take was not sent because the media core is offline.",
                         "Shot Layout Take is awaiting confirmation. Retry Take to check the same operation.",
                         "Take unavailable - Preview is already on Program.",
                         "Media core did not acknowledge FTB.", AppModel.ftbOffline,
                         "The core could not confirm the Take. Cue the Shot Layout again.",
                         "Mic audio sync not applied: x", "Choose an audio processing target first"]
        for status in important {
            expectEqual(notice(.offStudio, status: status), nil, "keeps \"\(status)\"")
            expectEqual(notice(.offStudio, .unknown, status: status), nil, "keeps it for an unknown event too: \"\(status)\"")
        }
        for status in ["", TakeStatusText.programUpdated, TakeStatusText.ftbFading, TakeStatusText.ftbRestoring,
                       TakeStatusText.transitionPrefix + "Cut", takeNotice, ftbNotice, TakeStatusText.menuChooseAgain("Take")] {
            expectEqual(notice(.offStudio, status: status, for: .fadeToBlack), ftbNotice, "may replace \"\(status)\"")
        }
    }

    /// Each surface, through the real seam, with a real rollback message from a failed Take.
    @MainActor
    private static func testMenuBarRefusalNoticePerSurface() {
        let core = FakeTakeCore()
        let model = takeModel(core)
        var takes = 0
        model.takeForTesting = { takes += 1 }
        let take = MenuBarModel.transport(model).first { $0.action == .take }!
        let ftb = MenuBarModel.transport(model).first { $0.action == .fadeToBlack }!
        let cmdReturn = MenuEventInfo(isKeyDown: true, characters: "\r", command: true)
        func press(_ item: MenuItemModel, _ event: MenuEventInfo?, tab: StudioTab, console: Bool = true, typing: Bool = false) {
            model.selectedTab = tab
            model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: console, textEntryFocus: typing)
            model.currentMenuEventForTesting = { event }
            model.performMenuBar(item)
        }
        func reset() { model.selectedTab = .studio; model.takeStatus = ""; model.menuRefusalText = nil }

        press(take, cmdReturn, tab: .sources)
        expectEqual(model.takeStatus, TakeStatusText.menuRefused("Take"), "Cmd+Return on Sources: the notice")
        press(ftb, MenuEventInfo(isKeyDown: true, characters: "и", command: true, shift: true), tab: .audio)
        expectEqual(model.takeStatus, TakeStatusText.menuRefused("Fade to black"), "Cmd+Shift+B on Audio: its own notice")
        reset()
        press(take, cmdReturn, tab: .sources, typing: true)
        expectEqual(model.takeStatus, "", "typing on Sources: silent")
        press(take, cmdReturn, tab: .studio, typing: true)
        expectEqual(model.takeStatus, "", "typing on Studio: silent")
        press(take, cmdReturn, tab: .studio, console: false)
        expectEqual(model.takeStatus, "", "a pop-out is key: silent")
        press(take, cmdReturn, tab: .sources, console: false)
        expectEqual(model.takeStatus, "", "a pop-out is key while the console is on Sources: silent")
        var held = cmdReturn
        held.isRepeat = true
        press(take, held, tab: .sources)
        expectEqual(model.takeStatus, "", "a held key on Sources: silent")
        expectEqual(takes, 0, "none of these Took")

        reset()
        model.takeStatus = TakeStatusText.programUpdated
        press(take, cmdReturn, tab: .sources)
        expectEqual(model.takeStatus, TakeStatusText.menuRefused("Take"), "replaces the benign \"Program updated\"")

        // A real rollback message, written by a failed Take.
        reset()
        model.takeForTesting = nil
        core.failure = "boom"
        _ = runTake(model)
        let rollback = model.takeStatus
        expect(rollback.hasPrefix("Take was not confirmed; previous local Program restored."), "the failed Take left its rollback message")
        core.failure = nil
        model.takeForTesting = { takes += 1 }
        press(take, cmdReturn, tab: .sources)
        expectEqual(model.takeStatus, rollback, "a refused key on Sources never overwrites the rollback message")
        press(take, nil, tab: .sources)
        expectEqual(model.takeStatus, rollback, "nor does an unknown event")
        expectEqual(model.menuRefusalText, nil, "nothing was recorded as shown")
        model.selectedTab = .zoom
        expectEqual(model.takeStatus, rollback, "and a tab change does not clear it")
    }

    /// NSApp is nil in the headless harness: the install is pinned at the source.
    @MainActor
    private static func testMenuBarWiring() {
        let app = sourceFile("ShellApp.swift") ?? ""
        expect(app.contains("ConsoleCommands(model: model)"), "ShellApp installs ConsoleCommands")
        expect(app.contains("CommandGroup(replacing: .newItem) {}"), "New Window stays removed")
        let cmds = sourceFile("MenuBarCommands.swift") ?? ""
        expect(cmds.contains("CommandGroup(before: .toolbar)"), "View items join SwiftUI's own View menu")
        expect(!cmds.contains("CommandMenu(\"View\")"), "no second View menu")
        expect(cmds.contains("CommandMenu(\"Transport\")") && cmds.contains("CommandMenu(\"Scene\")"), "Transport and Scene menus")
        expect(cmds.contains("MenuItemsView(") && cmds.contains("model.performMenuBar("), "items render from the model and act through performMenuBar")
        expect(cmds.contains("MenuBarModel.view(") && cmds.contains("MenuBarModel.transport(") && cmds.contains("MenuBarModel.scene("), "built from the pure model")
        expect(!cmds.contains("keyboardShortcut"), "shortcuts come only from MenuItemModel.shortcut")
        let dispatch = sourceFile("MenuDispatch.swift") ?? ""
        for name in ["case .take:", "case .fadeToBlack:", "case .selectTab", "case .multiviewLayout", "case .recording",
                     "case .streaming", "case .openWindow", "func performMenuBar"] {
            expect(dispatch.contains(name), "dispatch has \(name)")
        }
        expect(dispatch.contains("MenuKeyGate.refusal("), "performMenuBar asks the gate")
        expect(dispatch.contains("isRepeat: event?.isRepeat"), "and tells it whether the key is held")
        expect(dispatch.contains("MenuRefusalNotice.text("), "a refusal's notice is the pure function's decision")
        expect(dispatch.contains("MenuInvocationClassifier.classify("), "and classifies the invocation from the event and the item's shortcut")
        expect(!dispatch.contains("type == .keyDown"), "no bare key-down test decides the gate")
        expect(!app.contains("CommandMenu(\"View\")"), "ShellApp adds no menus of its own")
    }
}
