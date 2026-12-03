#!/bin/bash
# The ONE place the shipped Swift flags of the macOS shell are defined, and the check that the shipped
# configuration works. scripts/release-macos.sh builds the shell with it; CI (mac-shell-tests) builds
# and verifies with it, so the configuration that ships is compiled and smoke-tested on every push.
#
#   scripts/build-macos-shell-release-config.sh --scratch-path DIR [--product NAME] [--verify]
#       swift build -c release with the shipped flags into DIR (all products unless --product);
#       --verify then runs the checks below on DIR/release/CoreVideoProShell
#   scripts/build-macos-shell-release-config.sh --verify-only BIN [--extra-root DIR]
#       the checks alone, on an already built shell binary (release-macos.sh, before signing)
#   scripts/build-macos-shell-release-config.sh --print-swift-flags [ROOT HOME]
#       the swiftc flags, one per line (default ROOT = this checkout, HOME = $HOME)
#
# The shipped flags: -file-prefix-map/-debug-prefix-map (home -> ~, checkout -> .; pairs from
# path_remap_pairs in macos-dsym-lib.sh, which the C/C++/ObjC release builds share), ConciseMagicFile
# (`#file` is the module-relative form; the package builds in Swift 5 mode) and -DCOREVIDEO_RELEASE (no
# `#filePath` anywhere, and every repository harness refuses: RepositoryHarness.swift).
#
# The checks (each failure stops with a non-zero exit):
#   1. COREVIDEO_SHELL_SELFCHECK=1 passes (the redaction + prefs self-check needs no repository file)
#   2. every repository harness entry point exits 2 with one line, and reads or writes nothing: each runs
#      from an empty nested folder whose whole tree must still be empty afterwards
#   3. a `strip -S` copy (what ships: release-macos.sh strips before signing) passes
#      scripts/check-macos-no-build-paths.sh, with the scratch folder as an extra forbidden root
set -uo pipefail
cd "$(dirname "$0")/.."
ROOT="$(pwd -P)"
. scripts/macos-dsym-lib.sh

die() { echo "error: $*" >&2; exit 1; }

# Repository harness entry points (RepositoryHarness.entryPoints; a shell test keeps the lists equal).
# A `*` entry there is checked here through one concrete variable.
HARNESS_ENTRY_POINTS=(
    COREVIDEO_SHELL_TESTS
    COREVIDEO_SHELL_TAB_SNAPSHOT
    COREVIDEO_SHELL_TAB_SNAPSHOT_WIDTHS
    COREVIDEO_SHELL_GRAPHICS_SNAPSHOT
    COREVIDEO_WRITE_COMPANION_FIXTURE
    COREVIDEO_WRITE_GRAPHICS_SHELL_VECTORS
    COREVIDEO_SHELL_LIVE_CORE
    COREVIDEO_SHELL_SNAPSHOT
    COREVIDEO_SHELL_FOOTER_SNAPSHOT
)

swift_flags() {  # swift_flags <root> <home>
    local pair
    case "$1$2" in *" "*) die "a space in the repository or home path breaks the prefix-map flags" ;; esac
    while IFS= read -r pair; do
        printf '%s\n' -file-prefix-map "$pair" -debug-prefix-map "$pair"
    done < <(path_remap_pairs "$1" "$2")
    printf '%s\n' -enable-upcoming-feature ConciseMagicFile -DCOREVIDEO_RELEASE
}

# A process that does not exit in time (a harness that was NOT refused runs for minutes) is a failure.
bounded() { /usr/bin/perl -e 'alarm shift; exec @ARGV or die "exec: $!"' "$@"; }

