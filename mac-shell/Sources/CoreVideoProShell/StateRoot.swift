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

    /// The decision, or the refusal of an explicit root (`refusal` set, `root` nil).
    struct Decision: CustomStringConvertible {
        var root: Root?
        var refusal: String?
        var description: String { root.map { "\($0)" } ?? "refused: \(refusal ?? "")" }
    }

    static func refusalSentence(_ given: String, _ why: String) -> String {
        "CoreVideo Pro: \(overrideVariable) (\(given)) \(why); refusing to run (exit 2)."
    }

    /// Decides the root. An explicit root (non-interactive modes only) must be an existing absolute folder
    /// whose REAL path (symlinks resolved, compared without case, as the volume does) is not the real
    /// ~/Library or inside it, and which is not the real ~/Library by file identity either. A refused root
    /// is an error, never a silent temp fallback.
    static func decideChecked(environment: [String: String], arguments: [String], home: String,
                              temporaryDirectory: String, pid: Int32,
                              resolve: (String) -> String? = { path in
                                  var buffer = [CChar](repeating: 0, count: Int(PATH_MAX))
                                  return realpath(path, &buffer) != nil ? String(cString: buffer) : nil
                              }) -> Decision {
        let realLibrary = home + "/Library"
        guard isNonInteractive(environment: environment, arguments: arguments) else {
            return Decision(root: Root(applicationSupport: realLibrary + "/Application Support/CoreVideoPro", logs: realLibrary + "/Logs",
                                       isolated: false, ownsDirectory: false))
        }
        if let given = environment[overrideVariable] {
            guard given.hasPrefix("/") else { return Decision(refusal: refusalSentence(given, "is not an absolute path")) }
            var isDirectory: ObjCBool = false
            guard FileManager.default.fileExists(atPath: given, isDirectory: &isDirectory), isDirectory.boolValue,
                  let real = resolve(given) else {
                return Decision(refusal: refusalSentence(given, "is not an existing folder"))
            }
            let library = (resolve(realLibrary) ?? realLibrary).lowercased()
            let candidate = real.lowercased()
            if candidate == library || candidate.hasPrefix(library + "/") || sameFile(real, resolve(realLibrary) ?? realLibrary) {
                return Decision(refusal: refusalSentence(given, "is the real ~/Library or inside it"))
            }
            return Decision(root: Root(applicationSupport: real, logs: real + "/Logs", isolated: true, ownsDirectory: false))
        }
        let tmp = temporaryDirectory.hasSuffix("/") ? temporaryDirectory : temporaryDirectory + "/"
        let root = tmp + "corevideo-shell-harness-\(pid)"
        return Decision(root: Root(applicationSupport: root, logs: root + "/Logs", isolated: true, ownsDirectory: true))
    }

    private static func sameFile(_ a: String, _ b: String) -> Bool {
        var sa = stat(), sb = stat()
        return stat(a, &sa) == 0 && stat(b, &sb) == 0 && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino
    }

    /// Pure-ish wrapper for the decision table (a refused root reports as isolated with no folder).
    static func decide(environment: [String: String], arguments: [String], home: String,
                       temporaryDirectory: String, pid: Int32) -> Root {
        decideChecked(environment: environment, arguments: arguments, home: home, temporaryDirectory: temporaryDirectory, pid: pid).root
            ?? Root(applicationSupport: "", logs: "", isolated: true, ownsDirectory: false)
    }

    /// The home the real folders hang off: the user database's in a shipped build (not $HOME or
    /// CFFIXED_USER_HOME, which any launcher can set); NSHomeDirectory() in developer builds (tests point it
    /// at a fake home).
    static func systemHome(isRelease: Bool = RepositoryHarness.isReleaseBuild) -> String {
        isRelease ? CoreLaunchEnvironment.SystemIdentity.current.home : NSHomeDirectory()
    }

    private static func createPrivateDirectory(_ path: String) -> String? {
        var template = Array(path.utf8CString)
        guard mkdtemp(&template) != nil else { return nil }
        return String(cString: template)
    }

    /// An automatically chosen root becomes usable and owned only after the private folder is created.
    static func prepare(_ decision: Decision, makePrivateDirectory: (String) -> String? = createPrivateDirectory) -> Decision {
        guard var root = decision.root, root.ownsDirectory else { return decision }
        guard let path = makePrivateDirectory(root.applicationSupport + "-XXXXXX") else {
            return Decision(refusal: "CoreVideo Pro: could not create a private state directory; refusing to run (exit 2).")
        }
        root.applicationSupport = path
        root.logs = path + "/Logs"
        return Decision(root: root)
    }

    static let current: Root = {
        let decision = prepare(decideChecked(environment: ShellEnvironment.current, arguments: CommandLine.arguments, home: systemHome(),
                                             temporaryDirectory: NSTemporaryDirectory(), pid: getpid()))
        guard let root = decision.root else {
            let line = decision.refusal ?? refusalSentence("?", "was refused")
            FileHandle.standardError.write(Data((line + "\n").utf8))
            print(line)
            fflush(stdout)
            exit(2)
        }
        if root.ownsDirectory {
            let parent = (root.applicationSupport as NSString).deletingLastPathComponent
            sweepStaleRoots(in: parent + "/", keeping: root.applicationSupport)
            atexit { StateRoot.removeOwnedDirectory() }
        }
        return root
    }()

    /// Removes `corevideo-shell-harness-*` folders older than a day (a crashed run's leftovers).
    static func sweepStaleRoots(in directory: String, keeping: String, now: Date = Date()) {
        let fm = FileManager.default
        for name in (try? fm.contentsOfDirectory(atPath: directory)) ?? [] where name.hasPrefix("corevideo-shell-harness-") {
            let path = directory + name
            guard path != keeping, let modified = (try? fm.attributesOfItem(atPath: path))?[.modificationDate] as? Date,
                  now.timeIntervalSince(modified) > 86_400 else { continue }
            try? fm.removeItem(atPath: path)
        }
    }

    static func removeOwnedDirectory() {
        guard current.ownsDirectory else { return }
        try? FileManager.default.removeItem(atPath: current.applicationSupport)
    }

    /// The operator's REAL folders. Isolation CHECKS only (a harness aborts when a path resolves inside
    /// them); never a read or write target. The ONLY place the shell spells these folders: every
    /// `realPath`/`realRoot`/`realDirectory` derives from here and a shell test fails a new literal.
    static var realApplicationSupport: String { systemHome() + "/Library/Application Support/CoreVideoPro" }
    static var realLogs: String { systemHome() + "/Library/Logs" }

    /// The crash reports the support bundle lists: the system folder only for an interactive launch.
    static var crashReportDirectory: String {
        current.isolated ? current.logs + "/DiagnosticReports" : realLogs + "/DiagnosticReports"
    }
}

