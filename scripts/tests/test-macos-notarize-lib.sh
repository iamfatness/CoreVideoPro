#!/bin/bash
# A notarization that is not Accepted always stops the release, with a sentence
# saying what failed and what the operator does next.
#
#   bash scripts/tests/test-macos-notarize-lib.sh
#
# Part 1 (any OS with bash and python3): scripts/macos-notarize-lib.sh
#   in-process against a fake `xcrun` driven by FAKE_NOTARY_MODE.
# Part 2 (macOS only; needs PlistBuddy, clang, openssl): the two real scripts,
#   scripts/make-macos-shell-bundle.sh --notarize and scripts/release-macos.sh,
#   run whole with every Apple tool stubbed on PATH. Nothing here signs,
#   notarizes, staples, packages, installs or contacts Apple; HOME is a temp
#   dir, so nothing reads or writes the real ~/Library or keychain.
set -uo pipefail
cd "$(dirname "$0")/../.."
REPO="$PWD"
T="$(mktemp -d "${TMPDIR:-/tmp}/cvp-notary-test.XXXXXX")"
T="$(cd "$T" && pwd -P)"
cleanup() {
    # A hang case leaves nothing behind (the fake execs its sleep), but be sure.
    pkill -f "$T/" 2>/dev/null || true
    rm -rf "$T"
}
trap cleanup EXIT
fails=0
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }

ID="11111111-2222-3333-4444-555555555555"
AGREEMENT="Apple refused the notarization request (403). Sign in at developer.apple.com, accept the updated developer agreement, wait a few minutes, and run the release again."
LOCKED="The notary credentials could not be read. Unlock this Mac's screen and run the release again."
NETWORK="Could not reach Apple's notary service"
NO_ANSWER="No answer from the notary."
HANG="the notary did not answer within"

# ── The fake xcrun ───────────────────────────────────────────────────────────
# FAKE_NOTARY_MODE        answer to `notarytool submit` (and `history`)
# FAKE_NOTARY_MODE_PKG    answer when the submitted file is a .pkg (default: same)
# FAKE_HISTORY_MODE       answer to `notarytool history` (default ok)
# FAKE_STAPLER_RC         exit status of `stapler staple|validate` (default 0);
#                         "v<N>": staple succeeds, validate exits N
# FAKE_CHILD_PIDFILE      hang-child mode writes its child's pid here
# FAKE_XCRUN_LOG          every call is appended here
mkdir -p "$T/fakebin"
cat >"$T/fakebin/xcrun" <<'FAKE'
#!/bin/bash
echo "xcrun $*" >>"${FAKE_XCRUN_LOG:-/dev/null}"
tool="${1:-}"; sub="${2:-}"
answer() {  # answer <mode>
    case "$1" in
        accepted)    echo '{"id":"11111111-2222-3333-4444-555555555555","status":"Accepted","message":"Processing complete"}' ;;
        invalid)     echo '{"id":"11111111-2222-3333-4444-555555555555","status":"Invalid","message":"Processing complete"}' ;;
        rejected)    echo '{"id":"11111111-2222-3333-4444-555555555555","status":"Rejected","message":"Processing complete"}' ;;
        in-progress) echo '{"id":"11111111-2222-3333-4444-555555555555","status":"In Progress","message":"Timed out"}' ;;
        agreement)   echo 'Error: HTTP status code: 403. A required agreement is missing or has expired. This request requires an in-effect agreement that has not been signed or has expired.' >&2; exit 1 ;;
        locked)      echo 'Error: No Keychain password item found for profile: CoreVideo Pro' >&2; exit 1 ;;
        network)     echo 'Error: The Internet connection appears to be offline. (NSURLErrorDomain -1009)' >&2; exit 1 ;;
        unauthorized) echo 'Error: HTTP status code: 401. Unable to authenticate. Invalid credentials.' >&2; exit 1 ;;
        empty)       : ;;
        no-id)       echo '{"status":"Accepted"}' ;;
        bad-id)      echo '{"id":"../../etc","status":"Accepted"}' ;;
        garbage)     echo 'not json' ;;
        accepted-nonzero) echo '{"id":"11111111-2222-3333-4444-555555555555","status":"Accepted"}'; exit 3 ;;
        hang)        exec sleep 600 ;;
        hang-child)  sleep 600 & echo $! >"${FAKE_CHILD_PIDFILE:-/dev/null}"; wait; exit 0 ;;
        id401)       echo 'Error: upload of submission 4011aaaa-0401-4010-8401-401401401401 failed: the file is damaged.' >&2; exit 1 ;;
        id403)       echo 'Error: submission 403f0000-4030-4403-a403-000000000403 could not be processed: the file is damaged.' >&2; exit 1 ;;
        ok)          echo 'Successfully received submission history.' ;;
        *)           echo "fake xcrun: unknown mode '$1'" >&2; exit 99 ;;
    esac
    exit 0
}
case "$tool $sub" in
    "notarytool submit")
        case "${3:-}" in *.pkg) answer "${FAKE_NOTARY_MODE_PKG:-${FAKE_NOTARY_MODE:-accepted}}" ;; esac
        answer "${FAKE_NOTARY_MODE:-accepted}" ;;
    "notarytool history") answer "${FAKE_HISTORY_MODE:-ok}" ;;
    "notarytool log")
        # notarytool log <id> [<output-path>] --keychain-profile <p>: the
        # output path is the positional argument after the id, if any.
        shift 3; out=""
        while [ $# -gt 0 ]; do
            case "$1" in --keychain-profile) shift 2 ;; -*) shift ;; *) out="$1"; shift ;; esac
        done
        body='{"status":"Invalid","issues":[{"severity":"error","message":"The binary is not signed with a valid Developer ID certificate."}]}'
        if [ -n "$out" ]; then echo "$body" >"$out"; else echo "$body"; fi
        exit 0 ;;
    "stapler staple"|"stapler validate")
        echo "fake stapler $sub ${3:-}"
        rc="${FAKE_STAPLER_RC:-0}"
        case "$rc" in v*) [ "$sub" = validate ] && exit "${rc#v}"; exit 0 ;; esac
        exit "$rc" ;;
