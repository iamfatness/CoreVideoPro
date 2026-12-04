// GuardedLayoutTake — the guarded Shot Layout Take (G4-G7 Task 15). Ports of
// ITransportHost.CreateGuardedTake (StudioViewModel.Transport.cs:324-334), the graphicsLayout wire
// (MediaCoreCommandBuilder.BuildTakeTransitionCommand :141-152) and TransportCoordinator.Layouts.cs
// (ResolveGuardedTakeAsync / FinishGuardedTakeAsync). AppModel.take() drives it.
//
// HOW WINDOWS KEEPS ORDINARY SCENE SYNCS OUT WHILE A GUARDED TAKE IS PENDING (read 2026-11-25,
// StudioViewModel.SyncActiveSceneAsync :9062-9070 and its callers). The core's own rule is in
// GuardedLayoutTake.cpp handleGuardedLayoutBatch: while `pendingLayoutTake_` is set, ANY batch that
// carries a load-scene-graph or a begin-take-transition without the pending guard is swallowed whole
// and recorded as the protocol failure "guarded-layout-take-pending" (a batch with neither passes).
// Windows never sends one: SyncActiveSceneAsync, the single funnel every scene/output sync goes
// through, throws MediaCoreSyncInFlightException at capture time when
// `_transportCoordinator.GuardedTakePending` and the call is not the guarded Take itself, so nothing
// reaches the bridge. Callers treat that exception as backpressure: the coalesced production sync and
// the multiviewer resend re-arm and retry, the record/stream paths retry their bounded loop, and a
// few fire-and-forget callers (e.g. the NDI settings sync) only log it. So Windows HOLDS the sync, it
// does not send it and tolerate the core's refusal. The Mac keeps plan D10 in the same spirit and a
// little stricter: pushScenes() returns early while a guarded Take is pending and records that one
// sync is owed, and resolving the Take (committed, refused, or failed) runs exactly that one sync —
// no caller has to own a retry. The spine/output ticks carry no load-scene-graph, so they pass.

import Foundation

/// GraphicsLayoutTakeRequest: the guard the Take transition carries (operationId = the attempt id).
struct GraphicsLayoutTakeRequest: Equatable {
    let operationId: String
    let coreEpoch: String
    let sceneId: String
    let previewRevision: Int64
    let keepProgramScene: Bool
    let playOutOthers: Bool
    let cues: [GraphicsLayoutCue]

    /// The `graphicsLayout` object of begin-take-transition.
    var wire: JSONObject {
        ["coreEpoch": coreEpoch, "sceneId": sceneId, "previewRevision": previewRevision, "keepProgramScene": keepProgramScene,
         "playOutOthers": playOutOthers, "cues": cues.map { ["instanceId": $0.instanceId, "cueRevision": $0.cueRevision] as JSONObject }]
    }
}

/// One Take, from its local bus swap to its end: what Program was before it, so a failed, refused or abandoned
/// Take can put exactly that back (`AppModel.rollBackTake`), whatever happened while it was busy.
struct TakeAttempt {
    /// This attempt's identity (a confirm holds it, so it can never act on a later Take).
    let id = UUID().uuidString
    let guarded: Bool
    let keepProgram: Bool
    let previousProgram: String
    let previousPreview: String
    /// The scene the Take tried to put on Program (the previous Program itself for a keep-Program layout Take).
    let taken: String
    /// Where the Take's own swap left Preview: a different Preview at rollback is the operator's newer choice.
    let expectedPreview: String
    /// The pre-Take Program scene, whole (layers, background, Tiles), and its one-up cue.
    let programScene: SceneDef
    let programSoloCue: ShowInputSlot?
    let mediaBeforeTake: MediaSelectionState
    var mediaAfterTake: MediaSelectionState
    var attemptedProgramRoutes: [JSONObject]

    /// Everything of a scene that reaches the wire (the name never does).
    static func sameContent(_ a: SceneDef, _ b: SceneDef) -> Bool {
        a.id == b.id && a.layout == b.layout && a.layers == b.layers
            && a.backgroundAssetId == b.backgroundAssetId && a.tiles == b.tiles
    }
}

/// TransportCoordinator.PendingLayoutTake: the request, the Take it belongs to (what its rollback restores) and
/// whether the next round must (re)send the batch.
struct PendingGuardedTake {
    let request: GraphicsLayoutTakeRequest
    let transition: JSONObject
    let attempt: TakeAttempt
    var submitNeeded = true
    var previousProgramSceneId: String { attempt.previousProgram }
}

