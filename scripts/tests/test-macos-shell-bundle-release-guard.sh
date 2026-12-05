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
if let dir = env["COREVIDEO_SHELL_EXPORT_BUNDLE"] {
    try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
    FileManager.default.createFile(atPath: dir + "/stand-in-bundle.json", contents: Data("{}".utf8))
    print("support bundle: stand-in"); exit(0)
}
answerPolicyStandIn("$2" == "dev" ? "developer" : "shipped")
printHelpersStandIn("good")
if env.keys.contains(where: { \$0.hasPrefix("COREVIDEO_SHELL_") || \$0.hasPrefix("COREVIDEO_WRITE_") }) {
    if "$2" == "dev" { print("running harness"); print("  running case"); exit(0) }
    print("refused"); exit(2)
}
SWIFT
    local extra=()
    [ "$2" = release ] && extra=("${FLAGS[@]}")
    mkdir -p "$T/src-$1" && mv "$T/$1.swift" "$T/src-$1/main.swift" && cp scripts/tests/print-helpers-stand-in.swift.txt "$T/src-$1/standin_print.swift"
    swiftc -O -swift-version 5 ${extra[@]+"${extra[@]}"} "$T/src-$1/main.swift" "$T/src-$1/standin_print.swift" -o "$T/$1" 2>"$T/$1.err" || { cat "$T/$1.err"; echo "FAIL swiftc $1"; exit 1; }
}
stand_in devshell dev
stand_in relshell release
stand_in camera release

bundle() {  # bundle <shell> <sign-id or -> [args...]
    local shell="$1" id="$2"; shift 2
    rm -f "$T/calls.log"
    PATH="$T/bin:$PATH" COREVIDEO_SIGN_IDENTITY="$id" COREVIDEO_SHELL_BIN="$shell" COREVIDEO_CAMERA_EXT_BIN="$T/camera" \
        COREVIDEO_APP_OUT="$T/out/CoreVideo Pro.app" COREVIDEO_REQUIRE_HELPERS=0 \
        COREVIDEO_CORE_BUILD_DIR="${CORE_DIR_FOR_TEST:-$T/core-shipped}" COREVIDEO_ENGINE_APP="$T/none/engine.app" COREVIDEO_FFMPEG_BUILT_DIR="$T/none" \
        COREVIDEO_APP_PROFILE="$T/none/app.provisionprofile" COREVIDEO_CAMERA_PROFILE="$T/none/camera.provisionprofile" \
        scripts/make-macos-shell-bundle.sh "$@"
}

# Stand-in media cores: each answers --corevideo-print-policy (the bundle script requires "shipped").
for p in shipped dev; do
    mkdir -p "$T/core-$p"
    printf 'int main(int c,char**v){if(c==2){extern int puts(const char*);puts("corevideo-native policy=%s minos=14.2 version=9.9.9");}return 0;}\n' \
        "$( [ $p = shipped ] && echo shipped || echo developer )" >"$T/core-$p/m.c"
    clang -o "$T/core-$p/corevideo-native" "$T/core-$p/m.c" || { echo "FAIL clang core-$p"; exit 1; }
done
ID="Developer ID Application: Stub Test (STUBTEAM00)"
bundle "$T/devshell" "$ID" >"$T/dev.out" 2>&1; rc=$?
check "a developer-build shell is REFUSED for a real-identity sign" '[ $rc -ne 0 ] && grep -q "refusing to sign" "$T/dev.out"'
check "and nothing was signed" '! grep -q "^codesign" "$T/calls.log" 2>/dev/null'
bundle "$T/devshell" "$ID" --notarize "Stub Profile" >"$T/devn.out" 2>&1; rc=$?
check "a developer-build shell is REFUSED for notarization" '[ $rc -ne 0 ] && grep -q "refusing to sign" "$T/devn.out" && ! grep -q "^xcrun" "$T/calls.log" 2>/dev/null'
bundle "$T/relshell" "$ID" >"$T/rel.out" 2>&1; rc=$?
check "a release-configuration shell passes the guard (then stops at the missing profiles, unsigned)" \
    'grep -q "release configuration verified" "$T/rel.out" && grep -q "provisioning profiles" "$T/rel.out" && ! grep -q "^codesign" "$T/calls.log" 2>/dev/null'
CORE_DIR_FOR_TEST="$T/core-dev" bundle "$T/relshell" "$ID" >"$T/devcore.out" 2>&1; rc=$?
check "a shipped shell with a DEVELOPER core is REFUSED for a real-identity sign, nothing signed" \
    '[ $rc -eq 2 ] && grep -q "media core at .* is not a shipped build" "$T/devcore.out" && ! grep -q "^codesign" "$T/calls.log" 2>/dev/null'
CORE_DIR_FOR_TEST="$T/core-shipped" bundle "$T/devshell" "$ID" >"$T/devshell-okcore.out" 2>&1; rc=$?
check "a developer shell with a shipped core is REFUSED too" \
    '[ $rc -eq 2 ] && grep -q "the shell at .* is not a shipped build" "$T/devshell-okcore.out" && ! grep -q "^codesign" "$T/calls.log" 2>/dev/null'
# Review 10, M3: the bundle refuses the TEST child guard (its --require-requirement seam), ad-hoc or not.
mkdir -p "$T/core-testguard" "$T/core-prodguard"
cp "$T/core-shipped/corevideo-native" "$T/core-testguard/" && cp "$T/core-shipped/corevideo-native" "$T/core-prodguard/"
printf 'static const char *s = "--require-requirement"; int main(void){return s[0] == 0;}\n' >"$T/gt.c" && clang -o "$T/core-testguard/corevideo-child-guard" "$T/gt.c"
printf 'int main(void){return 0;}\n' >"$T/gp.c" && clang -o "$T/core-prodguard/corevideo-child-guard" "$T/gp.c"
CORE_DIR_FOR_TEST="$T/core-testguard" bundle "$T/devshell" - >"$T/testguard.out" 2>&1; rc=$?
check "the TEST child guard is refused at bundling (exit 2), not copied" \
    '[ $rc -eq 2 ] && grep -q "is the TEST child guard" "$T/testguard.out" && [ ! -e "$T/out/CoreVideo Pro.app/Contents/Resources/corevideo-child-guard" ]'
CORE_DIR_FOR_TEST="$T/core-prodguard" bundle "$T/devshell" - >"$T/prodguard.out" 2>&1; rc=$?
check "the production child guard is bundled" '[ $rc -eq 0 ] && [ -x "$T/out/CoreVideo Pro.app/Contents/Resources/corevideo-child-guard" ]'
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
COREVIDEO_TEST_PRE_SIGN_GATE="$T/stand-in-gate" COREVIDEO_SCRIPT_TEST_MARKER="$T/marker" bundle "$T/relshell" "$ID" >"$T/release-override.out" 2>&1; rc=$?
check "a real-identity sign refuses the marked test override before signing" \
    '[ $rc -eq 2 ] && grep -q "test-only override is only available for ad-hoc builds without notarization" "$T/release-override.out" && ! grep -q "^codesign" "$T/calls.log" 2>/dev/null'
[ "$fail" = 0 ] && echo "test-macos-shell-bundle-release-guard: PASS" || { echo "test-macos-shell-bundle-release-guard: FAIL"; exit 1; }
