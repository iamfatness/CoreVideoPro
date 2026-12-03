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
    case sourcePreview(slot: Int), sourceRename(slot: Int), sourceGrade(slot: Int), sourceIso(slot: Int)
    case sourceRemoveFromScene(sceneId: String, layerIndex: Int)
    case audioMute(String, on: Bool), audioSolo(String, on: Bool), audioRoute(channel: String, bus: String, on: Bool), audioLipSync(String)
    case take, fadeToBlack, editLayoutHere, multiviewLayout(String)
    case selectTab(StudioTab), back, toggleRecording, toggleStreaming, openWindow(String)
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

/// Program honesty (port of W/Views/ContextMenuSafety.cs): no item changes Program unless its
/// label says so. Tests run `violations` over every menu builder.
enum MenuSafety {
    static let programLabels = ["Take", "Cue and Take", "Fade to black", "Show", "Hide", "Update", "Update on air"]
    static let programAudioSuffix = "(Program audio)"
    static let programAudioBusIds: Set<String> = ["master", "pgm-l", "pgm-r"]

    private static func changesProgram(_ action: MenuAction?) -> Bool {
        switch action {
        case .take?, .fadeToBlack?, .sceneTake?: return true
        default: return false
        }
    }

    private static func changesProgramAudio(_ action: MenuAction?) -> Bool {
        switch action {
        case .audioMute?, .audioSolo?: return true
        case .audioRoute(_, let bus, _)?: return programAudioBusIds.contains(bus)
        default: return false
        }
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
