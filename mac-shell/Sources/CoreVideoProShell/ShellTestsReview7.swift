// Security review round 7: the shell side. Each case names the review item it covers.

import Foundation

extension ShellTests {
    static var review7Cases: [(String, () -> Void)] {
        [
            ("review7/1-the-shell-answers-its-build-policy-and-reports-both", testReview7BuildPolicy),
            ("review7/2-an-isolated-process-uses-an-in-memory-keychain-and-defaults", testReview7IsolatedKeychainAndDefaults),
            ("review7/2-only-state-root-touches-the-keychain-or-defaults", testReview7KeychainDefaultsChokePoint),
            ("review7/2-children-touch-no-keychain-and-no-defaults", testReview7ChildrenKeychainDefaults),
            ("review7/3-the-core-is-launched-only-when-its-signature-matches", testReview7CoreSignature),
            ("review7/3-background-refusal-logging-keeps-every-line", testReview7ConcurrentRefusalLog),
            ("review7/5-a-shipped-build-ignores-a-mode-variable-without-the-argument", testReview7NonInteractiveArgument),
            ("review7/5-a-shipped-build-never-reads-lan-control-from-the-environment", testReview7NoLanFromEnvironment),
            ("review7/6-the-state-root-override-is-resolved-and-a-refusal-is-an-error", testReview7StateRootOverride),
            ("review7/6-forwarded-locale-values-are-validated", testReview7LocaleValidation),
            ("review7/6-the-source-scan-also-flags-other-library-spellings", testReview7MoreLibrarySpellings),
            ("review7/7-quitting-never-rewrites-unchanged-grades", testReview7GradesFlushOnlyWhenDirty),
            // Last: nothing this whole run reached the system Keychain.
            ("review7/2-this-run-never-reached-the-system-keychain", testReview7NoSystemKeychainCalls),
        ]
    }

    // ── 1 ──────────────────────────────────────────────────────────────────────
    @MainActor
    private static func testReview7BuildPolicy() {
        expectEqual(ShellBuildPolicy.policy, "developer", "this harness run is a developer build")
        expect(ShellBuildPolicy.line.hasPrefix("CoreVideoProShell policy=developer"), "the answer line: \(ShellBuildPolicy.line)")
        expectEqual(ShellBuildPolicy.label("shipped"), "shipped build", "label")
        expectEqual(ShellBuildPolicy.label("developer"), "developer build", "label")
        expect(ShellBuildPolicy.label("").contains("unknown"), "no answer is unknown, never assumed")
        expectEqual(ShellBuildPolicy.corePolicy(snapshot: ["buildPolicy": ["policy": "shipped"]]), "shipped", "the core's answer from its snapshot")
        expectEqual(ShellBuildPolicy.corePolicy(snapshot: [:]), "", "no snapshot: no answer")
        guard let app = repoFile("mac-shell/Sources/CoreVideoProShell/ShellApp.swift").flatMap({ String(data: $0, encoding: .utf8) }),
              let answerAt = app.range(of: "ShellBuildPolicy.answerAndExitIfAsked()")?.lowerBound,
              let guardAt = app.range(of: "RepositoryHarness.refuseInReleaseBuild()")?.lowerBound else {
            expect(false, "ShellApp answers --corevideo-print-policy"); return
        }
        expect(answerAt < guardAt, "the policy is answered before anything else runs")
        let model = AppModel()
        let state = (try? JSONSerialization.jsonObject(with: model.supportBundleInput().shellStateJson)) as? JSONObject
        expectEqual(state?["shellBuild"] as? String, "developer build", "the support bundle states the shell's build")
        expect((state?["coreBuild"] as? String)?.contains("unknown") == true, "and the core's (unknown with no core running)")
        guard let diag = repoFile("mac-shell/Sources/CoreVideoProShell/Diagnostics.swift").flatMap({ String(data: $0, encoding: .utf8) }) else { return }
        expect(diag.contains("\"shell build\"") && diag.contains("\"core build\""), "Diagnostics shows both")
    }

