// C18a Lane 3: the audio strip menu and its actions. Pure builder tests plus the dispatcher.

import Foundation

extension ShellTests {

    @MainActor
    static var menuAudioCases: [(String, () -> Void)] {
        [
            ("menu-audio/states", testAudioMenuStates),
            ("menu-audio/actions-match-buttons", testAudioActionsMatchButtons),
            ("menu-audio/edit-processing-popout-rule", testAudioEditProcessingPopoutRule),
            ("menu-audio/lip-sync-hook", testAudioLipSyncHook),
            ("menu-audio/stale-menus-act-once", testAudioStaleMenus),
            ("menu-audio/views-wiring", testAudioViewsWiring),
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

    @MainActor private static func testAudioActionsMatchButtons() {
        let model = audioMenuModel()
        model.performMenu(.on("Mute (Program audio)", .audioMute("101")))
        expect(model.strips[0].muted, "Mute toggles the A1's mute on")
        expect(model.strips[0].sourceMuted, "the Zoom-side mute is untouched")
        model.performMenu(.on("Mute (Program audio)", .audioMute("101")))
        expect(!model.strips[0].muted && model.strips[0].sourceMuted, "the same item undoes it; sourceMuted still untouched")
        model.performMenu(.on("Solo (Program audio)", .audioSolo("101")))
        expect(model.strips[0].solo, "Solo on")
        model.performMenu(.on("Solo (Program audio)", .audioSolo("101")))
        expect(!model.strips[0].solo, "Solo off")
        let on = MenuItemModel.on("AUX 1", .audioRoute(channel: "101", bus: "aux-1", on: true))
        model.performMenu(on)
        expectEqual(model.sendGain(source: "101", bus: "aux-1"), 0, "route sends through selectOrRouteSend")
        model.performMenu(on)
        expectEqual(model.sendGain(source: "101", bus: "aux-1"), 0, "the same stale action again changes nothing")
        model.performMenu(.on("AUX 1", .audioRoute(channel: "101", bus: "aux-1", on: false)))
        expect(model.sendGain(source: "101", bus: "aux-1") == nil, "off removes the send")
        model.performMenu(.on("AUX 1", .audioRoute(channel: "101", bus: "aux-1", on: false)))
        expect(model.sendGain(source: "101", bus: "aux-1") == nil, "off again does nothing")
        // ISO buses are exclusive: the existing rule moves the route; the menu adds no second path.
        var other = AudioStrip(id: "102", outputLevel: 0, manualGainDb: 0, muted: false, solo: false, pan: 0, status: "")
        other.sourceMuted = false
        model.strips.append(other)
        model.selectOrRouteSend(source: "102", bus: "iso-1")
        model.performMenu(.on("ISO 1", .audioRoute(channel: "101", bus: "iso-1", on: true)))
        expect(model.sendGain(source: "101", bus: "iso-1") != nil && model.sendGain(source: "102", bus: "iso-1") == nil,
               "routing to iso-1 moves it, as the matrix does")
        let before = model.strips
        model.performMenu(.on("Mute (Program audio)", .audioMute("gone")))
        model.performMenu(.on("Solo (Program audio)", .audioSolo("gone")))
        expectEqual(model.strips, before, "an unknown id changes nothing")
        model.performMenu(.off("Mute (Program audio)", .audioMute("101"), "x"))
        expect(!model.strips[0].muted, "a dimmed item does nothing")
        model.performMenu(.on("Route", .audioRoute(channel: "gone", bus: "aux-1", on: true)))
        expect(model.sendGain(source: "gone", bus: "aux-1") == nil, "no strip, no route: nothing is created around a strip")
    }

    @MainActor private static func testAudioEditProcessingPopoutRule() {
        let item = MenuItemModel.on("Edit processing…", .edit(EditLink(kind: .audio, id: "101")))
        let open = audioMenuModel()
        var forward = 0
        open.mixerPopoutOpenForTesting = { true }
        open.bringMixerForwardForTesting = { forward += 1 }
        open.performMenu(item, window: "main")
        expectEqual(open.selectedAudioStripId, "101", "the strip is selected")
        expectEqual(forward, 1, "the mixer was brought forward once")
        expect(open.selectedTab == .studio && !open.editNavigator.canGoBack, "no tab change, no return point")
        let closed = audioMenuModel()
        closed.mixerPopoutOpenForTesting = { false }
        closed.audioSurface = "ROUTING"
        closed.performMenu(item, window: "main")
        expect(closed.selectedTab == .audio, "lands on the Audio tab")
        expectEqual(closed.audioSurface, "SHOW", "and on SHOW, not ROUTING")
        expectEqual(closed.editNavigator.backLabel, "Back to Studio", "Back returns to Studio")
        closed.goBack()
        expect(closed.selectedTab == .studio && closed.audioSurface == "ROUTING", "Back restores the tab and the surface")
    }

    @MainActor private static func testAudioLipSyncHook() {
        let model = audioMenuModel()
        model.performMenu(.off("Lip Sync…", .audioLipSync("101"), "x"))
        expect(!model.guestLipSyncPopoverOpen, "a dimmed Lip Sync does nothing")
        model.performMenu(.on("Lip Sync…", .audioLipSync("101")))
        expectEqual(model.selectedAudioStripId, "101", "the strip is selected")
        expect(!model.guestLipSyncPopoverOpen, "no meeting: the popover stays closed")
        let live = AppModel()
        live.meetingState = "in_meeting"
        live.zoomAudioSourceIds = ["101"]
        live.refreshStrips()
        live.selectAudioStrip("101")
        let c = AudioStripMenu.context(live, stripId: "101")
        expect(c?.lipSyncReason == nil, "a live Zoom guest in per-guest ISO can be adjusted")
        live.selectedAudioStripId = nil
        live.performMenu(AudioStripMenu.items(c!)[3])
        expectEqual(live.selectedAudioStripId, "101", "selected by the menu")
        expect(live.guestLipSyncPopoverOpen, "the popover opens for an eligible guest")
        live.performMenu(.on("Lip Sync…", .audioLipSync("gone")))
        expectEqual(live.selectedAudioStripId, "101", "an unknown id selects nothing")
    }

    @MainActor private static func testAudioStaleMenus() {
        // The menu was built while the guest could be adjusted; the meeting ended before the click.
        let live = AppModel()
        live.meetingState = "in_meeting"
        live.zoomAudioSourceIds = ["101"]
        live.refreshStrips()
        let item = AudioStripMenu.items(AudioStripMenu.context(live, stripId: "101")!)[3]
        expect(item.enabled, "enabled when built")
        live.meetingState = "ended"
        live.performMenu(item)
        expect(!live.guestLipSyncPopoverOpen, "checked at the moment of acting")
    }

    /// The chip and the strip attach the menu through performMenu; the pop-out gets no confirm host.
    @MainActor private static func testAudioViewsWiring() {
        let src = sourceFile("AudioConsole.swift") ?? ""
        expect(src.contains("model.performMenu($0, window: window)"), "items go through performMenu")
        expect(!src.contains("dispatchMenu") && !src.contains("confirmHost"), "no direct dispatch, no confirm host in the audio views")
        expectEqual(src.components(separatedBy: ".stripMenu(model:").count - 1, 2, "one on the chip and one on the strip")
        let popout = functionBody(named: "AudioPane(isPopout: true)", in: "ShellApp.swift") ?? ""
        expect(popout.contains("studioChrome") && !popout.contains("confirmHost"), "the Audio Mixer pop-out gets no confirm host")
    }
}