esac
echo "fake xcrun: unexpected call: $*" >&2
exit 98
FAKE
chmod +x "$T/fakebin/xcrun"

# ── Part 1: the lib, in-process ──────────────────────────────────────────────
echo "== part 1: scripts/macos-notarize-lib.sh with a fake xcrun"
if [ ! -f scripts/macos-notarize-lib.sh ]; then
    fail "scripts/macos-notarize-lib.sh exists"
else
printf 'zip bytes\n' >"$T/f.zip"
lib_case() {  # lib_case <mode> -> RC, OUT (stdout), ERR (stderr) of notarize_submit
    rm -rf "$T/logs"; mkdir -p "$T/logs"
    ( export FAKE_NOTARY_MODE="$1" FAKE_XCRUN_LOG="$T/xcrun.log"
      export XCRUN="$T/fakebin/xcrun" PROFILE="CoreVideo Pro" NOTARY_LOG_DIR="$T/logs" NOTARY_HARD_TIMEOUT_SECONDS=3
      # shellcheck source=../macos-notarize-lib.sh
      . scripts/macos-notarize-lib.sh
      notarize_submit "$T/f.zip" app ) >"$T/out" 2>"$T/err"
    RC=$?; OUT="$(cat "$T/out")"; ERR="$(cat "$T/err")"
}
check() {  # check <name> <want-rc> <want-stdout ("" = empty)> [stderr substring]
    local name="$1" want_rc="$2" want_out="$3" want_err="${4:-}"
    if [ "$RC" = "$want_rc" ] && [ "$OUT" = "$want_out" ] && { [ -z "$want_err" ] || grep -qF -- "$want_err" <<<"$ERR"; }; then
        pass "$name"
    else
        fail "$name: rc=$RC (want $want_rc) stdout='$OUT' (want '$want_out') stderr=<<$ERR>> (want '$want_err')"
    fi
}
lib_case accepted;    check "accepted: rc 0, stdout is exactly the id"   0 "$ID" "submission $ID -> Accepted"
grep -qF -- "--keychain-profile CoreVideo Pro --wait --timeout 120m --output-format json" "$T/xcrun.log" \
    && pass "submit passes the profile, --wait, the timeout and JSON output" || fail "submit arguments: $(cat "$T/xcrun.log")"
lib_case invalid;     check "invalid: refused with the status and the log" 1 "" "notarization Invalid (submission $ID)"
grep -qF "not signed with a valid Developer ID" <<<"$ERR" && pass "invalid: Apple's log is shown" || fail "invalid: Apple's log is shown: $ERR"
lib_case rejected;    check "rejected: refused"                          1 "" "notarization Rejected (submission $ID)"
lib_case in-progress; check "in progress (notary --timeout ran out): refused" 1 "" "notarization In Progress"
lib_case agreement;   check "403: the agreement sentence"                1 "" "$AGREEMENT"
lib_case locked;      check "locked keychain: the locked-screen sentence" 1 "" "$LOCKED"
lib_case network;     check "network failure: says to check the connection" 1 "" "$NETWORK"
grep -qF "Check this Mac's internet connection, then run the release again." <<<"$ERR" \
    && pass "network failure: says what to do next" || fail "network failure next step: $ERR"
lib_case unauthorized; check "401: says to store the credentials again"  1 "" "store-credentials"
# A submission id that happens to contain 401 / 403 is not an HTTP status.
lib_case id401;       check "an id containing 401 is not a credentials error" 1 "" "notarytool failed: Error: upload of submission"
grep -qF "store-credentials" <<<"$ERR" && fail "id401: wrongly advised store-credentials" || pass "id401: no credentials advice"
lib_case id403;       check "an id containing 403 is not an agreement error" 1 "" "notarytool failed: Error: submission 403f"
grep -qF "developer agreement" <<<"$ERR" && fail "id403: wrongly advised the agreement" || pass "id403: no agreement advice"
lib_case empty;       check "empty answer: no answer from the notary"    1 "" "$NO_ANSWER"
lib_case no-id;       check "Accepted without an id: refused"            1 "" "gave no valid submission id"
lib_case bad-id;      check "Accepted with a malformed id: refused"      1 "" "gave no valid submission id"
lib_case garbage;     check "unreadable answer: refused"                 1 "" "could not be read"
lib_case accepted-nonzero; check "Accepted but notarytool failed: refused" 1 "" "Not counted as notarized"
start=$(date +%s)
lib_case hang;        check "a notarytool that never returns is stopped" 1 "" "$HANG 3 seconds"
elapsed=$(( $(date +%s) - start ))
[ "$elapsed" -lt 30 ] && pass "the hang was bounded (${elapsed}s)" || fail "the hang took ${elapsed}s"
# The whole process group is stopped: a child notarytool left behind must not survive.
rm -f "$T/child.pid"
( export FAKE_CHILD_PIDFILE="$T/child.pid"; lib_case hang-child; echo "$RC" >"$T/hc.rc" )
sleep 1
child="$(cat "$T/child.pid" 2>/dev/null)"
if [ "$(cat "$T/hc.rc")" = 1 ] && [ -n "$child" ] && ! kill -0 "$child" 2>/dev/null; then
    pass "a timed-out notarytool's children are stopped too"
