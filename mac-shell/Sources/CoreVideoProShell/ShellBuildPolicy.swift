// What this shell and its media core were built as: "shipped" (the release configuration,
// -DCOREVIDEO_RELEASE / COREVIDEO_SHIPPED_BUILD) or "developer".
//
// `CoreVideoProShell --corevideo-print-policy` (argument only, answered before anything else runs) and
// `corevideo-native --corevideo-print-policy` print it; scripts/build-macos-shell-release-config.sh checks
// both and the bundle/release scripts refuse to sign unless both say shipped. Diagnostics and the support
// bundle show the same answers (the core's from its `buildPolicy` snapshot node).

import Foundation

enum ShellBuildPolicy {
    static let printArgument = "--corevideo-print-policy"

    static var policy: String { RepositoryHarness.isReleaseBuild ? "shipped" : "developer" }

    static var line: String {
        let version = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "unbundled"
        return "CoreVideoProShell policy=\(policy) version=\(version)"
    }

    /// The core's answer, from its snapshot ("" when there is no core or no answer).
    static func corePolicy(snapshot: JSONObject) -> String {
        ((snapshot["buildPolicy"] as? JSONObject)?["policy"] as? String) ?? ""
    }

    static func label(_ policy: String) -> String {
        switch policy {
        case "shipped": return "shipped build"
        case "developer": return "developer build"
        default: return "unknown (no answer from the media core)"
        }
    }

    /// First thing the app does: answer the argument and exit, before any state is touched.
    static func answerAndExitIfAsked(arguments: [String] = CommandLine.arguments) {
        guard arguments.count == 2, arguments[1] == printArgument else { return }
        print(line)
        fflush(stdout)
        exit(0)
    }
}
