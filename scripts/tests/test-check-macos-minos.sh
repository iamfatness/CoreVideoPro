#!/bin/bash
# The minimum-OS gate (scripts/check-macos-minos.sh) reads the minos every
# Mach-O really carries and refuses any that is not scripts/macos-min-version.sh.
#
#   bash scripts/tests/test-check-macos-minos.sh
#
# macOS only (needs clang and vtool); elsewhere prints SKIP and exits 0.
# Builds three tiny arm64 executables in a temp dir; touches nothing else.
set -uo pipefail
cd "$(dirname "$0")/../.."
if ! command -v clang >/dev/null 2>&1 || ! command -v vtool >/dev/null 2>&1; then
    echo "SKIP: needs clang and vtool"; exit 0
fi

T="$(mktemp -d "${TMPDIR:-/tmp}/cvp-minos-test.XXXXXX")"
trap 'rm -rf "$T"' EXIT
GATE="$PWD/scripts/check-macos-minos.sh"
fails=0
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; fails=$((fails + 1)); }

printf 'int main(void){return 0;}\n' >"$T/m.c"
for v in 14.2:ok 13.0:old 15.0:new; do
    clang -arch arm64 "-mmacosx-version-min=${v%%:*}" -o "$T/${v#*:}" "$T/m.c" \
        || { echo "FAIL could not compile the ${v#*:} fixture"; exit 1; }
done
mkdir -p "$T/v/corevideo-zoom-engine.app/Contents/Frameworks" "$T/empty"
cp "$T/old" "$T/v/corevideo-zoom-engine.app/Contents/Frameworks/libvendor"
# A non-Mach-O file must be skipped, never counted.
printf 'not a binary\n' >"$T/v/corevideo-zoom-engine.app/Contents/Frameworks/README"

run() {  # run <args...> -> sets RC and OUT
    OUT="$(bash "$GATE" "$@" 2>&1)"; RC=$?
}
expect() {  # expect <name> <rc> <substring>...
    local name="$1" want_rc="$2"; shift 2
    local ok=1 s
    [ "$RC" = "$want_rc" ] || ok=0
    for s in "$@"; do grep -qF -- "$s" <<<"$OUT" || ok=0; done
    if [ "$ok" = 1 ]; then pass "$name"; else fail "$name (rc $RC, want $want_rc): $OUT"; fi
}

run "$T/ok";          expect "a 14.2 binary passes"                 0 "ok 14.2 $T/ok"
run "$T/old";         expect "a 13.0 binary is refused"             1 "FAIL 13.0 $T/old"
run "$T/new";         expect "a 15.0 binary is refused"             1 "FAIL 15.0 $T/new"
run "$T/v";           expect "a vendor-only tree proves nothing"    1 "vendor 13.0" "checked 0 Mach-O files"
run "$T/ok" "$T/v";   expect "vendor files are reported, not gated" 0 "ok 14.2 $T/ok" "vendor 13.0 $T/v/corevideo-zoom-engine.app/Contents/Frameworks/libvendor"
[ "$(grep -c '^vendor ' <<<"$OUT")" = 1 ] && pass "exactly one vendor line" || fail "exactly one vendor line: $OUT"
grep -qF README <<<"$OUT" && fail "a non-Mach-O file was reported: $OUT" || pass "non-Mach-O files are skipped"
run "$T/empty";       expect "an empty directory fails"             1 "checked 0 Mach-O files"
run --expect 13.0 "$T/old"; expect "--expect 13.0 accepts a 13.0 binary" 0 "ok 13.0 $T/old"
run "$T/old" --expect 13.0; expect "--expect after the path works too"   0 "ok 13.0 $T/old"
run "$T/ok" "$T/old"; expect "one bad file fails the whole run"     1 "ok 14.2 $T/ok" "FAIL 13.0 $T/old"
# A universal file is judged by its arm64 slice (an x86_64 slice at another
# minimum is not what runs on Apple Silicon).
if clang -arch x86_64 -mmacosx-version-min=13.0 -o "$T/x86" "$T/m.c" 2>/dev/null \
        && lipo -create "$T/ok" "$T/x86" -output "$T/fat" 2>/dev/null; then
    run "$T/fat"; expect "a universal file is judged by its arm64 slice" 0 "ok 14.2 $T/fat"
    run "$T/x86"; expect "an x86_64-only file of ours is refused" 1 "FAIL no-arm64 $T/x86"
