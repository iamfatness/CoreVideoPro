// C18a: the context-menu model. Every menu is a pure value ([MenuItemModel]) built
// from model state by a pure builder; views only render it. The Program safety rule
// is a port of Windows ContextMenuSafety.cs, and EditLink a port of Windows
// CoreVideoPro.Control/EditLink.cs. Nothing here sends a command.

import Foundation

enum EditTargetKind: String {
    case source, scene, graphicRow = "graphic-row", design, audio
}

enum EditLinkError: Error, Equatable {
    case badShape
    case noId

    var message: String {
        switch self {
        case .badShape: return "Edit link must look like edit://<source|scene|graphic-row|design|audio>/<id>."
        case .noId: return "Edit link has no id."
        }
    }
}

/// An edit://<kind>/<id> deep link to something the operator can edit.
struct EditLink: Equatable {
    let kind: EditTargetKind
    let id: String
    static let maxLinkLength = 1024
    static let maxIdLength = 256
    private static let prefix = "edit://"
    private static let unreserved = CharacterSet(
        charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~")

    func format() -> String {
        let escaped = id.addingPercentEncoding(withAllowedCharacters: Self.unreserved) ?? id
        return Self.prefix + kind.rawValue + "/" + escaped
    }

    static func parse(_ text: String?) -> Result<EditLink, EditLinkError> {
        guard let text, text.count <= maxLinkLength, text.hasPrefix(prefix) else { return .failure(.badShape) }
        let rest = text.dropFirst(prefix.count)
        guard let slash = rest.firstIndex(of: "/"),
              let kind = EditTargetKind(rawValue: String(rest[rest.startIndex..<slash])),
              let id = String(rest[rest.index(after: slash)...]).removingPercentEncoding,
              id.count <= maxIdLength else { return .failure(.badShape) }
        if id.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { return .failure(.noId) }
        return .success(EditLink(kind: kind, id: id))
    }
}

enum MenuAction: Equatable {
    case edit(EditLink)
    case sceneCue(String), sceneTake(String), sceneRename(String), sceneDuplicate(String), sceneRemove(String)
    /// C03: cue the screen-share scene the item promised to PREVIEW (Scene > Cue screen share scene and the readiness
    /// strip's button). Never a Take. The dispatcher re-checks it in full at the click (`cueScreenShareScene`): someone
    /// still shares, the scene still shows a share, and it is not already on a bus (Program is refused, never seeded).
    case shareCue(sceneId: String)
    /// Send to Preview and ISO record name the source the operator saw (`sourceKey`), and ISO the state the item
    /// promised (`on`): re-checked at the click, so a slot re-seated or an ISO flipped elsewhere is never acted on.
    case sourcePreview(slot: Int, sourceKey: String), sourceRename(slot: Int), sourceGrade(slot: Int)
    case sourceIso(slot: Int, sourceKey: String, on: Bool)
    /// The layer by its stable id (`layerId`); `layerIndex` is where it was when the menu was built, re-resolved from
    /// the id at every step. Nil only for an action built by hand without an id (the index is then all there is).
    case sourceRemoveFromScene(sceneId: String, layerIndex: Int, layerId: String? = nil)
    case audioMute(String, on: Bool), audioSolo(String, on: Bool), audioRoute(channel: String, bus: String, on: Bool), audioLipSync(String)
    case take, fadeToBlack, editLayoutHere, multiviewLayout(String)
    /// Start/Stop Recording and Start/Stop Stream carry the direction their title promised (`on`).
    case selectTab(StudioTab), back, recording(on: Bool), streaming(on: Bool), openWindow(String)
    /// Abandon the waiting Take with this id (a layout Take's operation id, or an unconfirmed Take's attempt id).
    /// Always asked first (`requestAbandonTake`); re-checked by id at the confirm.
    case abandonTake(String)
}

struct MenuShortcut: Equatable {
    let key: String
    let command: Bool
    let shift: Bool
}

struct MenuItemModel: Equatable {
    var title: String
    var action: MenuAction?
    var enabled: Bool
    var reason: String?
    var checked: Bool
    var isSeparator: Bool
    var confirm: Bool
    var children: [MenuItemModel]?
    var shortcut: MenuShortcut?
    /// What the item promised when it was built (the layer it names, the state its tick showed, the Preview it
    /// would Take). Re-checked by `performMenu` at the click: a mismatch does nothing and says so.
    var promise: MenuPromise?
    /// What VoiceOver reads instead of the title (the menu bar adds the source or channel the item acts on).
    var accessibilityLabel: String?

    init(title: String, action: MenuAction? = nil, enabled: Bool = true, reason: String? = nil,
         checked: Bool = false, isSeparator: Bool = false, confirm: Bool = false,
         children: [MenuItemModel]? = nil, shortcut: MenuShortcut? = nil) {
        self.title = title
        self.action = action
        self.enabled = enabled
        self.reason = reason
        self.checked = checked
        self.isSeparator = isSeparator
        self.confirm = confirm
        self.children = children
        self.shortcut = shortcut
    }

    /// A dimmed item shows "<title> — <reason>" (em dash). No subtitle, no tooltip.
    var shownTitle: String {
        if isSeparator { return "" }
        if !enabled, let reason, !reason.isEmpty { return "\(title) — \(reason)" }
        return title
    }

    static func on(_ title: String, _ action: MenuAction) -> MenuItemModel {
        MenuItemModel(title: title, action: action)
    }

