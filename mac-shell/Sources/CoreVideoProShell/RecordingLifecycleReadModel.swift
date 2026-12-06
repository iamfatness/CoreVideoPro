import Foundation

enum RecordingLifecycleReadModel {
    static func status(_ recording: [String: Any]) -> String {
        guard recording.keys.contains("lifecycle") else {
            return recording["status"] as? String ?? "idle"
        }
        guard let lifecycle = recording["lifecycle"] as? [String: Any],
              validateOutputLifecycle(lifecycle),
              let state = lifecycle["state"] as? String else { return "unknown" }
        if state == "live" || state == "producing" {
            let health = lifecycle["health"] as? String
            if health == "healthy" { return "recording" }
            if health == "degraded" { return state == "producing" ? "warning" : "recording" }
            return health == "failed" ? "failed" : "unknown"
        }
        if state == "completed", lifecycle["finalized"] as? Bool != true { return "unknown" }
        return state
    }

    static func finishedForQuit(_ recording: [String: Any]?) -> Bool {
        guard let recording, QuitGuardPolicy.recordingTerminal(status(recording)) else { return false }
        // The Stop may have reached B just as it activated. A terminal cached
        // writer A cannot prove that B closed. Older cores omit the association.
        guard let owner = recording["lifecycleCommandSessionId"] as? String, !owner.isEmpty else { return true }
        return owner == recording["sessionId"] as? String
    }

    static func sessionId(_ recording: [String: Any]) -> String? {
        let id = (recording["lifecycle"] as? [String: Any])?["sessionId"] as? String
            ?? recording["sessionId"] as? String
        return (id?.isEmpty ?? true) ? nil : id
    }
}
