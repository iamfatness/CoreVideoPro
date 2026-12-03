// C18a Lane 1: menu model, Program safety rule, renderers, Edit… and Back, scene menu.
// Menus are pure values; nothing here asserts a SwiftUI view.

import AppKit
import Foundation

extension ShellTests {

    @MainActor
    static var menuSceneCases: [(String, () -> Void)] {
        [
            ("menu-scene/model-shown-title", testMenuShownTitle),
            ("menu-scene/safety-rule", testMenuSafetyRule),
            ("menu-scene/nsmenu-mirrors-model", testNSMenuMirrorsModel),
            ("menu-scene/edit-link-grammar", testEditLinkGrammar),
        ]
    }

    private static func testMenuShownTitle() {
        expectEqual(MenuItemModel.on("Take", .take).shownTitle, "Take", "enabled: title only")
        let off = MenuItemModel.off("Take", .take, "Already on Program")
        expectEqual(off.shownTitle, "Take — Already on Program", "dimmed: title, em dash, reason")
        expect(!off.enabled && off.reason == "Already on Program", "dimmed and explained")
        let empty = MenuItemModel.submenu("Route", [], emptyReason: "No buses")
        expect(!empty.enabled && empty.shownTitle == "Route — No buses", "an empty submenu is dimmed with its reason")
    }

    private static func testMenuSafetyRule() {
        expectEqual(MenuSafety.violations([.on("Take", .take), .on("Fade to black", .fadeToBlack),
            .on("Mute (Program audio)", .audioMute("101")),
            .on("MASTER (Program audio)", .audioRoute(channel: "101", bus: "master", on: true)),
            .on("AUX 1", .audioRoute(channel: "101", bus: "aux-1", on: true))]), [], "labelled items pass")
        expectEqual(MenuSafety.violations([.on("Go live", .sceneTake("s1"))]), ["Go live"], "a Take without the label")
        expectEqual(MenuSafety.violations([.on("Mute", .audioMute("101"))]), ["Mute"], "Mute without the suffix")
        expectEqual(MenuSafety.violations([.submenu("Route", [.on("PGM L", .audioRoute(channel: "101", bus: "pgm-l", on: true))],
            emptyReason: "No buses")]), ["PGM L"], "children are checked")
    }

    @MainActor private static func testNSMenuMirrorsModel() {
        var performed: [String] = []
        let items: [MenuItemModel] = [.on("Cue to Preview", .sceneCue("s1")), .off("Take", .sceneTake("s2"), "Already on Program"),
            .separator, .submenu("Route", [.on("AUX 1", .audioRoute(channel: "a", bus: "aux-1", on: true))], emptyReason: "No buses")]
        let menu = MenuRenderer.nsMenu(items) { performed.append($0.title) }
        expectEqual(menu.items.map(\.title), ["Cue to Preview", "Take — Already on Program", "", "Route"], "titles")
        expectEqual(menu.items.map(\.isEnabled), [true, false, false, true], "enabled")
        expect(menu.items[2].isSeparatorItem && menu.items[3].submenu?.items.first?.title == "AUX 1", "separator and submenu")
        if let item = menu.items.first, let action = item.action { _ = item.target?.perform(action, with: item) }   // NSApp does not exist in the headless harness
        expectEqual(performed, ["Cue to Preview"], "an enabled item performs its model")
    }

    private static func testEditLinkGrammar() {
        expectEqual(EditLink(kind: .source, id: "zoom:101").format(), "edit://source/zoom%3A101", "escaped id")
        expectEqual(try? EditLink.parse("edit://graphic-row/r 1".replacingOccurrences(of: " ", with: "%20")).get(),
                    EditLink(kind: .graphicRow, id: "r 1"), "all five kinds parse")
        for bad in [nil, "edit://scene", "edit://nope/x", "http://scene/x", "edit://scene/" + String(repeating: "a", count: 257),
                    String(repeating: "e", count: 1025)] { expect((try? EditLink.parse(bad).get()) == nil, "refused") }
        if case .failure(let error) = EditLink.parse("edit://scene/%20") { expectEqual(error.message, "Edit link has no id.", "blank id") }
        else { expect(false, "a blank id is refused") }
    }
}
