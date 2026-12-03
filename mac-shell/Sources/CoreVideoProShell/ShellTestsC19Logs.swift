// C19 Lane A: bounded logs, one previous core session, one registry of log files.
// Every path is under a fresh temporary directory; nothing here touches ~/Library.

import Foundation

extension ShellTests {
    static var c19LogCases: [(String, () -> Void)] {
        [
            ("c19-logs/cap-keeps-the-newest", testLogCapKeepsNewest),
            ("c19-logs/oversized-entry", testLogOversizedEntry),
            ("c19-logs/rotate-keeps-one-previous", testLogRotateKeepsPrevious),
            ("c19-logs/rotate-skips-an-empty-log", testLogRotateSkipsEmpty),
            ("c19-logs/registry", testLogRegistry),
            ("c19-logs/bundle-reads-every-source", testBundleReadsEverySource),
            ("c19-logs/harness-writes-nothing-real", testHarnessWritesNothingReal),
            ("c19-logs/log-paths-only-in-registry", testLogPathsOnlyInRegistry),
            ("c19-logs/write-does-not-block-the-caller", testLogWriteDoesNotBlockTheCaller),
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
        var bytes = [UInt8](repeating: 0x61, count: 2_097_152)
        bytes[bytes.count - 1] = 0x5A   // 'Z'
        BoundedLog.append(path: path, text: String(decoding: bytes, as: UTF8.self))
        let data = (try? Data(contentsOf: URL(fileURLWithPath: path))) ?? Data()
        expectEqual(data.count, 1_048_576, "an oversized entry is cut to its last 1 MiB")
        expectEqual(data.last ?? 0, 0x5A, "and keeps the entry's last byte")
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
        expectEqual(LogSources.defaultDirectory, NSHomeDirectory() + "/Library/Logs", "default directory")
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

    /// The registry is the only place a log path is spelled. Every other non-test source
    /// file must not open a `.log` file or the Logs folder itself; later lanes add logs by
    /// adding a LogSource, and this fails if they open one by hand.
    private static func testLogPathsOnlyInRegistry() {
        let dir = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
        guard let names = try? FileManager.default.contentsOfDirectory(atPath: dir.path) else {
            expect(false, "source directory is readable"); return
        }
        var scanned = 0
        var offenders: [String] = []
        let literal = try! NSRegularExpression(pattern: #""[^"\n]*(\.log|/Library/Logs/?)""#)
        for name in names.sorted() where name.hasSuffix(".swift") {
            if name == "LogSources.swift" || name.hasPrefix("ShellTests") || name.hasPrefix("ControlApiTests") { continue }
            guard let text = try? String(contentsOf: dir.appendingPathComponent(name), encoding: .utf8) else { continue }
            scanned += 1
            for (n, line) in text.split(separator: "\n", omittingEmptySubsequences: false).enumerated() {
                let l = String(line)
                if l.trimmingCharacters(in: .whitespaces).hasPrefix("//") { continue }
                if literal.firstMatch(in: l, range: NSRange(l.startIndex..., in: l)) != nil {
                    offenders.append("\(name):\(n + 1)")
                }
            }
        }
        expect(scanned > 50, "the scan really read the source files (\(scanned))")
        expect(offenders.isEmpty, "log paths outside LogSources.swift: \(offenders.joined(separator: ", "))")
        // The scan itself must catch what it claims to.
        for probe in [#"let p = home + "/Library/Logs/x.log""#, #"open("CoreVideoPro-new.log")"#, #"let d = "/Library/Logs""#] {
            expect(literal.firstMatch(in: probe, range: NSRange(probe.startIndex..., in: probe)) != nil,
                   "scanner catches: \(probe)")
        }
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
}
