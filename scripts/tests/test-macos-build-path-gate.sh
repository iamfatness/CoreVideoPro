#!/bin/bash
# The release gate scripts/check-macos-no-build-paths.sh: no Mach-O we build may embed the repository
# root, the build user's home directory or the user name as a path component.
# Real locally built binaries (unsigned, temp dir): one built WITHOUT the path remap must FAIL the
# gate, one built WITH the release's remap flags (path_remap_pairs in macos-dsym-lib.sh) must PASS.
# With COREVIDEO_GATE_TEST_PLAIN / COREVIDEO_GATE_TEST_REMAPPED set to real shell binaries, those are
# checked the same way (the real before/after run).
#
#   scripts/tests/test-macos-build-path-gate.sh
set -uo pipefail
cd "$(dirname "$0")/../.."
fail=0
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fail=1; fi; }
# shellcheck source=../macos-dsym-lib.sh
. scripts/macos-dsym-lib.sh
GATE=scripts/check-macos-no-build-paths.sh
[ -x "$GATE" ] || { echo "FAIL missing $GATE"; exit 1; }

T="$(mktemp -d "${TMPDIR:-/tmp}/cvp-gate-test.XXXXXX")"
trap 'rm -rf "$T"' EXIT
T="$(cd "$T" && pwd -P)"   # the compiler records physical paths (/var is a symlink to /private/var)
FAKEHOME="$T/home/zanzibarquill"; ROOTDIR="$FAKEHOME/Developer/CoreVideoPro"
mkdir -p "$ROOTDIR/mac-shell/Sources"
cat >"$ROOTDIR/mac-shell/Sources/main.swift" <<'SWIFT'
import Foundation
// The same shape as the shell: the CheckoutSource #filePath pattern, a #file default argument, an assertion.
enum CheckoutSource {
    #if COREVIDEO_RELEASE
    static func file() -> String { "" }
    #else
    static func file(_ path: StaticString = #filePath) -> String { "\(path)" }
    #endif
}
func expect(_ c: Bool, _ what: String, _ file: StaticString = #file) { if !c { print(what, file) } }
print(CheckoutSource.file(), #fileID)
expect(CommandLine.arguments.count < 100, "too many arguments")
precondition(CommandLine.arguments.count < 100, "too many arguments")
SWIFT

build() {  # build <out> [remap]
    local out="$1" extra=()
    if [ "${2:-}" = remap ]; then   # the release's own flags (macos-dsym-lib.sh)
        while IFS= read -r flag; do extra+=("$flag"); done < <(swift_release_flags "$ROOTDIR" "$FAKEHOME")
    fi
    ( cd "$ROOTDIR/mac-shell/Sources" && swiftc -O -g -swift-version 5 ${extra[@]+"${extra[@]}"} "$ROOTDIR/mac-shell/Sources/main.swift" -o "$out" ) 2>"$T/build.err"
}
build "$T/plain" || { cat "$T/build.err"; echo "FAIL swiftc plain"; exit 1; }
build "$T/remapped" remap || { cat "$T/build.err"; echo "FAIL swiftc remapped"; exit 1; }
strip_debug "$T/plain" "$T/remapped"
gate() { "$GATE" --root "$ROOTDIR" --home "$FAKEHOME" --user zanzibarquill "$@"; }

before="$(strings -a "$T/plain" | grep -cF "$FAKEHOME")"; after="$(strings -a "$T/remapped" | grep -cF "$FAKEHOME")"
echo "info before: $before strings with the home path; after: $after"
check "fixture: the plain binary carries the home path after strip -S" '[ "$before" -gt 0 ]'
check "the remapped binary carries none" '[ "$after" -eq 0 ]'
gate "$T/plain" >"$T/out1.txt" 2>&1; rc=$?
check "the gate FAILS the binary built without the remap" '[ $rc -ne 0 ]'
check "and names the file and the first offending strings" 'grep -q "plain" "$T/out1.txt" && grep -q "zanzibarquill" "$T/out1.txt"'
gate "$T/remapped" >"$T/out2.txt" 2>&1; rc=$?
check "the gate PASSES the binary built with the remap" '[ $rc -eq 0 ]'

# User name as a path component, with no home or root string at all (a literal in a remapped build).
mkdir -p "$T/named"; printf 'print("/builds/zanzibarquill/obj/a.o")\n' >"$T/named/main.swift"
( cd "$T/named" && swiftc -O -swift-version 5 main.swift -o "$T/withname" ) 2>/dev/null
gate "$T/withname" >"$T/out3.txt" 2>&1; rc=$?
check "the gate catches the user name as a path component" '[ $rc -ne 0 ]'

# Directory mode: Mach-O we build are checked; the Zoom SDK frameworks and ffmpeg are listed as skipped.
APP="$T/App.app"; mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources/corevideo-zoom-engine.app/Contents/Frameworks" "$APP/Contents/Resources"
cp "$T/remapped" "$APP/Contents/MacOS/CoreVideoProShell"
cp "$T/plain" "$APP/Contents/Resources/corevideo-zoom-engine.app/Contents/Frameworks/ZoomVendor"
cp "$T/plain" "$APP/Contents/Resources/ffmpeg"
gate "$APP" >"$T/out4.txt" 2>&1; rc=$?
check "a bundle passes when only skipped vendor files carry paths" '[ $rc -eq 0 ]'
check "the skipped files are listed with the reason" 'grep -q "skipped.*ZoomVendor" "$T/out4.txt" && grep -q "skipped.*ffmpeg" "$T/out4.txt"'
cp "$T/plain" "$APP/Contents/Resources/corevideo-native"
gate "$APP" >"$T/out5.txt" 2>&1; rc=$?
check "a bundle FAILS when a binary we build carries a path" '[ $rc -ne 0 ]'

if [ -n "${COREVIDEO_GATE_TEST_PLAIN:-}" ] && [ -n "${COREVIDEO_GATE_TEST_REMAPPED:-}" ]; then
    gate "$COREVIDEO_GATE_TEST_PLAIN" "$COREVIDEO_GATE_TEST_REMAPPED" >/dev/null 2>&1
    "$GATE" "$COREVIDEO_GATE_TEST_PLAIN" >"$T/real1.txt" 2>&1; r1=$?
    "$GATE" "$COREVIDEO_GATE_TEST_REMAPPED" >"$T/real2.txt" 2>&1; r2=$?
    echo "info real shell: plain $(strings -a "$COREVIDEO_GATE_TEST_PLAIN" | grep -cF "$HOME") strings with \$HOME; remapped $(strings -a "$COREVIDEO_GATE_TEST_REMAPPED" | grep -cF "$HOME")"
    check "real shell binary built without the remap FAILS the gate" '[ $r1 -ne 0 ]'
    check "real shell binary built with the remap PASSES the gate" '[ $r2 -eq 0 ]'
fi

# The release script wires the remap and the gate.
R=scripts/release-macos.sh
check "swift build gets the release flags" 'grep -q "swift_release_flags" "$R" && grep -q "SWIFT_REMAP\[@\]" "$R"'
check "the C/C++/ObjC release configures get -ffile-prefix-map" '[ "$(grep -c "ffile-prefix-map" "$R")" -ge 2 ]'
check "the gate runs before signing, from the bundle script" 'grep -q "COREVIDEO_PRE_SIGN_GATE" "$R" && grep -q "COREVIDEO_PRE_SIGN_GATE" scripts/make-macos-shell-bundle.sh'
check "developer and CI builds are not remapped" '! grep -q "file-prefix-map" scripts/run-mac-shell.sh scripts/make-macos-shell-bundle.sh'
[ "$fail" = 0 ] && echo "test-macos-build-path-gate: PASS" || { echo "test-macos-build-path-gate: FAIL"; exit 1; }
