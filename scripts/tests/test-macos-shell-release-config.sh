#!/bin/bash
# scripts/build-macos-shell-release-config.sh --verify-only: the checks CI and release-macos.sh run on
# the shipped shell binary. Small stand-in binaries (built here with the script's own release flags)
# show each check passing a good binary and failing a bad one, without a full shell build:
#   good       self-check passes, every repository harness prints one line and exits 2
#   runs       a harness is NOT refused: it writes a file above its working directory and exits 0
#   chatty     refuses with exit 2 but prints more than one line
#   selfbad    the self-check fails
#   obeys      the print-helpers mode RUNS the helper COREVIDEO_PLUGIN_HOST_PATH names (the planted script)
#   leaks      the print-helpers mode reports the inherited COREVIDEO_ZOOM_ENGINE_PATH instead of the bundle
# With COREVIDEO_RELEASE_CONFIG_BIN set to a real release-configuration shell, that one is verified too.
#
#   scripts/tests/test-macos-shell-release-config.sh
set -uo pipefail
cd "$(dirname "$0")/../.."
fail=0
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fail=1; fi; }
S=scripts/build-macos-shell-release-config.sh
[ -x "$S" ] || { echo "FAIL missing $S"; exit 1; }
T="$(mktemp -d "${TMPDIR:-/tmp}/cvp-release-config-test.XXXXXX")"
trap 'rm -rf "$T"' EXIT

FLAGS=()
while IFS= read -r f; do FLAGS+=("$f"); done < <("$S" --print-swift-flags)
check "the flags carry the release define, ConciseMagicFile and both prefix maps" \
    'printf "%s\n" "${FLAGS[@]}" | grep -qx -- -DCOREVIDEO_RELEASE && printf "%s\n" "${FLAGS[@]}" | grep -qx ConciseMagicFile && printf "%s\n" "${FLAGS[@]}" | grep -qx -- "$HOME=~"'

stand_in() {  # stand_in <name> <mode>
    cat >"$T/$1.swift" <<SWIFT
import Foundation
let env = ProcessInfo.processInfo.environment
let mode = "$2"
if env["COREVIDEO_SHELL_SELFCHECK"] != nil {
    print(mode == "selfbad" ? "self-check: FAIL — seeded" : "self-check: PASS — stand-in"); exit(mode == "selfbad" ? 1 : 0)
}
if env["COREVIDEO_SHELL_PRINT_HELPERS"] != nil {
    let res = Bundle.main.resourcePath ?? "none"
    if mode == "obeys", let host = env["COREVIDEO_PLUGIN_HOST_PATH"] {
        let p = Process(); p.executableURL = URL(fileURLWithPath: host); try? p.run(); p.waitUntilExit()
    }
    print("bundle resources: \(res)")
    print(mode == "leaks" ? "helper zoom-engine: \(env["COREVIDEO_ZOOM_ENGINE_PATH"] ?? "")" : "helper zoom-engine: missing: CoreVideo Pro will not run the Zoom engine.")
    let host = res + "/corevideo-plugin-host"
    print(FileManager.default.isExecutableFile(atPath: host) ? "helper plugin-host: \(host)" : "helper plugin-host: missing: none.")
    print("core-env COREVIDEO_FFMPEG_BIN_DIR=\(res)")
    print("core-env HOME")
    print("core-env PATH=/usr/bin:/bin:/usr/sbin:/sbin")
    print("print-helpers: shipped build")
    exit(0)
}
if env.keys.contains(where: { \$0.hasPrefix("COREVIDEO_SHELL_TESTS") || \$0.hasPrefix("COREVIDEO_SHELL_TAB_SNAPSHOT") || \$0.hasPrefix("COREVIDEO_WRITE_") || \$0 == "COREVIDEO_SHELL_GRAPHICS_SNAPSHOT" || \$0 == "COREVIDEO_SHELL_LIVE_CORE" || \$0 == "COREVIDEO_SHELL_SNAPSHOT" || \$0 == "COREVIDEO_SHELL_FOOTER_SNAPSHOT" }) {
    if mode == "runs" {
        let up = URL(fileURLWithPath: FileManager.default.currentDirectoryPath).deletingLastPathComponent().deletingLastPathComponent()
        try? "fixture".write(to: up.appendingPathComponent("written.json"), atomically: true, encoding: .utf8)
        print("running harness"); exit(0)
    }
    print("refused"); if mode == "chatty" { print("second line") }
    exit(2)
}
SWIFT
    swiftc -O -swift-version 5 "${FLAGS[@]}" "$T/$1.swift" -o "$T/$1" 2>"$T/$1.err" || { cat "$T/$1.err"; echo "FAIL swiftc $1"; exit 1; }
}
for m in good runs chatty selfbad obeys leaks; do stand_in "$m" "$m"; done

"$S" --verify-only "$T/good" >"$T/good.out" 2>&1; rc=$?
check "a binary that self-checks and refuses every harness passes" '[ $rc -eq 0 ] && grep -q "release configuration verified" "$T/good.out"'
check "every entry point was run" '[ "$(grep -c "^refused " "$T/good.out")" -ge 9 ]'
"$S" --verify-only "$T/runs" >"$T/runs.out" 2>&1; rc=$?
check "a binary whose harness runs (and writes above its cwd) FAILS" '[ $rc -ne 0 ] && grep -q "exit 0 (want 2)" "$T/runs.out" && grep -q "wrote" "$T/runs.out"'
"$S" --verify-only "$T/chatty" >"$T/chatty.out" 2>&1; rc=$?
check "a refusal of more than one line FAILS" '[ $rc -ne 0 ] && grep -q "2 output lines (want 1)" "$T/chatty.out"'
"$S" --verify-only "$T/selfbad" >"$T/selfbad.out" 2>&1; rc=$?
check "a failing self-check FAILS" '[ $rc -ne 0 ] && grep -q "self-check failed" "$T/selfbad.out"'
check "hostile helper variables were planted and ignored (bare and in a stand-in app)" \
    '[ "$(grep -c "^hostile helper variables ignored" "$T/good.out")" -eq 2 ] && grep -q "self-check under hostile helper variables: passed" "$T/good.out"'
"$S" --verify-only "$T/obeys" >"$T/obeys.out" 2>&1; rc=$?
check "a binary that RUNS a planted helper named by a variable FAILS" '[ $rc -ne 0 ] && grep -q "RAN a planted helper" "$T/obeys.out"'
"$S" --verify-only "$T/leaks" >"$T/leaks.out" 2>&1; rc=$?
check "a binary that reports an inherited helper path FAILS" '[ $rc -ne 0 ] && grep -q "hostile value reached the printed locations" "$T/leaks.out"'
"$S" --verify-only "$T/missing" >/dev/null 2>&1; rc=$?
check "a missing binary FAILS" '[ $rc -ne 0 ]'

if [ -n "${COREVIDEO_RELEASE_CONFIG_BIN:-}" ]; then
    "$S" --verify-only "$COREVIDEO_RELEASE_CONFIG_BIN" >"$T/real.out" 2>&1; rc=$?
    cat "$T/real.out"
    check "the real release-configuration shell passes" '[ $rc -eq 0 ]'
fi
[ "$fail" = 0 ] && echo "test-macos-shell-release-config: PASS" || { echo "test-macos-shell-release-config: FAIL"; exit 1; }
