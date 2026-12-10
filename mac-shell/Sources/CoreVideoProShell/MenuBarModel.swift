// C18a Lane 4: the menu bar as pure values (View, Transport, Scene, Window) and the one decision
// about whether a key stroke may act. Nothing here sends a command; `AppModel.performMenuBar`
// (MenuDispatch.swift) asks the gate, then the one dispatcher. Lane 5 added the Source and Audio menus.

import AppKit
import Foundation

/// How a menu item was reached: a click, or its key equivalent.
enum MenuInvocation { case pointer, keyEquivalent }

/// What the live window system says about the key stroke, read at the moment the item fires.
struct MenuKeyState: Equatable {
    var consoleIsKeyWindow: Bool
    var textEntryFocus: Bool

    /// NSApp is nil in the headless harness: no key window, nobody typing.
    @MainActor static func live() -> MenuKeyState {
        let window = NSApp?.keyWindow
        return MenuKeyState(consoleIsKeyWindow: MainWindowTracker.isMain(window),
                            textEntryFocus: TransportKeys.isTextEntry(window?.firstResponder))
    }
}

/// What the current event looked like when a menu item fired (a value, so the classifier is pure and testable).
struct MenuEventInfo: Equatable {
    var isKeyDown: Bool
    /// `charactersIgnoringModifiers`, lowercased; only read for a key-down.
    var characters: String
    var command = false, shift = false, option = false, control = false
    /// A key-down the system generated because the key is still HELD (`NSEvent.isARepeat`). Never a new press;
    /// never true for a mouse event.
    var isRepeat = false

    @MainActor static func live() -> MenuEventInfo? { from(NSApp?.currentEvent) }

    /// The translation, over any event (testable with synthesized NSEvents).
    static func from(_ event: NSEvent?) -> MenuEventInfo? {
        guard let event else { return nil }
        guard event.type == .keyDown else { return MenuEventInfo(isKeyDown: false, characters: "") }
        let flags = event.modifierFlags
        return MenuEventInfo(isKeyDown: true, characters: event.charactersIgnoringModifiers?.lowercased() ?? "",
                             command: flags.contains(.command), shift: flags.contains(.shift),
                             option: flags.contains(.option), control: flags.contains(.control),
                             isRepeat: event.isARepeat)
    }
}

enum MenuInvocationClass: Equatable { case keyEquivalent, selection, unknown }

enum MenuInvocationClassifier {
    /// Any key-down with Command held is a key equivalent: keyboard menu navigation never uses Command, and on
    /// Russian, Greek, Hebrew or Dvorak-QWERTY-Cmd layouts macOS still matches the Latin shortcut while the
    /// event's characters are not that Latin key, so characters cannot decide it. A key-down without Command
    /// (Return or Space during menu navigation, VoiceOver) is a deliberate selection, unless the item's own
    /// shortcut has no Command and matches exactly. A mouse event is a selection. No event is unknown.
    static func classify(event: MenuEventInfo?, shortcut: MenuShortcut?) -> MenuInvocationClass {
        guard let event else { return .unknown }
        guard event.isKeyDown else { return .selection }
        if event.command { return .keyEquivalent }
        if let shortcut, !shortcut.command, shortcut.key.lowercased() == event.characters, event.shift == shortcut.shift,
           !event.option, !event.control { return .keyEquivalent }
        return .selection
    }

    /// The invocation the gate is asked about. Every action that changes on-air state fails CLOSED: an
    /// unclassifiable invocation is judged by the stricter key rule, never the click rule.
    static func invocation(_ cls: MenuInvocationClass, action: MenuAction) -> MenuInvocation {
        switch cls {
        case .keyEquivalent: return .keyEquivalent
        case .selection: return .pointer
        case .unknown:
            return MenuActionRules.rule(action).changesOnAir ? .keyEquivalent : .pointer
        }
    }
}

/// Why the gate refused a menu item. Read in this order, so the most specific situation names the refusal:
/// a held key, the quit prompt, a pop-out is key, a field has focus, another tab.
enum MenuRefusal: Equatable { case repeatPress, quitPrompt, notConsole, textEntry, offStudio, keyUnavailable }

