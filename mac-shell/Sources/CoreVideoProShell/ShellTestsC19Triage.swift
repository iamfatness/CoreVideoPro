// C19 Lane E (OPS-46): the triage summary. A port of the Windows BuildTriageLines, held to
// contracts/triage.fixtures.json, which TriageFixtureExportTests.cs writes from the real
// SupportBundleBuilder. The raw snapshot paths read are listed in TriageSummary.swift.

import Foundation

extension ShellTests {
    static var c19TriageCases: [(String, () -> Void)] {
        [
            ("c19-triage/shared-vectors", testTriageSharedVectors),
            ("c19-triage/vectors-use-only-mac-core-keys", testTriageVectorsUseOnlyMacCoreKeys),
            ("c19-triage/windows-only-lines-are-absent", testTriageWindowsOnlyLinesAreAbsent),
            ("c19-triage/mac-lines", testTriageMacLines),
            ("c19-triage/no-line-without-a-mac-input", testTriageNoLineWithoutAMacInput),
            ("c19-triage/adds-no-names-or-secrets", testTriageAddsNoNamesOrSecrets),
            ("c19-triage/redacts-free-text", testTriageRedactsFreeText),
            ("c19-triage/scrub-paths-table", testTriageScrubPathsTable),
            ("c19-triage/no-names-or-paths-in-any-vector", testTriageNoNamesOrPathsInAnyVector),
            ("c19-triage/iso-warning-from-the-mac-emitter", testTriageIsoWarningFromTheMacEmitter),
            ("c19-triage/mac-encoder-warnings-never-carry-a-name", testTriageMacEncoderWarningsNeverCarryAName),
            ("c19-triage/bundle-carries-summary", testTriageBundleCarriesSummary),
        ]
    }

    private static let triageStreamKey = "live_c19triage_9f3a2b77c1"

    private static func triageFacts(label: String = "Native media core", status: String = "running", restarts: Int = 0,
                                    crashes: Int = 0, system: SystemSample? = nil) -> TriageShellFacts {
        TriageShellFacts(runtimeLabel: label, runtimeStatus: status, coreRestarts: restarts,
                         pendingCrashReports: crashes, system: system)
    }

    private static func triageSnap(_ json: String?) -> Snap {
        guard let json, let object = (try? JSONSerialization.jsonObject(with: Data(json.utf8))) as? JSONObject else { return Snap([:]) }
        return Snap(object)
    }

    private static func triageVectors() -> [[String: Any]]? {
        repoJSON("contracts/triage.fixtures.json")?["vectors"] as? [[String: Any]]
    }

    private static func testTriageSharedVectors() {
        guard let vectors = triageVectors() else {
            expect(false, "contracts/triage.fixtures.json is readable from the checkout"); return
        }
        expectEqual(vectors.map { $0["name"] as? String ?? "?" },
                    ["idle-no-snapshot", "program-live", "audio-warning-limiter", "audio-capture-fault", "sender-failed", "recording-iso-faults",
                     "recording-finalizing"],
                    "the vector set")
        for vector in vectors {
            let name = vector["name"] as? String ?? "?"
            let runtime = vector["runtime"] as? [String: Any] ?? [:]
            var facts = triageFacts(label: runtime["label"] as? String ?? "", status: runtime["status"] as? String ?? "",
                                    restarts: runtime["restartCount"] as? Int ?? 0)
            facts.latestCrashExit = runtime["latestCrashExit"] as? Int
            facts.latestCrashAt = runtime["latestCrashAt"] as? String
            let lines = TriageSummary.commonLines(snapshot: triageSnap(vector["snapshotJson"] as? String), shell: facts)
            expectEqual(lines, vector["commonLines"] as? [String] ?? [], "vector \(name)")
        }
    }

