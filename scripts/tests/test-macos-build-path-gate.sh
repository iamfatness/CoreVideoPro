#!/bin/bash
# The release gate scripts/check-macos-no-build-paths.sh: no Mach-O we build may embed the repository
# root, the build user's home directory or the user name as a path component.
# Real locally built binaries (unsigned, temp dir): one built WITHOUT the path remap must FAIL the
# gate, one built WITH the release's Swift flags (build-macos-shell-release-config.sh) must PASS.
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
    if [ "${2:-}" = remap ]; then   # the release's own flags (build-macos-shell-release-config.sh)
        while IFS= read -r flag; do extra+=("$flag"); done < <(scripts/build-macos-shell-release-config.sh --print-swift-flags "$ROOTDIR" "$FAKEHOME")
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

# A tool error is a FAIL, never "ok": a malformed Mach-O (load commands past the end of the file) makes
# `strings` exit non-zero, and the build-machine path it carries must not be waved through.
python3 - "$T/malformed" "$FAKEHOME" <<'PY'
import struct, sys
header = struct.pack('<IiiIIIII', 0xfeedfacf, 0x0100000c, 0, 2, 50, 0xffff, 0, 0)
open(sys.argv[1], 'wb').write(header + (sys.argv[2] + '/leak\0').encode() * 3)
PY
gate "$T/malformed" >"$T/out6.txt" 2>&1; rc=$?
check "a file strings cannot read FAILS the gate (tool error)" '[ $rc -ne 0 ] && ! grep -q "^ok " "$T/out6.txt"'
check "and the failure names the tool error" 'grep -q "could not read" "$T/out6.txt"'
gate "$T/does-not-exist" >"$T/out7.txt" 2>&1; rc=$?
check "a missing file FAILS the gate" '[ $rc -ne 0 ]'
check "the gate calls strings by absolute path" 'grep -q "^STRINGS=/usr/bin/strings" "$GATE"'
# Every tool the gate (and the dSYM lib it sources) runs is pinned: lying grep/od/strip/strings/find
# earlier on PATH cannot turn a failing binary into a pass.
mkdir -p "$T/liars"
for tool in grep od strings strip find sed head; do printf '#!/bin/bash\nexit 0\n' >"$T/liars/$tool"; chmod +x "$T/liars/$tool"; done
PATH="$T/liars:$PATH" gate "$T/plain" >"$T/out8.txt" 2>&1; rc=$?
check "with lying tools on PATH the gate still FAILS the plain binary" '[ $rc -ne 0 ] && grep -q "embeds a build-machine path" "$T/out8.txt"'
PATH="$T/liars:$PATH" gate "$APP" >"$T/out9.txt" 2>&1; rc=$?
check "and still finds and fails the bundle's Mach-O files" '[ $rc -ne 0 ] && grep -q "corevideo-native" "$T/out9.txt"'
build "$T/strip-me" || { cat "$T/build.err"; echo "FAIL swiftc strip-me"; exit 1; }
before_size="$(stat -f %z "$T/strip-me")"
( PATH="$T/liars:$PATH"; . scripts/macos-dsym-lib.sh; strip_debug "$T/strip-me" ) >/dev/null 2>&1
check "strip_debug uses the real strip (a lying strip on PATH would strip nothing)" '[ "$(stat -f %z "$T/strip-me")" -lt "$before_size" ]'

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
check "the release builds the shell with the one release-config script" 'grep -q "build-macos-shell-release-config.sh --scratch-path" "$R" && ! grep -q "^swift build" "$R"'
check "and self-checks the shell it built before signing" 'grep -q "build-macos-shell-release-config.sh --verify-only" "$R" && [ "$(grep -n "verify-only" "$R" | head -1 | cut -d: -f1)" -lt "$(grep -n "make-macos-shell-bundle.sh$" "$R" | head -1 | cut -d: -f1)" ]'
check "the Swift release flags are defined in exactly one script" '[ "$(grep -rl "DCOREVIDEO_RELEASE" scripts --include=*.sh | grep -v /tests/ | wc -l | tr -d " ")" = 1 ]'
check "CI builds and verifies the shipped configuration" 'grep -q "build-macos-shell-release-config.sh .*--verify" .github/workflows/ci.yml'
check "the C/C++/ObjC release configures get -ffile-prefix-map" '[ "$(grep -c "ffile-prefix-map" "$R")" -ge 2 ]'
check "the gate runs before signing, from the bundle script, and no variable can swap it" '! grep -q "COREVIDEO_PRE_SIGN_GATE=" "$R" && grep -q "PRE_SIGN_GATE=\"\${TEST_GATE:-scripts/check-macos-no-build-paths.sh}\"" scripts/make-macos-shell-bundle.sh'
check "the release core is configured as the shipped build, and nothing else sets it" \
    '[ "$(grep -c -- "-DCOREVIDEO_SHIPPED_BUILD=ON" "$R")" = 1 ] && [ "$(grep -rl -- "COREVIDEO_SHIPPED_BUILD=ON" scripts .github --include=*.sh --include=*.yml --include=*.ps1 | grep -v /tests/ | tr "\n" " ")" = "$R " ]'
check "developer and CI builds are not remapped" '! grep -q "file-prefix-map" scripts/run-mac-shell.sh scripts/make-macos-shell-bundle.sh'
[ "$fail" = 0 ] && echo "test-macos-build-path-gate: PASS" || { echo "test-macos-build-path-gate: FAIL"; exit 1; }
