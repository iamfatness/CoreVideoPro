// Every non-interactive run mode keeps ALL persistent state in an isolated root (StateRoot.swift): an
// interactive launch uses the operator's real folders; the harnesses, the self-check, the print mode and
// the snapshot/proof-shot modes never read or write ~/Library/Application Support or ~/Library/Logs.
// The child-process case runs this very binary against a FAKE home and requires the fake home untouched.

import Foundation

extension ShellTests {
    static var stateRootCases: [(String, () -> Void)] {
        [
            ("state-root/each-mode-decides-real-or-isolated", testStateRootDecisionTable),
            ("state-root/this-harness-run-is-isolated-everywhere", testStateRootHarnessRunIsIsolated),
            ("state-root/children-against-a-fake-home-write-nothing-outside-the-state-root", testStateRootChildrenFakeHome),
            ("state-root/the-verify-script-and-ci-pass-an-isolated-state-root", testStateRootScriptsPassARoot),
            ("state-root/the-real-folders-are-spelled-only-in-state-root", testStateRootSingleChokePoint),
            ("state-root/an-app-model-built-inside-a-test-uses-the-isolated-root", testStateRootModelInsideATest),
            ("state-root/filtered-test-runs-with-the-grade-action-touch-no-real-folder", testStateRootFilteredTestChildren),
        ]
    }

