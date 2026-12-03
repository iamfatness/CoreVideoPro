// C18a integration of Lanes 2, 3 and 4: what no lane could test alone. Every MenuAction is classified once
// (MenuActionRules); the menu-bar key gate covers the source and audio actions; each lane's refusal keeps to
// its own line; only the console window hosts the confirm and the rename bubble.

import Foundation

extension ShellTests {

    @MainActor
    static var menuIntCases: [(String, () -> Void)] {
        [
            ("menu-int/every-action-classified", testEveryMenuActionClassified),
            ("menu-int/built-items-match-the-confirm-rule", testBuiltItemsMatchConfirmRule),
            ("menu-int/held-key-and-typing-never-fire-source-or-audio", testHeldKeyAndTypingGateSourceAudio),
            ("menu-int/held-key-through-performmenubar", testHeldKeyThroughPerformMenuBar),
            ("menu-int/refusals-keep-their-own-lines", testRefusalsKeepTheirOwnLines),
            ("menu-int/hosts-in-the-console-only", testHostsInTheConsoleOnly),
            ("menu-int/remove-confirms-target-by-id", testRemoveConfirmsTargetById),
        ]
    }

    /// One example of every MenuAction case. `expectedRule` below is an exhaustive switch with no `default:`, so
    /// adding a case to MenuAction does not compile until this test (and MenuActionRules) classify it.
    private static let everyMenuActionExample: [MenuAction] = [
        .edit(EditLink(kind: .source, id: "zoom:101")),
        .sceneCue("s1"), .sceneTake("s1"), .sceneRename("s1"), .sceneDuplicate("s1"), .sceneRemove("s1"),
        .sourcePreview(slot: 1), .sourceRename(slot: 1), .sourceGrade(slot: 1), .sourceIso(slot: 1),
        .sourceRemoveFromScene(sceneId: "s1", layerIndex: 0),
        .audioMute("101", on: true), .audioSolo("101", on: true),
        .audioRoute(channel: "101", bus: "master", on: true), .audioRoute(channel: "101", bus: "aux-1", on: true),
        .audioLipSync("101"),
        .take, .fadeToBlack, .editLayoutHere, .multiviewLayout("grid"),
        .selectTab(.audio), .back, .toggleRecording, .toggleStreaming, .openWindow(PopoutWindow.audioMixer),
    ]

    /// The classification written out longhand, independently of the production function.
    private static func expectedRule(_ action: MenuAction) -> MenuActionRules.Rule {
        typealias R = MenuActionRules.Rule
        let none = R(changesOnAir: false, confirms: false, changesProgram: false, changesProgramAudio: false, key: .open)
        switch action {
        case .edit, .sceneRename, .sceneDuplicate, .sourceRename, .sourceGrade, .audioLipSync,
             .editLayoutHere, .multiviewLayout, .openWindow:
            return none
        case .selectTab, .back:
            return R(changesOnAir: false, confirms: false, changesProgram: false, changesProgramAudio: false, key: .console)
        case .sceneRemove, .sourceRemoveFromScene:
            return R(changesOnAir: false, confirms: true, changesProgram: false, changesProgramAudio: false, key: .open)
        case .sceneCue, .sourcePreview, .sourceIso:
            return R(changesOnAir: true, confirms: false, changesProgram: false, changesProgramAudio: false, key: .notWhileTyping)
        case .audioMute, .audioSolo:
            return R(changesOnAir: true, confirms: false, changesProgram: false, changesProgramAudio: true, key: .notWhileTyping)
        case .audioRoute(_, let bus, _):
            return R(changesOnAir: true, confirms: false, changesProgram: false,
                     changesProgramAudio: MenuSafety.programAudioBusIds.contains(bus), key: .notWhileTyping)
        case .sceneTake:
            return R(changesOnAir: true, confirms: false, changesProgram: true, changesProgramAudio: false, key: .open)
        case .take, .fadeToBlack:
            return R(changesOnAir: true, confirms: false, changesProgram: true, changesProgramAudio: false, key: .studioConsole)
        case .toggleRecording, .toggleStreaming:
            return R(changesOnAir: true, confirms: false, changesProgram: false, changesProgramAudio: false, key: .open)
        }
    }

