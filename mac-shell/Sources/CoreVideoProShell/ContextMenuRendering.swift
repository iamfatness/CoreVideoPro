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
            if let label = model.accessibilityLabel { item.setAccessibilityLabel(label) }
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
                .modifier(MenuAccessibilityLabel(label: item.accessibilityLabel))
        } else if item.children != nil {
            Button(item.shownTitle) {}.disabled(true)
                .modifier(MenuAccessibilityLabel(label: item.accessibilityLabel))
        } else if item.checked {
            Toggle(item.shownTitle, isOn: Binding(get: { true }, set: { _ in perform(item) }))
                .disabled(!item.enabled)
                .modifier(MenuShortcutModifier(shortcut: item.shortcut))
                .modifier(MenuAccessibilityLabel(label: item.accessibilityLabel))
        } else {
            Button(item.shownTitle) { perform(item) }
                .disabled(!item.enabled)
                .modifier(MenuShortcutModifier(shortcut: item.shortcut))
                .modifier(MenuAccessibilityLabel(label: item.accessibilityLabel))
        }
    }
}

struct MenuAccessibilityLabel: ViewModifier {
    let label: String?

    @ViewBuilder func body(content: Content) -> some View {
        if let label { content.accessibilityLabel(Text(label)) } else { content }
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

// ── Pointer menu host (C18a Lane 5) ──────────────────────────────────────────
// The Program / Preview monitors need the point the menu was opened at (to name the layer under it), which
// SwiftUI's `.contextMenu` does not give, so they use this AppKit bridge. It claims ONLY the events that open a
// context menu (right mouse down, which a two-finger click is, and Control-click): `hitTest` returns nil for every
// other event, so a click, a double-click and a drag reach whatever is under it exactly as before. It draws
// nothing, owns no layer or surface, runs no timer, and builds its menu only in `menu(for:)` — once per opening,
// never per frame.

enum PointerMenuPolicy {
    /// Does this event open a context menu? Right mouse down (a two-finger click is one), or Control-click.
    static func claimsEvent(isRightMouseDown: Bool, isLeftMouseDown: Bool, controlHeld: Bool) -> Bool {
        isRightMouseDown || (isLeftMouseDown && controlHeld)
    }

    static func claims(_ event: NSEvent?) -> Bool {
        guard let event else { return false }
        return claimsEvent(isRightMouseDown: event.type == .rightMouseDown, isLeftMouseDown: event.type == .leftMouseDown,
                           controlHeld: event.modifierFlags.contains(.control))
    }

    /// A point in the view (in POINTS, AppKit's bottom-left origin) normalised to its bounds, top-left origin.
    /// Nil for an empty view or a point outside it.
    static func normalised(x: Double, yFromBottom: Double, width: Double, height: Double) -> (x: Double, y: Double)? {
        guard width > 0, height > 0, width.isFinite, height.isFinite,
              (0...width).contains(x), (0...height).contains(yFromBottom) else { return nil }
        return (x / width, 1 - yFromBottom / height)
    }

    static func viewAspect(width: Double, height: Double) -> Double {
        width > 0 && height > 0 ? width / height : 0
    }
}

final class PointerMenuView: NSView {
    var accessibilityName = "" { didSet { setAccessibilityLabel(accessibilityName) } }
    /// Built when the menu opens: the point (normalised, top-left origin; nil when opened without one, e.g. by
    /// VoiceOver) and the view's aspect.
    var items: ((x: Double, y: Double)?, Double) -> [MenuItemModel] = { _, _ in [] }
    var perform: (MenuItemModel) -> Void = { _ in }

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        setAccessibilityElement(true)
        setAccessibilityRole(.group)
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }

    /// Only a context-menu event lands here; everything else passes through to the views underneath.
    override func hitTest(_ point: NSPoint) -> NSView? {
        guard PointerMenuPolicy.claims(NSApp?.currentEvent) else { return nil }
        return super.hitTest(point)
    }

    override func menu(for event: NSEvent) -> NSMenu? {
        let local = convert(event.locationInWindow, from: nil)
        let point = PointerMenuPolicy.normalised(x: local.x, yFromBottom: isFlipped ? bounds.height - local.y : local.y,
                                                 width: bounds.width, height: bounds.height)
        return MenuRenderer.nsMenu(items(point, PointerMenuPolicy.viewAspect(width: bounds.width, height: bounds.height)),
                                   perform: perform)
    }

    /// VoiceOver's "show menu" (VO-Shift-M): the same menu with no point, so no layer is named for a pointer.
    override func accessibilityPerformShowMenu() -> Bool {
        let menu = MenuRenderer.nsMenu(items(nil, PointerMenuPolicy.viewAspect(width: bounds.width, height: bounds.height)),
                                       perform: perform)
        menu.popUp(positioning: nil, at: NSPoint(x: bounds.midX, y: bounds.midY), in: self)
        return true
    }
}

struct PointerMenuHost: NSViewRepresentable {
    let accessibilityName: String
    let items: ((x: Double, y: Double)?, Double) -> [MenuItemModel]
    let perform: (MenuItemModel) -> Void

    func makeNSView(context: Context) -> PointerMenuView { PointerMenuView(frame: .zero) }

    /// Hands over the closures only; nothing is built or drawn here.
    func updateNSView(_ view: PointerMenuView, context: Context) {
        if view.accessibilityName != accessibilityName { view.accessibilityName = accessibilityName }
        view.items = items
        view.perform = perform
    }
}
