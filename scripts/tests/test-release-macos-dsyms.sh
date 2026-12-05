#!/bin/bash
# archive_dsyms (scripts/macos-dsym-lib.sh): the release archives one dSYM per shipped
# binary, checks each dSYM's UUID against its binary, and fails the release on a gap.
# Uses two tiny clang -g binaries in a temp dir; touches nothing else, signs and uploads nothing.
#
#   scripts/tests/test-release-macos-dsyms.sh
set -uo pipefail
cd "$(dirname "$0")/../.."
fail=0
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fail=1; fi; }

# shellcheck source=../macos-dsym-lib.sh
. scripts/macos-dsym-lib.sh || { echo "FAIL cannot source scripts/macos-dsym-lib.sh"; exit 1; }

T="$(mktemp -d "${TMPDIR:-/tmp}/cvp-dsym-test.XXXXXX")"
trap 'rm -rf "$T"' EXIT
W="$T/work"; mkdir -p "$W"
printf 'int main(void){return 1;}\n' >"$T/a.c"
printf 'int main(void){return 2;}\n' >"$T/b.c"
# Keep the object files: dsymutil reads DWARF from them through the binary's debug map.
build() { clang -g -c "$2" -o "$T/$1.o" && clang "$T/$1.o" -o "$W/$1"; }
build alpha "$T/a.c" && build beta "$T/b.c" || { echo "FAIL clang"; exit 1; }
make_dsyms "$W" >/dev/null 2>"$T/make.err" || { cat "$T/make.err"; echo "FAIL make_dsyms"; exit 1; }

ZIP="$T/out/dsyms.zip"; mkdir -p "$T/out"
archive_dsyms "$W" "$ZIP" >"$T/map.txt" 2>"$T/err.txt"; rc=$?
check "archive_dsyms succeeds with both dSYMs" '[ $rc -eq 0 ]'
LIST="$(unzip -l "$ZIP")"   # capture: grep -q in a pipe can SIGPIPE under pipefail
check "the zip lists alpha.dSYM" 'grep -q "alpha.dSYM/" <<<"$LIST"'
check "the zip lists beta.dSYM" 'grep -q "beta.dSYM/" <<<"$LIST"'
check "the UUID map has two entries" '[ "$(grep -c "^uuid " "$T/map.txt")" -eq 2 ]'
check "the map UUID is the binary UUID" 'grep -q "^uuid alpha $(dwarfdump --uuid "$W/alpha" | awk "{print \$2}")$" "$T/map.txt"'

# A missing dSYM fails the release with the plan's sentence.
rm -rf "$W/beta.dSYM"
archive_dsyms "$W" "$T/out/missing.zip" >/dev/null 2>"$T/err2.txt"; rc=$?
check "a missing dSYM exits non-zero" '[ $rc -ne 0 ]'
check "and says which one" 'grep -q "error: missing dSYM for beta" "$T/err2.txt"'
check "and writes no zip" '[ ! -e "$T/out/missing.zip" ]'

# A dSYM from a different build of the same name fails too.
make_dsyms "$W" >/dev/null 2>&1
printf 'int main(void){return 3;}\n' >"$T/c.c"
build alpha "$T/c.c"    # alpha rebuilt: a new UUID, the old dSYM stays
archive_dsyms "$W" "$T/out/stale.zip" >/dev/null 2>"$T/err3.txt"; rc=$?
check "a stale dSYM exits non-zero" '[ $rc -ne 0 ]'
check "and names the UUID mismatch" 'grep -q "error: UUID mismatch for alpha" "$T/err3.txt"'

# A required name with no binary at all.
archive_dsyms "$W" "$T/out/req.zip" gamma >/dev/null 2>"$T/err4.txt"; rc=$?
check "a required but absent binary exits non-zero" '[ $rc -ne 0 ]'
check "and says missing dSYM for it" 'grep -q "error: missing dSYM for gamma" "$T/err4.txt"'

# Stub dsymutil on PATH that "succeeds" and writes nothing: the release must still fail.
mkdir -p "$T/stubs" "$T/w2"; printf '#!/bin/sh\nexit 0\n' >"$T/stubs/dsymutil"; chmod +x "$T/stubs/dsymutil"
cp "$W/beta" "$T/w2/beta"
( PATH="$T/stubs:$PATH"; make_dsyms "$T/w2" >/dev/null 2>&1; archive_dsyms "$T/w2" "$T/out/stub.zip" >/dev/null 2>"$T/err5.txt" ); rc=$?
check "a dsymutil that writes nothing fails the release" '[ $rc -ne 0 ] && grep -q "error: missing dSYM for beta" "$T/err5.txt"'