verify() {  # verify <bin> [extra-root]
    local bin="$1" extra="${2:-}" t rc out var lines left
    [ -x "$bin" ] || die "no shell binary at $bin"
    t="$(mktemp -d "${TMPDIR:-/tmp}/cvp-release-verify.XXXXXX")"; t="$(cd "$t" && pwd -P)"
    VERIFY_TMP="$t"; trap 'rm -rf "$VERIFY_TMP"' EXIT

    mkdir -p "$t/selfcheck"
    out="$(cd "$t/selfcheck" && COREVIDEO_SHELL_SELFCHECK=1 bounded 120 "$bin" 2>&1)"; rc=$?
    printf '%s\n' "$out" | grep "self-check:" | tail -1
    [ $rc -eq 0 ] || { printf '%s\n' "$out" | tail -20 >&2; die "the self-check failed on the release binary (exit $rc)"; }

    for var in "${HARNESS_ENTRY_POINTS[@]}"; do
        rm -rf "$t/cwd"; mkdir -p "$t/cwd/a/b/c/d"
        out="$(cd "$t/cwd/a/b/c/d" && export "$var=$t/cwd/out" && bounded 30 "$bin" 2>&1)"; rc=$?
        lines="$(printf '%s\n' "$out" | sed '/^$/d' | wc -l | tr -d ' ')"
        left="$(find "$t/cwd" -mindepth 1 -not -path "$t/cwd/a" -not -path "$t/cwd/a/b" -not -path "$t/cwd/a/b/c" -not -path "$t/cwd/a/b/c/d" | head -3)"
        if [ $rc -ne 2 ] || [ "$lines" != 1 ] || [ -n "$left" ]; then
            printf '%s\n' "$out" | head -5 >&2
            die "$var on the release binary: exit $rc (want 2), $lines output lines (want 1)${left:+, wrote $left}"
        fi
        echo "refused $var (exit 2): $out"
    done

    cp "$bin" "$t/CoreVideoProShell" && strip_debug "$t/CoreVideoProShell" CoreVideoProShell || die "strip -S of a copy failed"
    scripts/check-macos-no-build-paths.sh ${extra:+--root "$extra"} --root "$ROOT" "$t/CoreVideoProShell" \
        || die "the stripped release binary embeds a build-machine path"
    echo "release configuration verified: $bin"
}

SCRATCH=""; PRODUCT=""; DO_VERIFY=0; VERIFY_ONLY=""; EXTRA_ROOT=""
while [ $# -gt 0 ]; do
    case "$1" in
        --print-swift-flags) swift_flags "${2:-$ROOT}" "${3:-$HOME}"; exit $? ;;
        --scratch-path) SCRATCH="${2:?--scratch-path needs a directory}"; shift 2 ;;
        --product) PRODUCT="${2:?--product needs a name}"; shift 2 ;;
        --verify) DO_VERIFY=1; shift ;;
        --verify-only) VERIFY_ONLY="${2:?--verify-only needs a binary}"; shift 2 ;;
        --extra-root) EXTRA_ROOT="${2:?--extra-root needs a directory}"; shift 2 ;;
        *) echo "error: unknown argument '$1'" >&2; exit 2 ;;
    esac
done
if [ -n "$VERIFY_ONLY" ]; then verify "$VERIFY_ONLY" "$EXTRA_ROOT"; exit $?; fi
[ -n "$SCRATCH" ] || { echo "usage: $0 --scratch-path DIR [--product NAME] [--verify] | --verify-only BIN | --print-swift-flags" >&2; exit 2; }

FLAGS=()
while IFS= read -r flag; do FLAGS+=(-Xswiftc "$flag"); done < <(swift_flags "$ROOT" "$HOME")
[ ${#FLAGS[@]} -gt 0 ] || die "no release flags"
start=$SECONDS
swift build -c release --package-path mac-shell --scratch-path "$SCRATCH" ${PRODUCT:+--product "$PRODUCT"} "${FLAGS[@]}" \
    || die "swift build (release configuration) failed"
echo "release-configuration build: $((SECONDS - start)) s"
if [ "$DO_VERIFY" = 1 ]; then
    mkdir -p "$SCRATCH"; verify "$SCRATCH/release/CoreVideoProShell" "$(cd "$SCRATCH" && pwd -P)"
fi
