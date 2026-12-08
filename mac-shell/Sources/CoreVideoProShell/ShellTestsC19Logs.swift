// C19 Lane A: bounded logs, one previous core session, one registry of log files.
// Every path is under a fresh temporary directory; nothing here touches ~/Library.

import Foundation

extension ShellTests {
    static var c19LogCases: [(String, () -> Void)] {
        [
            ("c19-logs/cap-keeps-the-newest", testLogCapKeepsNewest),
            ("c19-logs/oversized-entry", testLogOversizedEntry),
            ("c19-logs/rollover-starts-on-a-record-boundary", testLogRolloverStartsOnARecordBoundaryAndMarkerHasNoContent),
            ("c19-logs/previous-session-is-patterns-only", testLogPreviousSessionIsPatternsOnly),
            ("c19-logs/rotate-keeps-one-previous", testLogRotateKeepsPrevious),
            ("c19-logs/rotate-skips-an-empty-log", testLogRotateSkipsEmpty),
            ("c19-logs/registry", testLogRegistry),
            ("c19-logs/bundle-reads-every-source", testBundleReadsEverySource),
            ("c19-logs/harness-writes-nothing-real", testHarnessWritesNothingReal),
            ("c19-logs/log-paths-only-in-registry", testLogPathsOnlyInRegistry),
            ("c19-logs/write-does-not-block-the-caller", testLogWriteDoesNotBlockTheCaller),
            ("c19-logs/two-writers-never-interleave", testLogTwoWritersNeverInterleave),
            ("c19-logs/rollover-is-crash-safe", testLogRolloverIsCrashSafe),
            ("c19-logs/second-instance-does-not-rotate", testLogSecondInstanceDoesNotRotate),
            ("c19-logs/literals-scope-needs-a-launch-reset", testLogLiteralsScopeNeedsALaunchReset),
        ]
    }

    private static func c19TempDir() -> URL {
        let d = FileManager.default.temporaryDirectory.appendingPathComponent("cvp-c19-logs-\(UUID().uuidString)")
        try? FileManager.default.createDirectory(at: d, withIntermediateDirectories: true)
        return d
    }

    private static func c19Read(_ path: String) -> String {
        (try? String(contentsOfFile: path, encoding: .utf8)) ?? ""
    }

    private static func testLogCapKeepsNewest() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let path = d.appendingPathComponent("a.log").path
        for k in 1...9 {
            var entry = ""
            for i in 0..<65_536 {
                let line = "e\(k) line-" + String(format: "%05d", i)   // 13 bytes
                entry += line + String(repeating: " ", count: 15 - line.utf8.count) + "\n"
            }
            expectEqual(entry.utf8.count, 1_048_576, "entry \(k) is exactly 1 MiB")
            BoundedLog.append(path: path, text: entry)
        }
        let size = (try? FileManager.default.attributesOfItem(atPath: path)[.size] as? Int) ?? 0
        expect((size ?? 0) <= 8_388_608, "file stays within 8 MiB (was \(size ?? -1))")
        let lines = c19Read(path).split(separator: "\n", omittingEmptySubsequences: true).map { $0.trimmingCharacters(in: .whitespaces) }
        expect(lines.first?.hasPrefix("[log-rollover] older entries removed; retained newest ") == true,
               "first line is the marker")
        expectEqual(lines.last ?? "", "e9 line-65535", "newest line survives")
        let second = lines.count > 1 ? lines[1] : ""
        expect(second.range(of: #"^e\d line-\d{5}$"#, options: .regularExpression) != nil,
               "second line is a whole line, not a fragment: \(second)")
        expect(!lines.contains { $0.hasPrefix("e1 ") }, "the oldest entry is gone")
    }

