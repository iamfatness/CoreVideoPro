// The developer harnesses that need the source checkout, and how a shipped build refuses them.
//
// The in-binary test harness, the tab-snapshot renderer and the fixture writers read (and some write)
// repository files located through CheckoutSource (#filePath). A shipped build is compiled with
// -DCOREVIDEO_RELEASE (scripts/build-macos-shell-release-config.sh) and has no checkout to find: there
// `URL(fileURLWithPath: "")` would be the CURRENT WORKING DIRECTORY, and a harness would read fixtures
// above it, walk every .swift file two levels up (all of $HOME from ~/x/y: privacy prompts in a signed
// app) or write a fixture four levels up. So in a release build each entry point below prints ONE plain
// line and exits 2 before anything is read or written; CheckoutSource.file() refuses the same way, so a
// harness added later without an entry here still cannot get a path. Developer and CI builds: unchanged.
//
// The two proof-shot harnesses (COREVIDEO_SHELL_SNAPSHOT, COREVIDEO_SHELL_FOOTER_SNAPSHOT) are refused too:
// they write PNGs to an environment-given place with the operator's real prefs and have no operator use.
//
// What stays available in a shipped build, because it needs no repository file:
//   COREVIDEO_SHELL_SELFCHECK        redaction + prefs self-check (temp dir only); the release script runs it
//   COREVIDEO_SHELL_EXPORT_BUNDLE    headless support bundle (an operator feature)
//
// scripts/build-macos-shell-release-config.sh --verify runs every entry point below against the built
// release binary and requires exit 2; a test keeps the two lists equal.

import Foundation

enum RepositoryHarness {
    /// Variables that start a repository harness. A name ending in `*` is a prefix.
    static let entryPoints: [(variable: String, what: String)] = [
        ("COREVIDEO_SHELL_TESTS", "the in-binary test suite (reads contracts/, native/ and Swift sources)"),
        ("COREVIDEO_SHELL_TAB_SNAPSHOT*", "the tab-snapshot renderer (seeds from contracts/comms fixtures)"),
        ("COREVIDEO_SHELL_GRAPHICS_SNAPSHOT", "the graphics snapshot renderer (reads contracts/graphics-shell data)"),
        ("COREVIDEO_WRITE_COMPANION_FIXTURE", "the Companion fixture writer (writes into the checkout)"),
        ("COREVIDEO_WRITE_GRAPHICS_SHELL_VECTORS", "the graphics vector writer (writes into the checkout)"),
        ("COREVIDEO_SHELL_LIVE_CORE", "the live-core harness cases (read native/resources from the checkout)"),
        // Not repository readers, but developer proof-shot harnesses that write PNGs to an environment-given
        // place (overwriting) with the operator's real prefs; no release script or operator doc uses them.
        ("COREVIDEO_SHELL_SNAPSHOT", "the window proof-shot harness (writes a PNG to an environment-given path)"),
        ("COREVIDEO_SHELL_FOOTER_SNAPSHOT", "the footer proof-shot harness (writes PNGs into an environment-given folder)"),
    ]

    static var isReleaseBuild: Bool {
        #if COREVIDEO_RELEASE
        return true
        #else
        return false
        #endif
    }

    static func matches(_ variable: String, _ entry: String) -> Bool {
        entry.hasSuffix("*") ? variable.hasPrefix(String(entry.dropLast())) : variable == entry
    }

    /// The refusal line for this environment, or nil when nothing needs refusing. Pure, for the tests.
    static func refusal(environment: [String: String], isRelease: Bool) -> String? {
        guard isRelease else { return nil }
        for entry in entryPoints {
            if let variable = environment.keys.sorted().first(where: { matches($0, entry.variable) }) {
                return refusalLine(variable)
            }
        }
        return nil
    }

    static func refusalLine(_ what: String) -> String {
        "CoreVideo Pro: \(what) is a developer harness that needs the source checkout; this shipped build refuses it (exit 2)."
    }

    /// First thing the app does: in a release build, refuse a repository harness before anything else runs.
    static func refuseInReleaseBuild(environment: [String: String] = ProcessInfo.processInfo.environment) {
        if let line = refusal(environment: environment, isRelease: isReleaseBuild) { refuseAndExit(line) }
    }

    static func refuseAndExit(_ line: String) -> Never {
        print(line)
        fflush(stdout)
        exit(2)
    }
}