enum MenuKeyGate {
    /// The actions that change what is on air, on Preview, recorded, streamed or heard (MenuActionRules). A held
    /// key's repeat is refused for these and for anything that creates or removes, and for Back (`refusesRepeat`).
    static func togglesOnAir(_ action: MenuAction) -> Bool { MenuActionRules.rule(action).changesOnAir }

    /// The single gate. A key REPEAT (the key is held) never fires anything whose rule `refusesRepeat`, by any
    /// route: the key monitor swallows repeats too (TransportKeys.decide), and the in-flight guards only cover
    /// a command still running, so a held Cmd+Shift+B would otherwise fade and then restore. A click always
    /// passes. A key equivalent for Take, Fade to black or Scene > Take keeps today's key monitor rule (Studio tab, console
    /// window, nobody typing, no quit prompt), so showing the key on the Transport menu never makes it fire
    /// twice or from another tab or window; Cmd+1-9 and Cmd+[ also wait for the console window and never fire
    /// while typing. A pending Remove confirm is deliberately not an input: it is non-blocking and Space still
    /// Takes while it shows.
    static func refusal(_ action: MenuAction, invocation: MenuInvocation, isRepeat: Bool, tab: StudioTab,
                        consoleIsKeyWindow: Bool, textEntryFocus: Bool, quitPromptVisible: Bool) -> MenuRefusal? {
        if isRepeat && MenuActionRules.rule(action).refusesRepeat { return .repeatPress }
        guard invocation == .keyEquivalent else { return nil }
        guard !quitPromptVisible else { return .quitPrompt }
        switch MenuActionRules.rule(action).key {
        case .studioConsole:
            if !consoleIsKeyWindow { return .notConsole }
            if textEntryFocus { return .textEntry }
            return tab == .studio ? nil : .offStudio
        case .console:
            if !consoleIsKeyWindow { return .notConsole }
            return textEntryFocus ? .textEntry : nil
        case .notWhileTyping:
            return textEntryFocus ? .textEntry : nil
        case .never:
            return .keyUnavailable
        case .open:
            return nil
        }
    }

    static func allows(_ action: MenuAction, invocation: MenuInvocation, isRepeat: Bool, tab: StudioTab,
                       consoleIsKeyWindow: Bool, textEntryFocus: Bool, quitPromptVisible: Bool) -> Bool {
        refusal(action, invocation: invocation, isRepeat: isRepeat, tab: tab, consoleIsKeyWindow: consoleIsKeyWindow,
                textEntryFocus: textEntryFocus, quitPromptVisible: quitPromptVisible) == nil
    }
}

/// The footer status sentences (`takeStatus`) the refusal notice needs to recognise. Writers use these
/// constants, so the notice's "may I replace this?" test cannot drift from what is actually written.
enum TakeStatusText {
    static let programUpdated = "Program updated"
    static let ftbFading = "Fading Program to black — audio continues"
    static let ftbRestoring = "Restoring Program picture"
    static let transitionPrefix = "Take transition set to "
    /// "<action> was not run. Press it again from the Studio tab." A key equivalent refused on another console tab.
    static func menuRefused(_ name: String) -> String { "\(name) was not run. Press it again from the Studio tab." }
    /// "<action> was not run. Choose it again." An unclassifiable invocation refused anywhere else (already on Studio,
    /// a pop-out key, a field focused), where "from the Studio tab" would be wrong.
    static func menuChooseAgain(_ name: String) -> String { "\(name) was not run. Choose it again." }
    static func isMenuRefusal(_ status: String) -> Bool {
        status.hasSuffix(" was not run. Press it again from the Studio tab.") || status.hasSuffix(" was not run. Choose it again.")
    }
}

