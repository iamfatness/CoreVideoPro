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

    /// The core's reply carries a `setting` object (participantId, offsetMs, revision, ...)
    /// beside a reply tag; only `setting` is read. (The reply tag is not spelled out
    /// here: the contract scan reads quoted "type" strings in product Swift.)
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
        blockedReason(forChannel: selectedId()) ?? "Positive delays this guest's audio. Negative delays this guest's video."
    }

    /// Why lip sync could not be adjusted for this channel, nil when it could (the same three conditions
    /// as `canAdjust`, asked about a channel that need not be selected). Used by the strip's menu.
    func blockedReason(forChannel id: String?) -> String? {
        if !zoomLive() { return "Join a Zoom meeting before adjusting a source." }
        if !perGuestIso() { return "Per-guest ISO audio is required; Zoom program mix cannot isolate a guest." }
        guard let id, !id.isEmpty, isZoomGuest(id) else { return "Select a Zoom guest channel to adjust lip sync." }
        return nil
    }

    /// Called after every refresh; the model closes the popover if the guest went ineligible.
    var onRefresh: (() -> Void)?

    func refresh() { objectWillChange.send(); onRefresh?() }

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

// ── The strip's lip-sync button and popover (spec C16 section 4) ─────────────

enum GuestLipSyncCopy {
    static func title(guestName: String) -> String { "GUEST LIP SYNC · \(guestName)" }
    static let leftCaption = "Audio later"
    static let rightCaption = "Video later"
    static let footnote = "Cleared when the guest rejoins."

    /// The slider's left end is AUDIO later (positive offsets), so the slider
    /// value is the negated target.
    static func sliderValue(targetMs: Int) -> Double { targetMs == 0 ? 0 : -Double(targetMs) }

    /// Snaps to the 10 ms step and clamps to +/-200.
    static func targetMs(sliderValue: Double) -> Int {
        let step = Double(GuestAvSyncPolicy.stepMs)
        let ms = GuestAvSyncPolicy.clamp(Int((-sliderValue / step).rounded()) * GuestAvSyncPolicy.stepMs)
        return ms
    }

    enum Side { case left, right }

    /// The popover's step buttons are labelled by DIRECTION and agree with the
    /// slider and the arrow keys: left = thumb left = audio later (+10 ms),
    /// right = thumb right = video later (-10 ms).
    static func buttonDeltaMs(_ side: Side) -> Int {
        side == .left ? GuestAvSyncPolicy.stepMs : -GuestAvSyncPolicy.stepMs
    }
    static func buttonTitle(_ side: Side) -> String { side == .left ? "\u{2039} 10" : "10 \u{203A}" }
    static func buttonAccessibilityLabel(_ side: Side) -> String {
        side == .left ? "Audio later 10 ms" : "Video later 10 ms"
    }

    /// "+40 ms", "0 ms", "−40 ms" (U+2212, as the mockup).
    static func valueText(targetMs: Int) -> String {
        targetMs > 0 ? "+\(targetMs) ms" : targetMs < 0 ? "\u{2212}\(-targetMs) ms" : "0 ms"
    }
}

/// The full-width button under the channel name. Disabled unless a live Zoom
/// guest is selected in Per-guest ISO mode; the help text says why.
struct GuestLipSyncButton: View {
    @EnvironmentObject var model: AppModel
    @ObservedObject var sync: GuestAvSyncController
    let guestName: String

    var body: some View {
        Button { model.guestLipSyncPopoverOpen = true } label: {
            Text(sync.label).font(.grotesk(10, .semibold)).lineLimit(1).truncationMode(.tail)
                .frame(maxWidth: .infinity)
        }
        .buttonStyle(GhostButtonStyle())
        .controlSize(.small)
        .disabled(!sync.canAdjust)
        .help(sync.explanation)
        .accessibilityLabel("Guest lip sync, \(sync.label)")
        .onChange(of: sync.canAdjust) { _ in sync.refresh() }
        .popover(isPresented: Binding(
            get: { model.guestLipSyncPopoverOpen && sync.canAdjust },
            set: { model.guestLipSyncPopoverOpen = $0 }), arrowEdge: .trailing) {
            GuestLipSyncPopover(sync: sync, guestName: guestName) { model.guestLipSyncPopoverOpen = false }
        }
    }
}

struct GuestLipSyncPopover: View {
    @ObservedObject var sync: GuestAvSyncController
    let guestName: String
    let close: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(GuestLipSyncCopy.title(guestName: guestName))
                .font(.plexMono(9, .bold)).tracking(0.8).foregroundStyle(Studio.secondary)
                .lineLimit(1).truncationMode(.tail)
            Slider(value: Binding(
                get: { GuestLipSyncCopy.sliderValue(targetMs: sync.targetMs) },
                set: { sync.set(GuestLipSyncCopy.targetMs(sliderValue: $0)) }),
                   in: -Double(GuestAvSyncPolicy.limitMs)...Double(GuestAvSyncPolicy.limitMs),
                   step: Double(GuestAvSyncPolicy.stepMs))
                .accessibilityLabel("Lip sync offset")
                .accessibilityValue(GuestLipSyncCopy.valueText(targetMs: sync.targetMs))
            HStack {
                Text(GuestLipSyncCopy.leftCaption)
                Spacer()
                Text(GuestLipSyncCopy.rightCaption)
            }
            .font(.grotesk(10)).foregroundStyle(Studio.secondary)
            HStack(spacing: 8) {
                Button(GuestLipSyncCopy.buttonTitle(.left)) { sync.nudge(GuestLipSyncCopy.buttonDeltaMs(.left)) }
                    .accessibilityLabel(GuestLipSyncCopy.buttonAccessibilityLabel(.left))
                Text(GuestLipSyncCopy.valueText(targetMs: sync.targetMs))
                    .font(.plexMono(13, .bold)).foregroundStyle(Studio.textPrimary)
                    .frame(maxWidth: .infinity)
                Button(GuestLipSyncCopy.buttonTitle(.right)) { sync.nudge(GuestLipSyncCopy.buttonDeltaMs(.right)) }
                    .accessibilityLabel(GuestLipSyncCopy.buttonAccessibilityLabel(.right))
            }
            .buttonStyle(GhostButtonStyle())
            .controlSize(.small)
            HStack {
                Text(sync.label).font(.grotesk(11, .semibold)).foregroundStyle(Studio.textPrimary)
                    .lineLimit(1).truncationMode(.tail)
                Spacer()
                Button("Reset") { sync.reset() }
                    .buttonStyle(GhostButtonStyle())
                    .controlSize(.small)
                    .keyboardShortcut("0", modifiers: .option)
            }
            if !sync.status.isEmpty {
                Text(sync.status).font(.grotesk(10)).foregroundStyle(Studio.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Text(GuestLipSyncCopy.footnote).font(.grotesk(10)).foregroundStyle(Studio.textDim)
        }
        .padding(12)
        .frame(width: 290, alignment: .leading)
        .focusable()
        .onMoveCommand { direction in
            switch direction {
            case .left: sync.nudge(GuestLipSyncCopy.buttonDeltaMs(.left))
            case .right: sync.nudge(GuestLipSyncCopy.buttonDeltaMs(.right))
            default: break
            }
        }
        .onExitCommand(perform: close)
    }
}