    /// Every key at EVERY depth of a vector's snapshot must be a key the Mac core's emitter publishes
    /// (native/src/core/CoreStateCapture.cpp, and contracts/Lifecycle.h for lifecycle objects), written
    /// the way the emitter writes a key: `{"key", value}` or `emplace("key", ...)`.
    private static func testTriageVectorsUseOnlyMacCoreKeys() {
        guard let vectors = triageVectors(),
              let emitter = ["native/src/core/CoreStateCapture.cpp", "native/src/contracts/Lifecycle.h"]
                .map({ repoFile($0).flatMap { String(data: $0, encoding: .utf8) } }) as? [String] else {
            expect(false, "fixtures and the core emitter are readable"); return
        }
        let source = emitter.joined(separator: "\n")
        var checked = 0
        func walk(_ value: Any, _ path: String, _ name: String) {
            if let object = value as? [String: Any] {
                for (key, child) in object {
                    checked += 1
                    expect(source.contains("{\"\(key)\",") || source.contains("emplace(\"\(key)\""),
                           "key \(path).\(key) of \(name) is emitted by the Mac core")
                    walk(child, path + "." + key, name)
                }
            } else if let array = value as? [Any] {
                for child in array { walk(child, path + "[]", name) }
            }
        }
        for vector in vectors {
            guard let json = vector["snapshotJson"] as? String,
                  let object = (try? JSONSerialization.jsonObject(with: Data(json.utf8))) as? [String: Any] else { continue }
            walk(object, "", vector["name"] as? String ?? "?")
            expect(object["sourceSnapshot"] == nil && object["warnings"] == nil, "no Windows-merged key in \(vector["name"] as? String ?? "?")")
        }
        expect(checked > 100, "keys were really checked (\(checked))")
    }

    private static func testTriageWindowsOnlyLinesAreAbsent() {
        guard let vectors = triageVectors() else { expect(false, "fixtures readable"); return }
        let sample = SystemSample(cpuPercent: 41, pressure: .ok, diskFreeBytes: 212_400_000_000, diskVolumeName: "Macintosh HD", thermal: .nominal)
        for vector in vectors {
            let lines = TriageSummary.lines(snapshot: triageSnap(vector["snapshotJson"] as? String),
                                            shell: triageFacts(crashes: 1, system: sample))
            for banned in ["Monitor isolation", "Monitor inputs", "Program monitor reader", "SHM capture preparation",
                           "Video source", "Output warnings"] {
                expect(!lines.contains { $0.hasPrefix(banned) }, "no \(banned) line in \(vector["name"] as? String ?? "?")")
            }
        }
    }

