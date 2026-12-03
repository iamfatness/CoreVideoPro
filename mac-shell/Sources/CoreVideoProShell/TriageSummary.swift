// C19 Lane E (OPS-46): the triage summary at the top of Diagnose and the support bundle.
//
// A port of SupportBundleBuilder.BuildTriageLines (native-shell/CoreVideoPro.MediaCore/Services/
// SupportBundleBuilder.cs), held to contracts/triage.fixtures.json. TEXT ONLY: every line is a
// count, an id the core published, or a fixed sentence. No guest name, meeting id or join
// payload is ever read, so the summary adds nothing personal to a bundle.
//
// Raw snapshot paths (core wire: native/src/core/CoreStateCapture.cpp):
//   Program scene        sceneId
//   render plan          programFrame.renderPlanId, then compositor.renderPlanId, then
//                        renderPlan.renderPlanId ("idle" or empty = none)
//   Video source         sourceSnapshot.{kind,adapterId,subscribedSourceCount,liveFrameCount,staleFrameCount}
//   Output warnings      warnings (count), else programFrame.warnings (count)
//   Audio capture        captureAudioSources.{sourceCount,streamingCount,captureFramesReceived,
//                        routedMasterFrames,routedStreamFrames,routedMonitorFrames,
//                        fallbackMonitorFrames,monitorFramesPlayed}; audioMixSession.{monitorEnabled,monitorFramesPlayed}
// `sourceSnapshot` and a top-level `warnings` are merged by the Windows shell and are NOT on the
// core's wire today, so on the Mac those values read "unknown" (as Windows does for a missing
// value) until the core publishes them. The Windows lines for monitor isolation, monitor inputs,
// the program monitor reader and SHM capture preparation are omitted, never faked; so are the
// Windows audio diagnostics/validation lines, recording, ISO and output-sender lines.

import Foundation

struct TriageShellFacts: Equatable {
    var runtimeLabel: String
    var runtimeStatus: String
    var coreRestarts: Int
    var pendingCrashReports: Int
    var system: SystemSample?
}

enum TriageSummary {
    private static let unknown = "unknown"

    private static func renderPlanId(_ snap: Snap) -> String? {
        for path in ["programFrame.renderPlanId", "compositor.renderPlanId"] {
            if let id = snap.string(path) { return id }
        }
        let declared = snap.string("renderPlan.renderPlanId")
        return declared == nil || declared == "idle" ? nil : declared
    }

    private static func count(_ snap: Snap, _ path: String) -> String {
        snap.int(path).map(String.init) ?? unknown
    }

    private static func warningCount(_ snap: Snap) -> String {
        for path in ["warnings", "programFrame.warnings"] where snap.has(path) {
            return String(snap.strings(path).count)
        }
        return unknown
    }

    static func commonLines(snapshot: Snap, shell: TriageShellFacts) -> [String] {
        var lines = ["Runtime: \(shell.runtimeLabel) (\(shell.runtimeStatus))"]
        if shell.coreRestarts > 0 { lines.append("Media core restarts: \(shell.coreRestarts)") }
        guard !snapshot.isEmpty else { return lines }
        lines.append("Program scene: \(snapshot.string("sceneId") ?? "none"); render plan: \(renderPlanId(snapshot) ?? "none")")
        var backing = unknown
        if let kind = snapshot.string("sourceSnapshot.kind"), let adapter = snapshot.string("sourceSnapshot.adapterId") {
            backing = kind == "zoom-sdk" && !adapter.hasPrefix("renderer-") ? "native-frame" : "fallback-simulated"
        }
        lines.append("Video source: \(backing); subscribed \(count(snapshot, "sourceSnapshot.subscribedSourceCount"));"
                     + " live frames \(count(snapshot, "sourceSnapshot.liveFrameCount"));"
                     + " stale \(count(snapshot, "sourceSnapshot.staleFrameCount"))")
        lines.append("Output warnings: \(warningCount(snapshot))")

        if let sources = snapshot.int("captureAudioSources.sourceCount"), sources > 0 {
            let streaming = snapshot.int("captureAudioSources.streamingCount") ?? 0
            let pcm = snapshot.number("captureAudioSources.captureFramesReceived") ?? 0
            let master = snapshot.number("captureAudioSources.routedMasterFrames") ?? 0
            let stream = snapshot.number("captureAudioSources.routedStreamFrames") ?? 0
            let monitor = snapshot.number("captureAudioSources.routedMonitorFrames") ?? 0
            let fallback = snapshot.number("captureAudioSources.fallbackMonitorFrames") ?? 0
            let played = snapshot.number("captureAudioSources.monitorFramesPlayed") ?? 0
            func n(_ v: Double) -> String { String(Int(v)) }
            lines.append("Audio capture: \(streaming)/\(sources) streaming; PCM \(n(pcm)); master \(n(master));"
                         + " stream \(n(stream)); MON \(n(monitor)); monitor played \(n(played))")
            if pcm > 0 && master <= 0 {
                lines.append("Audio capture fault: source PCM is present but not reaching the master bus.")
            }
            if pcm > 0 && stream <= 0 {
                lines.append("Audio stream fault: source PCM is present but not reaching the stream bus.")
            }
            if master > 0 && monitor <= 0 && fallback <= 0 {
                lines.append("Audio monitor fault: program/master PCM is present but the MON bus has no routed PCM.")
            }
            if snapshot.bool("audioMixSession.monitorEnabled") == true && monitor > 0
                && (snapshot.number("audioMixSession.monitorFramesPlayed") ?? 0) <= 0 {
                lines.append("Audio monitor fault: MON bus has PCM but the monitor output reported no playback frames.")
            }
        }
        return lines
    }

    static func macLines(shell: TriageShellFacts) -> [String] {
        var lines: [String] = []
        if shell.pendingCrashReports > 0 { lines.append("Crash reports waiting: \(shell.pendingCrashReports)") }
        if let system = shell.system {
            lines.append("System: \(SystemReadout.line1(system)); \(SystemReadout.line2(system))")
        }
        return lines
    }

    static func lines(snapshot: Snap, shell: TriageShellFacts) -> [String] {
        commonLines(snapshot: snapshot, shell: shell) + macLines(shell: shell)
    }
}