    private static func testLogOversizedEntry() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let path = d.appendingPathComponent("a.log").path
        BoundedLog.append(path: path, text: "before\n")
        // A secret-shaped token sits at the very end of a 2 MiB record: a tail cut would keep it as a fragment.
        let token = "sk_" + "live_C19FragmentToken0123456789abcdef"
        let big = String(repeating: "a", count: 2_097_152 - token.count - 1) + token + "\n"
        BoundedLog.append(path: path, text: big)
        BoundedLog.append(path: path, text: "after\n")
        let text = c19Read(path)
        expect(!text.contains("sk_live"), "no part of the oversized record's token survives")
        expect(!text.contains("C19Fragment") && !text.contains("0123456789abcdef"), "no fragment either")
        expect(!text.contains("aaaaaaaa"), "none of the oversized record's content is kept")
        expect(text.contains("before\n") && text.contains("after\n"), "its neighbours are intact")
        expect(text.contains("[log-oversized] entry of \(big.utf8.count) bytes dropped"), "a marker says what was dropped")
        expect((text.utf8.count) < 1024, "the file stays tiny")
        // A multi-byte record over the cap is dropped whole, never split.
        let wide = String(repeating: "\u{1F600}", count: 300_000) + "\n"
        BoundedLog.append(path: path, text: wide)
        expect(String(data: (try? Data(contentsOf: URL(fileURLWithPath: path))) ?? Data(), encoding: .utf8) != nil,
               "the file is still valid UTF-8")
    }

    private static func testLogRolloverStartsOnARecordBoundaryAndMarkerHasNoContent() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let path = d.appendingPathComponent("a.log").path
        // 40-byte records with a secret-shaped word; the keep-half cut lands mid-record.
        var n = 0
        while n < 60 {
            var chunk = ""
            for i in 0..<10_000 { chunk += "rec\(String(format: "%07d", n * 10_000 + i)) token=sk_live_SECRETWORD1234\n" }
            BoundedLog.append(path: path, text: chunk, maxBytes: 2_000_000)
            n += 1
            if n == 9 { break }
        }
        let lines = c19Read(path).split(separator: "\n", omittingEmptySubsequences: true).map(String.init)
        expect(lines.first?.hasPrefix("[log-rollover] older entries removed; retained newest ") == true, "marker first")
        let marker = lines.first ?? ""
        expect(!marker.contains("rec0") && !marker.contains("sk_live") && !marker.contains("token="), "the marker holds no log content")
        expect(marker.range(of: #"^\[log-rollover\] older entries removed; retained newest \d+ bytes at \d{4}-\d{2}-\d{2}T[\d:]+Z$"#, options: .regularExpression) != nil,
               "the marker is only counts and a time: \(marker)")
        let second = lines.count > 1 ? lines[1] : ""
        expect(second.range(of: #"^rec\d{7} token=sk_live_SECRETWORD1234$"#, options: .regularExpression) != nil,
               "the first retained line is a whole record: \(second)")
        expect(lines.dropFirst().allSatisfy { $0.range(of: #"^rec\d{7} token=sk_live_SECRETWORD1234$"# , options: .regularExpression) != nil },
               "every retained line is whole")
    }

    private static func testLogRotateKeepsPrevious() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let core = LogSources.source("core", directory: d.path), prev = LogSources.source("core-previous", directory: d.path)
        BoundedLog.append(path: core.path, text: "session-1\n")
        expect(BoundedLog.rotate(path: core.path, previousPath: prev.path), "first rotate reports true")
        BoundedLog.append(path: core.path, text: "session-2\n")
        expect(BoundedLog.rotate(path: core.path, previousPath: prev.path), "second rotate reports true")
        BoundedLog.append(path: core.path, text: "session-3\n")
        let p = c19Read(prev.path), c = c19Read(core.path)
        expect(p.contains("session-2") && !p.contains("session-1") && !p.contains("session-3"), "previous holds session 2 only")
        expect(c.contains("session-3") && !c.contains("session-2") && !c.contains("session-1"), "current holds session 3 only")
    }

    private static func testLogRotateSkipsEmpty() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let core = LogSources.source("core", directory: d.path), prev = LogSources.source("core-previous", directory: d.path)
        try? "crash-session\n".write(toFile: prev.path, atomically: true, encoding: .utf8)
        FileManager.default.createFile(atPath: core.path, contents: nil)
        expect(!BoundedLog.rotate(path: core.path, previousPath: prev.path), "an empty current log is not rotated")
        expectEqual(c19Read(prev.path), "crash-session\n", "the crash session's log is untouched")
        try? FileManager.default.removeItem(atPath: core.path)
        expect(!BoundedLog.rotate(path: core.path, previousPath: prev.path), "a missing current log is not rotated")
        expectEqual(c19Read(prev.path), "crash-session\n", "still untouched")
    }

    private static func testLogRegistry() {
        let all = LogSources.all(directory: "/d")
        expectEqual(all.map(\.id), ["shell", "core", "core-previous"], "registry ids in order")
        expectEqual(all.map(\.path), ["/d/CoreVideoPro-shell.log", "/d/CoreVideoPro-core.log",
                                      "/d/CoreVideoPro-core.previous.log"], "registry paths")
        expectEqual(all.map(\.bundleEntry), ["shell-log-tail.txt", "core-log-tail.txt",
                                             "core-previous-log-tail.txt"], "bundle entries")
        expectEqual(LogSources.source("core", directory: "/d"), all[1], "source(id) matches all()")
        // The default directory is the state root's logs: ~/Library/Logs for an interactive launch only (StateRoot.swift).
        expectEqual(LogSources.defaultDirectory, StateRoot.current.logs, "default directory = the state root's logs")
        expectEqual(StateRoot.decide(environment: [:], arguments: ["/x"], home: NSHomeDirectory(), temporaryDirectory: "/t/", pid: 1).logs,
                    NSHomeDirectory() + "/Library/Logs", "an interactive launch logs to ~/Library/Logs")
    }

    private static func testLogPreviousSessionIsPatternsOnly() {
        let all = LogSources.all(directory: "/d")
        expectEqual(all.map(\.redactionScope), [.patternsOnly, .currentSessionLiterals, .patternsOnly],
                    "only the core log, reset at every launch, is covered by this session's literals")
        expect(all[2].previousSession, "core-previous is flagged as a previous session")
        expectEqual(LogSource(id: "x", path: "/x", bundleEntry: "x").redactionScope, .patternsOnly,
                    "a new source defaults to the conservative scope")
        let forced = LogSource(id: "p", path: "/p", bundleEntry: "p", previousSession: true,
                               redactionScope: .currentSessionLiterals)
        expectEqual(forced.redactionScope, .patternsOnly,
                    "a previous-session source can never be registered as covered by current-session literals")
    }

    private static func testBundleReadsEverySource() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let logs = d.appendingPathComponent("logs"); try? FileManager.default.createDirectory(at: logs, withIntermediateDirectories: true)
        let sources = LogSources.all(directory: logs.path)
        for s in sources { try? "line from \(s.id)\n".write(toFile: s.path, atomically: true, encoding: .utf8) }
        var input = SupportBundleInput()
        input.logSources = sources
        input.crashReportDirectory = d.path
        input.destinationRoot = d.appendingPathComponent("out")
        guard let result = try? SupportBundle.write(input) else { expect(false, "bundle written"); return }
        for s in sources {
            expect(result.includedFiles.contains(s.bundleEntry), "\(s.bundleEntry) is included")
            expect(c19Read(result.folder.appendingPathComponent(s.bundleEntry).path).contains("line from \(s.id)"),
                   "\(s.bundleEntry) carries its line")
        }
        try? FileManager.default.removeItem(atPath: sources[2].path)
        input.destinationRoot = d.appendingPathComponent("out2")
        guard let again = try? SupportBundle.write(input) else { expect(false, "second export does not throw"); return }
        expect(c19Read(again.folder.appendingPathComponent("manifest.txt").path)
                .contains("[skipped] core-previous-log-tail.txt: not found at "), "manifest says the previous log was skipped")
    }

    private static func testHarnessWritesNothingReal() {
        let realCore = LogSources.source("core"), realPrev = LogSources.source("core-previous")
        let before = (FileManager.default.fileExists(atPath: realCore.path), FileManager.default.fileExists(atPath: realPrev.path))
        expect(!CoreLog.startSession(), "the default directory is refused under the harness")
        CoreLog.write("c19 harness line that must never reach the real log")
        ShellLog.write("c19 harness shell line that must never reach the real log")
        CoreLog.flush()
        expectEqual(FileManager.default.fileExists(atPath: realCore.path), before.0, "real core log not created")
        expectEqual(FileManager.default.fileExists(atPath: realPrev.path), before.1, "real previous log not created")
        expect(!c19Read(realCore.path).contains("c19 harness line"), "real core log not written")
        expect(!c19Read(LogSources.source("shell").path).contains("c19 harness shell line"), "real shell log not written")

        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let core = LogSources.source("core", directory: d.path), prev = LogSources.source("core-previous", directory: d.path)
        try? "old\n".write(toFile: core.path, atomically: true, encoding: .utf8)
        expect(CoreLog.startSession(directory: d.path), "an explicit directory is allowed")
        CoreLog.write("new session line")
        CoreLog.flush()
        expectEqual(c19Read(prev.path), "old\n", "previous holds the old session")
        expect(c19Read(core.path).contains("new session line"), "current holds the new line")
        CoreLog.endSessionForTests()
        expectEqual(FileManager.default.fileExists(atPath: realCore.path), before.0, "real core log still untouched")
    }

    /// The registry is the only place a log path is spelled. Every non-test source file in EVERY
    /// Swift target (recursively) must not open a `.log` file or the Logs folder itself, nor build
    /// one in pieces. Later lanes add a log by adding a LogSource; this fails if they open one by hand.
    /// It cannot catch: a path assembled from unrelated constants or an environment variable, a log
    /// whose name does not end in `.log` or carry the CoreVideoPro- prefix, or non-Swift code.
    private static let c19LogPathPatterns: [NSRegularExpression] = [
        #""[^"\n]*(\.log|/Library/Logs/?)""#,
        #"appendingPathComponent\(\s*"(Logs|Library)""#,
        #"\.libraryDirectory"#,
        #"appendingPathExtension\(\s*"log"\s*\)"#,
        #""/?Logs/"#,
        #""CoreVideoPro-(shell|core)"#,
    ].map { try! NSRegularExpression(pattern: $0) }

    private static func c19Hits(_ line: String) -> Bool {
        let range = NSRange(line.startIndex..., in: line)
        return c19LogPathPatterns.contains { $0.firstMatch(in: line, range: range) != nil }
    }

    private static func testLogPathsOnlyInRegistry() {
        let sources = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().deletingLastPathComponent()
        guard let walker = FileManager.default.enumerator(at: sources, includingPropertiesForKeys: nil) else {
            expect(false, "source tree is readable"); return
        }
        var scanned = 0
        var targets = Set<String>()
        var offenders: [String] = []
        for case let url as URL in walker where url.pathExtension == "swift" {
            let name = url.lastPathComponent
            // StateRoot.swift decides the folder the registry uses (the real ~/Library/Logs or an isolated root).
            if name == "LogSources.swift" || name == "StateRoot.swift" || name.hasPrefix("ShellTests") || name.hasPrefix("ControlApiTests") { continue }
            guard let text = try? String(contentsOf: url, encoding: .utf8) else { continue }
            scanned += 1
            targets.insert(url.deletingLastPathComponent().lastPathComponent)
            for (n, line) in text.split(separator: "\n", omittingEmptySubsequences: false).enumerated() {
                let l = String(line)
                if l.trimmingCharacters(in: .whitespaces).hasPrefix("//") { continue }
                if c19Hits(l) { offenders.append("\(name):\(n + 1)") }
            }
        }
        expect(scanned > 60, "the scan really read the source files (\(scanned))")
        for target in ["CoreVideoProShell", "CameraExtensionKit", "CoreVideoProCamera", "VcamProbe"] {
            expect(targets.contains(target), "the scan covers the \(target) target")
        }
        expect(offenders.isEmpty, "log paths outside LogSources.swift: \(offenders.joined(separator: ", "))")
        // The scan itself must catch what it claims to.
        let probes = [
            #"let p = home + "/Library/Logs/x.log""#, #"open("CoreVideoPro-new.log")"#, #"let d = "/Library/Logs""#,
            #"let l = lib.appendingPathComponent("Logs")"#, #"let l = base.appendingPathComponent("Library")"#,
            #"FileManager.default.urls(for: .libraryDirectory, in: .userDomainMask)"#,
            #"let u = dir.appendingPathExtension("log")"#, #"let n = "Logs/new""#, #"let n = "CoreVideoPro-core-new""#,
        ]
        for probe in probes { expect(c19Hits(probe), "scanner catches: \(probe)") }
        expect(!c19Hits(#"labeled("Logs") {"#), "scanner leaves a UI label alone")
    }

    private static func testLogWriteDoesNotBlockTheCaller() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        expect(CoreLog.startSession(directory: d.path), "session starts")
        let started = Date()
        for i in 0..<2000 { CoreLog.write("line \(i)") }
        let elapsed = Date().timeIntervalSince(started)
        expect(elapsed < 0.25, "2000 queued writes return quickly on the caller (\(elapsed) s)")
        CoreLog.flush()
        let text = c19Read(LogSources.source("core", directory: d.path).path)
        expect(text.contains("line 1999\n"), "every queued line lands")
        CoreLog.endSessionForTests()
    }

    private static func testLogTwoWritersNeverInterleave() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let path = d.appendingPathComponent("shared.log").path
        let writers = 4, perWriter = 3000, cap = 64 * 1024
        func record(_ writer: Int, _ index: Int) -> String {
            "w\(writer) rec-\(String(format: "%05d", index)) payload-payload-payload"
        }

        // Separate opens per call behave as separate processes for O_APPEND and flock. The same cap
        // forces many rollovers while the writers race.
        DispatchQueue.concurrentPerform(iterations: writers) { w in
            for i in 0..<(perWriter - 1) {
                BoundedLog.append(path: path, text: record(w, i) + "\n", maxBytes: cap)
            }
        }

        // A writer that finishes its burst early can lose its last record to later rollovers.
        // Synchronize only between phases: all writers race to append their terminal record, and
        // the whole terminal batch fits in the newest half even if one of those appends rolls over.
        let terminal = (0..<writers).map { record($0, perWriter - 1) }
        let terminalBytes = terminal.reduce(0) { $0 + $1.utf8.count + 1 }
        expect(terminalBytes <= cap / 2, "the terminal batch fits in the retained rollover tail")
        DispatchQueue.concurrentPerform(iterations: writers) { w in
            BoundedLog.append(path: path, text: terminal[w] + "\n", maxBytes: cap)
        }

        let text = c19Read(path)
        let lines = text.split(separator: "\n", omittingEmptySubsequences: false).dropLast().map(String.init)
        let whole = lines.filter { $0.range(of: #"^w\d rec-\d{5} payload-payload-payload$"#, options: .regularExpression) != nil }
        let markers = lines.filter {
            $0.range(of: #"^\[log-rollover\] older entries removed; retained newest \d+ bytes at [^ ]+$"#,
                     options: .regularExpression) != nil
        }
        expect(!markers.isEmpty, "the concurrent write burst exercised rollover")
        expect(text.hasSuffix("\n") && whole.count + markers.count == lines.count,
               "every line is a whole record or rollover marker")
        expectEqual(Set(lines.suffix(writers)), Set(terminal), "every writer's terminal record is retained at the end")
        expect(text.utf8.count <= cap, "the cap held under contention")
        let leftovers = ((try? FileManager.default.contentsOfDirectory(atPath: d.path)) ?? []).filter { $0.hasSuffix(".tmp") }
        expect(leftovers.isEmpty, "no temp file is left behind: \(leftovers)")
    }

    private static func testLogRolloverIsCrashSafe() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let path = d.appendingPathComponent("a.log").path
        // A temp file left by an earlier crashed rollover must not matter, and the log is never
        // truncated in place: the inode the file had before the rollover is replaced by rename.
        try? "stale half-written rollover".write(toFile: path + ".tmp", atomically: false, encoding: .utf8)
        BoundedLog.append(path: path, text: String(repeating: "x", count: 99) + "\n", maxBytes: 400)
        let before = (try? FileManager.default.attributesOfItem(atPath: path)[.systemFileNumber] as? Int) ?? nil
        for _ in 0..<6 { BoundedLog.append(path: path, text: String(repeating: "y", count: 99) + "\n", maxBytes: 400) }
        let after = (try? FileManager.default.attributesOfItem(atPath: path)[.systemFileNumber] as? Int) ?? nil
        expect(before != nil && after != nil && before != after, "a rollover replaces the file by rename (new inode)")
        expect(!c19Read(path).contains("stale half-written"), "the stale temp file did not leak in")
        expect(!FileManager.default.fileExists(atPath: path + ".tmp"), "no temp file remains")
        expect(c19Read(path).hasSuffix(String(repeating: "y", count: 99) + "\n"), "the newest entry is last")
    }

    private static func testLogSecondInstanceDoesNotRotate() {
        let d = c19TempDir(); defer { try? FileManager.default.removeItem(at: d) }
        let core = LogSources.source("core", directory: d.path), prev = LogSources.source("core-previous", directory: d.path)
        try? "crash-session\n".write(toFile: core.path, atomically: true, encoding: .utf8)
        let first = LogSession.begin(directory: d.path)
        expect(first.primary, "the first launch is the primary instance")
        expectEqual(c19Read(prev.path), "crash-session\n", "the crash session's log became core-previous")
        BoundedLog.append(path: core.path, text: "first instance live line\n")
        let second = LogSession.begin(directory: d.path)
        expect(!second.primary, "a second launch while the first is alive is not primary")
        expectEqual(c19Read(prev.path), "crash-session\n", "the crash session's log survives the second launch")
        expect(c19Read(core.path).contains("first instance live line"), "the live core log was not renamed away")
        expect(c19Read(core.path).contains("another CoreVideo Pro is running; this one does not rotate the core log"),
               "the second launch says so in one log line")
        LogSession.end(first); LogSession.end(second)
        let third = LogSession.begin(directory: d.path)
        expect(third.primary, "once the first is gone the next launch is primary again")
        expectEqual(c19Read(prev.path).contains("first instance live line"), true, "and rotates the live session's log")
        LogSession.end(third)
    }

    private static func testLogLiteralsScopeNeedsALaunchReset() {
        for source in LogSources.all(directory: "/d") where source.redactionScope == .currentSessionLiterals {
            expect(source.resetsEveryLaunch && !source.previousSession,
                   "\(source.id) is covered by current-session literals only because it is reset at every launch")
        }
        let shell = LogSources.source("shell", directory: "/d")
        expect(!shell.resetsEveryLaunch && shell.redactionScope == .patternsOnly, "the shell log is continuous, so patterns only")
        let forced = LogSource(id: "n", path: "/n", bundleEntry: "n", resetsEveryLaunch: false, redactionScope: .currentSessionLiterals)
        expectEqual(forced.redactionScope, .patternsOnly, "a source not reset at launch cannot claim current-session literals")
    }
}