/// Which refused menu-bar key or unclassifiable choice shows what on the footer status line (`takeStatus`, drawn on
/// every tab of the MAIN window; AppModel.showMenuRefusal writes it). Pure, so each case is tested. Only actions that
/// change on-air state and have a name here ever show one (Take, Fade to black, Scene > Take, Start/Stop Recording,
/// Start/Stop Stream):
/// - a held key's repeat: silent (it is not a new press);
/// - a key equivalent while a text field has focus: silent (they are typing; never interrupt);
/// - a key equivalent while a pop-out window is key: silent (the main window's footer is not visible from there);
/// - a key equivalent under the quit prompt: silent (the prompt owns the screen);
/// - a key equivalent on another tab of the console: "<name> was not run. Press it again from the Studio tab.";
/// - an unclassifiable invocation (no current event, failed closed): on another tab that same sentence, otherwise
///   "<name> was not run. Choose it again.";
/// and never over a more important message (`mayReplace`).
enum MenuRefusalNotice {
    /// The operator's name for an action, as its menu item says it; nil for one that never shows a notice.
    static func name(_ action: MenuAction) -> String? {
        switch action {
        case .take, .sceneTake: return "Take"
        case .fadeToBlack: return "Fade to black"
        case .recording(let on): return on ? "Start Recording" : "Stop Recording"
        case .streaming(let on): return on ? "Start Stream" : "Stop Stream"
        default: return nil
        }
    }

    static func text(action: MenuAction, refusal: MenuRefusal, classification: MenuInvocationClass,
                     currentStatus: String, lastNotice: String?) -> String? {
        guard let name = name(action) else { return nil }
        guard refusal != .repeatPress else { return nil }
        guard classification == .unknown || refusal == .offStudio else { return nil }
        guard mayReplace(currentStatus, lastNotice: lastNotice) else { return nil }
        return refusal == .offStudio ? TakeStatusText.menuRefused(name) : TakeStatusText.menuChooseAgain(name)
    }

    /// May a refusal replace this status? Only an empty line, a refusal, or a benign confirmation of
    /// something already done. Everything else (a failed Take's rollback message, "Program selected locally…",
    /// "awaiting confirmation", an FTB failure, audio and sync messages) stays.
    static func mayReplace(_ status: String, lastNotice: String?) -> Bool {
        status.isEmpty || status == lastNotice
            || TakeStatusText.isMenuRefusal(status)
            || status == TakeStatusText.programUpdated || status == TakeStatusText.ftbFading
            || status == TakeStatusText.ftbRestoring || status.hasPrefix(TakeStatusText.transitionPrefix)
    }
}

enum MenuBarModel {
    static let tabNumbers: [(tab: StudioTab, digit: Int)] = [
        (.studio, 1), (.zoom, 2), (.sources, 3), (.scenes, 4), (.routing, 5),
        (.overlays, 6), (.audio, 7), (.comms, 8), (.media, 9),
    ]

    /// Multiview layouts: titles are the Settings names (SettingsPane.swift).
    static let layouts: [(title: String, mode: String)] = [
        ("P/P top", "pgmPvwTop"), ("P/P large", "pgmPvwLarge"), ("P/P side", "pgmPvwSide"), ("Grid", "grid"),
    ]

    static let selectSceneFirst = "Cue a scene to Preview first."

    @MainActor
    static func view(_ model: AppModel, commsEnabled: Bool = CommsGate.enabled) -> [MenuItemModel] {
        var items: [MenuItemModel] = StudioTab.navigation(commsEnabled: commsEnabled).map { tab in
            var item = MenuItemModel.on(tab.navLabel, .selectTab(tab))
            item.checked = tab == model.selectedTab
            item.shortcut = tabNumbers.first { $0.tab == tab }.map { MenuShortcut(key: String($0.digit), command: true, shift: false) }
            return item
        }
        items.append(.separator)
        var back: MenuItemModel = model.editNavigator.canGoBack
            ? .on("Back", .back) : .off("Back", .back, EditNavigator.nothingToGoBack)
        back.shortcut = MenuShortcut(key: "[", command: true, shift: false)
        items.append(back)
        items.append(.separator)
        items.append(.submenu("Multiview layout", MonitorMenu.layoutItems(mode: model.multiviewLayoutMode), emptyReason: ""))
        return items
    }