extension GraphicsModel {
    /// ITransportHost.CreateGuardedTake: nil when the prepared layout is not current, or (a layout with a
    /// scene) the core's Preview is not that scene at a real revision.
    func createGuardedTake(snapshot: JSONObject, activeSceneId: String) -> GraphicsLayoutTakeRequest? {
        guard let prepared = playout.preparedLayout,
              playout.isPreparedLayoutCurrent(prepared, previewStamp: layoutPreviewStamp()) else { return nil }
        let preview = snapshot["previewScene"] as? JSONObject
        let previewSceneId = preview?["sceneId"] as? String
        let revision = GraphicsDataBinding.int64(preview?["revision"]) ?? 0
        let keepProgram = prepared.layout.sceneId.isEmpty
        if !keepProgram && (previewSceneId != prepared.layout.sceneId || revision <= 0) { return nil }
        return GraphicsLayoutTakeRequest(operationId: prepared.attemptId, coreEpoch: prepared.coreEpoch,
                                         sceneId: keepProgram ? activeSceneId : prepared.layout.sceneId, previewRevision: revision,
                                         keepProgramScene: keepProgram, playOutOthers: prepared.layout.playOutOthers, cues: prepared.cues)
    }

    /// ITransportHost.FinishGuardedTakeAsync: a committed Take confirms the prepared layout; anything else
    /// cancels it (releasing the attempt's own cues).
    func finishGuardedTake(operationId: String, committed: Bool) async {
        if committed { playout.confirmLayoutTake(attemptId: operationId) }
        else if playout.preparedLayout?.attemptId == operationId { report(await playout.cancelLayout()) }
    }
}

extension AppModel {
    static let guardedTakeRounds = 16
    static let guardedTakeRoundDelayNs: UInt64 = 125_000_000

    /// ResolveGuardedTakeAsync: up to 16 rounds, each sending the batch (first round, or after a `ready`
    /// receipt: the same transition, a fresh batch) or polling, then reading the operation's receipt.
    func resolveGuardedTake() async -> TakeResult {
        guard var pending = pendingGuardedTake else { return .failed("No Shot Layout Take is pending.") }
        let request = pending.request
        var latest: JSONObject?
        for round in 0..<Self.guardedTakeRounds {
            let sending = pending.submitNeeded
            pending.submitNeeded = false
            pendingGuardedTake = pending
            var observation: JSONObject?
            do {
                let commands = sending ? guardedSceneSyncBatch(transition: pending.transition) : []
                observation = try await outputRequest(["type": "media-core-sync", "elapsedMs": elapsedMs(), "commands": commands])["snapshot"] as? JSONObject
            } catch {
                // The request may have been committed. Read the operation receipt before doing anything else.
            }
            latest = observation ?? latest
            if let graphics = observation?["graphics"] as? JSONObject {
                if graphics["coreEpoch"] as? String != request.coreEpoch {
                    return await finishGuardedTake(pending, refusal: "Core restarted. Cue the Shot Layout again.")
                }
                let receipt = (graphics["layoutTakeReceipts"] as? [JSONObject] ?? []).first { $0["operationId"] as? String == request.operationId }
                switch receipt?["disposition"] as? String {
                case "committed": return await finishGuardedTake(pending, refusal: nil)
                case "refused": return await finishGuardedTake(pending, refusal: "Shot Layout Take refused. \(receipt?["reason"] as? String ?? "")")
                case let disposition:
                    // A cold source is prepared by the render tick; the core retained the original batch.
                    pending.submitNeeded = disposition == "ready"
                    pendingGuardedTake = pending
                }
            }
            if round < Self.guardedTakeRounds - 1 { await timerSleep(nanoseconds: Self.guardedTakeRoundDelayNs) }
        }
        if let latest, let graphics = latest["graphics"] as? JSONObject, graphics["coreEpoch"] as? String == request.coreEpoch,
           !(graphics["layoutTakeReceipts"] as? [JSONObject] ?? []).contains(where: { $0["operationId"] as? String == request.operationId }) {
            // No receipt at all. The core's own Program decides: on the attempted scene the Take happened (adopt
            // it); anywhere else Program goes back (#1341: never left on a scene the core did not take).
            return await finishGuardedTake(pending, refusal: "The core could not confirm the Take. Cue the Shot Layout again.",
                                           restore: !Self.coreTookScene(latest, pending.attempt))
        }
        let unconfirmed = "Shot Layout Take is awaiting confirmation. Retry Take to check the same operation."
        takeStatus = unconfirmed
        guardedTakeTimedOut = true          // the operator's way out is now offered (Abandon Take)
        return .failed(unconfirmed)
    }

    /// The core's Program is the scene this Take tried to put there (and that is a different scene from before).
    static func coreTookScene(_ snapshot: JSONObject, _ attempt: TakeAttempt) -> Bool {
        !attempt.keepProgram && attempt.taken != attempt.previousProgram && snapshot["sceneId"] as? String == attempt.taken
    }

    // ── Abandon Take (#1341 I3) ──────────────────────────────────────────────

    static let abandonUnavailable = "There is no Shot Layout Take to abandon."
    static let abandonTooEarly = "Press Check Take first. Abandon Take is offered once the core has not confirmed in time."
    static let abandonedNothingChanged =
        "Take abandoned. The core is still on the previous Program, so nothing changed on air."
    static let abandonedTakeHappened =
        "Take abandoned. The core had already taken the scene, so it stays on Program."
    static let abandonedCoreSilent =
        "Take abandoned. The core did not answer, so the previous Program is restored here and will be sent to the core when it returns."

