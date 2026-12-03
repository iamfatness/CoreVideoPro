// The path of the source checkout, for the in-binary test harness and the tab-snapshot seed, which
// read repository fixture files (contracts/..., native/src/...) relative to the file they are in.
//
// The harness is compiled into the shipped target, and `#filePath` cannot be removed from a binary by
// a compiler prefix map, so the RELEASE build (scripts/release-macos.sh passes -DCOREVIDEO_RELEASE)
// has no `#filePath` at all: there is no checkout to find in a shipped app. Developer and CI builds
// keep the absolute path, which the harness relies on.
//
// Every use (what it is for):
//   TabPageLayout.swift            tab-snapshot seed: contracts/comms/zoom-comms-state.fixtures.json
//   ShellTests*.swift, *Tests*.swift   harness: repoFile / repoJSON / native sources and contract fixtures
//   ShellTestsC19Logs.swift        harness: the source tree the log-path registry scan walks

import Foundation

enum CheckoutSource {
    #if COREVIDEO_RELEASE
    static func file() -> String { "" }
    #else
    static func file(_ path: StaticString = #filePath) -> String { "\(path)" }
    #endif
}