    @MainActor
    static func transport(_ model: AppModel) -> [MenuItemModel] {
        var take: MenuItemModel = model.takeBlockedReason.map { .off("Take", .take, $0) } ?? .on("Take", .take)
        take.shortcut = MenuShortcut(key: "\r", command: true, shift: false)
        var ftb: MenuItemModel = model.fadeToBlackRefusal.map { .off("Fade to black", .fadeToBlack, $0) }
            ?? .on("Fade to black", .fadeToBlack)
        ftb.checked = model.programBlackout
        ftb.promise = .toggled(model.programBlackout)     // a click never does the opposite of the tick it saw
        ftb.shortcut = MenuShortcut(key: "b", command: true, shift: true)
        return [take, ftb, .separator,
                .on(model.recordingNeedsStop ? "Stop Recording" : "Start Recording", .recording(on: !model.recordingNeedsStop)),
                .on(model.streamingDesired ? "Stop Stream" : "Start Stream", .streaming(on: !model.streamingDesired))]
    }

    /// C03: Scene > Cue screen share scene, below the scene items. Its action is `.shareCue`, whose dispatcher arm is
    /// the same full re-check as the strip button (cueScreenShareScene). Cues to PREVIEW, never a Take. No keyboard
    /// shortcut (C18 owns the key map): only a deliberate click or menu selection fires it.
    @MainActor
    static func screenShareCue(_ model: AppModel) -> [MenuItemModel] {
        let title = "Cue screen share scene"
        let item: MenuItemModel
        if let prompt = model.sharePrompt {
            if let sceneId = prompt.sceneId {
                if let busy = model.sceneEditLockShown { item = .off(title, .shareCue(sceneId: sceneId), busy) }   // #1335
                else { item = prompt.canCue ? .on(title, .shareCue(sceneId: sceneId)) : .off(title, .shareCue(sceneId: sceneId), prompt.reason ?? "") }
            } else {
                item = .off(title, nil, SharePrompt.addLayerTitle)
            }
        } else {
            item = .off(title, nil, SharePrompt.nobodySharing)
        }
        return [.separator, item]
    }

    /// The Mac's selected scene is the Preview scene; a one-up cue has no rail scene to act on. The rail menu's
    /// "Cue to Preview" is left out: for the scene already on Preview it could only ever be dimmed.
    @MainActor
    static func scene(_ model: AppModel) -> [MenuItemModel] {
        guard model.railScenes.contains(where: { $0.id == model.previewSceneId }) else {
            return [MenuItemModel(title: selectSceneFirst, enabled: false)]
        }
        return SceneMenu.items(SceneMenu.context(model, sceneId: model.previewSceneId))
            .filter { if case .sceneCue? = $0.action { return false } else { return true } }
    }

    /// New Mac sentences (owner to read): the Source and Audio menus with nothing chosen.
    static let selectSourceFirst = "Select a source first"
    static let selectAudioChannelFirst = "Select an audio channel first"

    /// The Sources table's row menu for the input selected there (never one the operator did not choose). The
    /// selection is not visible from other tabs, so the menu names it: a dimmed header, and every item's
    /// accessibility label. Nothing selected: the same items, dimmed with the reason.
    @MainActor
    static func source(_ model: AppModel) -> [MenuItemModel] {
        guard let id = model.sourcesWorkspace.selectedSlotId, let slot = model.slots.first(where: { $0.id == id }) else {
            return ["Edit source…", "Send to Preview", "Rename", "Grade…", "Audio…", "ISO record"].map { .off($0, nil, selectSourceFirst) }
        }
        let name = LayerTarget.resolve(.slot(slot.id), slotNumber: 0, slots: model.slots, roster: model.roster,
                                       roles: model.productionRoles.byParticipant).label
        return named(SourceMenu.items(SourceMenu.context(model, slot: slot)), header: "Source: \(name)", target: name)
    }

    /// The strip menu for the channel the operator selected, named the same way. Not the console's first-strip
    /// fallback (`effectiveAudioStrip`): the menu bar never acts on a strip nobody chose.
    @MainActor
    static func audio(_ model: AppModel) -> [MenuItemModel] {
        guard let id = model.selectedAudioStripId, let context = AudioStripMenu.context(model, stripId: id) else {
            return ["Edit processing…", "Mute (Program audio)", "Solo (Program audio)", "Lip Sync…", "Route"]
                .map { .off($0, nil, selectAudioChannelFirst) }
        }
        let name = model.audioSourceLabel(id)
        return named(AudioStripMenu.items(context), header: "Audio channel: \(name)", target: name)
    }

