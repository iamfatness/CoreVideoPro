// C19 Lane E (OPS-46): the triage summary at the top of Diagnose and the support bundle.
//
// A port of SupportBundleBuilder.BuildTriageLines (native-shell/CoreVideoPro.MediaCore/Services/
// SupportBundleBuilder.cs), held to contracts/triage.fixtures.json. TEXT ONLY: every line is a
// count, an id the core published, or a fixed sentence. No guest name, meeting id or join
// payload is ever read, so the summary adds nothing personal to a bundle.
//
// Every input is a key the Mac core really publishes (native/src/core/CoreStateCapture.cpp, the
// emitter the Mac wire comes from; sender rows are the captured rows of
// ShellTestsC15StatusFixtures.swift): sceneId, programFrame.{renderPlanId,warnings},
// compositor.renderPlanId, captureAudioSources.*, audioMixSession.*, outputSenderSession.*,
// recording.{active,status,lifecycle,proof,streams[]}.
//
// NOT produced on the Mac, because the Windows shell merges the input and the core does not publish it:
//   Video source:      sourceSnapshot.*           (ZoomMediaSpineSnapshotMerger.cs; it would always read unknown)
//   Output warnings:   top-level warnings         (the Mac says "Program frame warnings: n" instead, labelled
//                      as what it is: programFrame.warnings; a different, narrower thing)
//   Monitor isolation, Monitor inputs, Program monitor reader, SHM capture preparation: Windows-only.
// Differences from Windows by design: the Mac never prints a guest display name (recording queue lines
// use the stream kind; ISO lines use the ISO number and the canonical source id or participant id) and
// never a file path (ISO files are named ISO-NN-<guest name> under the operator's home folder), so the
// per-file ISO line is Mac-only and not in the shared vectors; free text (destination, errors, writer
// warnings) goes through `scrub`: Redactor.scrub, then any path becomes <path>. The local support bundle's
// OTHER files keep recording paths (an existing decision); only this summary does not.

import Foundation

struct TriageShellFacts: Equatable {
    var runtimeLabel: String
    var runtimeStatus: String
    var coreRestarts: Int
    var pendingCrashReports: Int
    var system: SystemSample?
    /// The latest core process exit this session ("Latest crash:"), if any.
    var latestCrashExit: Int? = nil
    var latestCrashAt: String? = nil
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

    /// C# bool formatting, as the Windows lines print it.
    private static func cs(_ b: Bool) -> String { b ? "True" : "False" }
    private static func n(_ v: Double) -> String { String(Int(v)) }
    /// Free text: secrets out (Redactor.scrub), then every path and file name out (scrubPaths).
    static func scrub(_ text: String) -> String { scrubPaths(Redactor.scrub(text)) }

    /// Media and support-file extensions: a token ending in one is a file name.
    private static let fileExtension = #"\.(?i:mp4|m4v|mov|m4a|mkv|avi|mxf|mts|wav|aiff?|caf|aac|mp3|flac|json|ndjson|log|txt|csv|png|jpe?g|heic|tiff?|cube|zip|ips|crash|plist|cvshow)(?![\p{L}\p{N}_])"#
    /// Where a path or name with no extension ends: `: ` (the cause follows), `;`, a quote, a newline, the end.
    private static let clauseEnd = #"(?=: |;|\n|["“”]|$)"#
    /// A path may contain spaces (guest names do), so it runs to the end of its clause or its last extension.
    private static let clauseBody = #"[^;\n"“”]"#
    /// Absolute (`/…`, not the `//` or `host/` of a URL), home-relative (`~/`), dot-relative (`./`, `../`), file URL.
    private static let anchoredStart = #"(?:(?i:file)://|(?<![\p{L}\p{N}_:/.~\-])(?:~|\.{1,2})?/(?=\S))"#
    /// A relative path: a token at a word start, a separator, more path. Only taken when it ends in a file
    /// extension, starts at a home folder, or has two separators (`audio/video` is not a path).
    private static let relativeStart = #"(?<![^\s(\[=,])[^\s/:;"“”'‘’<>]+/(?=\S)"#
    private static let relativeStrict = #"(?<![^\s(\[=,])(?:(?:Movies|Desktop|Documents|Downloads|Music|Pictures|Library|Volumes|Users|Public)/|[^\s/:;"“”'‘’<>]+/[^\s/;]+/)"#

