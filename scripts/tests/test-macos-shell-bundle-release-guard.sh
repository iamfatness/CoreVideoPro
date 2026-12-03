#!/bin/bash
# scripts/make-macos-shell-bundle.sh signs with a real identity (or notarizes) ONLY a shell that passes
# scripts/build-macos-shell-release-config.sh --verify-only: a developer build (harness live, build paths
# embedded) is refused before anything is signed. Ad-hoc bundling still works and says it is not a
# release build. Stub tools only: codesign / security / xcrun on PATH record calls and sign nothing.
#
#   scripts/tests/test-macos-shell-bundle-release-guard.sh
set -uo pipefail
cd "$(dirname "$0")/../.."
fail=0
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fail=1; fi; }
T="$(mktemp -d "${TMPDIR:-/tmp}/cvp-bundle-guard-test.XXXXXX")"
trap 'rm -rf "$T"' EXIT
T="$(cd "$T" && pwd -P)"

mkdir -p "$T/bin"
for tool in codesign security xcrun spctl; do
    printf '#!/bin/bash\necho "%s $*" >>"%s/calls.log"\nexit 0\n' "$tool" "$T" >"$T/bin/$tool"
    chmod +x "$T/bin/$tool"
done

FLAGS=()
while IFS= read -r f; do FLAGS+=("$f"); done < <(scripts/build-macos-shell-release-config.sh --print-swift-flags)
stand_in() {  # stand_in <name> dev|release
    cat >"$T/$1.swift" <<SWIFT
import Foundation
let env = ProcessInfo.processInfo.environment
if env["COREVIDEO_SHELL_SELFCHECK"] != nil { print("self-check: PASS — stand-in"); exit(0) }
if env["COREVIDEO_SHELL_PRINT_HELPERS"] != nil {
    print("bundle resources: \(Bundle.main.resourcePath ?? "none")"); print("helper core: missing: none.")
    print("helper plugin-host: \(Bundle.main.resourcePath ?? "none")/corevideo-plugin-host")
    print("print-helpers: shipped build"); exit(0)
}
if env.keys.contains(where: { \$0.hasPrefix("COREVIDEO_SHELL_") || \$0.hasPrefix("COREVIDEO_WRITE_") }) {
    if "$2" == "dev" { print("running harness"); print("  running case"); exit(0) }
    print("refused"); exit(2)
}
SWIFT
    local extra=()
    [ "$2" = release ] && extra=("${FLAGS[@]}")
    swiftc -O -swift-version 5 ${extra[@]+"${extra[@]}"} "$T/$1.swift" -o "$T/$1" 2>"$T/$1.err" || { cat "$T/$1.err"; echo "FAIL swiftc $1"; exit 1; }
}
stand_in devshell dev
stand_in relshell release
stand_in camera release

bundle() {  # bundle <shell> <sign-id or -> [args...]
    local shell="$1" id="$2"; shift 2
    rm -f "$T/calls.log"
    PATH="$T/bin:$PATH" COREVIDEO_SIGN_IDENTITY="$id" COREVIDEO_SHELL_BIN="$shell" COREVIDEO_CAMERA_EXT_BIN="$T/camera" \
        COREVIDEO_APP_OUT="$T/out/CoreVideo Pro.app" COREVIDEO_REQUIRE_HELPERS=0 \
        COREVIDEO_CORE_BUILD_DIR="$T/none" COREVIDEO_ENGINE_APP="$T/none/engine.app" COREVIDEO_FFMPEG_BUILT_DIR="$T/none" \
        COREVIDEO_APP_PROFILE="$T/none/app.provisionprofile" COREVIDEO_CAMERA_PROFILE="$T/none/camera.provisionprofile" \
        scripts/make-macos-shell-bundle.sh "$@"
}

