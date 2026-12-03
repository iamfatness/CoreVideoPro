// C18a Lane 3: the audio strip right-click menu, a port of Windows AudioStripMenuBuilder.cs.
// A pure builder over a small context read from the model when the strip is drawn (not when the menu opens), so
// the dispatcher re-checks at the click. Mute and Solo
// are the operator's own (`AudioStrip.muted` / `.solo`); a mute made in Zoom (`sourceMuted`) is
// display only and is never read here. Route only offers the existing sends, so no path goes
// around a strip (the fader law). Nothing here confirms: Mute, Solo and Program-bus routing act
// at once, say "(Program audio)", and are undone by the same item.

import Foundation

struct AudioStripMenuContext: Equatable {
    let channelId: String
    let muted: Bool
    let solo: Bool
    let buses: [(id: String, label: String, routed: Bool)]
    let lipSyncReason: String?

    static func == (a: AudioStripMenuContext, b: AudioStripMenuContext) -> Bool {
        a.channelId == b.channelId && a.muted == b.muted && a.solo == b.solo && a.lipSyncReason == b.lipSyncReason
            && a.buses.count == b.buses.count
            && zip(a.buses, b.buses).allSatisfy { $0.id == $1.id && $0.label == $1.label && $0.routed == $1.routed }
    }
}

enum AudioStripMenu {
    static func items(_ c: AudioStripMenuContext) -> [MenuItemModel] {
        // Titles are Windows AudioStripMenuBuilder.cs, verbatim.
        let lipSync: MenuItemModel = c.lipSyncReason.map { .off("Lip Sync…", .audioLipSync(c.channelId), $0) }
            ?? .on("Lip Sync…", .audioLipSync(c.channelId))
        let routes = c.buses.map { bus -> MenuItemModel in
            let title = MenuSafety.programAudioBusIds.contains(bus.id) ? "\(bus.label) \(MenuSafety.programAudioSuffix)" : bus.label
            var item = MenuItemModel.on(title, .audioRoute(channel: c.channelId, bus: bus.id, on: !bus.routed))
            item.checked = bus.routed
            return item
        }
        return [
            .on("Edit processing…", .edit(EditLink(kind: .audio, id: c.channelId))),
            MenuItemModel(title: "Mute \(MenuSafety.programAudioSuffix)", action: .audioMute(c.channelId, on: !c.muted), checked: c.muted),
            MenuItemModel(title: "Solo \(MenuSafety.programAudioSuffix)", action: .audioSolo(c.channelId, on: !c.solo), checked: c.solo),
            lipSync,
            .submenu("Route", routes, emptyReason: "No buses"),
        ]
    }

    /// Nil for an id with no strip. Mute and Solo are the strip's own; `sourceMuted` is never read.
    @MainActor
    static func context(_ model: AppModel, stripId: String) -> AudioStripMenuContext? {
        guard let strip = model.strips.first(where: { $0.id == stripId }) else { return nil }
        return AudioStripMenuContext(
            channelId: stripId, muted: strip.muted, solo: strip.solo,
            buses: model.buses.map { (id: $0.id, label: $0.label, routed: model.sendGain(source: stripId, bus: $0.id) != nil) },
            lipSyncReason: model.guestAvSync.blockedReason(forChannel: stripId))
    }
}
