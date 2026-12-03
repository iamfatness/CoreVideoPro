// C18a Lane 4: the menu bar as pure values (View, Transport, Scene, Window) and the one decision
// about whether a key stroke may act. Nothing here sends a command; `AppModel.performMenuBar`
// (MenuDispatch.swift) asks the gate, then the one dispatcher. Lane 5 adds the Source and Audio menus here.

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

    @MainActor static func live() -> MenuEventInfo? { from(NSApp?.currentEvent) }

    /// The translation, over any event (testable with synthesized NSEvents).
    static func from(_ event: NSEvent?) -> MenuEventInfo? {
        guard let event else { return nil }
        guard event.type == .keyDown else { return MenuEventInfo(isKeyDown: false, characters: "") }
        let flags = event.modifierFlags
        return MenuEventInfo(isKeyDown: true, characters: event.charactersIgnoringModifiers?.lowercased() ?? "",
                             command: flags.contains(.command), shift: flags.contains(.shift),
                             option: flags.contains(.option), control: flags.contains(.control))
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

    /// The invocation the gate is asked about. Take and Fade to black fail CLOSED: an unclassifiable
    /// invocation is judged by the stricter key rule, never the click rule.
    static func invocation(_ cls: MenuInvocationClass, action: MenuAction) -> MenuInvocation {
        switch cls {
        case .keyEquivalent: return .keyEquivalent
        case .selection: return .pointer
        case .unknown:
            switch action {
            case .take, .fadeToBlack: return .keyEquivalent
            default: return .pointer
            }
        }
    }
}

enum MenuKeyGate {
    /// The single gate. A click always passes. A key equivalent for Take or Fade to black keeps today's key
    /// monitor rule (Studio tab, console window, nobody typing, no quit prompt), so showing the key on the
    /// Transport menu never makes it fire twice or from another tab or window; Cmd+1-9 and Cmd+[ also wait for
    /// the console window and never fire while typing. A pending Remove confirm is deliberately not an input:
    /// it is non-blocking and Space still Takes while it shows.
    static func allows(_ action: MenuAction, invocation: MenuInvocation, tab: StudioTab, consoleIsKeyWindow: Bool,
                       textEntryFocus: Bool, quitPromptVisible: Bool) -> Bool {
        guard invocation == .keyEquivalent else { return true }
        guard !quitPromptVisible else { return false }
        switch action {
        case .take, .fadeToBlack:
            return tab == .studio && consoleIsKeyWindow && !textEntryFocus
        case .selectTab, .back:
            return consoleIsKeyWindow && !textEntryFocus
        default:
            return true
        }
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

    static let takeUnavailable = "Take unavailable"
    static let selectSceneFirst = "Select a scene first."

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
        items.append(.submenu("Multiview layout", layouts.map { entry in
            var item = MenuItemModel.on(entry.title, .multiviewLayout(entry.mode))
            item.checked = model.multiviewLayoutMode == entry.mode
            return item
        }, emptyReason: ""))
        return items
    }

    @MainActor
    static func transport(_ model: AppModel) -> [MenuItemModel] {
        var take: MenuItemModel = model.canTake ? .on("Take", .take) : .off("Take", .take, takeUnavailable)
        take.shortcut = MenuShortcut(key: "\r", command: true, shift: false)
        var ftb: MenuItemModel = model.fadeToBlackRefusal.map { .off("Fade to black", .fadeToBlack, $0) }
            ?? .on("Fade to black", .fadeToBlack)
        ftb.checked = model.programBlackout
        ftb.shortcut = MenuShortcut(key: "b", command: true, shift: true)
        return [take, ftb, .separator,
                .on(model.recordingDesired ? "Stop Recording" : "Start Recording", .toggleRecording),
                .on(model.streamingDesired ? "Stop Stream" : "Start Stream", .toggleStreaming)]
    }

    /// The Mac's selected scene is the Preview scene; a one-up cue has no rail scene to act on.
    @MainActor
    static func scene(_ model: AppModel) -> [MenuItemModel] {
        guard model.railScenes.contains(where: { $0.id == model.previewSceneId }) else {
            return [MenuItemModel(title: selectSceneFirst, enabled: false)]
        }
        return SceneMenu.items(SceneMenu.context(model, sceneId: model.previewSceneId))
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
    static let ftbOffline = "FTB unavailable: media core is offline."
    static let ftbInFlight = "FTB command is already in progress."

    /// Why Fade to black cannot be asked right now (the same refusals as `performProgramBlackout`), or nil.
    var fadeToBlackRefusal: String? {
        if blackoutInFlight { return Self.ftbInFlight }
        if bridge == nil && quitRequestForTesting == nil { return Self.ftbOffline }
        return nil
    }
}
