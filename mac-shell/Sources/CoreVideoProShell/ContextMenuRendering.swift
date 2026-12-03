// C18a: the two renderers of one menu model. Rows, tiles and strips use SwiftUI
// `.contextMenu` / `.commands` (MenuItemsView); only the monitors need the pointer and
// use the AppKit NSMenu. Neither decides anything: dimmed items carry their reason in
// the title, and `perform` is only ever called for an enabled item.

import AppKit
import SwiftUI

private final class MenuItemTarget: NSObject {
    let model: MenuItemModel
    let perform: (MenuItemModel) -> Void
    init(model: MenuItemModel, perform: @escaping (MenuItemModel) -> Void) {
        self.model = model
        self.perform = perform
    }
    @objc func fire(_ sender: Any?) {
        guard model.enabled, !model.isSeparator else { return }
        perform(model)
    }
}

enum MenuRenderer {
    @MainActor
    static func nsMenu(_ items: [MenuItemModel], perform: @escaping (MenuItemModel) -> Void) -> NSMenu {
        let menu = NSMenu()
        menu.autoenablesItems = false
        for model in items {
            if model.isSeparator {
                menu.addItem(.separator())
                continue
            }
            let item = NSMenuItem(title: model.shownTitle, action: nil, keyEquivalent: "")
            item.isEnabled = model.enabled
            item.state = model.checked ? .on : .off
            if let children = model.children, !children.isEmpty {
                item.submenu = nsMenu(children, perform: perform)
            } else {
                let target = MenuItemTarget(model: model, perform: perform)
                item.target = target
                item.action = #selector(MenuItemTarget.fire(_:))
                item.representedObject = target        // NSMenuItem.target is weak; this keeps it alive
            }
            menu.addItem(item)
        }
        return menu
    }
}

struct MenuItemsView: View {
    let items: [MenuItemModel]
    let perform: (MenuItemModel) -> Void

    var body: some View {
        ForEach(Array(items.enumerated()), id: \.offset) { _, item in
            row(item)
        }
    }

    @ViewBuilder private func row(_ item: MenuItemModel) -> some View {
        if item.isSeparator {
            Divider()
        } else if let children = item.children, !children.isEmpty {
            Menu(item.shownTitle) { MenuItemsView(items: children, perform: perform) }
                .disabled(!item.enabled)
        } else if item.children != nil {
            Button(item.shownTitle) {}.disabled(true)
        } else if item.checked {
            Toggle(item.shownTitle, isOn: Binding(get: { true }, set: { _ in perform(item) }))
                .disabled(!item.enabled)
                .modifier(MenuShortcutModifier(shortcut: item.shortcut))
        } else {
            Button(item.shownTitle) { perform(item) }
                .disabled(!item.enabled)
                .modifier(MenuShortcutModifier(shortcut: item.shortcut))
        }
    }
}

struct MenuShortcutModifier: ViewModifier {
    let shortcut: MenuShortcut?

    private var resolved: (KeyEquivalent, EventModifiers)? {
        guard let shortcut, let first = shortcut.key.first else { return nil }
        var modifiers: EventModifiers = []
        if shortcut.command { modifiers.insert(.command) }
        if shortcut.shift { modifiers.insert(.shift) }
        return (first == "\r" ? .return : KeyEquivalent(first), modifiers)
    }

    @ViewBuilder func body(content: Content) -> some View {
        if let resolved {
            content.keyboardShortcut(resolved.0, modifiers: resolved.1)
        } else {
            content
        }
    }
}