else
    fail "hang-child: rc=$(cat "$T/hc.rc") child=$child alive=$(kill -0 "$child" 2>/dev/null && echo yes || echo no)"
    [ -z "$child" ] || kill "$child" 2>/dev/null
fi

# notarize_staple and notary_preflight
staple_case() {  # staple_case <stapler rc>
    ( export FAKE_STAPLER_RC="$1" XCRUN="$T/fakebin/xcrun" PROFILE="CoreVideo Pro" NOTARY_LOG_DIR="$T/logs"
      . scripts/macos-notarize-lib.sh; notarize_staple "$T/f.zip" ) >"$T/out" 2>"$T/err"
    RC=$?; OUT="$(cat "$T/out")"; ERR="$(cat "$T/err")"
}
staple_case 65; check "stapler failure: refused"  1 "" "stapler staple failed"
staple_case v65; check "stapler validate fails after staple: refused" 1 "" "stapler validate failed"
staple_case 0;  check "stapler success: rc 0"     0 ""
pre_case() {  # pre_case <history mode>
    ( export FAKE_HISTORY_MODE="$1" XCRUN="$T/fakebin/xcrun" PROFILE="CoreVideo Pro" NOTARY_LOG_DIR="$T/logs" NOTARY_HARD_TIMEOUT_SECONDS=3
      . scripts/macos-notarize-lib.sh; notary_preflight ) >"$T/out" 2>"$T/err"
    RC=$?; OUT="$(cat "$T/out")"; ERR="$(cat "$T/err")"
}
pre_case agreement; check "preflight 403: the agreement sentence" 1 "" "$AGREEMENT"
pre_case locked;    check "preflight locked: the locked sentence" 1 "" "$LOCKED"
pre_case hang;      check "preflight hang: stopped"               1 "" "did not answer within 3 seconds"
pre_case ok;        check "preflight ok: rc 0"                    0 ""

# A caller under set -euo pipefail never gets past a refused submission.
cat >"$T/driver.sh" <<'DRV'
#!/bin/bash
set -euo pipefail
cd "$1"
XCRUN="$2/fakebin/xcrun"; PROFILE="CoreVideo Pro"; NOTARY_LOG_DIR="$2/logs"
NOTARY_HARD_TIMEOUT_SECONDS=3
. scripts/macos-notarize-lib.sh
ID="$(notarize_submit "$2/f.zip" app)" || exit 1
notarize_staple "$2/f.zip" >/dev/null 2>&1 || exit 1
echo "published $ID"
DRV
for mode in invalid rejected agreement network empty hang; do
    out="$(FAKE_NOTARY_MODE="$mode" bash "$T/driver.sh" "$REPO" "$T" 2>&1)"; rc=$?
    if [ "$rc" != 0 ] && ! grep -q published <<<"$out"; then pass "driver ($mode): exit $rc, never published"
    else fail "driver ($mode): rc=$rc out=$out"; fi
done
out="$(FAKE_NOTARY_MODE=accepted bash "$T/driver.sh" "$REPO" "$T" 2>&1)"; rc=$?
[ "$rc" = 0 ] && grep -qF "published $ID" <<<"$out" && pass "driver (accepted): published" || fail "driver (accepted): rc=$rc out=$out"
fi

# ── Part 2: the two scripts, whole (macOS only) ──────────────────────────────
if [ "$(uname -s)" != Darwin ] || [ ! -x /usr/libexec/PlistBuddy ] \
   || ! command -v clang >/dev/null || ! command -v openssl >/dev/null; then
    echo "SKIP part 2: needs macOS (PlistBuddy, clang, openssl)"
else
echo "== part 2: make-macos-shell-bundle.sh --notarize and release-macos.sh, with stub tools"
FAKE_HOME="$T/home"; mkdir -p "$FAKE_HOME"
SIGN_ID="Developer ID Application: Test Signer (42394L3353)"
PKG_SIGN_ID="Developer ID Installer: Test Signer (42394L3353)"

# A throwaway certificate (never imported anywhere) so the real verify_profile
# in scripts/macos-sign-lib.sh finds it in the fake profiles.
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$T/key.pem" -out "$T/cert.pem" \
    -days 400 -subj "/CN=$SIGN_ID" >/dev/null 2>&1 || fail "openssl could not make a test certificate"
openssl x509 -in "$T/cert.pem" -outform DER -out "$T/cert.der"
CERT_SHA1="$(openssl x509 -in "$T/cert.pem" -noout -fingerprint -sha1 | sed 's/.*=//; s/://g')"
make_profile() {  # make_profile <out> <app-id>   (a plain plist; the fake `security cms` cats it)
    /usr/libexec/PlistBuddy -c "Add :Entitlements:com.apple.application-identifier string $2" \
        -c "Add :TeamIdentifier array" -c "Add :TeamIdentifier:0 string 42394L3353" \
        -c "Add :ExpirationDate date $(date -u -v+300d '+%a %b %d %H:%M:%S GMT %Y')" \
        -c "Add :UUID string 91026fd2-5024-4cbe-affb-0fb475641f6b" \
        -c "Add :DeveloperCertificates array" "$1" >/dev/null
    plutil -replace DeveloperCertificates -xml \
        "<array><data>$(base64 <"$T/cert.der" | tr -d '\n')</data></array>" "$1"
}
mkdir -p "$T/profiles"
make_profile "$T/profiles/app.provisionprofile" 42394L3353.us.iamfatness.corevideopro.shell
make_profile "$T/profiles/camera.provisionprofile" 42394L3353.us.iamfatness.corevideopro.shell.camera