    /// The case name alone (payload dropped), exhaustive, so the example list can be checked for completeness.
    private static func caseName(_ action: MenuAction) -> String {
        switch action {
        case .edit: return "edit"
        case .sceneCue: return "sceneCue"
        case .sceneTake: return "sceneTake"
        case .sceneRename: return "sceneRename"
        case .sceneDuplicate: return "sceneDuplicate"
        case .sceneRemove: return "sceneRemove"
        case .sourcePreview: return "sourcePreview"
        case .sourceRename: return "sourceRename"
        case .sourceGrade: return "sourceGrade"
        case .sourceIso: return "sourceIso"
        case .sourceRemoveFromScene: return "sourceRemoveFromScene"
        case .audioMute: return "audioMute"
        case .audioSolo: return "audioSolo"
        case .audioRoute: return "audioRoute"
        case .audioLipSync: return "audioLipSync"
        case .take: return "take"
        case .fadeToBlack: return "fadeToBlack"
        case .editLayoutHere: return "editLayoutHere"
        case .multiviewLayout: return "multiviewLayout"
        case .selectTab: return "selectTab"
        case .back: return "back"
        case .toggleRecording: return "toggleRecording"
        case .toggleStreaming: return "toggleStreaming"
        case .openWindow: return "openWindow"
        }
    }

    private static func testEveryMenuActionClassified() {
        // 24 cases in MenuAction. A new case breaks `caseName` and `expectedRule` at compile time; this count
        // makes sure the example list was extended too.
        expectEqual(Set(everyMenuActionExample.map(caseName)).count, 24, "one example of every MenuAction case")
        for action in everyMenuActionExample {
            expectEqual(MenuActionRules.rule(action), expectedRule(action), "\(action) classified")
            expectEqual(MenuKeyGate.togglesOnAir(action), expectedRule(action).changesOnAir, "\(action): repeat guard reads the rule")
        }
        // Dispatch and the dispatcher's switch: exhaustive, no default swallowing a case.
        let dispatch = functionBody(named: "func dispatchMenu(", in: "MenuDispatch.swift") ?? ""
        expect(!dispatch.isEmpty, "found dispatchMenu")
        expect(!dispatch.contains("default:"), "dispatchMenu has no default arm")
        for name in Set(everyMenuActionExample.map(caseName)) {
            expect(dispatch.contains("case .\(name)") || dispatch.contains(", .\(name)"), "dispatchMenu has an arm for .\(name)")
        }
        let gate = sourceFile("MenuBarModel.swift") ?? ""
        expect(gate.contains("MenuActionRules.rule(action).changesOnAir"), "the repeat guard reads the one classification")
        expect(gate.contains("switch MenuActionRules.rule(action).key"), "the key gate reads the one classification")
    }

    @MainActor
    private static func testBuiltItemsMatchConfirmRule() {
        func flatItems(_ items: [MenuItemModel]) -> [MenuItemModel] { items.flatMap { [$0] + flatItems($0.children ?? []) } }
        let model = sceneEditModel()
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        model.openSourceGradeWindow = { _ in }
        var strip = AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")
        strip.sourceMuted = false
        model.strips = [strip]
        model.selectOrRouteSend(source: "101", bus: "master")
        let tileContext = SourceMenuContext(sourceId: "zoom:101", name: "Dana", slot: 1, assigned: true, isoAvailable: true,
                                            isoOn: false, audioChannel: "101", sceneId: "s1", layerIndex: 0)
        let popoutReachable = SourceMenu.tileItems(tileContext)
            + (AudioStripMenu.context(model, stripId: "101").map(AudioStripMenu.items) ?? [])
        let all = SceneMenu.items(SceneMenu.context(model, sceneId: "s1"))
            + SourceMenu.items(SourceMenu.context(model, slot: model.slots[0], sceneId: "s1", layerIndex: 0))
            + popoutReachable
            + MenuBarModel.view(model, commsEnabled: false) + MenuBarModel.transport(model) + MenuBarModel.scene(model)
            + MenuBarModel.window()
        var checked = 0
        for item in flatItems(all) where !item.isSeparator {
            guard let action = item.action else { continue }
            expectEqual(item.confirm, MenuActionRules.rule(action).confirms, "\(item.title): confirm matches the rule")
            checked += 1
        }
        expect(checked > 20, "every builder contributed items (\(checked))")
        expect(!flatItems(popoutReachable).contains { $0.confirm }, "nothing a pop-out can show asks the confirm")
        expectEqual(MenuSafety.violations(all), [], "every built item is honest about Program")
        // Every action that confirms has an anchor and (for a layer) an id target.
        for action in everyMenuActionExample where MenuActionRules.rule(action).confirms {
            expect(!MenuConfirmCopy.anchor(for: action).isEmpty, "\(action): confirm anchor")
        }
    }

