// C18a Lane 4: installs the menu bar. The items come from `MenuBarModel` (pure, tested); this file only
// renders them and hands every click or key equivalent to `AppModel.performMenuBar`, which asks the one
// key gate. No shortcut is declared here: they all come from `MenuItemModel.shortcut`.
//
// Window menu: the four pop-outs are single-instance `Window` scenes, and SwiftUI lists those in the Window
// menu itself, so `MenuBarModel.window()` is NOT installed here (it would duplicate them). The Source and
// Audio menus act on what is selected on the Sources tab and in the mixer.

import SwiftUI

struct ConsoleCommands: Commands {
    @ObservedObject var model: AppModel

    var body: some Commands {
        // Joins SwiftUI's own View menu (a menu of our own with that title would make a second one).
        CommandGroup(before: .toolbar) {
            MenuItemsView(items: MenuBarModel.view(model)) { model.performMenuBar($0) }
        }
        CommandMenu("Transport") {
            MenuItemsView(items: MenuBarModel.transport(model)) { model.performMenuBar($0) }
        }
        CommandMenu("Scene") {
            MenuItemsView(items: MenuBarModel.scene(model)) { model.performMenuBar($0) }
            MenuItemsView(items: MenuBarModel.screenShareCue(model)) { model.performScreenShareCue($0) }
        }
        CommandMenu("Source") {
            MenuItemsView(items: MenuBarModel.source(model)) { model.performMenuBar($0) }
        }
        CommandMenu("Audio") {
            MenuItemsView(items: MenuBarModel.audio(model)) { model.performMenuBar($0) }
        }
    }
}

/// Gives the model the console's `openWindow`, for `.openWindow` menu items.
struct MenuWindowOpenerRegistration: ViewModifier {
    let model: AppModel
    @Environment(\.openWindow) private var openWindow

    func body(content: Content) -> some View {
        content.onAppear {
            let open = openWindow
            model.openWindowById = { open(id: $0) }
        }
    }
}
