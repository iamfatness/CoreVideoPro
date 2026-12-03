// GuestAvSync: AUD-22, the per-guest lip-sync trim. Port of
// W/ViewModels/GuestAvSyncController.cs (native-shell/CoreVideoPro.WinUI).
//
// Command `set-zoom-guest-av-sync-offset {participantId, offsetMs}`: positive
// delays that guest's audio, negative delays that guest's video. Step 10 ms,
// clamp +/-200, SESSION ONLY (never in a show file or the prefs).
//
// The Mac difference (owner decision): the control is a slider that applies
// LIVE. A drag is a burst of values, so nudge/set/reset return at once, record
// one pending target per guest, and a single drain loop sends the latest one
// and waits for its ack before sending again (only if the target moved). At most one request is in
// flight, and the guest always ends on the last value dragged.

import Foundation
import SwiftUI

struct GuestAvSyncAck: Equatable {
    let offsetMs: Int
    let revision: Int64

    /// The core's reply: `{"type":"zoom-guest-av-sync-offset","setting":{participantId,offsetMs,revision,...}}`.
    static func decode(_ response: JSONObject) -> GuestAvSyncAck? {
        guard let setting = response["setting"] as? JSONObject,
              let offset = (setting["offsetMs"] as? NSNumber)?.intValue,
              let revision = (setting["revision"] as? NSNumber)?.int64Value else { return nil }
        return GuestAvSyncAck(offsetMs: offset, revision: revision)
    }
}

enum GuestAvSyncPolicy {
    static let stepMs = 10
    static let limitMs = 200

    static func clamp(_ ms: Int) -> Int { min(max(ms, -limitMs), limitMs) }
}

@MainActor
final class GuestAvSyncController: ObservableObject {
    private let send: (String, Int) async throws -> GuestAvSyncAck
    private let selectedId: () -> String?
    private let perGuestIso: () -> Bool
    private let zoomLive: () -> Bool
    private let isZoomGuest: (String) -> Bool

    private var applied: [String: Int] = [:]
    private var pending: [String: Int] = [:]
    private var draining = false
    private var sessionGeneration = 0
    private var lastRevision: Int64 = -1
    @Published private(set) var status = ""

    init(send: @escaping (String, Int) async throws -> GuestAvSyncAck,
         selectedId: @escaping () -> String?,
         perGuestIso: @escaping () -> Bool,
         zoomLive: @escaping () -> Bool,
         isZoomGuest: @escaping (String) -> Bool) {
        self.send = send
        self.selectedId = selectedId
        self.perGuestIso = perGuestIso
        self.zoomLive = zoomLive
        self.isZoomGuest = isZoomGuest
    }

    /// Windows SelectedZoomId plus the shell's guest set: a bare id that the
    /// meeting actually lists (a stale strip id must not send a trim).
    private var selectedZoomId: String? {
        guard let id = selectedId(), !id.isEmpty, isZoomGuest(id) else { return nil }
        return id
    }

    var canAdjust: Bool { zoomLive() && perGuestIso() && selectedZoomId != nil }
    var offsetMs: Int { selectedZoomId.flatMap { applied[$0] } ?? 0 }
    /// What the slider shows: the pending target while a drag is being applied.
    var targetMs: Int { selectedZoomId.flatMap { pending[$0] } ?? offsetMs }
    var isIdle: Bool { !draining && pending.isEmpty }

    var label: String {
        guard canAdjust else { return "Guest sync unavailable" }
        let ms = offsetMs
        return ms > 0 ? "Audio +\(ms) ms later" : ms < 0 ? "Video \(-ms) ms later" : "Lip sync 0 ms"
    }

    var explanation: String {
        if !zoomLive() { return "Join a Zoom meeting before adjusting a source." }
        if !perGuestIso() { return "Per-guest ISO audio is required; Zoom program mix cannot isolate a guest." }
        if selectedZoomId == nil { return "Select a Zoom guest channel to adjust lip sync." }
        return "Positive delays this guest's audio. Negative delays this guest's video."
    }

    func refresh() { objectWillChange.send() }

    func nudge(_ deltaMs: Int) {
        guard canAdjust, let id = selectedZoomId else { return }
        request(id, (pending[id] ?? applied[id] ?? 0) + deltaMs)
    }

    func set(_ ms: Int) {
        guard canAdjust, let id = selectedZoomId else { return }
        request(id, ms)
    }

    func reset() { set(0) }

    /// A meeting ended: the next meeting reuses participant ids, so nothing
    /// carries over (an in-flight ack from the old session is dropped).
    func clearSession() {
        sessionGeneration += 1
        applied.removeAll()
        pending.removeAll()
        lastRevision = -1
        status = ""
        refresh()
    }

    /// A new core is a new guest incarnation with no trims: clear, send nothing.
    func coreGenerationChanged() {
        sessionGeneration += 1
        applied.removeAll()
        pending.removeAll()
        lastRevision = -1
        refresh()
    }

    func applySnapshot(revision: Int64, settings: [(participantId: String, offsetMs: Int)]) {
        guard revision >= lastRevision else { return }
        lastRevision = revision
        var next: [String: Int] = [:]
        for item in settings where !item.participantId.isEmpty {
            next[item.participantId] = GuestAvSyncPolicy.clamp(item.offsetMs)
        }
        if next != applied { applied = next; refresh() }
    }

    private func request(_ id: String, _ ms: Int) {
        pending[id] = GuestAvSyncPolicy.clamp(ms)
        refresh()
        guard !draining else { return }
        draining = true
        Task { @MainActor in await drain() }
    }

    /// `pending[id]` is the latest value the operator asked for and is KEPT
    /// while that value is in flight, so a nudge during a request stacks on the
    /// target (not on the stale applied value) and the slider does not jump back.
    private func drain() async {
        defer { draining = false; refresh() }
        while let (id, target) = pending.first {
            let generation = sessionGeneration
            do {
                let ack = try await send(id, target)
                guard generation == sessionGeneration else { continue }
                if pending[id] == target { pending[id] = nil }
                guard ack.revision >= lastRevision else { continue }
                lastRevision = ack.revision
                if ack.offsetMs == 0 { applied[id] = nil } else { applied[id] = ack.offsetMs }
                status = ack.offsetMs > 0 ? "\(id): audio delayed \(ack.offsetMs) ms"
                    : ack.offsetMs < 0 ? "\(id): video delayed \(-ack.offsetMs) ms"
                    : "\(id): lip sync reset"
            } catch {
                guard generation == sessionGeneration else { continue }
                if pending[id] == target { pending[id] = nil }
                status = "Lip sync not applied: \(error.localizedDescription)"
            }
            refresh()
        }
    }
}
