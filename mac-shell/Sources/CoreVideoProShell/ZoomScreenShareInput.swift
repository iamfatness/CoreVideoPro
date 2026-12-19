// ZoomScreenShareInput — the "Zoom screen share" Show Input (#1460, owner ruling 1,
// 2026-12-16). Port of Windows ShowInputKind.ZoomScreenShare
// (native-shell/CoreVideoPro.WinUI: ShowInputRosterService, ShowInputRosterStore,
// ShowInputSlotViewModel, SceneCanvasLayerViewModel).
//
// The input follows whoever is sharing, so the KIND is the whole binding: it is assigned
// with no participant or device id. One per show: the picker offers it only to the slot
// holding it (or to every slot while none does), and roster load/save keeps one. A layer on
// it resolves to the screen-share route (AppModel.bindSlot), exactly like the Automatic -
// Screen Share layer mode, which is unchanged. Its audio is the fixed A1 strip
// AudioConsolePolicy.shareAudioId ("zoom-share-audio"): no second strip, no ISO toggle, no
// paired microphone. No multiview wall tile: the core has no share tile kind (follow-up).

import Foundation

enum ZoomScreenShareInput {
    /// The Mac slot kind (Windows ShowInputKind.ZoomScreenShare).
    static let kind = "zoom-share"
    /// Its canonical source id and picker key (Windows ShowInputRosterService.ZoomScreenShareSourceId).
    /// Deliberately NOT a "zoom:" id, which every roster-aware path reads as a guest.
    static let sourceKey = "zoom-share"
    static let label = "Zoom screen share"
    /// The Windows ShowInputKind name (control API inputs.list).
    static let windowsKind = "ZoomScreenShare"
    /// What the input's audio column says (Windows ShowInputSlotViewModel.AudioSummary).
    static let audioSummary = "Zoom screen-share audio (A1 strip)"
    static let refusedSecond = "Only one Zoom screen share input per show."

    /// The slot holding the share input, or nil. One per show.
    static func slotId(in slots: [ShowInputSlot]) -> Int? {
        slots.sorted { $0.id < $1.id }.first { $0.kind == kind }?.id
    }

    /// A share input is in the show, so the spine keeps the share picture subscribed (at
    /// preview) while someone shares, even with no share layer on a bus.
    static func inShow(_ slots: [ShowInputSlot]) -> Bool {
        slots.contains { $0.inShow && $0.kind == kind }
    }

    /// One per show: offered while no OTHER slot holds it.
    static func offered(to slotId: Int, slots: [ShowInputSlot]) -> Bool {
        guard let holder = self.slotId(in: slots) else { return true }
        return holder == slotId
    }

    /// THE answer to "does this STORED layer show the Zoom screen share?" (Windows
    /// ShowInputRosterService.IsZoomScreenShareLayer): the Automatic - Screen Share target,
    /// or a layer bound to the share INPUT. A bare `target == .screenShare` check on a stored
    /// layer misses the second, so every share check (share cue, warnings, presets, add-layer,
    /// fit on pick) resolves the slot first through here.
    static func isShareLayer(_ target: LayerTarget, slots: [ShowInputSlot]) -> Bool {
        switch target {
        case .screenShare: return true
        case .slot(let id): return slots.contains { $0.id == id && $0.kind == kind }
        case .activeSpeaker, .role, .unsupported: return false
        }
    }

    /// One share input per show, on every roster load and save (Windows
    /// ShowInputRosterSerializer.EnforceOneZoomScreenShare): keeps the lowest-numbered IN-SHOW
    /// share slot, else the lowest-numbered parked one, and drops every other share record.
    /// Returns the kept records and one warning line per dropped slot (logged by the caller).
    static func enforceOne(_ records: [PersistedSlot]) -> (records: [PersistedSlot], warnings: [String]) {
        let shares = records.filter { $0.kind == kind }.sorted { $0.slotId < $1.slotId }
        guard shares.count > 1, let keeper = shares.first(where: \.inShow) ?? shares.first else {
            return (records, [])
        }
        var warnings: [String] = []
        let kept = records.filter { record in
            guard record.kind == kind, record.slotId != keeper.slotId else { return true }
            warnings.append("WARNING show-inputs: slot \(record.slotId) also held the Zoom screen share input "
                + "(one per show); kept slot \(keeper.slotId), unassigned slot \(record.slotId)")
            return false
        }
        return (kept, warnings)
    }
}