    /// Offered once a guarded Take has waited past its first timeout (`guardedTakeTimedOut`) and is not being checked.
    var canAbandonTake: Bool {
        !takeInFlight && ((pendingGuardedTake != nil && guardedTakeTimedOut) || unconfirmedTake != nil)
    }

    static let abandonConfirmSentence = "Abandon this Take? The core is asked which scene is on Program. If it took the "
        + "scene, the scene stays on Program. If it did not, or does not answer, the previous Program is restored here."
    static let abandonTakeGone = "That Take is no longer waiting, so nothing was abandoned."

    /// The footer button: asks first, in the main window, and holds the waiting Take by its id. Inert until Abandon
    /// is offered. Confirming runs `dispatchMenu(.abandonTake)`, which re-checks the Take at the click.
    func requestAbandonTake() {
        guard canAbandonTake, let id = waitingTakeId else { return }
        requestConfirm(PendingConfirm(anchor: MenuConfirmCopy.abandonTakeAnchor, window: "main", sentence: Self.abandonConfirmSentence,
                                      action: .abandonTake(id), target: id, origin: .menuBar))
    }

    /// The operator's way out of a guarded Take the core never answers (only a terminal receipt clears it
    /// otherwise). It asks the core which scene is on Program and resolves by that, never by a guess:
    /// the previous Program -> full rollback; the attempted scene -> the Take happened, adopt it; no answer ->
    /// roll back here, and the next core generation is synced from that (`onConnected`). Returns the sentence it
    /// put on the footer and the Studio line.
    @discardableResult
    func abandonGuardedTake() async -> String {
        func say(_ text: String) -> String { takeStatus = text; studioCommandStatus = text; return text }
        if let attempt = unconfirmedTake, pendingGuardedTake == nil {
            guard canAbandonTake else { return say(Self.takeRunning) }
            return say(await abandonUnconfirmedTake(attempt))
        }
        guard let pending = pendingGuardedTake else { return say(Self.abandonUnavailable) }
        guard canAbandonTake else { return say(takeInFlight ? Self.takeRunning : Self.abandonTooEarly) }
        beginTakeOperation()                // no Check Take, no scene sync, no edit while the core is asked
        var snapshot: JSONObject?
        do {
            snapshot = try await outputRequest(["type": "media-core-sync", "elapsedMs": elapsedMs(), "commands": []])["snapshot"] as? JSONObject
        } catch {
            snapshot = nil
        }
        let receipts = ((snapshot?["graphics"] as? JSONObject)?["layoutTakeReceipts"] as? [JSONObject]) ?? []
        let committed = receipts.contains {
            $0["operationId"] as? String == pending.request.operationId && $0["disposition"] as? String == "committed"
        }
        let outcome: String
        if let snapshot, committed || Self.coreTookScene(snapshot, pending.attempt) {
            outcome = Self.abandonedTakeHappened
            _ = await finishGuardedTake(pending, refusal: nil)
        } else {
            outcome = snapshot == nil ? Self.abandonedCoreSilent : Self.abandonedNothingChanged
            _ = await finishGuardedTake(pending, refusal: outcome)
        }
        ShellLog.write("take: abandoned op=\(pending.request.operationId) outcome=\(snapshot == nil ? "core-silent" : outcome == Self.abandonedTakeHappened ? "adopted" : "rolled-back")")
        endTakeOperation()
        if outcome != Self.abandonedTakeHappened {
            // The core may hold the unconfirmed Take for up to 5 s of warm-up and swallows scene loads until it
            // expires (GuardedLayoutTake.cpp): re-assert the restored scenes once after that. Bounded, one shot.
            Task { @MainActor [weak self] in
                await self?.timerSleep(nanoseconds: Self.abandonReassertDelayNs)
                guard let self, self.pendingGuardedTake == nil, !self.takeInFlight else { return }
                self.syncScenes()
            }
        }
        return say(outcome)
    }
    static let abandonReassertDelayNs: UInt64 = 5_500_000_000

    /// A new core generation: a pending guarded Take (not mid-resolution) ends as "Core restarted".
    func resolvePendingGuardedTakeAfterRestart() {
        guard let pending = pendingGuardedTake, !takeInFlight else { return }
        Task { @MainActor in
            guard self.pendingGuardedTake != nil, !self.takeInFlight else { return }
            _ = await self.finishGuardedTake(pending, refusal: "Core restarted. Cue the Shot Layout again.")
        }
    }

    /// FinishGuardedTakeAsync. A Take that did not commit is rolled back, always (`restore: false` only when the
    /// core itself is on the attempted scene). The one scene sync held while the Take was busy runs when the Take
    /// ends (`takeEnded`: at once here, or when the caller clears `takeInFlight`).
    func finishGuardedTake(_ pending: PendingGuardedTake, refusal: String?, restore: Bool = true) async -> TakeResult {
        if refusal != nil && restore { rollBackTake(pending.attempt) }
        pendingGuardedTake = nil
        await graphics.finishGuardedTake(operationId: pending.request.operationId, committed: refusal == nil)
        takeEnded()
        guard let refusal else {
            takeStatus = TakeStatusText.programUpdated
            return .success
        }
        takeStatus = refusal
        return .failed(refusal)
    }
}