    /// Where a whitespace-separated token starts (a path may be glued to a word: `error:/Users/…`).
    private static let tokenStart = #"(?<![^\s(\[=,"\u201C'\u2018])"#
    /// A token that IS a path wherever the path starts in it: it contains a home folder (`/Users/`, `~/`),
    /// a Windows drive or UNC path, or a non-streaming URL scheme followed by a path (smb://, afp://, file:…).
    /// Streaming destinations (rtmp, srt, http…) are left to Redactor: they name a server, not a person.
    private static let strongStart = tokenStart + #"(?:(?!(?i:rtmps?|srt|rtsp|udp|tcp|https?|wss?)://)[A-Za-z][A-Za-z0-9+.\-]*:/{1,3}(?=\S)|[^\s"\u201C\u201D'\u2018\u2019<>;]*?(?:/Users/|~/|(?<![A-Za-z0-9])[A-Za-z]:[\\/](?!/)|\\\\(?=[^\s\\])))"#

    private static func regex(_ pattern: String) -> NSRegularExpression? { try? NSRegularExpression(pattern: pattern) }

    private static func replace(_ text: String, _ pattern: String, with template: String) -> String {
        guard let re = regex(pattern) else { return text }
        return re.stringByReplacingMatches(in: text, range: NSRange(text.startIndex..., in: text), withTemplate: template)
    }