    /// A dimmed header naming the target, a separator, then the items, each labelled "<shown title>, <target>" for
    /// VoiceOver: a dimmed item keeps its reason ("Grade… — <reason>, <target>").
    static func named(_ items: [MenuItemModel], header: String, target: String) -> [MenuItemModel] {
        func label(_ items: [MenuItemModel]) -> [MenuItemModel] {
            items.map { item in
                var item = item
                if !item.isSeparator { item.accessibilityLabel = "\(item.shownTitle), \(target)" }
                if let children = item.children { item.children = label(children) }
                return item
            }
        }
        return [MenuItemModel(title: header, enabled: false), .separator] + label(items)
    }

    /// The readiness strip's share button, as the one item value the strip renders AND clicks (through
    /// `performMenu`: the one classification, re-check and refusal routing), so the every-surface table's row is the
    /// button itself. nil while nobody shares (the strip shows no button).
    @MainActor
    static func shareStripItem(_ model: AppModel) -> MenuItemModel? {
        guard let prompt = model.sharePrompt else { return nil }
        let action = prompt.sceneId.map { MenuAction.shareCue(sceneId: $0) }
        // #1335: dimmed with the reason while a Take is busy (the click re-checks: cueScreenShareScene). The SHOWN
        // lock (#1341 I4): the strip never flashes dimmed on an ordinary cut.
        if let busy = model.sceneEditLockShown, action != nil { return .off(prompt.buttonTitle, action, busy) }
        return prompt.canCue ? .on(prompt.buttonTitle, action ?? .shareCue(sceneId: ""))
            : .off(prompt.buttonTitle, action, prompt.reason ?? SharePrompt.addLayerTitle)
    }

    /// Every menu-bar menu as a value: View, Transport, Scene (with Cue screen share scene, as installed), Source,
    /// Audio, Window (the last is not installed).
    @MainActor
    static func all(_ model: AppModel) -> [[MenuItemModel]] {
        [view(model), transport(model), scene(model) + screenShareCue(model), source(model), audio(model), window()]
    }

    /// Not installed while SwiftUI lists the single-instance pop-out `Window` scenes itself (see MenuBarCommands).
    static func window() -> [MenuItemModel] {
        [.on("Multiviewer", .openWindow(PopoutWindow.multiview)),
         .on("Program / Preview", .openWindow(PopoutWindow.busMonitor)),
         .on("Audio Mixer", .openWindow(PopoutWindow.audioMixer)),
         .on("Program Look", .openWindow(PopoutWindow.colorGrade))]
    }
}

@MainActor
extension AppModel {
    static let ftbOffline = "Fade to black is unavailable: the engine is offline."
    static let ftbInFlight = "A fade to black is already in progress."
    static let ftbUnsupported = "This engine does not support Fade to black."
    static let ftbNotConfirmed = "The engine did not confirm Fade to black."
    static let ftbFailedPrefix = "Fade to black is unavailable: "
    static let takeRunning = "A Take is already running."
    static let takeLayoutPreparing = "The graphics layout is still being prepared."
    static let takeNothingCued = "Nothing is cued on Preview."
    static let takeNoProgram = "Program has no scene yet."
    static let takePreviewOnProgram = "Preview is already on Program."

    /// Why Take cannot run right now, from the same terms as `canTake`, or nil when it can.
    var takeBlockedReason: String? {
        if canTake { return nil }
        if takeInFlight { return Self.takeRunning }
        if graphics.playout.layoutPreparing { return Self.takeLayoutPreparing }
        if !scenes.contains(where: { $0.id == previewSceneId }) { return Self.takeNothingCued }
        if !scenes.contains(where: { $0.id == programSceneId }) { return Self.takeNoProgram }
        return Self.takePreviewOnProgram
    }

    /// Why Fade to black cannot be asked right now (the same refusals as `performProgramBlackout`), or nil.
    var fadeToBlackRefusal: String? {
        if blackoutInFlight { return Self.ftbInFlight }
        if bridge == nil && quitRequestForTesting == nil { return Self.ftbOffline }
        return nil
    }
}
