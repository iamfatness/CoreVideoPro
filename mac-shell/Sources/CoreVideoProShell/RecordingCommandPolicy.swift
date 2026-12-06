import Foundation

// Main-actor owned command intent. Observed media status remains independent.
struct RecordingCommandPolicy {
    struct Operation {
        let token: UInt64
        let stop: Bool
        fileprivate let previousStartId: String?
    }

    enum Completion { case accepted, refused, unconfirmed }

    private(set) var desired = false
    private var status = "idle"
    private var generation: UInt64 = 0
    private var pending: UInt64?
    // The operator can want Stop while an unconfirmed command still leaves a Start in the core.
    private var unsettledStartId: String?
    var needsExplicitStopOnQuit: Bool { unsettledStartId != nil }
    private var lastSessionId: String?
    private var supersededSessionId: String?

    private var observedLive: Bool { status == "recording" || status == "warning" }

    mutating func observe(_ status: String, sessionId: String? = nil, commandSessionId: String? = nil,
                          writerCommandSessionId: String? = nil) {
        self.status = status
        let closing = status == "stopping" || status == "finalizing"
        let progress = ["requested", "preparing", "producing", "starting"].contains(status) || observedLive
        let terminal = status == "failed" || status == "interrupted" || status == "completed"
        if let unsettledStartId {
            // A cached writer may still belong to A even after the top-level command
            // names B. New cores attach the owning Start to the writer observation.
            let owner = writerCommandSessionId.flatMap { $0.isEmpty ? nil : $0 }
            let previousCommand = commandSessionId.map { !$0.isEmpty && $0 != unsettledStartId } ?? false
            let retained = sessionId != nil && (sessionId == supersededSessionId || (previousCommand && (progress || closing)))
            if owner.map({ $0 != unsettledStartId }) ?? retained {
                if let sessionId {
                    supersededSessionId = sessionId
                    lastSessionId = sessionId
                }
                return
            }
            let current = owner == unsettledStartId || (owner == nil && sessionId == unsettledStartId)
            if (status == "idle" || status == "completed") && !current { return }
            // A live or temporarily interrupted writer still needs the Stop if
            // the operator wanted it off and its cancellation was unconfirmed.
            if current && (closing || status == "completed" || status == "failed") {
                self.unsettledStartId = nil
                desired = false
            } else if desired && (progress || closing || terminal || status == "idle") {
                self.unsettledStartId = nil
            }
        }
        if let sessionId {
            lastSessionId = sessionId
            if sessionId != supersededSessionId { supersededSessionId = nil }
        }
        guard pending == nil else { return }
        reconcile(fallback: desired)
    }

    mutating func begin(startSessionId: String = UUID().uuidString) -> Operation {
        generation &+= 1
        let operation = Operation(token: generation, stop: observedLive || desired,
                                  previousStartId: unsettledStartId)
        pending = generation
        desired = !operation.stop
        if desired {
            unsettledStartId = startSessionId
            supersededSessionId = lastSessionId
        }
        return operation
    }

    /// A stop that must go out whatever the observed status says (quit): it uses
    /// the same intent bookkeeping as `begin()` but can never become a start.
    mutating func beginStop() -> Operation {
        generation &+= 1
        let operation = Operation(token: generation, stop: true, previousStartId: unsettledStartId)
        pending = generation
        desired = false
        return operation
    }

    // Returns false for a completion superseded by a later command or exit.
    @discardableResult
    mutating func finish(_ operation: Operation, _ completion: Completion) -> Bool {
        guard pending == operation.token else { return false }
        pending = nil
        if completion == .accepted {
            if operation.stop { unsettledStartId = nil }
        } else {
            let observedStart = unsettledStartId == nil && observedLive
            if !operation.stop && completion == .refused && unsettledStartId != nil {
                // A rejected replacement cannot dispose of an earlier unresolved Start.
                unsettledStartId = operation.previousStartId
            }
            reconcile(fallback: !operation.stop && observedStart)
        }
        return true
    }

    mutating func interrupted() {
        generation &+= 1
        pending = nil
        status = "interrupted"
        desired = false
        unsettledStartId = nil
    }

    private mutating func reconcile(fallback: Bool) {
        // Live polls cannot re-arm a stopped intent. begin() independently uses
        // observedLive to offer Stop retries while media is still being written.
        switch status {
        case "idle", "completed", "failed", "interrupted", "stopping", "finalizing": desired = false
        default: desired = fallback
        }
    }
}

// ── ISO capture preflight (E11/E16) ──────────────────────────────────────

enum IsoCapturePreflight {
    /// Warn iff `zoomIsoCount > 0` AND (`captureIntended == false` OR `rawMediaActive == false`).
    /// `rawMediaActive == nil` with intent ON is unobserved → no warning (E11's round-2 ruling).
    /// Intent OFF is itself a fact — the shell owns the toggle — so it warns regardless of observation.
    /// The intent-ON/observed-OFF branch gets its OWN tail: Capture is actually on, so telling the
    /// operator to "turn Capture on" would be asking them to flip a switch that already reads on —
    /// the real instruction there is to re-arm it.
    static func warning(zoomIsoCount: Int, captureIntended: Bool, rawMediaActive: Bool?) -> String? {
        guard zoomIsoCount > 0 else { return nil }
        let plural = zoomIsoCount == 1 ? "source" : "sources"
        let lead = "\(zoomIsoCount) Zoom ISO \(plural) armed with Capture off"
        // Intent OFF: warn regardless of observation (shell owns the toggle)
        if !captureIntended {
            return "\(lead) — their ISO files will not start until frames flow. Turn Capture on, then record."
        }
        // Intent ON: only warn if observed OFF (not if nil = unobserved). Capture
        // IS on here, so the fix is re-arming it, not turning it on.
        if rawMediaActive == false {
            return "\(zoomIsoCount) Zoom ISO \(plural) armed, but Capture is on and the engine reports raw " +
                "media inactive — re-arm Capture, then record."
        }
        return nil
    }
}