    private static func testStateRootDecisionTable() {
        let home = "/Users/op", tmp = "/var/folders/xy/T/"
        let flag = ShippedHelpers.printFlag
        let rows: [([String: String], [String], Bool, String)] = [
            ([:], ["/App/CoreVideoProShell"], false, "an interactive launch: the real folders"),
            ([:], ["/App/CoreVideoProShell", "-psn_0_42"], false, "a Finder launch: the real folders"),
            (["COREVIDEO_SHELL_TESTS": "1"], ["/x"], true, "the test harness"),
            (["COREVIDEO_SHELL_SELFCHECK": "1"], ["/x"], true, "the self-check"),
            ([ShippedHelpers.printVariable: "1"], ["/x", flag], true, "the print mode"),
            (["COREVIDEO_SHELL_TAB_SNAPSHOT": "/o"], ["/x"], true, "the tab snapshot"),
            (["COREVIDEO_SHELL_TAB_SNAPSHOT_WIDTHS": "1"], ["/x"], true, "a tab snapshot option"),
            (["COREVIDEO_SHELL_GRAPHICS_SNAPSHOT": "/o"], ["/x"], true, "the graphics snapshot"),
            (["COREVIDEO_SHELL_FOOTER_SNAPSHOT": "/o"], ["/x"], true, "the footer proof shot (built a real AppModel: real prefs before)"),
            (["COREVIDEO_SHELL_SNAPSHOT": "/o.png"], ["/x"], true, "the window proof shot (a full launch on real prefs before)"),
            (["COREVIDEO_WRITE_COMPANION_FIXTURE": "1"], ["/x"], true, "a fixture writer"),
            (["COREVIDEO_SHELL_EXPORT_BUNDLE": "/o"], ["/x"], true, "the headless bundle export (read the real logs and prefs before)"),
            (["COREVIDEO_SHELL_LIVE_CORE": "1"], ["/x"], true, "the live-core harness"),
            ([StateRoot.overrideVariable: "/tmp/evil"], ["/x"], false, "the override alone never makes a launch use another folder"),
        ]
        for (env, args, isolated, what) in rows {
            let root = StateRoot.decide(environment: env, arguments: args, home: home, temporaryDirectory: tmp, pid: 7)
            expectEqual(root.isolated, isolated, what)
            if isolated {
                expect(root.applicationSupport.hasPrefix(tmp) && root.logs.hasPrefix(tmp), "\(what): inside the temp folder (\(root))")
                expect(root.ownsDirectory, "\(what): a fresh folder it removes on exit")
            } else {
                expectEqual(root.applicationSupport, home + "/Library/Application Support/CoreVideoPro", "\(what): real Application Support")
                expectEqual(root.logs, home + "/Library/Logs", "\(what): real Logs")
            }
        }
        // An explicit root (review 7: must exist, is resolved; a refused one is an error, never a temp fallback).
        let givenDir = realPathForTest(NSTemporaryDirectory()) + "/cvp-given-\(UUID().uuidString)"
        try? FileManager.default.createDirectory(atPath: givenDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: givenDir) }
        let given = StateRoot.decide(environment: ["COREVIDEO_SHELL_SELFCHECK": "1", StateRoot.overrideVariable: givenDir],
                                     arguments: ["/x"], home: home, temporaryDirectory: tmp, pid: 7)
        expectEqual(given.applicationSupport, givenDir, "a non-interactive run takes the explicit root")
        expectEqual(given.logs, givenDir + "/Logs", "logs inside it")
        expect(!given.ownsDirectory, "an explicit root is the caller's to remove")
        for refused in [home + "/Library/Application Support/CoreVideoPro", "rel", "/nonexistent-cvp-root"] {
            let decision = StateRoot.decideChecked(environment: ["COREVIDEO_SHELL_SELFCHECK": "1", StateRoot.overrideVariable: refused],
                                                   arguments: ["/x"], home: home, temporaryDirectory: tmp, pid: 7)
            expect(decision.root == nil && decision.refusal != nil, "\(refused) is refused with an error, not a temp fallback")
        }
    }

    private static func testStateRootHarnessRunIsIsolated() {
        let root = StateRoot.current
        expect(root.isolated, "this harness run is isolated")
        let realSupport = NSHomeDirectory() + "/Library/Application Support/CoreVideoPro"
        let realLogs = NSHomeDirectory() + "/Library/Logs"
        let paths: [(String, String)] = [
            ("prefs", ShellPrefs.path), ("grades", SourceGradeFile.path), ("media bin", MediaBin.root),
            ("graphics document", ShowFilePaths.graphicsDocument), ("show-files state", ShowFilePaths.statePath),
            ("restore record", RestoreJournal.path), ("telemetry consent + crash offers", TelemetryConsentStore.defaultPath()),
            ("show files folder (backup sets, pre-upgrade copies)", ShowFilePaths.supportDirectory),
            ("support bundles", SupportBundle.defaultRoot.path), ("logs", LogSources.defaultDirectory),
            ("crash reports read", StateRoot.crashReportDirectory),
        ]
        for (what, path) in paths {
            expect(!path.hasPrefix(realSupport) && !path.hasPrefix(realLogs), "\(what) is not in the real folders: \(path)")
            expect(path.hasPrefix(root.applicationSupport) || path.hasPrefix(root.logs) || path.hasPrefix(NSTemporaryDirectory()),
                   "\(what) is inside the state root: \(path)")
        }
    }

    /// Every env-var entry point ShellApp.init starts, and how this test covers it. Children run only the
    /// modes that touch no Keychain: the bundle export reads stored secrets (SupportBundleSecrets) and the
    /// snapshot modes build an AppModel, so they are covered by the decision table and the path test above,
    /// not by a child against the owner's Keychain. COREVIDEO_SHELL_TESTS is this run itself.
    static let shellAppEntryPoints: [(variable: String, child: Bool)] = [
        ("COREVIDEO_SHELL_TESTS", false), ("COREVIDEO_SHELL_SELFCHECK", true), ("COREVIDEO_SHELL_EXPORT_BUNDLE", false),
        ("COREVIDEO_SHELL_FOOTER_SNAPSHOT", false), ("COREVIDEO_SHELL_GRAPHICS_SNAPSHOT", false),
        ("COREVIDEO_SHELL_TAB_SNAPSHOT", false), (ShippedHelpers.printVariable, true),
    ]

    /// Runs THIS binary in each child-runnable mode with HOME, CFFIXED_USER_HOME and TMPDIR pointing at fresh
    /// folders, and requires the fake home to stay empty and an owned state root to be removed on exit.
    private static func testStateRootChildrenFakeHome() {
        let fm = FileManager.default
        // Every entry point ShellApp.init reads is listed above and decided non-interactive.
        if let app = repoFile("mac-shell/Sources/CoreVideoProShell/ShellApp.swift").flatMap({ String(data: $0, encoding: .utf8) }),
           let regex = try? NSRegularExpression(pattern: #"\["(COREVIDEO_SHELL_[A-Z_]+)"\]"#) {
            let read = Set(regex.matches(in: app, range: NSRange(app.startIndex..., in: app)).compactMap {
                Range($0.range(at: 1), in: app).map { String(app[$0]) } })
            let listed = Set(shellAppEntryPoints.map(\.variable))
            expect(read.isSubset(of: listed), "every ShellApp entry point is listed: missing \(read.subtracting(listed).sorted())")
            for variable in listed {
                let env = [variable: "/tmp/x"]
                let args = variable == ShippedHelpers.printVariable ? ["/x", ShippedHelpers.printFlag] : ["/x"]
                expect(StateRoot.decide(environment: env, arguments: args, home: "/Users/op", temporaryDirectory: "/t/", pid: 1).isolated,
                       "\(variable) runs on an isolated state root")
            }
        } else {
            expect(false, "ShellApp.swift is readable")
        }
        let base = NSTemporaryDirectory() + "cvp-state-root-test-\(UUID().uuidString)"
        defer { try? fm.removeItem(atPath: base) }
        let binary = URL(fileURLWithPath: CommandLine.arguments[0]).resolvingSymlinksInPath().path
        let modes: [(String, [String: String], [String])] = [
            ("self-check", ["COREVIDEO_SHELL_SELFCHECK": "1"], []),
            ("print mode", [ShippedHelpers.printVariable: "1"], [ShippedHelpers.printFlag]),
            ("self-check, explicit root", ["COREVIDEO_SHELL_SELFCHECK": "1", StateRoot.overrideVariable: base + "/given"], []),
        ]
        for (what, extra, args) in modes {
            let home = base + "/\(what.replacingOccurrences(of: " ", with: "-"))-home", tmp = base + "/\(what.replacingOccurrences(of: " ", with: "-"))-tmp/"
            try? fm.createDirectory(atPath: home, withIntermediateDirectories: true)
            try? fm.createDirectory(atPath: tmp, withIntermediateDirectories: true)
            if extra[StateRoot.overrideVariable] != nil { try? fm.createDirectory(atPath: base + "/given", withIntermediateDirectories: true) }
            var env = ["HOME": home, "CFFIXED_USER_HOME": home, "TMPDIR": tmp, "PATH": "/usr/bin:/bin:/usr/sbin:/sbin",
                       "USER": ProcessInfo.processInfo.userName]
            env.merge(extra) { $1 }
            let process = Process()
            process.executableURL = URL(fileURLWithPath: binary)
            process.arguments = args
            process.environment = env
            process.currentDirectoryURL = URL(fileURLWithPath: "/")
            process.standardOutput = FileHandle.nullDevice
            process.standardError = FileHandle.nullDevice
            do { try process.run() } catch { expect(false, "\(what): could not start the child: \(error)"); continue }
            let deadline = Date().addingTimeInterval(120)
            while process.isRunning && Date() < deadline { usleep(50_000) }
            if process.isRunning { process.terminate(); expect(false, "\(what): the child did not exit in 120 s"); continue }
            expectEqual(process.terminationStatus, 0, "\(what): the child exits 0")
            let left = (fm.enumerator(atPath: home)?.allObjects as? [String]) ?? []
            expect(left.isEmpty, "\(what): nothing was created under the fake home: \(left.prefix(5))")
            let owned = ((try? fm.contentsOfDirectory(atPath: tmp)) ?? []).filter { $0.hasPrefix("corevideo-shell-harness-") }
            expect(owned.isEmpty, "\(what): the owned state root was removed on exit: \(owned)")
        }
    }

    private static func testStateRootScriptsPassARoot() {
        guard let script = repoFile("scripts/build-macos-shell-release-config.sh").flatMap({ String(data: $0, encoding: .utf8) }),
              let ci = repoFile(".github/workflows/ci.yml").flatMap({ String(data: $0, encoding: .utf8) }) else {
            expect(false, "the verify script and ci.yml are readable"); return
        }
        expect(script.contains(StateRoot.overrideVariable) && script.contains("CFFIXED_USER_HOME"),
               "the verify script runs the binary with an explicit state root and a fake home")
        for step in ["COREVIDEO_SHELL_TESTS=1 mac-shell/.build/release/CoreVideoProShell",
                     "COREVIDEO_SHELL_SELFCHECK=1 mac-shell/.build/release/CoreVideoProShell",
                     "build-macos-shell-release-config.sh --scratch-path"] {
            guard let line = ci.components(separatedBy: "\n").first(where: { $0.contains(step) }) else {
                expect(false, "ci.yml runs \(step)"); continue
            }
            expect(line.contains(StateRoot.overrideVariable), "the CI step passes an explicit state root: \(line.trimmingCharacters(in: .whitespaces))")
        }
    }

    /// The single choke point: no non-test shell source spells the operator's real Application Support or
    /// Logs folder except StateRoot.swift, and the derived real-folder constants are used only by the
    /// isolation checks (never as a read/write target).
    private static func testStateRootSingleChokePoint() {
        let dir = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent()
        let files = ((try? FileManager.default.contentsOfDirectory(atPath: dir.path)) ?? [])
            .filter { $0.hasSuffix(".swift") && !$0.hasPrefix("ShellTests") && !$0.contains("Tests") }
        var spelled: [String] = [], realUses: [String] = []
        for name in files {
            guard let text = try? String(contentsOf: dir.appendingPathComponent(name), encoding: .utf8) else { continue }
            for (index, raw) in text.components(separatedBy: "\n").enumerated() {
                let line = raw.trimmingCharacters(in: .whitespaces)
                if line.hasPrefix("//") { continue }
                let at = "\(name):\(index + 1) \(line)"
                if name != "StateRoot.swift",
                   line.contains("Library/Application Support") || line.contains("Library/Logs")
                    || line.contains("applicationSupportDirectory") || line.contains(".libraryDirectory")
                    || line.contains("expandingTildeInPath") || line.contains(".cachesDirectory")
                    || line.contains("Library/Preferences") || line.contains("NSSearchPathForDirectoriesInDomains") {
                    spelled.append(at)
                }
                let usesReal = line.range(of: #"\.(realPath|realRoot|realDirectory|realApplicationSupport|realLogs)\b"#, options: .regularExpression) != nil
                if usesReal && !line.contains("static let real") && name != "StateRoot.swift" { realUses.append(at) }
            }
        }
        expect(spelled.isEmpty, "only StateRoot.swift spells the real folders: \(spelled)")
        expect(realUses.allSatisfy { $0.hasPrefix("ShellPrefs.swift:")
                   && ($0.contains("realPath: ShellPrefs.realPath") || $0.contains("realDirectory: ShowFilePaths.realDirectory")) },
               "the real-folder constants are used only by the harness isolation checks: \(realUses)")
    }

    /// An AppModel created inside a test case (not only the harness's own) resolves every file it persists
    /// through the same static paths, so it is isolated too: its grade store, prefs and graphics document.
    @MainActor
    private static func testStateRootModelInsideATest() {
        let model = AppModel()
        let root = StateRoot.current
        expect(root.isolated, "this run is isolated")
        expectEqual(model.sourceGrades.filePathForTesting, SourceGradeFile.path, "the model's grade store uses SourceGradeFile.path")
        expect(model.sourceGrades.filePathForTesting.hasPrefix(root.applicationSupport), "inside the state root: \(model.sourceGrades.filePathForTesting)")
        expect(!model.sourceGrades.filePathForTesting.hasPrefix(StateRoot.realApplicationSupport), "never the real grades file")
        expect(ShellPrefs.path.hasPrefix(root.applicationSupport), "prefs inside the state root")
    }

    /// COREVIDEO_SHELL_TESTS children with a filter covering the Grade menu action and the grade store, against a
    /// fake HOME/CFFIXED_USER_HOME/TMPDIR: nothing may appear under the fake home. (A filter never includes the
    /// state-root cases, so a child does not recurse.)
    private static func testStateRootFilteredTestChildren() {
        let fm = FileManager.default
        let base = NSTemporaryDirectory() + "cvp-state-root-tests-\(UUID().uuidString)"
        defer { try? fm.removeItem(atPath: base) }
        let binary = URL(fileURLWithPath: CommandLine.arguments[0]).resolvingSymlinksInPath().path
        for filter in ["menu-source", "menu-int", "grade/"] {
            let tag = filter.replacingOccurrences(of: "/", with: "")
            let home = base + "/\(tag)-home", tmp = base + "/\(tag)-tmp/"
            try? fm.createDirectory(atPath: home, withIntermediateDirectories: true)
            try? fm.createDirectory(atPath: tmp, withIntermediateDirectories: true)
            let process = Process()
            process.executableURL = URL(fileURLWithPath: binary)
            process.environment = ["HOME": home, "CFFIXED_USER_HOME": home, "TMPDIR": tmp, "PATH": "/usr/bin:/bin:/usr/sbin:/sbin",
                                   "USER": ProcessInfo.processInfo.userName, "COREVIDEO_SHELL_TESTS": "1",
                                   "COREVIDEO_SHELL_TESTS_FILTER": filter]
            process.currentDirectoryURL = URL(fileURLWithPath: "/")
            process.standardOutput = FileHandle.nullDevice
            process.standardError = FileHandle.nullDevice
            do { try process.run() } catch { expect(false, "\(filter): could not start the child: \(error)"); continue }
            let deadline = Date().addingTimeInterval(600)
            while process.isRunning && Date() < deadline { usleep(100_000) }
            if process.isRunning { process.terminate(); expect(false, "\(filter): the child did not finish in 600 s"); continue }
            expectEqual(process.terminationStatus, 0, "\(filter): the filtered suite passes in the child")
            let left = (fm.enumerator(atPath: home)?.allObjects as? [String]) ?? []
            expect(left.isEmpty, "\(filter): nothing was created under the fake home: \(left.prefix(5))")
        }
    }

    /// realpath(3) (resolves /var -> /private/var, which NSString.resolvingSymlinksInPath does not).
    static func realPathForTest(_ path: String) -> String {
        var buffer = [CChar](repeating: 0, count: Int(PATH_MAX))
        return realpath(path, &buffer) != nil ? String(cString: buffer) : path
    }
}