    // ── 2 ──────────────────────────────────────────────────────────────────────
    private static func testReview7IsolatedKeychainAndDefaults() {
        expect(StateRoot.current.isolated, "this run is isolated")
        expect(IsolatedServices.keychainBackend(isolated: true) is MemoryKeychain, "isolated: in-memory Keychain")
        expect(IsolatedServices.keychainBackend(isolated: false) is SystemKeychain, "interactive: the login Keychain")
        expect(KeychainStore.defaultBackend is MemoryKeychain, "this process's default backend was decided isolated")
        ShellDefaults.set("probe-value", forKey: "review7.probe")
        expectEqual(ShellDefaults.string(forKey: "review7.probe"), "probe-value", "isolated defaults are readable in-process")
        expectEqual(UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)["ApplePersistenceIgnoreState"] as? String,
                    "YES", "window restoration state is neither read nor written")
    }

    private static func testReview7KeychainDefaultsChokePoint() {
        var offenders: [String] = []
        for (name, text) in shellSources() {
            for (index, raw) in text.components(separatedBy: "\n").enumerated() {
                let line = raw.trimmingCharacters(in: .whitespaces)
                if line.hasPrefix("//") { continue }
                if line.contains("UserDefaults.standard") && name != "StateRoot.swift" { offenders.append("\(name):\(index + 1)") }
                if line.contains("SecItem") && name != "KeychainStore.swift" { offenders.append("\(name):\(index + 1)") }
                if line.contains("@AppStorage") { offenders.append("\(name):\(index + 1)") }
            }
        }
        expect(offenders.isEmpty, "UserDefaults.standard only in StateRoot.swift, SecItem only in KeychainStore.swift: \(offenders)")
    }

    private static func testReview7ChildrenKeychainDefaults() {
        let fm = FileManager.default
        let base = NSTemporaryDirectory() + "cvp-review7-\(UUID().uuidString)"
        defer { try? fm.removeItem(atPath: base) }
        let binary = URL(fileURLWithPath: CommandLine.arguments[0]).resolvingSymlinksInPath().path
        let home = base + "/home", tmp = base + "/tmp/", state = base + "/state"
        let output = URL(fileURLWithPath: base + "/self-check.log")
        let process = Process()
        process.executableURL = URL(fileURLWithPath: binary)
        process.environment = ["HOME": home, "CFFIXED_USER_HOME": home, "TMPDIR": tmp, "PATH": "/usr/bin:/bin",
                               "COREVIDEO_STATE_ROOT": state,
                               "USER": ProcessInfo.processInfo.userName, "COREVIDEO_SHELL_SELFCHECK": "1"]
        process.currentDirectoryURL = URL(fileURLWithPath: "/")
        let finished = DispatchSemaphore(value: 0)
        process.terminationHandler = { _ in finished.signal() }
        do {
            for path in [home, tmp, state] { try fm.createDirectory(atPath: path, withIntermediateDirectories: true) }
            try Data().write(to: output)
            let log = try FileHandle(forWritingTo: output)
            defer { try? log.close() }
            process.standardOutput = log
            process.standardError = log
            try process.run()
            guard finished.wait(timeout: .now() + 15) == .success else {
                kill(process.processIdentifier, SIGKILL)
                _ = finished.wait(timeout: .now() + 2)
                expect(false, "the self-check child timed out")
                return
            }
            let text = try String(contentsOf: output, encoding: .utf8)
            expectEqual(process.terminationStatus, 0, "the self-check child passes")
            expect(text.contains("self-check: system keychain calls 0"), "the self-check reached no SecItem call: \(text.suffix(200))")
            let homeEntries = try fm.contentsOfDirectory(atPath: home)
            expect(homeEntries.isEmpty, "the child wrote nothing in its fake home: \(homeEntries)")
        } catch {
            expect(false, "child: \(error)")
        }
    }

    private static func testReview7NoSystemKeychainCalls() {
        expectEqual(SystemKeychain.callCount, 0, "no SecItem call in this whole isolated run")
    }

    // ── 3 ──────────────────────────────────────────────────────────────────────
    private static func testReview7CoreSignature() {
        let file = NSTemporaryDirectory() + "cvp-review7-core-\(UUID().uuidString)"
        FileManager.default.createFile(atPath: file, contents: Data("x".utf8))
        defer { try? FileManager.default.removeItem(atPath: file); HelperSignature.resetForTesting() }
        var checks = 0
        func configure(_ verdict: HelperSignature.Verdict, team: String? = "TEAM123456", shipped: Bool = true) {
            HelperSignature.resetForTesting()
            HelperSignature.shippedForTesting = shipped
            HelperSignature.selfCheck = { (team, 0) }
            let outcome: HelperSignature.Outcome = verdict == .valid ? .valid : verdict == .wrongTeam ? .wrongTeam
                : verdict == .unsigned ? .unsigned : .invalid
            HelperSignature.check = { _, expected in checks += 1; expect(expected == "TEAM123456", "requirement from the running team"); return outcome }
        }
        configure(.valid)
        expect(HelperSignature.refusal(path: file, helperName: "its media core") == nil, "valid: launched")
        expect(HelperSignature.refusal(path: file, helperName: "its media core") == nil, "valid again")
        expectEqual(checks, 1, "verified once per file identity")
        for verdict in [HelperSignature.Verdict.wrongTeam, .unsigned, .invalid] {
            configure(verdict)
            let status: Int64 = verdict == .wrongTeam ? Int64(errSecCSReqFailed) : verdict == .unsigned ? Int64(errSecCSUnsigned) : 0
            expectEqual(HelperSignature.refusal(path: file, helperName: "its media core"),
                        "CoreVideo Pro will not start its media core: its signature does not match this copy of CoreVideo Pro; reinstall CoreVideo Pro."
                        + " (code H-file-\(status))",
                        "\(verdict): refused with one sentence and its code")
        }
        configure(.valid)
        checks = 0
        _ = HelperSignature.refusal(path: file, helperName: "x")
        try? Data("changed".utf8).write(to: URL(fileURLWithPath: file))
        HelperSignature.check = { _, _ in checks += 1; return .wrongTeam }
        expect(HelperSignature.refusal(path: file, helperName: "x") != nil, "a file changed after verification is verified again and refused")
        expectEqual(checks, 2, "re-verified")
        // Swap DURING the check: the verified file is not the one at the path any more: refused, not cached.
        configure(.valid)
        checks = 0
        let other = file + ".other"
        FileManager.default.createFile(atPath: other, contents: Data("other".utf8))
        HelperSignature.check = { _, _ in
            checks += 1
            if checks == 1 { _ = rename(other, file) }  // an attacker swaps the file mid-verification
            return .valid
        }
        expect(HelperSignature.refusal(path: file, helperName: "x") != nil, "a file swapped during verification is refused")
        expect(HelperSignature.refusal(path: file, helperName: "x") == nil, "the next attempt verifies the new file afresh")
        expectEqual(checks, 2, "the swapped verdict was never cached")
        expect(HelperSignature.refusal(path: file, helperName: "x") == nil, "unchanged: cached")
        expectEqual(checks, 2, "one verification for an unchanged file")
        // The spawn site holds the verified file open and spawns its resolved path.
        configure(.valid)
        switch HelperSignature.acquire(path: file, helperName: "x") {
        case .success(let helper):
            expect(helper.descriptor >= 0, "the verified file is held open while it is spawned")
            expectEqual(helper.resolvedPath, realPathForTest(file), "the spawn uses the resolved path that was verified")
            helper.close()
        case .failure(let refusal): expect(false, "acquire refused a valid helper: \(refusal)")
        }
        // Review 8: fail closed. A shipped shell with no validated team (ad hoc, unsigned, framework error)
        // refuses every helper; only a developer build skips.
        configure(.valid, team: nil)
        expectEqual(HelperSignature.refusal(path: file, helperName: "x"),
                    "This copy of CoreVideo Pro is not signed by its developer and will not start its helpers; reinstall CoreVideo Pro. (code H-self-0)",
                    "shipped + no team: refused")
        expectEqual(HelperSignature.selfRefusal, HelperSignature.selfRefusalSentence(status: 0), "the print mode reports it")
        for bad in ["team123456", "TEAM12345", "TEAM\" or 1"] {
            configure(.valid, team: bad)
            expectEqual(HelperSignature.refusal(path: file, helperName: "x"), HelperSignature.selfRefusalSentence(status: 0),
                        "an implausible team never reaches a requirement: \(bad)")
            expect(HelperSignature.requirement(for: bad) == nil, "no requirement for \(bad)")
        }
        expectEqual(HelperSignature.requirement(for: "ABCDE12345"),
                    "anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists and "
                    + "certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"ABCDE12345\"",
                    "the Developer ID requirement")
        // One verification at a time per process: a second caller waits and uses the first result.
        configure(.valid)
        checks = 0
        let slowCheck: (String, String) -> HelperSignature.Outcome = { _, _ in checks += 1; usleep(150_000); return .valid }
        HelperSignature.check = slowCheck
        let group = DispatchGroup()
        for _ in 0..<2 { DispatchQueue.global().async(group: group) { _ = HelperSignature.refusal(path: file, helperName: "x") } }
        expect(group.wait(timeout: .now() + 5) == .success, "concurrent callers finish")
        expectEqual(checks, 1, "two concurrent callers: one verification")
        configure(.wrongTeam, team: nil, shipped: false)
        expect(HelperSignature.refusal(path: file, helperName: "x") == nil, "only a developer build skips the check")
        // Review 9: a stalled check is refused at its deadline with its own code.
        configure(.valid)
        HelperSignature.deadline = 0.2
        HelperSignature.check = { _, _ in usleep(2_000_000); return .valid }
        let started = Date()
        let timedOut = HelperSignature.refusal(path: file, helperName: "x")
        expect(timedOut?.hasSuffix("(code H-timeout-200)") == true, "refused at the deadline: \(timedOut ?? "nil")")
        expect(Date().timeIntervalSince(started) < 1.5, "at the deadline, not after the stall")
        expect(timedOut?.hasPrefix("CoreVideo Pro could not finish checking x in time") == true,
               "a timeout never claims the signature does not match")
        expect(HelperSignature.waitForAbandonedWorkers(5), "the stalled worker finishes and is uncounted")
        // Review 10, I1: a stalled SELF check refuses with H-timeout (stage self), is not cached, and is retried.
        configure(.valid)
        HelperSignature.deadline = 0.2
        HelperSignature.selfCheck = { usleep(800_000); return ("TEAM123456", 0) }
        expectEqual(HelperSignature.refusal(path: file, helperName: "x"),
                    "CoreVideo Pro could not finish checking its own signature in time and will not start its helpers yet; "
                    + "try again in a moment. (code H-timeout-200)", "a stalled self check refuses at the deadline")
        HelperSignature.selfCheck = { ("TEAM123456", 0) }
        expect(HelperSignature.refusal(path: file, helperName: "x") == nil, "the timed-out attempt was not cached: the next start checks again")
        HelperSignature.selfCheck = { (nil, -1) }
        expect(HelperSignature.refusal(path: file, helperName: "x") == nil, "a completed self check is cached")
        expect(HelperSignature.waitForAbandonedWorkers(5), "the stalled self check finishes")
        // Review 10, M4: at most 4 abandoned workers; a fifth check refuses at once.
        configure(.valid)
        for _ in 0..<HelperSignature.maxVerificationWorkers {
            if case .timedOut = HelperSignature.runWithDeadline(0.01, { usleep(600_000); return 0 }) {} else { expect(false, "expected a timeout") }
        }
        expectEqual(HelperSignature.abandonedWorkerCount, HelperSignature.maxVerificationWorkers, "four abandoned")
        let busyStart = Date()
        let busy = HelperSignature.refusal(path: file, helperName: "x")
        expect(busy?.hasSuffix("(code H-timeout-5000)") == false && busy?.hasSuffix("(code H-busy-4)") == true, "busy: \(busy ?? "nil")")
        expect(Date().timeIntervalSince(busyStart) < 0.3, "refused at once, no fifth thread")
        expect(HelperSignature.waitForAbandonedWorkers(5), "they finish and the count drops")
        expect(HelperSignature.refusal(path: file, helperName: "x") == nil, "checks run again")
        // A live worker reserves a slot even before its caller times out.
        let entered = DispatchSemaphore(value: 0)
        let release = DispatchSemaphore(value: 0)
        let checksInFlight = DispatchGroup()
        for _ in 0..<HelperSignature.maxVerificationWorkers {
            DispatchQueue.global().async(group: checksInFlight) {
                _ = HelperSignature.runWithDeadline(5, {
                    entered.signal()
                    _ = release.wait(timeout: .now() + 5)
                    return 0
                })
            }
        }
        for _ in 0..<HelperSignature.maxVerificationWorkers {
            expect(entered.wait(timeout: .now() + 2) == .success, "each worker starts before trying one more")
        }
        let excess = HelperSignature.runWithDeadline(0.2, { 0 })
        if case .busy(let count) = excess {
            expectEqual(count, HelperSignature.maxVerificationWorkers, "all worker slots are reserved")
        } else {
            expect(false, "a concurrent check cannot start a fifth worker")
        }
        for _ in 0..<HelperSignature.maxVerificationWorkers { release.signal() }
        expect(checksInFlight.wait(timeout: .now() + 5) == .success, "the reserved checks all finish")
        // Review 10, M5: one lock PER PATH, and a waiter behind a stalled check keeps one deadline.
        configure(.valid)
        let second = file + ".second"
        FileManager.default.createFile(atPath: second, contents: Data("y".utf8))
        defer { try? FileManager.default.removeItem(atPath: second) }
        HelperSignature.deadline = 0.6
        // The slow check signals once it is running (and so holds its path's lock): a fixed sleep let a
        // loaded CI runner start the main thread's call first, which then checked uncontended and passed.
        let stalledEntered = DispatchSemaphore(value: 0)
        HelperSignature.check = { path, _ in if path.hasSuffix(".second") { return .valid }; stalledEntered.signal(); usleep(450_000); return .valid }
        let stalledGroup = DispatchGroup()
        DispatchQueue.global().async(group: stalledGroup) { _ = HelperSignature.refusal(path: file, helperName: "x") }
        expect(stalledEntered.wait(timeout: .now() + 5) == .success, "the slow check is running")
        let otherStart = Date()
        expect(HelperSignature.refusal(path: second, helperName: "y") == nil, "another path is not blocked by a slow check")
        expect(Date().timeIntervalSince(otherStart) < 0.3, "per-path lock: no wait on another file's check")
        expect(stalledGroup.wait(timeout: .now() + 5) == .success, "the stalled path finishes")
        configure(.valid)
        HelperSignature.deadline = 0.4
        let firstEntered = DispatchSemaphore(value: 0)
        HelperSignature.check = { _, _ in firstEntered.signal(); usleep(300_000); return .valid }
        let waiterGroup = DispatchGroup()
        DispatchQueue.global().async(group: waiterGroup) { _ = HelperSignature.refusal(path: file, helperName: "x") }
        expect(firstEntered.wait(timeout: .now() + 5) == .success, "the first caller's check is running")
        try? Data("changed again".utf8).write(to: URL(fileURLWithPath: file))  // force the waiter to check afresh
        let waiterStart = Date()
        let waiterRefusal = HelperSignature.refusal(path: file, helperName: "x")
        expect(waiterRefusal?.hasSuffix("(code H-timeout-400)") == true, "waiting and checking share one deadline")
        expect(Date().timeIntervalSince(waiterStart) < 0.75, "wait + check share one deadline")
        expect(waiterGroup.wait(timeout: .now() + 5) == .success, "the first caller finishes")
        expect(HelperSignature.waitForAbandonedWorkers(5), "no worker left behind")
        // The log line: stage, OSStatus number and text, bundle-relative name (never a home path).
        let line = HelperSignature.logLine(stage: "file", status: Int64(errSecCSReqFailed),
                                           path: "/Users/x/Applications/CoreVideo Pro.app/Contents/Resources/corevideo-native")
        expect(line.hasPrefix("helper-signature: refused stage=file status=-67050 (") && line.hasSuffix(" helper=CoreVideo Pro.app/Contents/Resources/corevideo-native")
               && !line.contains("/Users/"), "one line: \(line)")
        // The seam can only make a developer build stricter, never a shipped build looser.
        expect(sources0().first { $0.name == "HelperSignature.swift" }?.text
                .contains("static var shipped: Bool { RepositoryHarness.isReleaseBuild || (shippedForTesting ?? false) }") == true,
               "shipped = release || seam")
        expect(sources0().first { $0.name == "HelperSignature.swift" }?.text.contains("static let runningTeam") == false,
               "the self check is never a once-only static (it runs under the deadline)")
        expect(sources0().first { $0.name == "ShellApp.swift" }?.text.contains("HelperSignature.warmTeamInBackground()") == true,
               "the team is warmed off the main thread at launch")
        configure(.valid)
        checks = 0
        let directory = URL(fileURLWithPath: file).deletingLastPathComponent().path
        expect(HelperSignature.refusal(path: directory, helperName: "directory")?.hasSuffix("(code H-file-\(EINVAL))") == true,
               "a non-regular helper is refused before verification")
        expectEqual(checks, 0, "directories do not reach the signature checker")
        // A cache-only probe returns a live descriptor or a refusal without starting a check.
        configure(.valid)
        checks = 0
        expect(HelperSignature.acquireCached(path: file, helperName: "x") == nil, "no cached team or verdict yet")
        expectEqual(checks, 0, "a cache-only miss never verifies")
        expect(HelperSignature.refusal(path: file, helperName: "x") == nil, "warm the valid verdict on the full path")
        switch HelperSignature.acquireCached(path: file, helperName: "x") {
        case .success(let helper):
            expect(helper.descriptor >= 0 && fcntl(helper.descriptor, F_GETFD) >= 0, "the cached result holds the verified file open")
            expectEqual(helper.resolvedPath, realPathForTest(file), "the cached result uses the verified path")
            helper.close()
        default: expect(false, "warm valid verdict returns the verified file")
        }
        expectEqual(checks, 1, "the cache-only probe reused the existing verdict")
        configure(.wrongTeam)
        _ = HelperSignature.refusal(path: file, helperName: "x")
        func refusalLogCount() -> Int {
            ShellLog.harnessLines.filter {
                $0.hasPrefix("helper-signature: refused stage=file") && $0.hasSuffix(" helper=" + HelperSignature.displayName(file))
            }.count
        }
        let logsBeforeCachedRefusal = refusalLogCount()
        if case .failure(let failure)? = HelperSignature.acquireCached(path: file, helperName: "x") {
            expect(failure.sentence.hasSuffix("(code H-file-\(errSecCSReqFailed))"), "cached refusal preserves the error code")
        } else {
            expect(false, "warm invalid verdict refuses")
        }
        expectEqual(refusalLogCount(), logsBeforeCachedRefusal + 1, "a cached refusal emits one structured log line")
        // Review 10: the join status while the core checks the engine (past 2 s), and during the one retry.
        var tracker = ZoomJoinStatusTracker()
        tracker.beginJoin(signedIn: true)
        let joining = tracker.line
        tracker.observe(["meetingState": "idle", "engineCheck": "checking"])
        expectEqual(tracker.line, "Checking the Zoom engine…", "a long check shows even with a join in flight")
        tracker.observe(["meetingState": "idle", "engineCheck": "retrying"])
        expectEqual(tracker.line, "Checking the Zoom engine is taking longer than usual; trying again.", "the retry says so")
        tracker.observe(["meetingState": "idle"])
        expectEqual(tracker.line, joining, "the check ended: back to the join line")
        tracker.observe(["meetingState": "idle", "engineCheck": "checking"])
        tracker.joinAnswered(["meetingState": "error", "warnings": ["CoreVideo Pro could not finish checking x in time and has not started it; try again in a moment. (code H-timeout-15000)"]])
        expect(tracker.line.hasSuffix("(code H-timeout-15000)"), "a second timeout ends in the refusal with its code: \(tracker.line)")
        // The launch site and the probe go through it.
        let sources = shellSources()
        expect(sources.first { $0.name == "MediaCoreBridge.swift" }?.text.contains("HelperSignature.acquire(path: corePath") == true,
               "the core launch checks the signature (on the bridge's state queue)")
        expect(sources.first { $0.name == "CameraExtensionActivation.swift" }?.text.contains("HelperSignature.acquire(path:") == true,
               "the camera probe checks it too and spawns the resolved, verified path (review 8, M4)")
        expect(sources.first { $0.name == "ShippedHelpers.swift" }?.text.contains("\"signature: \"") == true,
               "the print mode states the self check (the verify step asserts the refusal on an unsigned build)")
        guard let diag = sources.first(where: { $0.name == "Diagnostics.swift" })?.text else { return }
        expect(diag.contains("ShellEnvironment.controlTokenNotice"), "Diagnostics states when a control token is in force (never the token)")
        expectEqual(ShellEnvironment.controlTokenNotice(["COREVIDEO_CONTROL_TOKEN": "secret-value"]),
                    "Remote control requires a token (set in the environment).", "the token line")
        expect(ShellEnvironment.controlTokenNotice([:]) == nil && ShellEnvironment.controlTokenNotice(["COREVIDEO_CONTROL_TOKEN": "  "]) == nil,
               "no line without a token")
    }

    private static func testReview7ConcurrentRefusalLog() {
        let prefix = "review7 concurrent log "
        DispatchQueue.concurrentPerform(iterations: 32) { index in ShellLog.write(prefix + String(index)) }
        let written = ShellLog.harnessLines.filter { $0.hasPrefix(prefix) }
        expectEqual(Set(written), Set((0..<32).map { prefix + String($0) }), "the log kept every concurrent write")
    }

    // ── 5 ──────────────────────────────────────────────────────────────────────
    private static func testReview7NonInteractiveArgument() {
        let arg = ShellEnvironment.noninteractiveArgument
        let env = ["COREVIDEO_SHELL_SELFCHECK": "1", "COREVIDEO_SHELL_TESTS": "1", "COREVIDEO_SHELL_EXPORT_BUNDLE": "/x",
                   "COREVIDEO_SHELL_FOOTER_SNAPSHOT": "/x", "COREVIDEO_SHELL_TAB_SNAPSHOT_WIDTHS": "1", "HOME": "/Users/op"]
        let shippedNoArg = ShellEnvironment.filtered(env, isRelease: true, arguments: ["/App/CoreVideoProShell"])
        expectEqual(shippedNoArg, ["HOME": "/Users/op"], "shipped, no argument: every mode variable is ignored (the app opens)")
        let shippedArg = ShellEnvironment.filtered(env, isRelease: true, arguments: ["/App/CoreVideoProShell", arg])
        expectEqual(shippedArg, env, "shipped, with the argument: the modes run (and the harnesses are refused)")
        expectEqual(ShellEnvironment.filtered(env, isRelease: false, arguments: ["/x"]), env, "developer: unchanged")
        let printOnly = ShellEnvironment.filtered([ShippedHelpers.printVariable: "1"], isRelease: true, arguments: ["/x", ShippedHelpers.printFlag])
        expectEqual(printOnly[ShippedHelpers.printVariable], "1", "the print mode's own flag is its argument")
        let lines = ShellEnvironment.ignoredLines(env, isRelease: true, arguments: ["/x"])
        expectEqual(lines.count, 1, "one log line: \(lines)")
        expect(lines.first.map { $0.contains("COREVIDEO_SHELL_SELFCHECK") && $0.contains(arg) } ?? false, "naming what was ignored and why")
        expect(RepositoryHarness.refusal(environment: shippedNoArg, isRelease: true) == nil, "no refusal: the shipped app opens")
        expect(RepositoryHarness.refusal(environment: shippedArg, isRelease: true) != nil, "with the argument the harness is refused")
        expect(!StateRoot.isNonInteractive(environment: shippedNoArg, arguments: ["/x"]), "and the state root stays interactive")
    }

    private static func testReview7NoLanFromEnvironment() {
        let env = ["COREVIDEO_HTTP_LAN": "1", "COREVIDEO_CONTROL_TOKEN": "t", "COREVIDEO_OSC_LAN": "1",
                   "COREVIDEO_OSC_TRUSTED_NETWORK": "1", "COREVIDEO_HTTP_PORT": "9999", "COREVIDEO_OSC_PORT": "9998"]
        let shipped = ShellEnvironment.filtered(env, isRelease: true, arguments: ["/x"])
        expectEqual(shipped, ["COREVIDEO_CONTROL_TOKEN": "t"],
                    "shipped: no LAN or port variable is read, but a configured token is kept (it only tightens)")
        expectEqual(ShellEnvironment.filtered(env, isRelease: false, arguments: ["/x"]), env, "developer: unchanged")
        let notice = ShellEnvironment.lanNotice(env, isRelease: true)
        expectEqual(notice, "COREVIDEO_HTTP_LAN, COREVIDEO_OSC_LAN were set, but this build listens on this Mac only (127.0.0.1); "
                    + "control from other computers needs a setting in a later version.", "the Diagnostics sentence")
        expect(ShellEnvironment.lanNotice(env, isRelease: false) == nil, "developer: no notice")
        expect(ShellEnvironment.lanNotice([:], isRelease: true) == nil, "nothing set: no notice")
        let options = ControlServerOptions.fromEnvironment(shipped)
        expect(options.host != "+", "the HTTP control server stays on loopback")
        expect(options.isLoopback, "loopback bind")
        expect(!ControlAuth.isAuthorized(token: options.authToken, authorization: nil, isWebSocketUpgrade: false, queryToken: nil),
               "with a token set, a loopback request without it is refused (nothing inherited may remove auth)")
        expect(ControlAuth.isAuthorized(token: options.authToken, authorization: "Bearer t", isWebSocketUpgrade: false, queryToken: nil),
               "and one with it is admitted")
        // Direction audit: every variable a shipped build drops must LOOSEN or redirect, never tighten.
        expect(!ShellEnvironment.droppedInShippedBuild.contains("COREVIDEO_CONTROL_TOKEN"), "the token is never dropped")
        for name in ShellEnvironment.droppedInShippedBuild {
            expect(ShellEnvironment.droppedDirection[name] != nil, "\(name) has a recorded direction")
            expect(ShellEnvironment.droppedDirection[name] != "tightens", "\(name) does not tighten security or privacy")
        }
    }

    // ── 6 ──────────────────────────────────────────────────────────────────────
    private static func testReview7StateRootOverride() {
        let fm = FileManager.default
        let base = realPathForTest(NSTemporaryDirectory()) + "/cvp-review7-root-\(UUID().uuidString)"
        let fakeHome = base + "/home"
        try? fm.createDirectory(atPath: fakeHome + "/Library/Application Support", withIntermediateDirectories: true)
        try? fm.createDirectory(atPath: base + "/given", withIntermediateDirectories: true)
        try? fm.createSymbolicLink(atPath: base + "/link-to-library", withDestinationPath: fakeHome + "/Library")
        defer { try? fm.removeItem(atPath: base) }
        let env = { (root: String) in ["COREVIDEO_SHELL_SELFCHECK": "1", StateRoot.overrideVariable: root] }
        let ok = StateRoot.decideChecked(environment: env(base + "/given"), arguments: ["/x"], home: fakeHome, temporaryDirectory: base + "/", pid: 1)
        expectEqual(ok.root?.applicationSupport, base + "/given", "an existing private folder is taken")
        for (what, path) in [("a symlink into the real Library", base + "/link-to-library/x"),
                             ("the real Library spelled in another case", fakeHome.uppercased() + "/LIBRARY/Application Support"),
                             ("a folder that does not exist", base + "/missing"), ("a relative path", "rel")] {
            let decision = StateRoot.decideChecked(environment: env(path), arguments: ["/x"], home: fakeHome, temporaryDirectory: base + "/", pid: 1)
            expect(decision.root == nil && decision.refusal?.contains("COREVIDEO_STATE_ROOT") == true,
                   "\(what) is refused with a sentence, never a silent temp fallback: \(decision)")
        }
        let interactive = StateRoot.decideChecked(environment: [StateRoot.overrideVariable: base + "/given"], arguments: ["/x"],
                                                  home: fakeHome, temporaryDirectory: base + "/", pid: 1)
        expect(interactive.root?.isolated == false, "an interactive launch ignores the override")
        expect(StateRoot.systemHome(isRelease: true) == CoreLaunchEnvironment.SystemIdentity.current.home,
               "shipped builds take the real root from the user database home")
        expect(StateRoot.current.applicationSupport.range(of: #"corevideo-shell-harness-\d+-[A-Za-z0-9]{6,}$"#, options: .regularExpression) != nil
               || ShellEnvironment.current[StateRoot.overrideVariable] != nil,
               "an owned temp root is an unpredictable mkdtemp folder: \(StateRoot.current.applicationSupport)")
        if StateRoot.current.ownsDirectory {
            let mode = (try? fm.attributesOfItem(atPath: StateRoot.current.applicationSupport)[.posixPermissions] as? NSNumber)?.intValue
            expectEqual(mode, 0o700, "the owned root is private (0700)")
        }
        let proposed = StateRoot.decideChecked(environment: ["COREVIDEO_SHELL_SELFCHECK": "1"],
                                               arguments: ["/x"], home: fakeHome, temporaryDirectory: base + "/", pid: 17)
        let failed = StateRoot.prepare(proposed, makePrivateDirectory: { _ in nil })
        expect(failed.root == nil && failed.refusal?.contains("could not create a private state directory") == true,
               "failed temporary directory creation refuses startup without owning the proposed path")
        // Stale roots older than a day are swept at start; a fresh one stays.
        let stale = base + "/corevideo-shell-harness-1-OLDOLD", fresh = base + "/corevideo-shell-harness-2-NEWNEW"
        try? fm.createDirectory(atPath: stale, withIntermediateDirectories: true)
        try? fm.createDirectory(atPath: fresh, withIntermediateDirectories: true)
        try? fm.setAttributes([.modificationDate: Date().addingTimeInterval(-2 * 86_400)], ofItemAtPath: stale)
        StateRoot.sweepStaleRoots(in: base + "/", keeping: "")
        expect(!fm.fileExists(atPath: stale) && fm.fileExists(atPath: fresh), "only the stale root is swept")
    }

    private static func testReview7LocaleValidation() {
        let inherited = ["LANG": "en_US.UTF-8", "LC_ALL": "de_DE@euro", "LC_CTYPE": "$(touch /tmp/x)",
                         "__CF_USER_TEXT_ENCODING": "0x1F5:0x0:0x0", "LC_TIME": String(repeating: "a", count: 200), "USER": "op"]
        let env = CoreLaunchEnvironment.coreEnvironment(inherited: inherited, helpers: ShellPaths.Paths(), zoomPublicAppKey: nil,
                                                        system: .init(home: "/Users/op", temporaryDirectory: "/t/"), isRelease: true)
        expectEqual(env["LANG"], "en_US.UTF-8", "an ordinary locale is forwarded")
        expectEqual(env["LC_ALL"], "de_DE@euro", "with a modifier too")
        expectEqual(env["__CF_USER_TEXT_ENCODING"], "0x1F5:0x0:0x0", "the CF encoding is forwarded")
        expect(env["LC_CTYPE"] == nil, "shell syntax in a locale value is dropped")
        expect(env["LC_TIME"] == nil, "an over-long locale value is dropped")
    }

    private static func testReview7MoreLibrarySpellings() {
        var offenders: [String] = []
        for (name, text) in shellSources() where name != "StateRoot.swift" {
            for (index, raw) in text.components(separatedBy: "\n").enumerated() {
                let line = raw.trimmingCharacters(in: .whitespaces)
                if line.hasPrefix("//") { continue }
                for spelling in ["expandingTildeInPath", ".cachesDirectory", "Library/Preferences", "NSSearchPathForDirectoriesInDomains"]
                    where line.contains(spelling) {
                    offenders.append("\(name):\(index + 1) \(spelling)")
                }
            }
        }
        expect(offenders.isEmpty, "no other spelling of a user Library folder outside StateRoot.swift: \(offenders)")
        guard let scan = repoFile("mac-shell/Sources/CoreVideoProShell/ShellTestsStateRoot.swift").flatMap({ String(data: $0, encoding: .utf8) }) else { return }
        expect(scan.contains("expandingTildeInPath") && scan.contains("NSSearchPathForDirectoriesInDomains"), "the choke-point scan lists them")
    }

    // ── 7 ──────────────────────────────────────────────────────────────────────
    @MainActor
    private static func testReview7GradesFlushOnlyWhenDirty() {
        let fm = FileManager.default
        let dir = NSTemporaryDirectory() + "cvp-review7-grades-\(UUID().uuidString)"
        try? fm.createDirectory(atPath: dir, withIntermediateDirectories: true)
        defer { try? fm.removeItem(atPath: dir) }
        let path = dir + "/source-grades.json"
        var file = SourceGradeFile()
        _ = file.remember(SourceColorGrade(lut: "none", exposure: 3), key: "capture:cam-1")
        try? file.save(to: path)
        try? file.save(to: path)  // a .bak exists, as on an operator's Mac
        func identity(_ p: String) -> String {
            guard let a = try? fm.attributesOfItem(atPath: p) else { return "missing" }
            return "\(a[.systemFileNumber] ?? 0)-\((a[.modificationDate] as? Date)?.timeIntervalSince1970 ?? 0)"
        }
        let primary = identity(path), backup = identity(path + ".bak")
        let store = SourceGradeStore(send: { _ in [:] }, filePath: path, saveDelay: 60)
        expect(store.flush(), "a clean quit reports success")
        expectEqual(identity(path), primary, "an unchanged file is not rewritten on quit")
        expectEqual(identity(path + ".bak"), backup, "and its good .bak is not replaced with an identical copy")
        var roi = GradeScopeRoi()
        roi.enabled = true; roi.x = 0.1; roi.y = 0.1; roi.width = 0.2; roi.height = 0.2
        store.rememberScopeRegion(roi, key: "capture:cam-1")
        expect(store.flush(), "a dirty store writes on quit")
        expect(identity(path) != primary, "the changed file is written")
        guard let model = repoFile("mac-shell/Sources/CoreVideoProShell/AppModel.swift").flatMap({ String(data: $0, encoding: .utf8) }) else { return }
        expect(model.contains("let gradesSaved = sourceGrades.flush()"), "quit still flushes (now dirty-only)")
    }

    private static func sources0() -> [(name: String, text: String)] { shellSources() }
}
