// The ONE place the shell reads its own process environment.
//
// Any local process can set an environment variable for the app's next launch (`launchctl setenv`,
// `open --env`, a LaunchAgent), so a shipped build (-DCOREVIDEO_RELEASE) drops the variables that
// would change where the operator's data goes or what the app does on its own. Every read in the
// shell goes through `current` / `value(_:)` (a shell test fails a new direct ProcessInfo read).
//
// Dropped in a shipped build (decided by the rule: selects code, loads something, redirects data,
// acts on the operator's behalf, or is a test seam):
//   COREVIDEO_SHELL_AUTOJOIN           joins a meeting chosen by whoever set it
//   COREVIDEO_TELEMETRY_ENDPOINT/_KEY  would send diagnostics to another server (no key is built in,
//                                      so a shipped build sends no telemetry until one is)
//   COREVIDEO_GRAPHICS_DOCUMENT_PATH   makes the shell read and write a file chosen by whoever set it
//   COREVIDEO_SHELL_SOCIAL_TEST_SOURCE a test seam
//   COREVIDEO_REPO_ROOT                the checkout (never consulted in a shipped build anyway)
//   COREVIDEO_VST3_SCAN_PATH           which plug-in code the host loads (ignored by VstScanRoots too)
// Kept, documented operator features (listed for the owner): COREVIDEO_HTTP_LAN + COREVIDEO_CONTROL_TOKEN
// (LAN control needs both), COREVIDEO_HTTP_PORT, COREVIDEO_OSC_LAN + COREVIDEO_OSC_TRUSTED_NETWORK,
// COREVIDEO_OSC_PORT, COREVIDEO_SHELL_EXPORT_BUNDLE (headless redacted support bundle),
// COREVIDEO_SHELL_COMMS (shows the gated Comms tab), COREVIDEO_OPEN_POPOUTS, COREVIDEO_SHELL_TAB,
// COREVIDEO_SHELL_AUDIO_SURFACE, the Zoom timeouts. The repository harnesses are refused outright
// (RepositoryHarness.swift); developer and CI builds see the whole environment, unchanged.

import Foundation

enum ShellEnvironment {
    static let droppedInShippedBuild: Set<String> = [
        "COREVIDEO_SHELL_AUTOJOIN", "COREVIDEO_TELEMETRY_ENDPOINT", "COREVIDEO_TELEMETRY_API_KEY",
        "COREVIDEO_GRAPHICS_DOCUMENT_PATH", "COREVIDEO_SHELL_SOCIAL_TEST_SOURCE", "COREVIDEO_REPO_ROOT",
        "COREVIDEO_VST3_SCAN_PATH",
        // Review round 7: a login variable must not change where a shipped app listens. Until a settings
        // UI exists (owner decision pending) a shipped build serves control on loopback only. NOT dropped:
        // COREVIDEO_CONTROL_TOKEN, which only TIGHTENS (a set token requires Bearer auth even on loopback):
        // nothing inherited may remove or weaken auth.
        "COREVIDEO_HTTP_LAN", "COREVIDEO_HTTP_PORT",
        "COREVIDEO_OSC_LAN", "COREVIDEO_OSC_TRUSTED_NETWORK", "COREVIDEO_OSC_PORT",
    ]

    /// Why each dropped variable is dropped: every one loosens, redirects or acts; none tightens.
    static let droppedDirection: [String: String] = [
        "COREVIDEO_SHELL_AUTOJOIN": "acts (joins a meeting chosen by whoever set it)",
        "COREVIDEO_TELEMETRY_ENDPOINT": "loosens privacy (sends diagnostics to another server)",
        "COREVIDEO_TELEMETRY_API_KEY": "loosens privacy (enables sending)",
        "COREVIDEO_GRAPHICS_DOCUMENT_PATH": "redirects data (reads/writes another file)",
        "COREVIDEO_SHELL_SOCIAL_TEST_SOURCE": "loosens (a test seam)",
        "COREVIDEO_REPO_ROOT": "redirects code (helpers from a checkout)",
        "COREVIDEO_VST3_SCAN_PATH": "redirects code (plug-ins loaded)",
        "COREVIDEO_HTTP_LAN": "loosens (binds control to every interface)",
        "COREVIDEO_HTTP_PORT": "redirects (where control listens)",
        "COREVIDEO_OSC_LAN": "loosens (binds OSC to every interface)",
        "COREVIDEO_OSC_TRUSTED_NETWORK": "loosens (unauthenticated LAN OSC)",
        "COREVIDEO_OSC_PORT": "redirects (where OSC listens)",
    ]

