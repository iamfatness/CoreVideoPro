// A shipped (COREVIDEO_RELEASE) build refuses every harness that needs the source checkout
// (RepositoryHarness.swift). These run in the developer build against the pure decision and the
// sources; scripts/build-macos-shell-release-config.sh --verify runs the real release binary.

import Foundation

extension ShellTests {
    static var releaseGuardCases: [(String, () -> Void)] {
        [
            ("release-guard/every-entry-point-is-refused-in-a-release-build", testReleaseGuardRefusesEveryEntryPoint),
            ("release-guard/repository-free-entry-points-still-run", testReleaseGuardKeepsRepositoryFreeEntryPoints),
            ("release-guard/developer-builds-are-unchanged", testReleaseGuardDeveloperBuildsUnchanged),
            ("release-guard/the-guard-runs-before-any-harness", testReleaseGuardRunsFirst),
            ("release-guard/checkout-source-never-yields-a-path-in-release", testReleaseGuardCheckoutSourceRelease),
            ("release-guard/every-fixture-writer-is-an-entry-point", testReleaseGuardEveryWriterIsAnEntryPoint),
            ("release-guard/the-release-verify-script-covers-every-entry-point", testReleaseGuardScriptCoversEveryEntryPoint),
            ("release-guard/no-filepath-outside-checkout-source", testReleaseGuardNoFilePathOutsideCheckoutSource),
            ("release-guard/snapshot-harnesses-are-refused-in-a-release-build", testReleaseGuardSnapshotHarnesses),
            ("release-guard/shipped-fonts-come-only-from-the-bundle", testReleaseGuardFontDirectories),
        ]
    }

    private static func releaseGuardEnv(_ entry: String) -> String {
        entry.hasSuffix("*") ? String(entry.dropLast()) + "_WIDTHS" : entry
    }

    private static func testReleaseGuardRefusesEveryEntryPoint() {
        expect(RepositoryHarness.entryPoints.count >= 6, "the entry points are listed")
        for entry in RepositoryHarness.entryPoints {
            for variable in Set([releaseGuardEnv(entry.variable), entry.variable.replacingOccurrences(of: "*", with: "")]) {
                let line = RepositoryHarness.refusal(environment: [variable: "1"], isRelease: true)
                expect(line != nil, "\(variable) is refused in a release build")
                expect(line.map { !$0.contains("\n") && $0.contains(variable) && $0.contains("exit 2") } ?? false,
                       "one plain line naming \(variable): \(line ?? "nil")")
            }
        }
        expect(RepositoryHarness.refusal(environment: ["COREVIDEO_SHELL_TESTS": "1", "COREVIDEO_SHELL_SELFCHECK": "1"], isRelease: true) != nil,
               "a repository harness is refused even next to the self-check")
    }

    private static func testReleaseGuardKeepsRepositoryFreeEntryPoints() {
        for variable in ["COREVIDEO_SHELL_SELFCHECK", "COREVIDEO_SHELL_EXPORT_BUNDLE", "COREVIDEO_HTTP_PORT", "COREVIDEO_SHELL_TAB"] {
            expect(RepositoryHarness.refusal(environment: [variable: "1"], isRelease: true) == nil, "\(variable) still runs in a release build")
        }
        expect(RepositoryHarness.refusal(environment: [:], isRelease: true) == nil, "an ordinary launch is not refused")
    }

    private static func testReleaseGuardDeveloperBuildsUnchanged() {
        for entry in RepositoryHarness.entryPoints {
            expect(RepositoryHarness.refusal(environment: [releaseGuardEnv(entry.variable): "1"], isRelease: false) == nil,
                   "\(entry.variable) runs in a developer build")
        }
        expect(!RepositoryHarness.isReleaseBuild, "this harness run is a developer build")
    }

    private static func testReleaseGuardRunsFirst() {
        guard let source = repoFile("mac-shell/Sources/CoreVideoProShell/ShellApp.swift").flatMap({ String(data: $0, encoding: .utf8) }),
              let guardAt = source.range(of: "RepositoryHarness.refuseInReleaseBuild()")?.lowerBound else {
            expect(false, "ShellApp.swift calls RepositoryHarness.refuseInReleaseBuild()"); return
        }
        for harness in ["ShellTests.runAndExit()", "DiagnosticsSelfCheck.runAndExit()", "GraphicsLayoutSnapshot.runAndExit",
                        "TabSnapshotHarness.runAndExit", "FooterSnapshotHarness.runAndExit", "DesignFonts.register()"] {
            guard let at = source.range(of: harness)?.lowerBound else { expect(false, "ShellApp.swift starts \(harness)"); continue }
            expect(guardAt < at, "the release guard runs before \(harness)")
        }
    }

    private static func testReleaseGuardCheckoutSourceRelease() {
        guard let source = repoFile("mac-shell/Sources/CoreVideoProShell/CheckoutSource.swift").flatMap({ String(data: $0, encoding: .utf8) }),
              let release = source.components(separatedBy: "#if COREVIDEO_RELEASE").dropFirst().first?.components(separatedBy: "#else").first else {
            expect(false, "CheckoutSource.swift has a release branch"); return
        }
        expect(release.contains("refuseAndExit"), "the release CheckoutSource refuses and exits")
        expect(!release.contains("\"\""), "the release CheckoutSource never answers \"\" (that is the current working directory)")
    }

