// C18a Lane 3: the audio strip menu and its actions. Pure builder tests plus the dispatcher.

import Foundation

extension ShellTests {

    @MainActor
    static var menuAudioCases: [(String, () -> Void)] {
        [
            ("menu-audio/states", testAudioMenuStates),
        ]
    }

    @MainActor private static func audioMenuModel() -> AppModel {
        let model = sceneEditModel()
        var strip = AudioStrip(id: "101", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")
        strip.sourceMuted = true                                       // muted in Zoom: display only (#481)
        model.strips = [strip]
        model.selectOrRouteSend(source: "101", bus: "master")
        return model
    }

    @MainActor private static func testAudioMenuStates() {
        let model = audioMenuModel()
        guard let c = AudioStripMenu.context(model, stripId: "101") else { return expect(false, "context") }
        let items = AudioStripMenu.items(c)
        expectEqual(items.map(\.title), ["Edit processing…", "Mute (Program audio)", "Solo (Program audio)", "Lip Sync…", "Route"], "order")
        expect(!items[1].checked, "a Zoom-side mute never ticks the A1's Mute")
        expectEqual(items[0].action, .edit(EditLink(kind: .audio, id: "101")), "edit link")
        let route = items[4].children ?? []
        expectEqual(Array(route.prefix(3).map(\.title)), ["MASTER (Program audio)", "PGM L (Program audio)", "PGM R (Program audio)"], "Program buses say so")
        expectEqual(route.first { $0.title == "AUX 1" }?.action, .audioRoute(channel: "101", bus: "aux-1", on: true), "unrouted bus routes")
        expect(route[0].checked && route[0].action == .audioRoute(channel: "101", bus: "master", on: false), "routed bus is ticked and un-routes")
        expect(!items[3].enabled && items[3].reason == "Join a Zoom meeting before adjusting a source.", "lip sync explains itself")
        expectEqual(MenuSafety.violations(items), [], "safety")
        expect(items.allSatisfy { !$0.confirm }, "no audio item confirms; each is undone by the same item")
        expect(AudioStripMenu.context(model, stripId: "nope") == nil, "no strip, no menu")
        model.editStrip("101") { $0.muted = true }
        expect(AudioStripMenu.items(AudioStripMenu.context(model, stripId: "101")!)[1].checked, "the A1's mute ticks it")
        expect(AudioStripMenu.context(model, stripId: "101") != c, "context equality sees the mute")
        let none = AudioStripMenu.items(AudioStripMenuContext(channelId: "101", muted: false, solo: false, buses: [], lipSyncReason: nil))
        expect(!none[4].enabled && none[4].reason == "No buses" && none[3].enabled, "no buses dims Route with its reason; lip sync open when allowed")
    }
}
