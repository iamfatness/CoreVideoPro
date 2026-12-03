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
    ]

    /// The environment as the shell may use it. Pure, for the tests.
    static func filtered(_ environment: [String: String], isRelease: Bool) -> [String: String] {
        isRelease ? environment.filter { !droppedInShippedBuild.contains($0.key) } : environment
    }

    /// This process's environment under the shipped rule.
    static var current: [String: String] {
        filtered(ProcessInfo.processInfo.environment, isRelease: RepositoryHarness.isReleaseBuild)
    }

    static func value(_ name: String) -> String? { current[name] }
}