    private static func testHeldKeyAndTypingGateSourceAudio() {
        func gate(_ action: MenuAction, _ inv: MenuInvocation, typing: Bool = false, held: Bool = false,
                  console: Bool = true, tab: StudioTab = .sources) -> Bool {
            MenuKeyGate.allows(action, invocation: inv, isRepeat: held, tab: tab, consoleIsKeyWindow: console,
                               textEntryFocus: typing, quitPromptVisible: false)
        }
        let lane23: [MenuAction] = [.sceneCue("s1"), .sourcePreview(slot: 1), .sourceIso(slot: 1),
                                    .audioMute("101", on: true), .audioSolo("101", on: false),
                                    .audioRoute(channel: "101", bus: "master", on: true),
                                    .audioRoute(channel: "101", bus: "aux-1", on: false)]
        for action in lane23 {
            expect(!gate(action, .keyEquivalent, held: true), "\(action): a held key never re-fires it")
            expect(!gate(action, .pointer, held: true), "\(action): nor a repeat read as a selection")
            expect(!gate(action, .keyEquivalent, typing: true), "\(action): no key equivalent while typing")
            expectEqual(MenuKeyGate.refusal(action, invocation: .keyEquivalent, isRepeat: false, tab: .sources,
                                            consoleIsKeyWindow: true, textEntryFocus: true, quitPromptVisible: false),
                        .textEntry, "\(action): refused as typing")
            expect(gate(action, .keyEquivalent), "\(action): a key equivalent, nobody typing, acts")
            expect(gate(action, .keyEquivalent, console: false), "\(action): from a pop-out (the multiview and mixer are pop-outs)")
            expect(gate(action, .pointer, typing: true), "\(action): a click while a field has focus acts")
        }
        // Not on-air: a held key may repeat them, typing does not block them.
        for action: MenuAction in [.sourceRename(slot: 1), .sourceGrade(slot: 1), .audioLipSync("101")] {
            expect(gate(action, .keyEquivalent, held: true), "\(action) is not on-air state")
        }
        // Removes confirm first: a repeat only re-asks the same confirm.
        expect(gate(.sourceRemoveFromScene(sceneId: "s1", layerIndex: 0), .keyEquivalent, held: true), "a repeated Remove re-asks")
    }

    @MainActor
    private static func testHeldKeyThroughPerformMenuBar() {
        let model = sceneEditModel()
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        model.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
        model.selectedTab = .audio
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        let held = MenuEventInfo(isKeyDown: true, characters: "m", command: true, isRepeat: true)
        let press = MenuEventInfo(isKeyDown: true, characters: "m", command: true)
        let mute = MenuItemModel.on("Mute (Program audio)", .audioMute("101", on: true))

        model.currentMenuEventForTesting = { held }
        model.performMenuBar(mute)
        expect(model.strips[0].muted == false, "a held key's repeat does not mute")
        expectEqual(model.takeStatus, "", "and says nothing (it is not a new press)")

        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: true)
        model.currentMenuEventForTesting = { press }
        model.performMenuBar(mute)
        expect(model.strips[0].muted == false, "a key equivalent while typing does not mute")

        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        model.performMenuBar(mute)
        expect(model.strips[0].muted, "a fresh key press, nobody typing, mutes")