    /// A harness that writes into the checkout is a repository entry point by definition: every
    /// COREVIDEO_WRITE_* / COREVIDEO_REWRITE_* variable a Swift source reads must be refused in a release build.
    private static func testReleaseGuardEveryWriterIsAnEntryPoint() {
        let dir = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent()
        let files = (try? FileManager.default.contentsOfDirectory(atPath: dir.path))?.filter { $0.hasSuffix(".swift") } ?? []
        expect(files.count > 50, "the shell sources are readable (\(files.count))")
        guard let pattern = try? NSRegularExpression(pattern: #"environment\["(COREVIDEO_(?:RE)?WRITE_[A-Z_]+)"\]"#) else { return }
        var writers = Set<String>()
        for file in files {
            guard let text = try? String(contentsOf: dir.appendingPathComponent(file), encoding: .utf8) else { continue }
            for match in pattern.matches(in: text, range: NSRange(text.startIndex..., in: text)) {
                if let r = Range(match.range(at: 1), in: text) { writers.insert(String(text[r])) }
            }
        }
        expect(writers.count >= 2, "the fixture writers were found (\(writers.sorted()))")
        for writer in writers {
            expect(RepositoryHarness.refusal(environment: [writer: "1"], isRelease: true) != nil, "\(writer) is refused in a release build")
        }
    }

    private static func testReleaseGuardScriptCoversEveryEntryPoint() {
        guard let script = repoFile("scripts/build-macos-shell-release-config.sh").flatMap({ String(data: $0, encoding: .utf8) }) else {
            expect(false, "scripts/build-macos-shell-release-config.sh is readable"); return
        }
        for entry in RepositoryHarness.entryPoints {
            expect(script.contains(releaseGuardEnv(entry.variable)), "the release verify runs \(releaseGuardEnv(entry.variable)) against the release binary")
        }
    }

    /// `#filePath` cannot be remapped out of a binary and is the current working directory's stand-in nowhere:
    /// the only use is CheckoutSource.swift's developer branch. (A merge from main brought one in a test.)
    private static func testReleaseGuardNoFilePathOutsideCheckoutSource() {
        let sources = URL(fileURLWithPath: CheckoutSource.file()).deletingLastPathComponent().deletingLastPathComponent()
        guard let walker = FileManager.default.enumerator(at: sources, includingPropertiesForKeys: nil) else {
            expect(false, "mac-shell/Sources is readable"); return
        }
        var checked = 0
        for case let url as URL in walker where url.pathExtension == "swift" && url.lastPathComponent != "CheckoutSource.swift" {
            guard let text = try? String(contentsOf: url, encoding: .utf8) else { continue }
            checked += 1
            let code = text.components(separatedBy: "\n").filter { !$0.trimmingCharacters(in: .whitespaces).hasPrefix("//") }
            let file = "#" + "file"            // spelled apart so this file does not match itself
            let magic = file + "Path"
            // A bare `#file` is module-relative only under ConciseMagicFile (release flags); allowed solely as
            // the default argument of an assertion helper (`_ file: StaticString = #file`), whether a later
            // argument follows it or it is the last one. ONE check per file (not per line), naming each offence.
            let offences = code.filter { line in
                let bare = line.replacingOccurrences(of: "StaticString = " + file + ",", with: "")
                    .replacingOccurrences(of: "StaticString = " + file + ")", with: "")
                    .replacingOccurrences(of: file + "ID", with: "").replacingOccurrences(of: magic, with: "")
                return line.contains(magic) || bare.contains(file)
            }
            expect(offences.isEmpty, "\(url.lastPathComponent) uses \(magic) or a bare \(file) outside an assertion helper default "
                   + "(use CheckoutSource.file()): \(offences.prefix(3).map { $0.trimmingCharacters(in: .whitespaces) })")
        }
        expect(checked > 100, "the Swift sources were scanned (\(checked))")
    }

    /// The proof-shot harnesses write PNGs to an environment-given place with the operator's real prefs.
    /// No release script or operator document uses them, so a shipped build refuses them.
    private static func testReleaseGuardSnapshotHarnesses() {
        for variable in ["COREVIDEO_SHELL_SNAPSHOT", "COREVIDEO_SHELL_FOOTER_SNAPSHOT"] {
            expect(RepositoryHarness.refusal(environment: [variable: "/tmp/x.png"], isRelease: true) != nil, "\(variable) is refused in a release build")
            expect(RepositoryHarness.refusal(environment: [variable: "/tmp/x.png"], isRelease: false) == nil, "\(variable) runs in a developer build")
        }
    }

    /// A shipped build registers fonts only from its own bundle: no environment variable, no ~/Developer path.
    private static func testReleaseGuardFontDirectories() {
        expectEqual(DesignFonts.directories(resourcePath: "/Applications/CoreVideo Pro.app/Contents/Resources",
                                            repoRoot: "/Users/x/Developer/CoreVideoPro", isRelease: true),
                    ["/Applications/CoreVideo Pro.app/Contents/Resources/Fonts"], "release: the bundle only")
        expectEqual(DesignFonts.directories(resourcePath: nil, repoRoot: "/Users/x/Developer/CoreVideoPro", isRelease: true),
                    [], "release without a bundle: nothing, never the checkout")
        expectEqual(DesignFonts.directories(resourcePath: "/b/Resources", repoRoot: "/r", isRelease: false),
                    ["/b/Resources/Fonts", "/r/mac-shell/Resources/Fonts"], "developer: the bundle, then the checkout (unchanged)")
        guard let source = repoFile("mac-shell/Sources/CoreVideoProShell/DesignSystem.swift").flatMap({ String(data: $0, encoding: .utf8) }),
              let body = source.components(separatedBy: "static func register()").dropFirst().first?.components(separatedBy: "\n    }").first else {
            expect(false, "DesignFonts.register is readable"); return
        }
        expect(body.contains("directories(") && body.contains("RepositoryHarness.isReleaseBuild"), "register() goes through the pure decision")
    }
}