    /// Whether a quoted token names a file or path: a separator, a file extension, an ISO file
    /// (ISO-NN-<guest name>), or the word before it says so (Apple: The file “…”, the folder “…”).
    private static func quotedIsFile(_ inner: String, after prefix: Substring) -> Bool {
        if inner.contains("/") || inner.hasPrefix("~") { return true }
        if let ext = regex(fileExtension + #"\s*$"#), ext.firstMatch(in: inner, range: NSRange(inner.startIndex..., in: inner)) != nil { return true }
        if inner.range(of: #"^ISO-\d+"#, options: .regularExpression) != nil { return true }
        return prefix.range(of: #"(?i)\b(file|folder|directory|document|item|volume|disk|path)\s*$"#, options: .regularExpression) != nil
    }

    /// Paths and file names out of free text, as a pure function (the triage table test drives it).
    /// Every absolute, home-relative, relative or file-URL path becomes `<path>`; every quoted token (straight
    /// or curly quotes) that names a file becomes `<file>` (or `<path>` with a separator), quotes kept; an ISO
    /// file name or a bare token ending in a file extension becomes `<file>`. A path ends at its LAST file
    /// extension in the clause, else at `: `, `;`, a quote or the end, so the cause after
    /// "…/x.mp4: No space left on device" is kept and no fragment of a name with spaces is left behind.
    static func scrubPaths(_ input: String) -> String {
        var text = input
        // 1. Quoted tokens (a path inside quotes is bounded by them).
        for (open, close) in [("\u{201C}", "\u{201D}"), ("\"", "\""), ("\u{2018}", "\u{2019}"), ("'", "'")] {
            let o = NSRegularExpression.escapedPattern(for: open), c = NSRegularExpression.escapedPattern(for: close)
            let single = open == "'" || open == "\u{2018}"
            let pattern = (single ? #"(?<![\p{L}\p{N}_])"# : "") + o + "([^" + c + #"\n]+)"# + c + (single ? #"(?![\p{L}\p{N}_])"# : "")
            guard let re = regex(pattern) else { continue }
            var out = "", last = text.startIndex
            for m in re.matches(in: text, range: NSRange(text.startIndex..., in: text)) {
                guard let whole = Range(m.range, in: text), let innerRange = Range(m.range(at: 1), in: text) else { continue }
                let inner = String(text[innerRange])
                out += text[last..<whole.lowerBound]
                if quotedIsFile(inner, after: text[text.startIndex..<whole.lowerBound]) {
                    out += open + ((inner.contains("/") || inner.hasPrefix("~")) && !inner.hasPrefix("ISO-") ? "<path>" : "<file>") + close
                } else {
                    out += text[whole]
                }
                last = whole.upperBound
            }
            text = out + text[last...]
        }
        // 2. Whole tokens that are paths wherever the path starts (home folder, drive, UNC, path URL).
        text = replace(text, strongStart + clauseBody + "*" + fileExtension, with: "<path>")
        text = replace(text, strongStart + clauseBody + "*?" + clauseEnd, with: "<path>")
        // 3. Paths: to the last file extension in the clause, else to the end of the clause.
        text = replace(text, "(?:" + anchoredStart + "|" + relativeStart + ")" + clauseBody + "*" + fileExtension, with: "<path>")
        text = replace(text, "(?:" + anchoredStart + "|" + relativeStrict + ")" + clauseBody + "*?" + clauseEnd, with: "<path>")
        // 4. ISO file names (ISO-NN-<guest name>), with or without an extension.
        text = replace(text, #"\bISO-\d+-"# + clauseBody + "*" + fileExtension, with: "<file>")
        text = replace(text, #"\bISO-\d+-"# + clauseBody + "*?" + clauseEnd, with: "<file>")
        // 5. Any other token ending in a file extension.
        text = replace(text, #"(?<![\p{L}\p{N}_<])[^\s"“”'‘’<>/:;,()]+"# + fileExtension, with: "<file>")
        return text
    }

    private static func lifecycleSuffix(_ lifecycle: Snap) -> String {
        guard let error = lifecycle.string("error"), !error.trimmingCharacters(in: .whitespaces).isEmpty else { return "" }
        return ": \(scrub(error))"
    }

    static func commonLines(snapshot: Snap, shell: TriageShellFacts) -> [String] {
        var lines = ["Runtime: \(shell.runtimeLabel) (\(shell.runtimeStatus))"]
        if shell.coreRestarts > 0 { lines.append("Media core restarts: \(shell.coreRestarts)") }
        if snapshot.isEmpty {
            lines.append("Media core snapshot: unavailable (engine off).")
        } else {
            lines.append("Program scene: \(snapshot.string("sceneId") ?? "none"); render plan: \(renderPlanId(snapshot) ?? "none")")
            if snapshot.has("audioMixSession") { lines += audioLines(snapshot) }
            lines += outputLines(snapshot)
        }
        if let at = shell.latestCrashAt {
            lines.append("Latest crash: exit \(shell.latestCrashExit.map(String.init) ?? "unknown") at \(at)")
        }
        return lines
    }

    private static func audioLines(_ snap: Snap) -> [String] {
        var lines: [String] = []
        let a = AudioChainInputs(snap)
        let warnings = snap.strings("audioMixSession.warnings")
        let participants = snap.objects("audioMixSession.participants").map { Snap($0) }
        let limiter = snap.bool("audioMixSession.limiterActive") ?? false
        let status = snap.string("audioMixSession.status") ?? "idle"
        let list = AudioChain.checklist(a)
        let full = AudioChain.fullChain(list)
        let includeValidation = !full.trimmingCharacters(in: .whitespaces).isEmpty && !full.lowercased().hasPrefix("full audio chain validated")
        if status == "warning" || !warnings.isEmpty || limiter || includeValidation {
            let categories = AudioChain.categories(
                warnings: warnings,
                participants: participants.map { ($0.bool("noiseSuppression") ?? false, $0.number("inputLevel") ?? 0) },
                limiterActive: limiter)
            lines.append("Audio diagnostics: \(status); categories: \(categories.isEmpty ? "none" : categories.joined(separator: ", ")); warnings: \(warnings.count)")
            let acceptance = AudioChain.acceptance(list)
            if !acceptance.trimmingCharacters(in: .whitespaces).isEmpty { lines.append(acceptance) }
            if !list.isEmpty { lines.append("Audio validation checklist: \(list.joined(separator: " | "))") }
            let first = AudioChain.firstBlockingStage(list)
            if !first.trimmingCharacters(in: .whitespaces).isEmpty { lines.append(first) }
            lines.append(full)
        }
        if a.sourceCount > 0 {
            lines.append("Audio capture: \(a.streamingCount)/\(a.sourceCount) streaming; PCM \(n(a.captureFramesReceived)); master \(n(a.routedMasterFrames));"
                         + " stream \(n(a.routedStreamFrames)); MON \(n(a.routedMonitorFrames));"
                         + " monitor played \(n(snap.number("captureAudioSources.monitorFramesPlayed") ?? 0))")
            if a.captureFramesReceived > 0 && a.routedMasterFrames <= 0 {
                lines.append("Audio capture fault: source PCM is present but not reaching the master bus.")
            }
            if a.captureFramesReceived > 0 && a.routedStreamFrames <= 0 {
                lines.append("Audio stream fault: source PCM is present but not reaching the stream bus.")
            }
            let fallback = snap.number("captureAudioSources.fallbackMonitorFrames") ?? 0
            if a.routedMasterFrames > 0 && a.routedMonitorFrames <= 0 && fallback <= 0 {
                lines.append("Audio monitor fault: program/master PCM is present but the MON bus has no routed PCM.")
            }
            if a.monitorEnabled && a.routedMonitorFrames > 0 && a.monitorFramesPlayed <= 0 {
                lines.append("Audio monitor fault: MON bus has PCM but the monitor output reported no playback frames.")
            }
        }
        return lines
    }

    private static func outputLines(_ snap: Snap) -> [String] {
        var lines: [String] = []
        let senders = snap.objects("outputSenderSession.senders").map { Snap($0) }
        let master = snap.number("captureAudioSources.routedMasterFrames") ?? 0
        for sender in senders {
            guard let lifecycle = sender.object("lifecycle").map({ Snap($0) }) else { continue }
            let destination = scrub(sender.string("destination") ?? "")
            let state = lifecycle.string("state") ?? "", frames = n(sender.number("framesSent") ?? 0)
            if state == "failed" || state == "interrupted" {
                lines.append("Output destination fault: \(destination) lifecycle \(state) (health \(lifecycle.string("health") ?? ""),"
                             + " finalized \(cs(lifecycle.bool("finalized") ?? false)), frames \(frames))\(lifecycleSuffix(lifecycle))")
            } else if state == "completed" && lifecycle.bool("finalized") != true {
                lines.append("Output destination ended without sending media: \(destination) (frames \(frames)).")
            }
        }
        let recording = snap.object("recording").map { Snap($0) }
        if let recording, let lifecycle = recording.object("lifecycle").map({ Snap($0) }) {
            let state = lifecycle.string("state") ?? ""
            lines.append("Recording lifecycle: \(state) (health \(lifecycle.string("health") ?? ""),"
                         + " finalized \(cs(lifecycle.bool("finalized") ?? false)), session \(lifecycle.string("sessionId") ?? ""))\(lifecycleSuffix(lifecycle))")
            if state == "stopping" || state == "finalizing" {
                lines.append("Recording fault: the bundle was exported while the writer was still finalizing — the file on disk is not yet complete.")
            } else if state == "interrupted" {
                lines.append("Recording fault: the writer stopped making progress without being asked to stop.")
            }
        }
        if (snap.int("outputSenderSession.activeSenderCount") ?? 0) > 0 {
            lines.append("Output senders: \(snap.string("outputSenderSession.status") ?? ""); active \(snap.int("outputSenderSession.activeSenderCount") ?? 0)")
            if master > 0 {
                for sender in senders {
                    let state = sender.object("lifecycle").flatMap { Snap($0).string("state") } ?? sender.string("status") ?? ""
                    if (state == "producing" || state == "live") && (sender.number("audioFramesSent") ?? 0) <= 0 {
                        lines.append("Output audio fault: \(scrub(sender.string("destination") ?? "")) is live but has accepted no program-audio frames.")
                    }
                }
            }
        }
        if let recording, let status = recording.string("status"), status == "recording" || status == "warning" {
            let streams = recording.objects("streams").map { Snap($0) }
            for stream in streams {
                guard let q = stream.object("writeQueue").map({ Snap($0) }) else { continue }
                let queued = q.number("queued") ?? 0, depth = q.number("depth") ?? 0
                lines.append("Recording queue \(stream.string("kind") ?? ""): \(n(queued))/\(n(depth)) frames; high-water \(n(q.number("highWater") ?? 0));"
                             + " full=\(queued >= depth ? "yes" : "no"); drops=\(n(q.number("dropped") ?? 0)) video/\(n(q.number("droppedAudio") ?? 0)) audio;"
                             + " startup drops=\(n(q.number("startupDropped") ?? 0)); oldest=\(n(q.number("oldestQueuedAgeMs") ?? 0))ms;"
                             + " high-water bytes=\(n(q.number("highWaterBytes") ?? 0))")
            }
            let iso = streams.filter { $0.string("kind") != "program" }
            if !iso.isEmpty {
                let withAudio = iso.filter { $0.bool("hasAudio") ?? false }.count
                let withWarning = iso.filter { !($0.string("warning") ?? "").trimmingCharacters(in: .whitespaces).isEmpty }.count
                lines.append("ISO recordings: \(iso.count) stream(s); \(withAudio) with audio; \(withWarning) with warnings")
            }
            let proof = recording.object("proof").map { Snap($0) }
            if let proof {
                lines.append("Recording audio proof: packets \(n(proof.number("audioPacketsObserved") ?? 0)); samples \(n(proof.number("audioSampleCount") ?? 0));"
                             + " \(proof.int("audioChannels") ?? 0) ch @ \(proof.int("audioSampleRate") ?? 0) Hz")
            }
            if master > 0 && proof == nil {
                lines.append("Recording audio fault: active recording has no audio proof telemetry from the native writer.")
            } else if master > 0 && (proof?.number("audioSampleCount") ?? 0) <= 0 && (proof?.number("audioPacketsObserved") ?? 0) <= 0 {
                lines.append("Recording audio fault: program/master PCM is present but the active recording has no audio samples.")
            }
        }
        return lines
    }

    /// One line per ISO file: its number, source id (an id, never a name), state and counts. Windows prints
    /// the file path here; the Mac core names ISO files ISO-NN-<guest name> and the path carries the
    /// operator's home folder, so the Mac prints neither the file name nor any folder.
    private static func isoStreamLines(_ snap: Snap) -> [String] {
        guard let recording = snap.object("recording").map({ Snap($0) }),
              let status = recording.string("status"), status == "recording" || status == "warning" else { return [] }
        return recording.objects("streams").map { Snap($0) }.filter { $0.string("kind") != "program" }.map { stream in
            let id = stream.string("sourceId") ?? stream.string("participantId") ?? "?"
            let number = stream.int("isoIndex").map { String(format: "%02d", $0) } ?? "?"
            let warning = (stream.string("warning")).map { $0.trimmingCharacters(in: .whitespaces).isEmpty ? "" : "; WARNING: \(scrub($0))" } ?? ""
            let audio = (stream.bool("hasAudio") ?? false) ? "\(n(stream.number("audioSamples") ?? 0)) audio samples" : "video-only"
            return "ISO \(number) \(id): \(stream.string("status") ?? ""); \(n(stream.number("framesWritten") ?? 0)) frames; \(audio)\(warning)"
        }
    }

    static func macLines(snapshot: Snap = Snap([:]), shell: TriageShellFacts) -> [String] {
        var lines: [String] = []
        // Labelled as what it is: the program frame's own warnings, not the Windows "Output warnings".
        lines += isoStreamLines(snapshot)
        if snapshot.has("programFrame.warnings") { lines.append("Program frame warnings: \(snapshot.strings("programFrame.warnings").count)") }
        if shell.pendingCrashReports > 0 { lines.append("Crash reports waiting: \(shell.pendingCrashReports)") }
        if let system = shell.system {
            lines.append("System: \(SystemReadout.line1(system)); \(SystemReadout.line2(system))")
        }
        return lines
    }

    static func lines(snapshot: Snap, shell: TriageShellFacts) -> [String] {
        commonLines(snapshot: snapshot, shell: shell) + macLines(snapshot: snapshot, shell: shell)
    }
}