        let cue = MenuItemModel.on("Send to Preview", .sourcePreview(slot: 1))
        let before = model.previewSceneId
        model.currentMenuEventForTesting = { held }
        model.performMenuBar(cue)
        expectEqual(model.previewSceneId, before, "a held key never cues Preview")
        model.currentMenuEventForTesting = { nil }        // unknown event: a non-Take action takes the click rule
        model.performMenuBar(cue)
        expect(AppModel.isSoloScene(model.previewSceneId), "an unclassifiable invocation of a cue acts as a click")
        expectEqual(model.programSceneId, "s2", "a cue never Takes")

        let iso = MenuItemModel.on("ISO record", .sourceIso(slot: 1))
        model.currentMenuEventForTesting = { held }
        model.performMenuBar(iso)
        expect(!model.isoSelectedSourceIds.contains("zoom:101"), "a held key never arms ISO")
    }

    @MainActor
    private static func testRefusalsKeepTheirOwnLines() {
        let core = FakeTakeCore()
        let model = takeModel(core)
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        model.takeForTesting = nil
        core.failure = "boom"
        _ = runTake(model)
        let rollback = model.takeStatus
        expect(rollback.hasPrefix("Take was not confirmed; previous local Program restored."), "a failed Take left its rollback message")
        core.failure = nil
        let studioBefore = model.studioCommandStatus

        // Lane 2 on the Studio tab (a multiview tile): Grade not ready goes to the Studio status line only.
        model.selectedTab = .studio
        model.openSourceGradeWindow = nil
        model.dispatchMenu(.sourceGrade(slot: 1), window: "main")
        expectEqual(model.studioCommandStatus, SourceMenu.gradeNotReadyReason, "Grade refusal on the Studio status line")
        expectEqual(model.takeStatus, rollback, "the Take's rollback message on the footer is untouched by a Grade refusal")
        expect(studioBefore != model.studioCommandStatus, "the Studio line changed")

        // Lane 4 on the Sources tab: a refused Take key never overwrites the rollback, nor Lane 2's lines.
        model.selectedTab = .sources
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        model.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: true, characters: "\r", command: true) }
        let take = MenuItemModel(title: "Take", action: .take, shortcut: MenuShortcut(key: "\r", command: true, shift: false))
        let studioLine = model.studioCommandStatus, notice = model.gradeNotice
        model.performMenuBar(take)
        expectEqual(model.takeStatus, rollback, "a refused key keeps the rollback message")
        expectEqual(model.studioCommandStatus, studioLine, "and leaves the Studio status line alone")
        expectEqual(model.gradeNotice, notice, "and the grade notice")

        // With the footer free, Lane 4's notice shows; a later Lane 2 refusal on Sources does not replace it.
        let fresh = sceneEditModel()
        fresh.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        fresh.selectedTab = .sources
        fresh.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        fresh.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: true, characters: "\r", command: true) }
        fresh.performMenuBar(take)
        expectEqual(fresh.takeStatus, TakeStatusText.menuRefused("Take"), "the menu refusal shows on the footer")
        fresh.openSourceGradeWindow = { _ in }
        fresh.dispatchMenu(.sourceGrade(slot: 3), window: "main")     // nothing assigned: the editor refuses
        expect(!fresh.gradeNotice.isEmpty, "the Grade refusal shows in the grade notice on Sources")
        expectEqual(fresh.takeStatus, TakeStatusText.menuRefused("Take"), "it does not touch the footer notice")
        expectEqual(fresh.studioCommandStatus, "", "nor the Studio status line")

        // A refused audio key while typing is silent everywhere.
        fresh.strips = [AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")]
        fresh.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: true)
        fresh.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: true, characters: "m", command: true) }
        let grade = fresh.gradeNotice
        fresh.performMenuBar(MenuItemModel.on("Mute (Program audio)", .audioMute("101", on: true)))
        expectEqual(fresh.takeStatus, TakeStatusText.menuRefused("Take"), "a refused Mute writes no footer notice")
        expectEqual(fresh.gradeNotice, grade, "nor a grade notice")
        expect(!fresh.strips[0].muted, "and does not mute")
    }

    @MainActor
    private static func testHostsInTheConsoleOnly() {
        let dir = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
        let files = (try? FileManager.default.contentsOfDirectory(atPath: dir.path)) ?? []
        var confirmHosts = 0, renameHosts = 0
        for name in files where name.hasSuffix(".swift") && !name.hasPrefix("ShellTests") && !name.hasPrefix("ControlApiTests") {
            let text = sourceFile(name) ?? ""
            confirmHosts += text.components(separatedBy: ".confirmHost(window:").count - 1
            renameHosts += text.components(separatedBy: ".sourceRenameHost(model:").count - 1
        }
        expectEqual(confirmHosts, 1, "exactly one window hosts the confirm")
        expectEqual(renameHosts, 1, "exactly one window hosts the rename bubble")
        let shell = sourceFile("ShellApp.swift") ?? ""
        expect(shell.contains(".confirmHost(window: \"main\", model: model)\n        .sourceRenameHost(model: model)"),
               "both on the console root (RootView), side by side")
        // A Rename asked in a pop-out raises the console rather than drawing anything there.
        let model = sceneEditModel()
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        var raised = 0
        let saved = MainWindowTracker.openMain
        MainWindowTracker.openMain = { raised += 1 }
        model.dispatchMenu(.sourceRename(slot: 1), window: PopoutWindow.multiview)
        MainWindowTracker.openMain = saved
        expectEqual(model.sourceRenameRequest, 1, "the request is the console's")
        expectEqual(raised, 1, "and the console is brought forward")
    }

    @MainActor
    private static func testRemoveConfirmsTargetById() {
        let model = sceneEditModel()
        model.assignSlot(1, kind: "zoom", sourceId: "101", name: "Dana")
        model.assignSlot(2, kind: "zoom", sourceId: "102", name: "Eli")
        model.ensureLayers(for: "s1")
        model.scenes[0].layers.append(SceneLayer(id: "s1-a", slotId: 1, x: 0, y: 0, width: 0.5, height: 0.5))
        model.scenes[0].layers.append(SceneLayer(id: "s1-b", slotId: 2, x: 0.5, y: 0, width: 0.5, height: 0.5))
        let before = model.scenes[0].layers.map(\.id)
        expectEqual(Array(before.suffix(2)), ["s1-a", "s1-b"], "fixture: two slot layers at the end of s1")
        let index = before.count - 1                                   // s1-b
        // The Sources row Remove (the one menu Remove of a layer; tiles and the audio menus have none).
        let remove = SourceMenu.items(SourceMenu.context(model, slot: model.slots[1], sceneId: "s1", layerIndex: index))
            .first { if case .sourceRemoveFromScene? = $0.action { return true } else { return false } }
        guard let remove else { return expect(false, "row menu has Remove from scene…") }
        // Through the menu bar path too: performMenuBar hands it to performMenu, which builds the same confirm.
        model.menuKeyStateForTesting = MenuKeyState(consoleIsKeyWindow: true, textEntryFocus: false)
        model.currentMenuEventForTesting = { MenuEventInfo(isKeyDown: false, characters: "") }
        model.performMenuBar(remove)
        expectEqual(model.pendingConfirm?.target, "s1-b", "the menu bar route asks by the layer's id")
        expectEqual(model.pendingConfirm?.window, "main", "in the console")
        model.cancelConfirm()
        model.performMenu(remove, window: "main")
        expectEqual(model.pendingConfirm?.target, "s1-b", "the context menu route asks by the layer's id")
        // The layer ahead of it goes; Confirm still removes the targeted layer, not whatever is now at its old index.
        model.removeLayer(sceneId: "s1", layerId: "s1-a")
        model.dropStaleConfirm()
        model.confirmPending()
        let left = model.scenes[0].layers.map(\.id)
        expectEqual(left, before.filter { $0 != "s1-a" && $0 != "s1-b" }, "the targeted layer went, and nothing else")
        // The Scene menu (rail and menu bar) Remove targets the scene by its id in the action itself.
        let sceneRemove = MenuBarModel.scene(model).first { if case .sceneRemove? = $0.action { return true } else { return false } }
        expect(sceneRemove?.confirm == true, "Scene > Remove… confirms")
    }
}