ID="Developer ID Application: Stub Test (STUBTEAM00)"
bundle "$T/devshell" "$ID" >"$T/dev.out" 2>&1; rc=$?
check "a developer-build shell is REFUSED for a real-identity sign" '[ $rc -ne 0 ] && grep -q "refusing to sign" "$T/dev.out"'
check "and nothing was signed" '! grep -q "^codesign" "$T/calls.log" 2>/dev/null'
bundle "$T/devshell" "$ID" --notarize "Stub Profile" >"$T/devn.out" 2>&1; rc=$?
check "a developer-build shell is REFUSED for notarization" '[ $rc -ne 0 ] && grep -q "refusing to sign" "$T/devn.out" && ! grep -q "^xcrun" "$T/calls.log" 2>/dev/null'
bundle "$T/relshell" "$ID" >"$T/rel.out" 2>&1; rc=$?
check "a release-configuration shell passes the guard (then stops at the missing profiles, unsigned)" \
    'grep -q "release configuration verified" "$T/rel.out" && grep -q "provisioning profiles" "$T/rel.out" && ! grep -q "^codesign" "$T/calls.log" 2>/dev/null'
bundle "$T/devshell" - >"$T/adhoc.out" 2>&1; rc=$?
check "ad-hoc bundling of a developer build still works" '[ $rc -eq 0 ] && [ -x "$T/out/CoreVideo Pro.app/Contents/MacOS/CoreVideoProShell" ]'
check "and says it is not a release build" 'grep -q "not a release build" "$T/adhoc.out"'
check "the guard runs before the profile checks and any signing" \
    '[ "$(grep -n "verify-only" scripts/make-macos-shell-bundle.sh | head -1 | cut -d: -f1)" -lt "$(grep -n "verify_profile \"\$APP_PROFILE\"" scripts/make-macos-shell-bundle.sh | head -1 | cut -d: -f1)" ]'
# The pre-sign gate cannot be swapped or turned off from the environment (COREVIDEO_PRE_SIGN_GATE is gone);
# the test-only override is refused without its test marker.
printf '#!/bin/bash\ntouch "%s/gate-ran"\nexit 0\n' "$T" >"$T/stand-in-gate" && chmod +x "$T/stand-in-gate"
COREVIDEO_PRE_SIGN_GATE=/usr/bin/true bundle "$T/relshell" "$ID" >"$T/oldgate.out" 2>&1; rc=$?
check "COREVIDEO_PRE_SIGN_GATE is refused (exit 2), nothing signed" \
    '[ $rc -eq 2 ] && grep -q "COREVIDEO_PRE_SIGN_GATE is no longer read" "$T/oldgate.out" && ! grep -q "^codesign" "$T/calls.log" 2>/dev/null'
COREVIDEO_TEST_PRE_SIGN_GATE="$T/stand-in-gate" bundle "$T/devshell" - >"$T/nomarker.out" 2>&1; rc=$?
check "the test-only gate override without its test marker is refused (exit 2)" \
    '[ $rc -eq 2 ] && grep -q "test-only" "$T/nomarker.out" && [ ! -e "$T/gate-ran" ]'
echo "not-the-marker" >"$T/badmarker"
COREVIDEO_TEST_PRE_SIGN_GATE="$T/stand-in-gate" COREVIDEO_SCRIPT_TEST_MARKER="$T/badmarker" bundle "$T/devshell" - >"$T/badmarker.out" 2>&1; rc=$?
check "a wrong test marker is refused too" '[ $rc -eq 2 ] && [ ! -e "$T/gate-ran" ]'
echo "corevideo-script-test" >"$T/marker"
COREVIDEO_TEST_PRE_SIGN_GATE="$T/stand-in-gate" COREVIDEO_SCRIPT_TEST_MARKER="$T/marker" bundle "$T/devshell" - >"$T/marker.out" 2>&1; rc=$?
check "with its test marker the stand-in gate runs" '[ $rc -eq 0 ] && [ -e "$T/gate-ran" ]'
check "a real-identity sign always uses the fixed gate" \
    'grep -q "PRE_SIGN_GATE=\"\${TEST_GATE:-scripts/check-macos-no-build-paths.sh}\"" scripts/make-macos-shell-bundle.sh && ! grep -q "COREVIDEO_PRE_SIGN_GATE=" scripts/release-macos.sh'
[ "$fail" = 0 ] && echo "test-macos-shell-bundle-release-guard: PASS" || { echo "test-macos-shell-bundle-release-guard: FAIL"; exit 1; }