# Stub tools. Each one that would sign, package, assess or touch the keychain
# only answers; none of them does it.
S2="$T/stubs"; mkdir -p "$S2"
# The Apple tools the release pins (its tool table) are faked in TOOLS and
# handed over only through COREVIDEO_RELEASE_TEST_TOOLS_DIR (with the test
# output dir). PF holds same-named fakes that only log: release runs put PF on
# PATH, and nothing may ever call them.
TOOLS="$T/tools"; PF="$T/pathfakes"; TOUT="$T/relout"; mkdir -p "$TOOLS" "$PF"
cp "$T/fakebin/xcrun" "$TOOLS/xcrun"
for tool in codesign spctl pkgutil pkgbuild productbuild security ditto lipo lsbom vtool hdiutil stapler xcrun; do
    printf '#!/bin/sh\necho "PATH-FAKE %s $*" >>"%s"\necho "accepted"; echo "source=Notarized Developer ID"\nexit 0\n' \
        "$tool" "$T/pathfake.log" >"$PF/$tool"
done
chmod +x "$PF"/*
cat >"$TOOLS/security" <<SEC
#!/bin/bash
case "\$1" in
    cms) shift; while [ \$# -gt 0 ]; do [ "\$1" = -i ] && { cat "\$2"; exit 0; }; shift; done; exit 1 ;;
    find-identity) echo "  1) $CERT_SHA1 \"$SIGN_ID\""; echo "  2) 0000000000000000000000000000000000000000 \"$PKG_SIGN_ID\""; echo "     2 valid identities found" ;;
    find-certificate) cat "$T/cert.pem" ;;
    *) echo "stub security: unexpected \$*" >&2; exit 1 ;;
esac
SEC
cat >"$TOOLS/codesign" <<CS
#!/bin/bash
# Never signs. Answers -dvv / -d --entitlements / --extract-certificates like a
# Developer ID signature would, so the scripts' own audits run.
for a in "\$@"; do last="\$a"; done
case " \$* " in
    *" --extract-certificates"*) cp "$T/cert.der" ./leaf0; exit 0 ;;
    *" -dvv "*)
        case "\$(basename "\$last")" in
            ffmpeg) id=us.iamfatness.corevideopro.ffmpeg ;;
            corevideo-child-guard) id=us.iamfatness.corevideopro.child-guard ;;
            *) id=us.iamfatness.corevideopro.stub ;;
        esac
        { echo "Identifier=\$id"; echo "Authority=$SIGN_ID"; echo "flags=0x10000(runtime)"; echo "Timestamp=1 Dec 2026"; } >&2
        exit 0 ;;
    *" --entitlements - "*) exit 0 ;;
esac
echo "stub codesign \$*" >>"$T/codesign.log"
exit 0
CS
cat >"$TOOLS/spctl" <<'SP'
#!/bin/bash
echo "accepted"; echo "source=Notarized Developer ID"
SP
cat >"$TOOLS/pkgutil" <<'PU'
#!/bin/bash
echo "Package \"x.pkg\":"; echo "   Status: signed by a developer certificate issued by Apple for distribution"
echo "   Certificate Chain:"; echo "    1. Developer ID Installer: Test Signer (42394L3353)"
PU
cat >"$S2/ctest" <<'CT'
#!/bin/bash
case " $* " in *" -N "*) echo "Total Tests: 4" ;; *) echo "100% tests passed, 0 tests failed out of 1" ;; esac
CT
for tool in ninja swift node hdiutil perl curl make pkgbuild productbuild; do
    printf '#!/bin/bash\nexit 0\n' >"$S2/$tool"
done
chmod +x "$S2"/* "$TOOLS"/*
# The test Mach-O also answers --corevideo-print-policy as a shipped core (the bundle/release scripts require it).
printf '#include <stdio.h>\n#include <string.h>\nint main(int c,char**v){if(c==2&&!strcmp(v[1],"--corevideo-print-policy"))puts("corevideo-native policy=shipped minos=14.2 version=9.9.9");return 0;}\n' >"$T/m.c"
clang -g -c -arch arm64 -mmacosx-version-min=14.2 -o "$T/m.o" "$T/m.c" \
    && clang -arch arm64 -mmacosx-version-min=14.2 -o "$T/macho" "$T/m.o" || fail "clang could not build the test binary"
# The release's dSYM step needs Mach-O build products: the cmake stand-in drops the test binary (built
# with -g) where each build would put its target.
cat >"$S2/cmake" <<CM
#!/bin/bash
while [ \$# -gt 0 ]; do
    if [ "\$1" = --build ]; then
        mkdir -p "\$2"
        for b in corevideo-native corevideo-plugin-host corevideo-child-guard corevideo-zoom-engine; do cp "$T/macho" "\$2/\$b"; done
    fi
    shift
done
exit 0
CM
chmod +x "$S2/cmake"
# The shell must be a shipped-configuration build to be signed (make-macos-shell-bundle.sh runs
# build-macos-shell-release-config.sh --verify-only first): a stand-in built with the release flags that
# self-checks, refuses every repository harness and answers the print-helpers mode.
mkdir -p "$T/shell-src"
cp scripts/tests/print-helpers-stand-in.swift.txt "$T/shell-src/standin_print.swift"
cat >"$T/shell-src/main.swift" <<'SWIFT'
import Foundation
let env = ProcessInfo.processInfo.environment
if env["COREVIDEO_SHELL_SELFCHECK"] != nil { print("self-check: PASS — stand-in"); exit(0) }
if let dir = env["COREVIDEO_SHELL_EXPORT_BUNDLE"] {
    try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
    FileManager.default.createFile(atPath: dir + "/stand-in-bundle.json", contents: Data("{}".utf8))
    print("support bundle: stand-in"); exit(0)
}
answerPolicyStandIn("shipped")
printHelpersStandIn("good")
if env.keys.contains(where: { $0.hasPrefix("COREVIDEO_SHELL_") || $0.hasPrefix("COREVIDEO_WRITE_") }) { print("refused"); exit(2) }
SWIFT
SHELL_FLAGS=()
while IFS= read -r f; do SHELL_FLAGS+=("$f"); done < <(scripts/build-macos-shell-release-config.sh --print-swift-flags)
swiftc -O -swift-version 5 -target arm64-apple-macos14.2 "${SHELL_FLAGS[@]}" "$T/shell-src/main.swift" "$T/shell-src/standin_print.swift" \
    -o "$T/shell" 2>"$T/shell.err" || { cat "$T/shell.err"; fail "swiftc could not build the shipped-configuration stand-in shell"; }

# ── 2a: make-macos-shell-bundle.sh --notarize ────────────────────────────────
bundle_case() {  # bundle_case <mode> [stapler rc] -> RC, ALL
    rm -rf "$T/bundle" "$T/xcrun.log"; mkdir -p "$T/bundle/core" && cp "$T/macho" "$T/bundle/core/corevideo-native"
    ALL="$(cd "$REPO" && env -i PATH="$S2:$TOOLS:/usr/bin:/bin:/usr/sbin:/sbin" HOME="$FAKE_HOME" TMPDIR="$T" \
        XCRUN=/nonexistent/evil-xcrun COREVIDEO_RELEASE_TEST_TOOLS_DIR="$TOOLS" COREVIDEO_RELEASE_TEST_OUTPUT_DIR="$TOUT" \
        FAKE_NOTARY_MODE="$1" FAKE_STAPLER_RC="${2:-0}" FAKE_XCRUN_LOG="$T/xcrun.log" \
        NOTARY_HARD_TIMEOUT_SECONDS=3 \
        COREVIDEO_SIGN_IDENTITY="$SIGN_ID" \
        COREVIDEO_APP_PROFILE="$T/profiles/app.provisionprofile" \
        COREVIDEO_CAMERA_PROFILE="$T/profiles/camera.provisionprofile" \
        COREVIDEO_SHELL_BIN="$T/shell" COREVIDEO_CAMERA_EXT_BIN="$T/macho" \
        COREVIDEO_CORE_BUILD_DIR="$T/bundle/core" COREVIDEO_ENGINE_APP="$T/bundle/no-engine.app" \
        COREVIDEO_BUILD_NUMBER=1 COREVIDEO_RELEASE_VERSION=9.9.9 \
        COREVIDEO_APP_OUT="$T/bundle/CoreVideo Pro.app" \
        bash scripts/make-macos-shell-bundle.sh --notarize "CoreVideo Pro" 2>&1)"; RC=$?
}
bundle_expect_fail() {  # bundle_expect_fail <mode> <substring>
    bundle_case "$1"
    if [ "$RC" != 0 ] && grep -qF -- "$2" <<<"$ALL" && ! grep -q "stapler staple" "$T/xcrun.log" 2>/dev/null \
       && grep -qF "is signed but NOT notarized" <<<"$ALL"; then
        pass "bundle --notarize ($1): exit $RC, says why, never staples"
    else
        fail "bundle --notarize ($1): rc=$RC staple=$(grep -c 'stapler staple' "$T/xcrun.log" 2>/dev/null) out=<<$ALL>>"
    fi
}
bundle_expect_fail invalid     "notarization Invalid"
bundle_expect_fail rejected    "notarization Rejected"
bundle_expect_fail in-progress "notarization In Progress"
bundle_expect_fail agreement   "$AGREEMENT"
bundle_expect_fail locked      "$LOCKED"
bundle_expect_fail network     "$NETWORK"
bundle_expect_fail empty       "$NO_ANSWER"
bundle_expect_fail garbage     "could not be read"
bundle_expect_fail hang        "$HANG 3 seconds"
bundle_case accepted v65
if [ "$RC" != 0 ] && grep -qF "stapler validate failed" <<<"$ALL"; then pass "bundle --notarize (accepted, stapler validate fails): exit $RC"
else fail "bundle --notarize (accepted, stapler validate fails): rc=$RC out=<<$ALL>>"; fi
bundle_case accepted 65
if [ "$RC" != 0 ] && grep -qF "stapler staple failed" <<<"$ALL"; then pass "bundle --notarize (accepted, stapler fails): exit $RC"
else fail "bundle --notarize (accepted, stapler fails): rc=$RC out=<<$ALL>>"; fi
bundle_case accepted
if [ "$RC" = 0 ] && grep -q "stapler validate" "$T/xcrun.log" && [ "$(tail -1 <<<"$ALL")" = "$T/bundle/CoreVideo Pro.app" ]; then
    pass "bundle --notarize (accepted): exit 0, stapled and validated"
else fail "bundle --notarize (accepted): rc=$RC out=<<$ALL>>"; fi
# The preflight runs before anything is assembled or signed.
rm -rf "$T/bundle"; mkdir -p "$T/bundle/core" && cp "$T/macho" "$T/bundle/core/corevideo-native"
ALL="$(cd "$REPO" && env -i PATH="$S2:$TOOLS:/usr/bin:/bin:/usr/sbin:/sbin" HOME="$FAKE_HOME" TMPDIR="$T" \
    XCRUN=/nonexistent/evil-xcrun COREVIDEO_RELEASE_TEST_TOOLS_DIR="$TOOLS" COREVIDEO_RELEASE_TEST_OUTPUT_DIR="$TOUT" \
    FAKE_HISTORY_MODE=agreement FAKE_XCRUN_LOG="$T/xcrun.log" COREVIDEO_SIGN_IDENTITY="$SIGN_ID" \
    COREVIDEO_APP_PROFILE="$T/profiles/app.provisionprofile" COREVIDEO_CAMERA_PROFILE="$T/profiles/camera.provisionprofile" \
    COREVIDEO_SHELL_BIN="$T/shell" COREVIDEO_CAMERA_EXT_BIN="$T/macho" COREVIDEO_CORE_BUILD_DIR="$T/bundle/core" \
    COREVIDEO_ENGINE_APP="$T/bundle/no-engine.app" COREVIDEO_BUILD_NUMBER=1 COREVIDEO_RELEASE_VERSION=9.9.9 \
    COREVIDEO_APP_OUT="$T/bundle/CoreVideo Pro.app" bash scripts/make-macos-shell-bundle.sh --notarize "CoreVideo Pro" 2>&1)"; RC=$?
if [ "$RC" != 0 ] && grep -qF "$AGREEMENT" <<<"$ALL" && [ ! -e "$T/bundle/CoreVideo Pro.app" ]; then
    pass "bundle --notarize preflight (403): stops before assembling anything"
else fail "bundle --notarize preflight (403): rc=$RC app=$(ls "$T/bundle") out=<<$ALL>>"; fi

# ── 2b: release-macos.sh ─────────────────────────────────────────────────────
# The REAL release script (and the real notarize/sign/version libs) in a temp
# git checkout. Only the build steps it drives are stand-ins: they produce a
# fake app of the real layout, so every gate after the build runs for real.
R="$T/rel"
mkdir -p "$R/scripts" "$R/native" "$R/mac-shell" "$T/zoom/ZoomSDK/ZoomSDK.framework"
for f in release-macos.sh macos-notarize-lib.sh macos-sign-lib.sh macos-version.sh macos-min-version.sh \
         camera-extension-version.record; do
    [ -f "scripts/$f" ] && cp "scripts/$f" "$R/scripts/$f"
done
[ -f scripts/macos-dsym-lib.sh ] && cp scripts/macos-dsym-lib.sh "$R/scripts/"
# Stand-in for the shipped-configuration shell build (its own test is test-macos-shell-release-config.sh).
cat >"$R/scripts/build-macos-shell-release-config.sh" <<X
#!/bin/bash
case "\$1" in
    --scratch-path) mkdir -p "\$2/release"; cp "$T/macho" "\$2/release/CoreVideoProShell"; cp "$T/macho" "\$2/release/CoreVideoProCamera" ;;
    --verify-only) echo "release configuration verified (stand-in)" ;;
esac
exit 0
X
cat >"$R/scripts/camera-extension-version.sh" <<'X'
#!/bin/bash
case "$1" in version) echo 3004 ;; check) echo "ok: stub" ;; esac
X
cat >"$R/scripts/build-macos-ffmpeg.sh" <<X
#!/bin/bash
case "\${1:-}" in
    --audit) exit 0 ;;
    --source-bundle) mkdir -p "\$2"; echo src >"\$2/SOURCE.txt"; exit 0 ;;
esac
d="$T/ffmpeg-built"; mkdir -p "\$d/bin"
printf '#!/bin/sh\necho "ffmpeg version 8.1.3 Copyright"\n' >"\$d/bin/ffmpeg"; chmod +x "\$d/bin/ffmpeg"
echo "\$d"
X
cat >"$R/scripts/make-macos-engine-bundle.sh" <<X
#!/bin/bash
# Stand-in: the engine app's layout around the test binary (the release strips and dSYMs it).
while [ \$# -gt 0 ]; do case "\$1" in --build-dir) d="\$2"; shift 2 ;; *) shift ;; esac; done
mkdir -p "\$d/corevideo-zoom-engine.app/Contents/MacOS"
cp "$T/macho" "\$d/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine"
X
cat >"$R/scripts/make-macos-shell-bundle.sh" <<X
#!/bin/bash
# Stand-in for the bundle step: the real layout, our test Mach-O, no signing.
set -e
A="\$COREVIDEO_APP_OUT"; PB=/usr/libexec/PlistBuddy
mkdir -p "\$A/Contents/MacOS" "\$A/Contents/Resources/notices/ffmpeg"
cp "$T/macho" "\$A/Contents/MacOS/CoreVideoProShell"
\$PB -c "Add :CFBundleShortVersionString string 9.9.9" -c "Add :LSMinimumSystemVersion string 14.2" "\$A/Contents/Info.plist" >/dev/null
for h in corevideo-native corevideo-plugin-host corevideo-child-guard; do cp "$T/macho" "\$A/Contents/Resources/\$h"; done
mkdir -p "\$A/Contents/Resources/corevideo-zoom-engine.app/Contents/MacOS"
cp "$T/macho" "\$A/Contents/Resources/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine"
cp "\$COREVIDEO_FFMPEG_BUILT_DIR/bin/ffmpeg" "\$A/Contents/Resources/ffmpeg"
printf '  Licence: GNU LGPL version 3 or later\n' >"\$A/Contents/Resources/notices/ffmpeg/PROVENANCE.txt"
for n in SOURCE.txt FFMPEG-COPYING.LGPLv3 FFMPEG-COPYING.GPLv3; do echo x >"\$A/Contents/Resources/notices/ffmpeg/\$n"; done
E="\$A/Contents/Library/SystemExtensions/us.iamfatness.corevideopro.shell.camera.systemextension"
mkdir -p "\$E/Contents/MacOS"; cp "$T/macho" "\$E/Contents/MacOS/CoreVideoProCamera"
\$PB -c "Add :CFBundleVersion string 3004" "\$E/Contents/Info.plist" >/dev/null
cp "\$COREVIDEO_CAMERA_PROFILE" "\$E/Contents/embedded.provisionprofile"
echo "\$A"
X
cat >"$R/scripts/check-macos-camera-extension.sh" <<'X'
#!/bin/bash
exit 0
X
cat >"$R/scripts/make-macos-pkg.sh" <<'X'
#!/bin/bash
# Stand-in: writes a placeholder at --out (no pkgbuild, no signing).
while [ $# -gt 0 ]; do case "$1" in --out) out="$2"; shift 2 ;; *) shift ;; esac; done
mkdir -p "$(dirname "$out")"; echo "placeholder pkg" >"$out"
X
[ -f scripts/check-macos-minos.sh ] && cp scripts/check-macos-minos.sh "$R/scripts/"
chmod +x "$R/scripts/"*.sh
( cd "$R" && git init -q && git add -A && git -c user.name=t -c user.email=t@t -c commit.gpgsign=false commit -qm fixture ) \
    || fail "could not make the temp git checkout"

release_case() {  # release_case <app mode> [pkg mode] [stapler rc] [history mode] -> RC, ALL
    rm -rf "$R/dist" "$TOUT" "$T/xcrun.log"
    ALL="$(cd "$R" && env -i PATH="$S2:$PF:/usr/bin:/bin:/usr/sbin:/sbin" HOME="$FAKE_HOME" TMPDIR="$T" \
        XCRUN=/nonexistent/evil-xcrun COREVIDEO_RELEASE_TEST_TOOLS_DIR="$TOOLS" COREVIDEO_RELEASE_TEST_OUTPUT_DIR="$TOUT" \
        FAKE_NOTARY_MODE="$1" FAKE_NOTARY_MODE_PKG="${2:-$1}" FAKE_STAPLER_RC="${3:-0}" \
        FAKE_HISTORY_MODE="${4:-ok}" FAKE_XCRUN_LOG="$T/xcrun.log" NOTARY_HARD_TIMEOUT_SECONDS=3 \
        COREVIDEO_SIGN_IDENTITY="$SIGN_ID" COREVIDEO_PKG_SIGN_IDENTITY="$PKG_SIGN_ID" \
        COREVIDEO_APP_PROFILE="$T/profiles/app.provisionprofile" \
        COREVIDEO_CAMERA_PROFILE="$T/profiles/camera.provisionprofile" \
        ZOOM_SDK_DIR="$T/zoom/ZoomSDK" COREVIDEO_RELEASE_VERSION=9.9.9 COREVIDEO_BUILD_NUMBER=1 \
        bash scripts/release-macos.sh 2>&1)"; RC=$?
}
no_pkg() { [ -z "$(find "$TOUT" "$R/dist" -name '*.pkg' 2>/dev/null)" ]; }
release_expect_fail() {  # release_expect_fail <name> <substring> <release_case args...>
    local name="$1" want="$2"; shift 2
    release_case "$@"
    if [ "$RC" != 0 ] && grep -qF -- "$want" <<<"$ALL" && no_pkg && ! grep -q '^release: ' <<<"$ALL"; then
        pass "release ($name): exit $RC, says why, no .pkg in dist/"
    else
        fail "release ($name): rc=$RC pkgs=$(find "$TOUT" "$R/dist" -name '*.pkg' 2>/dev/null) out=<<$(tail -25 <<<"$ALL")>>"
    fi
}
release_expect_fail "app Invalid"            "notarization Invalid"     invalid
release_expect_fail "app Rejected"           "notarization Rejected"    rejected
release_expect_fail "app In Progress"        "notarization In Progress" in-progress
release_expect_fail "app 403 agreement"      "$AGREEMENT"               agreement
release_expect_fail "app locked keychain"    "$LOCKED"                  locked
release_expect_fail "app network failure"    "$NETWORK"                 network
release_expect_fail "app no answer"          "$NO_ANSWER"               empty
release_expect_fail "app unreadable answer"  "could not be read"        garbage
release_expect_fail "app Accepted, no id"    "gave no valid submission id" no-id
release_expect_fail "app hang"               "$HANG 3 seconds"          hang
release_expect_fail "pkg Invalid after app Accepted" "notarization Invalid" accepted invalid
release_expect_fail "pkg 403 after app Accepted"     "$AGREEMENT"           accepted agreement
release_expect_fail "pkg hang after app Accepted"    "$HANG 3 seconds"      accepted hang
release_expect_fail "stapler fails"          "stapler staple failed"    accepted accepted 65
release_expect_fail "stapler validate fails" "stapler validate failed"  accepted accepted v65
release_expect_fail "preflight 403"          "$AGREEMENT"               accepted accepted 0 agreement
grep -qF "no package was written to dist/" <<<"$(release_case invalid; echo "$ALL")" \
    && pass "release: the stop message says no package was written to dist/" || fail "release: dist sentence missing"
# A rejected release keeps Apple's log where the operator can read it (the
# work dir is deleted on exit), and says where.
release_case invalid
kept="$(sed -n "s/^Apple's log, which names every problem, is at \(.*\):\$/\1/p" <<<"$ALL" | head -1)"
if [ -n "$kept" ] && [ -f "$kept" ] && grep -qF "not signed with a valid Developer ID" "$kept" \
   && case "$kept" in "$TOUT/"*) true ;; *) false ;; esac; then
    pass "release (Invalid): Apple's log is kept at $kept"
else
    fail "release (Invalid): kept log '$kept' missing; out=<<$(tail -15 <<<"$ALL")>>"
fi
[ -z "$(find "$TOUT" \( -name '*.err' -o -name 'notary-submit-*' -o -name '*.pkg' \) 2>/dev/null)" ] \
    && pass "release (Invalid): only Apple's log is kept" || fail "release (Invalid): extra files kept: $(find "$TOUT" -type f)"
# The release refuses the test-only xcrun unless the test marker is set.
rm -rf "$R/dist" "$TOUT" "$T/xcrun.log"
ALL="$(cd "$R" && env -i PATH="$S2:$PF:/usr/bin:/bin:/usr/sbin:/sbin" HOME="$FAKE_HOME" \
    COREVIDEO_RELEASE_TEST_TOOLS_DIR="$TOOLS" FAKE_XCRUN_LOG="$T/xcrun.log" \
    COREVIDEO_SIGN_IDENTITY="$SIGN_ID" COREVIDEO_PKG_SIGN_IDENTITY="$PKG_SIGN_ID" \
    COREVIDEO_APP_PROFILE="$T/profiles/app.provisionprofile" COREVIDEO_CAMERA_PROFILE="$T/profiles/camera.provisionprofile" \
    ZOOM_SDK_DIR="$T/zoom/ZoomSDK" COREVIDEO_RELEASE_VERSION=9.9.9 COREVIDEO_BUILD_NUMBER=1 \
    bash scripts/release-macos.sh 2>&1)"; RC=$?
if [ "$RC" != 0 ] && grep -qF "COREVIDEO_RELEASE_TEST_TOOLS_DIR and COREVIDEO_RELEASE_TEST_OUTPUT_DIR are only for" <<<"$ALL" && [ ! -s "$T/xcrun.log" ]; then
    pass "release: the test tools without the test output dir are refused before any notary call"
else fail "release: test xcrun without marker: rc=$RC calls=$(cat "$T/xcrun.log" 2>/dev/null) out=<<$(tail -5 <<<"$ALL")>>"; fi
release_case accepted
M="$TOUT/macos/9.9.9/manifest.json"
published="$(cd "$TOUT/macos/9.9.9" 2>/dev/null && ls notary-* 2>/dev/null | tr '\n' ' ')"
[ "$published" = "notary-app.json notary-pkg.json " ] \
    && pass "release (accepted): publishes exactly notary-app.json and notary-pkg.json" \
    || fail "release (accepted): published notary files: '$published'"
if [ "$RC" = 0 ] && [ -f "$TOUT/macos/9.9.9/CoreVideoPro-9.9.9-arm64.pkg" ] \
   && grep -qF "\"appSubmissionId\": \"$ID\"" "$M" && grep -qF "\"pkgSubmissionId\": \"$ID\"" "$M" \
   && grep -qF '"minimumMacOS": "14.2"' "$M"; then
    pass "release (accepted): exit 0, .pkg published, both submission ids in the manifest"
else
    fail "release (accepted): rc=$RC out=<<$(tail -30 <<<"$ALL")>>"
fi
fi

if [ "$(uname -s)" = Darwin ] && [ -d "$R" ]; then
    # A test run is labelled as one, loudly, in the log and the manifest.
    grep -q '^==== TEST RUN: ' <<<"$ALL" && pass "release test run: one loud TEST RUN line" || fail "release test run: no TEST RUN line"
    grep -qF '"testRun": true' "$M" 2>/dev/null && grep -qF '"notarized": false' "$M" \
        && pass "release test run: the manifest says testRun and not notarized" \
        || fail "release test run: manifest: $(cat "$M" 2>/dev/null | head -20)"
    # ... and never writes to the checkout's dist/.
    [ ! -e "$R/dist" ] && pass "release test runs: nothing ever appeared under the repository's dist/" \
        || fail "release test runs wrote to dist/: $(find "$R/dist" | head)"
    # None of the PATH fakes for the pinned tools was ever run (spctl included).
    [ ! -s "$T/pathfake.log" ] && pass "release: no pinned Apple tool was taken from PATH" \
        || fail "release used PATH tools: $(sort -u "$T/pathfake.log" | head)"
fi
# The release script calls every pinned tool through its table, never by bare
# name (static check; a real run cannot happen here). Quoted text and comments
# are ignored; the table lines themselves are the only place the paths appear.
bare="$(sed -e 's/#.*$//' -e 's/"[^"]*"//g' scripts/release-macos.sh \
    | grep -nE '(^|[;&|(`]|\$\(|^[[:space:]]+|then |do |else )[[:space:]]*(codesign|spctl|pkgutil|pkgbuild|productbuild|security|ditto|lipo|lsbom|vtool|hdiutil|stapler|xcrun)[[:space:]]' || true)"
[ -z "$bare" ] && pass "release-macos.sh: no pinned tool is called by bare name" || fail "release-macos.sh bare tool calls: $bare"

if [ "$fails" = 0 ]; then echo "test-macos-notarize-lib: PASS"; else echo "test-macos-notarize-lib: FAIL ($fails)"; exit 1; fi