    private static func testTriageMacLines() {
        let sample = SystemSample(cpuPercent: 41, pressure: .ok, diskFreeBytes: 212_400_000_000, diskVolumeName: "Macintosh HD", thermal: .nominal)
        expect(TriageSummary.macLines(shell: triageFacts(crashes: 2)).contains("Crash reports waiting: 2"), "two crash reports")
        expect(!TriageSummary.macLines(shell: triageFacts(crashes: 0)).contains { $0.hasPrefix("Crash reports waiting") }, "none, no line")
        expect(TriageSummary.macLines(shell: triageFacts(system: sample)).contains("System: CPU 41% \u{00B7} Mem OK; Disk 212 GB free"),
               "system line")
        expect(!TriageSummary.macLines(shell: triageFacts()).contains { $0.hasPrefix("System:") }, "no sample, no system line")
        let snap = triageSnap(#"{"sceneId":"s","programFrame":{"renderPlanId":"p","warnings":["a","b"]}}"#)
        expect(TriageSummary.macLines(snapshot: snap, shell: triageFacts()).contains("Program frame warnings: 2"),
               "the program frame's warnings are counted under their own label")
        let all = TriageSummary.lines(snapshot: triageSnap(nil), shell: triageFacts(crashes: 2, system: sample))
        expectEqual(all, ["Runtime: Native media core (running)", "Media core snapshot: unavailable (engine off).",
                          "Crash reports waiting: 2", "System: CPU 41% \u{00B7} Mem OK; Disk 212 GB free"],
                    "common lines then Mac lines")
    }

    private static func testTriageNoLineWithoutAMacInput() {
        let lines = TriageSummary.commonLines(snapshot: triageSnap(#"{"sceneId":"scene-main"}"#), shell: triageFacts())
        expectEqual(lines, ["Runtime: Native media core (running)", "Program scene: scene-main; render plan: none"],
                    "no audioMixSession, sender or recording key: no audio, sender or recording line, and nothing faked")
        expect(!lines.joined().contains("unknown"), "nothing is printed as unknown")
    }

    private static func testTriageAddsNoNamesOrSecrets() {
        // A guest name, the operator's home folder name, a meeting id and join secrets sit in the snapshot;
        // ISO files are named ISO-NN-<guest name> under the operator's home folder, as the core names them.
        let json = """
        {"sceneId":"scene-main","programFrame":{"renderPlanId":"plan-1","health":"good","warnings":["Alice Q. Attendee left"]},
         "participants":[{"userId":"pid-1","displayName":"Alice Q. Attendee"}],
         "zoomJoin":{"meetingId":"88812345678","passcode":"hunter2hunter2","userZak":"zak-secret-value"},
         "audioMixSession":{"status":"ready","participants":[{"participantId":"zoom:pid-1","displayName":"Alice Q. Attendee"}],"warnings":[]},
         "outputSenderSession":{"status":"failed","activeSenderCount":0,"senders":[
           {"destination":"rtmp","status":"failed","framesSent":0,"lifecycle":{"state":"failed","health":"failed","finalized":false,"sessionId":"x",
            "error":"cannot open /Users/zanzibarquill/Movies/Client/ISO-01-Alice Q. Attendee.mp4 for writing"}}]},
         "recording":{"active":true,"status":"recording","targetFolder":"/Users/zanzibarquill/Movies/Client","programPath":"/Users/zanzibarquill/Movies/Client/Program.mp4",
          "lifecycle":{"state":"producing","health":"healthy","finalized":false,"sessionId":"rec-1"},
          "streams":[
           {"kind":"program","path":"/Users/zanzibarquill/Movies/Client/Program.mp4","status":"recording","writeQueue":{"queued":1,"depth":8}},
           {"kind":"iso","isoIndex":1,"displayName":"Alice Q. Attendee","sourceId":"zoom:pid-1","participantId":"pid-1","status":"recording","framesWritten":3,
            "hasAudio":false,"path":"/Users/zanzibarquill/Movies/Client/ISO-01-Alice Q. Attendee.mp4",
            "warning":"track lost writing /Users/zanzibarquill/Movies/Client/ISO-01-Alice Q. Attendee.mp4"}]}}
        """
        var facts = triageFacts(crashes: 1)
        facts.latestCrashAt = "2026-12-03T19:00:00Z"
        facts.latestCrashExit = 139
        let lines = TriageSummary.lines(snapshot: triageSnap(json), shell: facts).joined(separator: "\n")
        for forbidden in ["Alice", "Attendee", "Q.", "88812345678", "hunter2", "zak-secret", "zanzibarquill", "/Users/", "Movies", ".mp4"] {
            expect(!lines.contains(forbidden), "the summary never carries \(forbidden)")
        }
        expect(lines.contains("ISO 01 zoom:pid-1: recording; 3 frames; video-only; WARNING: track lost writing <path>"),
               "ISO lines use the ISO number, the source id and the state, never a file name or folder")
        expect(lines.contains("Output destination fault: rtmp lifecycle failed") && lines.contains("cannot open <path>"),
               "a path in an error becomes <path>, to the end of its clause")
        expect(lines.contains("Recording queue program:"), "queue lines use the stream kind")
        expect(lines.contains("Program frame warnings: 1"), "warnings are counted, not quoted")
    }

    private static func testTriageRedactsFreeText() {
        let json = """
        {"sceneId":"s","audioMixSession":{"status":"ready","warnings":[]},
         "outputSenderSession":{"status":"failed","activeSenderCount":0,"senders":[
           {"destination":"rtmp://a.rtmp.youtube.com/live2/\(triageStreamKey)","status":"failed","framesSent":0,
            "lifecycle":{"state":"failed","health":"failed","finalized":false,"sessionId":"x","error":"connect failed for rtmp://a.rtmp.youtube.com/live2/\(triageStreamKey)"}}]}}
        """
        let text = TriageSummary.commonLines(snapshot: triageSnap(json), shell: triageFacts()).joined(separator: "\n")
        expect(text.contains("Output destination fault:"), "the fault line is produced")
        expect(!text.contains(triageStreamKey), "a stream key in a destination or an error never reaches the summary")
    }

    /// The free-text path scrub, one row per shape a writer error really takes. Apple's own error text
    /// names the file in curly quotes; the Mac writer passes it through (AVFoundationEncoderAdapter.mm).
    private static let triageScrubTable: [(String, String)] = [
        ("The file \u{201C}ISO-01-Alice Q. Attendee.mp4\u{201D} couldn\u{2019}t be saved in the folder \u{201C}Client\u{201D}.",
         "The file \u{201C}<file>\u{201D} couldn\u{2019}t be saved in the folder \u{201C}<file>\u{201D}."),
        ("The file \u{201C}ISO-02-Bob Smith\u{2026}.mov\u{201D} couldn\u{2019}t be opened.",
         "The file \u{201C}<file>\u{201D} couldn\u{2019}t be opened."),
        ("cannot open /Users/zanzibarquill/Movies/Client/ISO-01-Alice Q. Attendee.mp4: No space left on device",
         "cannot open <path>: No space left on device"),
        ("write failed file:///Users/zanzibarquill/Movies/Show/Program.mov: Permission denied",
         "write failed <path>: Permission denied"),
        ("rename Movies/Client/ISO-02-Bob Smith.mp4 failed; retrying", "rename <path> failed; retrying"),
        ("track lost writing ~/Movies/Client/ISO-03-Jos\u{00E9} \u{00D1}\u{00FA}\u{00F1}ez.mov", "track lost writing <path>"),
        ("could not open ISO-04-Dr: Who.mp4: Operation not permitted", "could not open <file>: Operation not permitted"),
        ("/Users/zanzibarquill/Movies/ISO-05-Ana\u{A789}Lee.mp4: disk full", "<path>: disk full"),
        ("encoder 'Program.mp4' stalled", "encoder '<file>' stalled"),
        ("writer \"/Users/zanzibarquill/a b/ISO-06-Kim.mp4\" closed", "writer \"<path>\" closed"),
        ("Program.mp4 finalize failed", "<file> finalize failed"),
        ("cannot create /Users/zanzibarquill/Movies/New Show: File exists", "cannot create <path>: File exists"),
        ("ISO-07-Mary Ann: track lost", "<file>: track lost"),
        ("see ./logs/writer.log for details", "see <path> for details"),
        // A path glued to a word by a colon, anywhere in a token; non-POSIX and network paths.
        ("error:/Users/jdoe/Movies/Alice Smith", "<path>"),
        ("error:/Users/jdoe/Movies/Alice Smith.mp4: disk full", "<path>: disk full"),
        ("file:/Users/jdoe/Movies/Alice Smith.mov failed", "<path> failed"),
        ("copy volume/Users/jdoe/Movies/Alice Smith: gone", "copy <path>: gone"),
        ("open x~/Movies/Alice Smith.mp4 failed", "open <path> failed"),
        ("C:\\Users\\jdoe\\Videos\\Alice Smith.mp4: Access is denied", "<path>: Access is denied"),
        ("write C:/Users/jdoe/Videos/Alice Smith: Access is denied", "write <path>: Access is denied"),
        ("\\\\nas\\shows\\Alice Smith\\ISO-01-Alice Smith.mov: The network path was not found", "<path>: The network path was not found"),
        ("smb://nas.local/Shows/Alice Smith/ISO-01-Alice Smith.mp4: Host is down", "<path>: Host is down"),
        ("afp://nas.local/Shows/Alice Smith", "<path>"),
        // Left alone: no path, no file name.
        ("Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination.",
         "Destination configuration was rejected and will be rejected again: H.265 over RTMP needs Enhanced RTMP; enable it in Stream settings or choose H.264.. Fix it and re-arm the destination."),
        ("connect failed for rtmp://a.rtmp.youtube.com/[redacted]", "connect failed for rtmp://a.rtmp.youtube.com/[redacted]"),
        ("srt://ingest.example:9000 refused", "srt://ingest.example:9000 refused"),
        ("audio/video mismatch at 10:30", "audio/video mismatch at 10:30"),
        ("rtmp", "rtmp"),
        ("", ""),
    ]

    private static func testTriageScrubPathsTable() {
        for (input, expected) in triageScrubTable {
            expectEqual(TriageSummary.scrubPaths(input), expected, "scrubPaths(\(input))")
        }
    }

    /// Free text a guest's name or the operator's folders can reach: a writer error, an ISO warning, a destination.
    private static let triageAdversarialText: [String] = triageScrubTable.map(\.0) + [
        "The file \u{201C}ISO-08-\u{674E}\u{5C0F}\u{9F99}.mp4\u{201D} couldn\u{2019}t be saved.",
        "Error Domain=NSCocoaErrorDomain Code=640 \"You can\u{2019}t save the file \u{201C}ISO-01-Alice Q. Attendee.mp4\u{201D} because the volume \u{201C}Client Drive\u{201D} is out of space.\" UserInfo={NSFilePath=/Users/zanzibarquill/Movies/Client/ISO-01-Alice Q. Attendee.mp4, NSUnderlyingError=0x6000 {Error Domain=NSPOSIXErrorDomain Code=28 \"No space left on device\"}}",
        "AVAssetWriter failed for file:///Users/zanzibarquill/Movies/Client/ISO-02-Bob%20Smith.mp4 (-11823)",
    ]

    private static func triageForbidden(in text: String, _ forbidden: [String], _ what: String) {
        for word in forbidden where text.contains(word) {
            expect(false, "\(what): the triage text carries \u{201C}\(word)\u{201D}: \(text)")
        }
    }

    /// The whole triage output, for every shared vector and for snapshots carrying adversarial free text in
    /// every field the summary prints (writer error, ISO warning, destination), never names a guest, the
    /// operator, a folder or a media file.
    private static func testTriageNoNamesOrPathsInAnyVector() {
        let sample = SystemSample(cpuPercent: 41, pressure: .ok, diskFreeBytes: 212_400_000_000, diskVolumeName: "Macintosh HD", thermal: .nominal)
        var facts = triageFacts(crashes: 1, system: sample)
        facts.latestCrashAt = "2026-12-03T19:00:00Z"
        facts.latestCrashExit = 139
        guard let vectors = triageVectors() else { expect(false, "fixtures readable"); return }
        for vector in vectors {
            let text = TriageSummary.lines(snapshot: triageSnap(vector["snapshotJson"] as? String), shell: facts).joined(separator: "\n")
            triageForbidden(in: text, ["Guest", "producer", "/Users/", "Movies", ".mp4", ".mov", NSUserName()],
                            "shared vector \(vector["name"] as? String ?? "?")")
        }
        let forbidden = ["jdoe", "nas.local", "\\Users", "Videos", "Alice", "Attendee", "Bob", "Smith", "Jos\u{00E9}", "\u{00D1}\u{00FA}\u{00F1}ez", "Ana\u{A789}", "Lee", "Kim", "Mary Ann",
                         "Dr: Who", "Who.", "\u{674E}\u{5C0F}\u{9F99}", "zanzibarquill", "Client", "New Show", "/Users/", "Movies", ".mp4", ".mov",
                         "writer.log", NSUserName()]
        for free in triageAdversarialText {
            let snapshot: JSONObject = [
                "sceneId": "scene-main",
                "outputSenderSession": ["status": "failed", "activeSenderCount": 1, "senders": [
                    ["destination": free, "status": "live", "framesSent": 0, "audioFramesSent": 0,
                     "lifecycle": ["state": "failed", "health": "failed", "finalized": false, "sessionId": "x", "error": free]] as JSONObject,
                    ["destination": free, "status": "live", "framesSent": 3, "audioFramesSent": 0,
                     "lifecycle": ["state": "producing", "health": "healthy", "finalized": false, "sessionId": "y"]] as JSONObject,
                ]] as JSONObject,
                "captureAudioSources": ["sourceCount": 1, "streamingCount": 1, "captureFramesReceived": 10, "routedMasterFrames": 10] as JSONObject,
                "recording": ["active": true, "status": "recording",
                              "lifecycle": ["state": "failed", "health": "failed", "finalized": false, "sessionId": "rec", "error": free] as JSONObject,
                              "streams": [["kind": "iso", "isoIndex": 1, "sourceId": "zoom:pid-1", "status": "recording", "framesWritten": 3,
                                           "hasAudio": false, "warning": free] as JSONObject]] as JSONObject,
            ]
            let lines = TriageSummary.lines(snapshot: Snap(snapshot), shell: facts)
            let text = lines.joined(separator: "\n")
            expect(text.contains("Output destination fault:") && text.contains("Recording lifecycle: failed") && text.contains("ISO 01 zoom:pid-1"),
                   "the free text really reached the error, warning and destination lines")
            triageForbidden(in: text, forbidden, "adversarial \(free.prefix(40))")
        }
    }

    /// The ISO warning exactly as the Mac encoder now writes it (AVFoundationEncoderAdapter.mm, size change),
    /// in a stream node shaped like CoreStateCapture.cpp's (displayName and path published alongside).
    private static func testTriageIsoWarningFromTheMacEmitter() {
        let warning = "ISO zoom:pid-1 changed size 1920x1080 after its writer opened at 1280x720; frames at the new size are not recorded."
        let snapshot: JSONObject = [
            "sceneId": "scene-main",
            "recording": ["active": true, "status": "recording",
                          "lifecycle": ["state": "producing", "health": "degraded", "finalized": false, "sessionId": "rec"] as JSONObject,
                          "streams": [["kind": "iso", "isoIndex": 1, "sourceId": "zoom:pid-1", "participantId": "pid-1",
                                       "displayName": "Alice Q. Attendee", "path": "/Users/zanzibarquill/Movies/Show/ISO-01-Alice Q. Attendee.mp4",
                                       "status": "recording", "framesWritten": 300, "hasAudio": false, "warning": warning] as JSONObject]] as JSONObject,
        ]
        let text = TriageSummary.lines(snapshot: Snap(snapshot), shell: triageFacts()).joined(separator: "\n")
        expect(text.contains("ISO 01 zoom:pid-1: recording; 300 frames; video-only; WARNING: " + warning),
               "the emitter's warning reaches triage whole: \(text)")
        triageForbidden(in: text, ["Alice", "Attendee", "zanzibarquill", "/Users/", ".mp4"], "the Mac emitter's ISO warning")
    }

    /// A bare guest name cannot be scrubbed, so the Mac encoder must never put one into a warning, an error
    /// or a log line: every statement there that builds one names the source id instead.
    private static func testTriageMacEncoderWarningsNeverCarryAName() {
        guard let source = repoFile("native/src/modules/AVFoundationEncoderAdapter.mm").flatMap({ String(data: $0, encoding: .utf8) }) else {
            expect(false, "AVFoundationEncoderAdapter.mm is readable"); return
        }
        var checked = 0
        for statement in source.components(separatedBy: ";")
        where ["warning", "Warning", "failRecording", "nativeLogf", "recordingError"].contains(where: statement.contains) {
            checked += 1
            expect(!statement.contains("displayName"), "a warning/error/log statement interpolates a display name: \(statement.suffix(160))")
        }
        expect(checked > 20, "the encoder's warning statements were checked (\(checked))")
    }

    private static func testTriageBundleCarriesSummary() {
        let fm = FileManager.default
        let d = fm.temporaryDirectory.appendingPathComponent("cvp-c19-triage-\(UUID().uuidString)")
        try? fm.createDirectory(at: d, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: d) }
        let lines = ["Runtime: Native media core (running)",
                     "Output warnings: 0",
                     "stream rtmp://a.rtmp.youtube.com/live2/\(triageStreamKey)"]
        var input = SupportBundleInput()
        input.logSources = []
        input.crashReportDirectory = d.path
        input.destinationRoot = d.appendingPathComponent("out")
        input.shellStateJson = Data(#"{"selectedTab":"studio"}"#.utf8)
        input.knownSecretLiterals = [triageStreamKey]
        input.triageLines = lines
        guard let result = try? SupportBundle.write(input) else { expect(false, "bundle written"); return }
        expect(result.includedFiles.contains("summary.txt"), "summary.txt is in the bundle")
        let summary = (try? String(contentsOf: result.folder.appendingPathComponent("summary.txt"), encoding: .utf8)) ?? ""
        let expectedLines = [lines[0], lines[1], "stream rtmp://a.rtmp.youtube.com/[redacted]"]
        expectEqual(summary, expectedLines.joined(separator: "\n"), "summary.txt is the lines joined by newlines, redacted")
        expect(!summary.contains(triageStreamKey), "the stream key is gone from summary.txt")
        let stateData = (try? Data(contentsOf: result.folder.appendingPathComponent("shell-state.json"))) ?? Data()
        let state = (try? JSONSerialization.jsonObject(with: stateData)) as? [String: Any] ?? [:]
        expectEqual(state["triageLines"] as? [String] ?? [], expectedLines, "shell-state.json carries the same lines")
        expectEqual(state["selectedTab"] as? String, "studio", "the rest of shell-state.json is untouched")
        // No triage lines: no summary file, and shell-state.json gets no empty array.
        input.triageLines = []
        input.destinationRoot = d.appendingPathComponent("out2")
        if let bare = try? SupportBundle.write(input) {
            expect(!bare.includedFiles.contains("summary.txt"), "no lines, no summary.txt")
        }
    }
}