/// The Keychain and the defaults domain follow the state root: an isolated process uses an in-memory
/// Keychain and in-memory defaults, and window restoration state is neither read nor written. Decided in
/// this ONE place (a shell test fails any other UserDefaults.standard or SecItem use).
enum IsolatedServices {
    static func keychainBackend(isolated: Bool) -> KeychainBackend {
        isolated ? MemoryKeychain() : SystemKeychain.shared
    }

    /// First thing after the state root is known (ShellApp.init).
    static func applyAtLaunch() {
        guard StateRoot.current.isolated else { return }
        // The argument domain is volatile: AppKit reads these as if passed on the command line.
        var arguments = UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)
        arguments["ApplePersistenceIgnoreState"] = "YES"
        arguments["NSQuitAlwaysKeepsWindows"] = "NO"
        UserDefaults.standard.setVolatileDomain(arguments, forName: UserDefaults.argumentDomain)
    }
}

/// The shell's defaults: the real domain for an interactive launch, an in-memory store when isolated.
enum ShellDefaults {
    nonisolated(unsafe) private static var memory: [String: Any] = [:]
    private static let lock = NSLock()

    static func string(forKey key: String) -> String? {
        if StateRoot.current.isolated {
            lock.lock(); defer { lock.unlock() }
            return memory[key] as? String
        }
        return UserDefaults.standard.string(forKey: key)
    }

    static func set(_ value: String?, forKey key: String) {
        if StateRoot.current.isolated {
            lock.lock(); memory[key] = value; lock.unlock()
            return
        }
        UserDefaults.standard.set(value, forKey: key)
    }
}