fi
# A vendor (Zoom SDK) binary that needs a NEWER macOS than we promise would
# crash the app on a supported Mac: refused. Older or equal stays allowed.
mkdir -p "$T/vn/corevideo-zoom-engine.app/Contents/Frameworks" "$T/ve/corevideo-zoom-engine.app/Contents/Frameworks"
cp "$T/new" "$T/vn/corevideo-zoom-engine.app/Contents/Frameworks/libnewer"
cp "$T/ok" "$T/ve/corevideo-zoom-engine.app/Contents/Frameworks/libequal"
run "$T/ok" "$T/vn"; expect "a vendor binary newer than the floor is refused" 1 "FAIL vendor 15.0 $T/vn/corevideo-zoom-engine.app/Contents/Frameworks/libnewer"
run "$T/ok" "$T/ve"; expect "a vendor binary at the floor is allowed" 0 "vendor 14.2 $T/ve/corevideo-zoom-engine.app/Contents/Frameworks/libequal"
run "$T/ok" "$T/v";  expect "a vendor binary older than the floor is allowed" 0 "vendor 13.0"
run --expect 15.0 "$T/new" "$T/vn"; expect "the vendor rule follows --expect" 0 "vendor 15.0"
# A vendor file whose minimum cannot be read is a failure, as for ours: the
# gate cannot vouch for it. One with Mach-O magic but no readable load
# commands, and one with its build version removed.
mkdir -p "$T/vu/corevideo-zoom-engine.app/Contents/Frameworks" "$T/vb/corevideo-zoom-engine.app/Contents/Frameworks"
{ printf '\xcf\xfa\xed\xfe'; head -c 64 /dev/zero; } >"$T/vu/corevideo-zoom-engine.app/Contents/Frameworks/libbroken"
run "$T/ok" "$T/vu"; expect "a vendor Mach-O whose minos is unreadable fails" 1 "FAIL vendor unreadable $T/vu/corevideo-zoom-engine.app/Contents/Frameworks/libbroken"
if vtool -remove-build-version macos -output "$T/vb/corevideo-zoom-engine.app/Contents/Frameworks/libnobuild" "$T/old" 2>/dev/null; then
    run "$T/ok" "$T/vb"; expect "a vendor Mach-O with no build version fails" 1 "FAIL vendor none $T/vb/corevideo-zoom-engine.app/Contents/Frameworks/libnobuild"
fi
# Apple Silicon only: an x86_64-only file in the bundle is suspicious. Zoom's
# Intel-only MKL-DNN library is the one named exception; any other fails.
if [ -f "$T/x86" ]; then
    mkdir -p "$T/vx/corevideo-zoom-engine.app/Contents/Frameworks/a" "$T/vm/corevideo-zoom-engine.app/Contents/Frameworks/a"
    cp "$T/x86" "$T/vx/corevideo-zoom-engine.app/Contents/Frameworks/a/libintelonly.dylib"
    cp "$T/x86" "$T/vm/corevideo-zoom-engine.app/Contents/Frameworks/a/libmkldnn.0.dylib"
    run "$T/ok" "$T/vx"; expect "an x86_64-only vendor file not on the allow-list fails" 1 "FAIL vendor no-arm64 $T/vx/corevideo-zoom-engine.app/Contents/Frameworks/a/libintelonly.dylib"
    run "$T/ok" "$T/vm"; expect "Zoom's Intel-only libmkldnn.0.dylib is allowed, with its reason" 0 "vendor no-arm64 $T/vm/corevideo-zoom-engine.app/Contents/Frameworks/a/libmkldnn.0.dylib (allowed:"
fi
run "$T/missing";     expect "a missing path fails"                 1 "no such file"
run;                  expect "no path is a usage error"             2 "usage"
# No vtool: exit 2 (a gate that cannot read anything must not pass).
mkdir -p "$T/novtool"
for tool in bash head od tr find sed grep dirname cat printf; do
    p="$(command -v "$tool")" && ln -sf "$p" "$T/novtool/$tool"
done
OUT="$(PATH="$T/novtool" "$T/novtool/bash" "$GATE" "$T/ok" 2>&1)"; RC=$?
expect "no vtool exits 2" 2 "vtool"

if [ "$fails" = 0 ]; then echo "test-check-macos-minos: PASS"; else echo "test-check-macos-minos: FAIL ($fails)"; exit 1; fi