# Stripping: after the dSYMs exist, the binaries that ship carry no build-machine path and keep their UUID.
SR="$T/buildroot-secret-user-7431"; mkdir -p "$SR"
printf 'int main(void){return 4;}\n' >"$SR/d.c"
clang -g -c "$SR/d.c" -o "$SR/d.o" && clang "$SR/d.o" -o "$T/w3bin" || { echo "FAIL clang strip fixture"; exit 1; }
mkdir -p "$T/w3"; cp "$T/w3bin" "$T/w3/gamma"
make_dsyms "$T/w3" >/dev/null 2>&1
before="$( { strings -a "$T/w3/gamma"; nm -a "$T/w3/gamma"; } 2>/dev/null | grep -c "buildroot-secret-user-7431" )"
check "fixture: the unstripped binary does carry the build path" '[ "$before" -gt 0 ]'
cp "$T/w3/gamma" "$T/shipped-gamma"
strip_debug "$T/shipped-gamma" >/dev/null 2>&1; rc=$?
after="$( { strings -a "$T/shipped-gamma"; nm -a "$T/shipped-gamma"; } 2>/dev/null | grep -c "buildroot-secret-user-7431" )"
check "strip_debug succeeds" '[ $rc -eq 0 ]'
check "the stripped binary has no build path (strings, nm -a)" '[ "$after" -eq 0 ]'
check "the stripped binary keeps the dSYM's UUID" '[ "$(dwarfdump --uuid "$T/shipped-gamma" | awk "{print \$2}")" = "$(dwarfdump --uuid "$T/w3/gamma.dSYM/Contents/Resources/DWARF/gamma" | awk "{print \$2}")" ]'
archive_dsyms "$T/w3" "$T/out/g.zip" >"$T/gmap.txt" 2>/dev/null
check "dsym_expect_uuid accepts the stripped binary" 'dsym_expect_uuid "$T/shipped-gamma" gamma "$T/gmap.txt"'
check "strip_debug fails on a missing file" '! strip_debug "$T/does-not-exist" >/dev/null 2>&1'

# The wiring in release-macos.sh (it cannot be dry-run without the signing identities).
R=scripts/release-macos.sh
check "release script sources the lib" 'grep -q "macos-dsym-lib.sh" "$R"'
check "release script archives all six dSYMs (stripped helpers included)" 'grep -q "archive_dsyms .* CoreVideoProShell corevideo-native corevideo-zoom-engine CoreVideoProCamera corevideo-plugin-host corevideo-child-guard" "$R"'
check "the manifest path is relative to the manifest folder" 'grep -q "\"file\": \"../private-symbols/" "$R"'
check "the dSYM zip is NOT in the folder of files to publish" '! grep -q "DSYM_ZIP=\"\$PUB/" "$R" && grep -q "private-symbols" "$R"'
check "a line says symbols are not for public release" 'grep -q "NOT for public release" "$R"'
sl() { grep -n "$1" "$R" | head -1 | cut -d: -f1; }
check "every shipped binary is stripped" 'for n in CoreVideoProShell CoreVideoProCamera corevideo-native corevideo-plugin-host corevideo-child-guard corevideo-zoom-engine; do grep -q "strip_debug .*$n" "$R" || return 1; done'
check "stripping comes after the dSYMs and before the bundle is signed" '[ "$(sl "make_dsyms \"")" -lt "$(sl "strip_debug")" ] && [ "$(sl "strip_debug")" -lt "$(sl "scripts/make-macos-shell-bundle.sh$")" ]'
check "the zip is never given to pkgbuild" '! grep -n "make-macos-pkg.sh" "$R" | grep -qi dsym'
check "manifest carries dsyms" 'grep -q "\"dsyms\":" "$R"'
check "the shipped binaries are compared to the dSYM UUIDs" 'grep -q "dsym_expect_uuid" "$R"'
check "no upload or network tool is used for dSYMs" '! grep -i dsym "$R" | grep -Eq "curl|gh release|notarytool|scp|rsync"'

[ "$fail" = 0 ] && echo "test-release-macos-dsyms: PASS" || { echo "test-release-macos-dsyms: FAIL"; exit 1; }