    static func off(_ title: String, _ action: MenuAction?, _ reason: String) -> MenuItemModel {
        MenuItemModel(title: title, action: action, enabled: false, reason: reason)
    }

    static let separator = MenuItemModel(title: "", enabled: false, isSeparator: true)

    static func submenu(_ title: String, _ children: [MenuItemModel], emptyReason: String) -> MenuItemModel {
        if children.isEmpty { return MenuItemModel(title: title, enabled: false, reason: emptyReason, children: []) }
        return MenuItemModel(title: title, children: children)
    }
}

/// Every MenuAction classified ONCE, by an exhaustive switch with no `default:`, so a new case does not
/// compile until someone decides its safety, its confirm, its on-air class and its key rule. The menu-bar
/// key gate (MenuKeyGate), the Program-honesty check (MenuSafety) and the confirm cross-check all read it.
enum MenuActionRules {
    /// What a key equivalent of this action must satisfy (a click is never gated, except by the repeat rule).
    enum KeyRule: Equatable {
        /// Take, Fade to black and Scene > Take: Studio tab, console window key, nobody typing (the key monitor's rule).
        case studioConsole
        /// Cmd+1-9 and Cmd+[: console window key, nobody typing.
        case console
        /// Changes what is on air, on Preview, recorded, streamed or heard: never by a key while a field has focus.
        case notWhileTyping
        /// No key equivalent can invoke this action.
        case never
        /// No extra rule: nothing on air changes.
        case open
    }

    struct Rule: Equatable {
        /// Changes what is on air, on Preview, recorded, streamed or heard. An unclassifiable invocation of it is
        /// judged by the strict key rule (fails closed).
        let changesOnAir: Bool
        /// A held key's repeat never fires it again: every on-air action, anything that creates or removes, and Back
        /// (a held Cmd+[ would walk the whole back stack).
        let refusesRepeat: Bool
        /// Its item asks the in-window confirm before it runs.
        let confirms: Bool
        /// Changes the Program picture: its label must say so (MenuSafety.programLabels).
        let changesProgram: Bool
        /// Can change Program audio: its label must carry "(Program audio)".
        let changesProgramAudio: Bool
        let key: KeyRule
    }

    static func rule(_ action: MenuAction) -> Rule {
        func r(onAir: Bool = false, repeatGuard: Bool = false, confirms: Bool = false, program: Bool = false,
               audio: Bool = false, key: KeyRule = .open) -> Rule {
            Rule(changesOnAir: onAir, refusesRepeat: onAir || repeatGuard, confirms: confirms, changesProgram: program,
                 changesProgramAudio: audio, key: key)
        }
        switch action {
        case .edit: return r()
        case .back: return r(repeatGuard: true, key: .console)
        case .selectTab: return r(key: .console)
        case .sceneCue, .shareCue: return r(onAir: true, key: .notWhileTyping)    // moves Preview
        case .sceneTake: return r(onAir: true, program: true, key: .studioConsole)
        case .sceneRename: return r()
        case .sceneDuplicate: return r(repeatGuard: true)                          // creates a scene
        // Removes ask first, and refuse the Program scene and a Take in flight.
        case .sceneRemove, .sourceRemoveFromScene: return r(repeatGuard: true, confirms: true)
        // Decides which scene this shell holds as Program (by asking the core): asked first, never repeated.
        case .abandonTake: return r(onAir: true, confirms: true, key: .never)
        case .sourcePreview: return r(onAir: true, key: .notWhileTyping)          // cues a one-up to Preview
        case .sourceIso: return r(onAir: true, key: .notWhileTyping)              // arms or disarms an ISO recording
        case .sourceRename, .sourceGrade: return r()
        case .audioMute, .audioSolo: return r(onAir: true, audio: true, key: .notWhileTyping)
        case .audioRoute(_, let bus, _):
            return r(onAir: true, audio: MenuSafety.programAudioBusIds.contains(bus), key: .notWhileTyping)
        case .audioLipSync: return r()                                            // opens the popover only
        case .take, .fadeToBlack: return r(onAir: true, program: true, key: .studioConsole)
        case .recording, .streaming: return r(onAir: true, key: .notWhileTyping)
        case .editLayoutHere, .multiviewLayout, .openWindow: return r()
        }
    }
}

/// Program honesty (port of W/Views/ContextMenuSafety.cs): no item changes Program unless its
/// label says so. Tests run `violations` over every menu builder.
enum MenuSafety {
    static let programLabels = ["Take", "Cue and Take", "Fade to black", "Show", "Hide", "Update", "Update on air"]
    static let programAudioSuffix = "(Program audio)"
    static let programAudioBusIds: Set<String> = ["master", "pgm-l", "pgm-r"]

    private static func changesProgram(_ action: MenuAction?) -> Bool {
        action.map { MenuActionRules.rule($0).changesProgram } ?? false
    }

    private static func changesProgramAudio(_ action: MenuAction?) -> Bool {
        action.map { MenuActionRules.rule($0).changesProgramAudio } ?? false
    }

    /// The title of every item (submenus included) whose action can change Program but whose label does not say so.
    static func violations(_ items: [MenuItemModel]) -> [String] {
        var found: [String] = []
        for item in items where !item.isSeparator {
            if changesProgram(item.action), !programLabels.contains(where: { item.title.hasPrefix($0) }) {
                found.append(item.title)
            }
            if changesProgramAudio(item.action), !item.title.contains(programAudioSuffix) {
                found.append(item.title)
            }
            if let children = item.children { found += violations(children) }
        }
        return found
    }
}