    /// A shipped build starts a non-interactive mode (self-check, headless export, a refused harness) only
    /// when launched with this argument too. A mode variable alone is ignored, with one log line: an app
    /// that will not open because of a stray login variable is a denial of service.
    static let noninteractiveArgument = "--corevideo-noninteractive"

    /// Variables that select a non-interactive run mode (StateRoot.isNonInteractive's inputs).
    static func isModeVariable(_ name: String) -> Bool {
        if ShellHarness.detect(in: [name: ""]) || name == "COREVIDEO_SHELL_EXPORT_BUNDLE" || name == ShippedHelpers.printVariable {
            return true
        }
        return RepositoryHarness.entryPoints.contains { RepositoryHarness.matches(name, $0.variable) }
    }

    private static func modeAllowed(_ name: String, arguments: [String]) -> Bool {
        let args = arguments.dropFirst()
        if args.contains(noninteractiveArgument) { return true }
        return name == ShippedHelpers.printVariable && args.contains(ShippedHelpers.printFlag)
    }

    /// The environment as the shell may use it. Pure, for the tests.
    static func filtered(_ environment: [String: String], isRelease: Bool, arguments: [String] = []) -> [String: String] {
        guard isRelease else { return environment }
        return environment.filter { key, _ in
            !droppedInShippedBuild.contains(key) && (!isModeVariable(key) || modeAllowed(key, arguments: arguments))
        }
    }

    /// The one log line a shipped build writes when it ignored mode variables (nil when none).
    static func ignoredLines(_ environment: [String: String], isRelease: Bool, arguments: [String]) -> [String] {
        guard isRelease else { return [] }
        let ignored = environment.keys.filter { isModeVariable($0) && !modeAllowed($0, arguments: arguments) }.sorted()
        guard !ignored.isEmpty else { return [] }
        return ["CoreVideo Pro ignored \(ignored.joined(separator: ", ")): a shipped build starts a non-interactive mode only with \(noninteractiveArgument)."]
    }

    /// The Diagnostics sentence when a LAN variable was set and ignored (nil when none, or developer builds).
    static func lanNotice(_ environment: [String: String], isRelease: Bool) -> String? {
        guard isRelease else { return nil }
        let set = ["COREVIDEO_HTTP_LAN", "COREVIDEO_OSC_LAN"].filter { environment[$0] != nil }
        guard !set.isEmpty else { return nil }
        return "\(set.joined(separator: ", ")) \(set.count == 1 ? "was" : "were") set, but this build listens on this Mac only (127.0.0.1); "
            + "control from other computers needs a setting in a later version."
    }

    /// Diagnostics: one line when a control token is in force (never the token itself).
    static func controlTokenNotice(_ environment: [String: String]) -> String? {
        let token = environment["COREVIDEO_CONTROL_TOKEN"]?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        return token.isEmpty ? nil : "Remote control requires a token (set in the environment)."
    }

    /// This process's environment under the shipped rule.
    static var current: [String: String] {
        filtered(ProcessInfo.processInfo.environment, isRelease: RepositoryHarness.isReleaseBuild, arguments: CommandLine.arguments)
    }

    /// For the launch log line and Diagnostics: what this process ignored.
    static var currentIgnoredLines: [String] {
        ignoredLines(ProcessInfo.processInfo.environment, isRelease: RepositoryHarness.isReleaseBuild, arguments: CommandLine.arguments)
    }
    static var currentLanNotice: String? {
        lanNotice(ProcessInfo.processInfo.environment, isRelease: RepositoryHarness.isReleaseBuild)
    }

    static func value(_ name: String) -> String? { current[name] }
}
