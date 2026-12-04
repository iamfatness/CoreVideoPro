// Where this process keeps ALL its persistent state: prefs, source grades, the graphics document, the
// media bin, backup sets and the restore record (Application Support), the telemetry consent and crash
// offer store, support bundles, and the shell/core logs plus the crash reports it reads (Logs).
//
// ONE decision per process (`current`):
//   - an interactive launch (Finder, Dock, `open`, a bare binary with no harness variable): the
//     operator's real ~/Library/Application Support/CoreVideoPro and ~/Library/Logs;
//   - any non-interactive mode (COREVIDEO_SHELL_TESTS, COREVIDEO_SHELL_SELFCHECK, the print-helpers mode,
//     the headless COREVIDEO_SHELL_EXPORT_BUNDLE,
//     every repository harness and proof-shot mode in RepositoryHarness.entryPoints, the tab/graphics
//     snapshots): a fresh per-process temp folder, removed on exit, or the absolute folder named by
//     COREVIDEO_STATE_ROOT (the verify script and CI pass one; never inside the real ~/Library, and never
//     honoured for an interactive launch, where it would redirect the operator's data).
// Before this existed only TESTS/SELFCHECK/TAB/GRAPHICS isolated prefs; the footer and window proof
// shots built a real AppModel on the operator's real prefs (and could save them).

import Foundation

enum StateRoot {
    struct Root: Equatable, CustomStringConvertible {
        var applicationSupport: String
        var logs: String
        var isolated: Bool
        var ownsDirectory: Bool
        var description: String { "support=\(applicationSupport) logs=\(logs) isolated=\(isolated)" }
    }

    static let overrideVariable = "COREVIDEO_STATE_ROOT"

    static func isNonInteractive(environment: [String: String], arguments: [String]) -> Bool {
        // The headless support-bundle export is non-interactive too: it exports an explicitly given root
        // (COREVIDEO_STATE_ROOT) or an empty temp one, never the operator's real folders; the operator's own
        // export is the Diagnostics button in an interactive launch.
        if ShellHarness.detect(in: environment) || ShippedHelpers.requested(environment: environment, arguments: arguments)
            || environment["COREVIDEO_SHELL_EXPORT_BUNDLE"] != nil {
            return true
        }
        return RepositoryHarness.entryPoints.contains { entry in
            environment.keys.contains { RepositoryHarness.matches($0, entry.variable) }
        }
    }

    /// Pure, for the tests.
    static func decide(environment: [String: String], arguments: [String], home: String,
                       temporaryDirectory: String, pid: Int32) -> Root {
        let realLibrary = home + "/Library"
        guard isNonInteractive(environment: environment, arguments: arguments) else {
            return Root(applicationSupport: realLibrary + "/Application Support/CoreVideoPro", logs: realLibrary + "/Logs",
                        isolated: false, ownsDirectory: false)
        }
        if let given = environment[overrideVariable], given.hasPrefix("/"),
           !(given as NSString).standardizingPath.hasPrefix(realLibrary) {
            let root = (given as NSString).standardizingPath
            return Root(applicationSupport: root, logs: root + "/Logs", isolated: true, ownsDirectory: false)
        }
        let tmp = temporaryDirectory.hasSuffix("/") ? temporaryDirectory : temporaryDirectory + "/"
        let root = tmp + "corevideo-shell-harness-\(pid)"
        return Root(applicationSupport: root, logs: root + "/Logs", isolated: true, ownsDirectory: true)
    }

    static let current: Root = {
        let root = decide(environment: ShellEnvironment.current, arguments: CommandLine.arguments, home: NSHomeDirectory(),
                          temporaryDirectory: NSTemporaryDirectory(), pid: getpid())
        if root.ownsDirectory { atexit { StateRoot.removeOwnedDirectory() } }
        return root
    }()

    static func removeOwnedDirectory() {
        guard current.ownsDirectory else { return }
        try? FileManager.default.removeItem(atPath: current.applicationSupport)
    }

    /// The operator's REAL folders. Isolation CHECKS only (a harness aborts when a path resolves inside
    /// them); never a read or write target. The ONLY place the shell spells these folders: every
    /// `realPath`/`realRoot`/`realDirectory` derives from here and a shell test fails a new literal.
    static var realApplicationSupport: String { NSHomeDirectory() + "/Library/Application Support/CoreVideoPro" }
    static var realLogs: String { NSHomeDirectory() + "/Library/Logs" }

    /// The crash reports the support bundle lists: the system folder only for an interactive launch.
    static var crashReportDirectory: String {
        current.isolated ? current.logs + "/DiagnosticReports" : realLogs + "/DiagnosticReports"
    }
}
