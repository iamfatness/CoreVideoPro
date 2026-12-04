#!/bin/bash
# The ONE place the shipped Swift flags of the macOS shell are defined, and the check that the shipped
# configuration works. scripts/release-macos.sh builds the shell with it; CI (mac-shell-tests) builds
# and verifies with it, so the configuration that ships is compiled and smoke-tested on every push.
#
#   scripts/build-macos-shell-release-config.sh --scratch-path DIR [--product NAME] [--verify]
#       swift build -c release with the shipped flags into DIR (all products unless --product);
#       --verify then runs the checks below on DIR/release/CoreVideoProShell
#   scripts/build-macos-shell-release-config.sh --verify-only BIN [--extra-root DIR] [--core CORE] [--guard GUARD]
#       the checks alone, on an already built shell binary (release-macos.sh, before signing); with
#       --core, the media core must also answer "policy=shipped" (the bundle and release scripts pass it)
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
#   3. hostile helper redirects are ignored (ShippedHelpers.swift): every variable that could point the
#      app at other code (COREVIDEO_ZOOM_ENGINE_PATH, COREVIDEO_FFMPEG_BIN_DIR, COREVIDEO_REPO_ROOT,
#      COREVIDEO_CHILD_GUARD_PATH, COREVIDEO_PLUGIN_HOST_PATH, COREVIDEO_VST3_SCAN_PATH and the rest in
#      HOSTILE below) points at a planted script that touches a marker file; the binary, bare and copied into
#      a stand-in .app (one planted helper in its Resources as a positive control), runs
#      COREVIDEO_SHELL_PRINT_HELPERS=1 and the self-check. The marker must never appear, and every printed
#      helper and helper variable must be inside the bundle or reported missing
#   4. a `strip -S` copy (what ships: release-macos.sh strips before signing) passes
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

# Check 3. The planted helper is a script that only touches a marker; nothing may ever run it.
# The hostile set is passed in a CLEAN environment (env -i semantics, without /usr/bin/env or perl:
# both are SIP-protected and dyld would strip DYLD_* before the shell saw them), so the printed core
# environment can be compared with the exact expected KEY SET.
HOSTILE_NAMES="COREVIDEO_ZOOM_ENGINE_PATH COREVIDEO_FFMPEG_BIN_DIR COREVIDEO_FFMPEG_DIR FFMPEG_BIN_DIR COREVIDEO_REPO_ROOT
 COREVIDEO_CHILD_GUARD_PATH COREVIDEO_PLUGIN_HOST_PATH COREVIDEO_VST3_SCAN_PATH COREVIDEO_BROWSER_HOST_PATH
 COREVIDEO_GRAPHICS_FONTS_DIR COREVIDEO_GRAPHICS_PACKS_DIR NDI_RUNTIME_DIR NDI_RUNTIME_DIR_V5 NDI_RUNTIME_DIR_V6
 DYLD_INSERT_LIBRARIES DYLD_LIBRARY_PATH DYLD_FRAMEWORK_PATH HOME TMPDIR PATH COREVIDEO_FAKE_ENGINE_FPS
 COREVIDEO_QA_PROGRAM_COUNTER COREVIDEO_AUDIO_DEBUG_DIR COREVIDEO_ZOOM_ENGINE_TRACE COREVIDEO_ZOOM_SDK_JWT
 COREVIDEO_ZOOM_PUBLIC_APP_KEY COREVIDEO_SHELL_AUTOJOIN COREVIDEO_TELEMETRY_ENDPOINT COREVIDEO_GRAPHICS_DOCUMENT_PATH"
# What the core must receive, exactly (the stand-in app has no fonts or packs, so neither folder variable).
EXPECTED_CORE_KEYS="COREVIDEO_CHILD_GUARD_PATH COREVIDEO_FFMPEG_BIN_DIR COREVIDEO_PLUGIN_HOST_PATH COREVIDEO_VST3_SCAN_PATH
 COREVIDEO_ZOOM_ENGINE_PATH COREVIDEO_ZOOM_JOIN_WAIT_MS HOME LANG PATH TMPDIR USER"

run_hostile() {  # run_hostile <seconds> <out-file> <plant> [NAME=VALUE...] -- <command...>; the command's exit code
    local secs="$1" outf="$2" plant="$3" pid ticks=0 var extra=(); shift 3
    while [ $# -gt 0 ] && [ "$1" != -- ]; do extra+=("$1"); shift; done
    shift
    (
        for var in $(compgen -e); do unset "$var" 2>/dev/null; done
        for var in $HOSTILE_NAMES; do
            case "$var" in
                DYLD_INSERT_LIBRARIES) export "$var=$plant/inert.dylib" ;;
                PATH) export "PATH=$plant:/usr/bin:/bin:/usr/sbin:/sbin" ;;
                *_PATH|COREVIDEO_REPO_ROOT|*_DIR|*_DIR_V5|*_DIR_V6|HOME|TMPDIR|DYLD_*|COREVIDEO_ZOOM_ENGINE_TRACE) export "$var=$plant/fake" ;;
                *) export "$var=hostile-$var" ;;
            esac
        done
        export COREVIDEO_FFMPEG_BIN_DIR="$plant" COREVIDEO_FFMPEG_DIR="$plant" FFMPEG_BIN_DIR="$plant" \
            NDI_RUNTIME_DIR="$plant" NDI_RUNTIME_DIR_V5="$plant" NDI_RUNTIME_DIR_V6="$plant" COREVIDEO_REPO_ROOT="$plant" \
            HOME="$plant" TMPDIR="$plant/" USER=cvp-verify LANG=en_US.UTF-8
        # The hostile HOME stays (it is under test); the state root and CoreFoundation's home are fixed.
        export COREVIDEO_STATE_ROOT="$VERIFY_STATE" CFFIXED_USER_HOME="$VERIFY_HOME"
        [ ${#extra[@]} -eq 0 ] || export "${extra[@]}"
        exec "$@"
    ) >"$outf" 2>&1 &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        sleep 0.2; ticks=$((ticks + 1))
        [ "$ticks" -gt $((secs * 5)) ] && { kill -9 "$pid" 2>/dev/null; break; }
    done
    wait "$pid"
}

verify_helpers() {  # verify_helpers <bin> <tmp>
    local bin="$1" t="$2" plant="$2/plant" marker="$2/planted-helper-ran" app="$2/Verify.app" f out rc where res line key value
    local home tmp keys
    VERIFY_STATE="$t/state"; VERIFY_HOME="$t/home"
    mkdir -p "$plant/native/build-metal" "$plant/native/build-engine/corevideo-zoom-engine.app/Contents/MacOS" \
        "$plant/vst3" "$app/Contents/MacOS" "$app/Contents/Resources" "$t/helpers-cwd"
    for f in "$plant/fake" "$plant/ffmpeg" "$plant/native/build-metal/corevideo-native" \
             "$plant/native/build-metal/corevideo-plugin-host" "$plant/native/build-metal/corevideo-child-guard" \
             "$plant/native/build-engine/corevideo-zoom-engine.app/Contents/MacOS/corevideo-zoom-engine" \
             "$app/Contents/Resources/corevideo-plugin-host"; do
        printf '#!/bin/sh\ntouch "%s"\n' "$marker" >"$f" && chmod +x "$f"
    done
    # A real, inert dylib for DYLD_INSERT_LIBRARIES: this unsigned binary loads it (only the signed, hardened
    # build ignores DYLD_*); what is checked here is that the variable never reaches the core.
    printf 'void cvp_verify_inert(void) {}\n' | /usr/bin/cc -dynamiclib -x c - -o "$plant/inert.dylib" \
        || die "could not build the inert dylib for the DYLD_INSERT_LIBRARIES check"
    cp "$bin" "$app/Contents/MacOS/CoreVideoProShell" || die "could not copy the binary into a stand-in app"
    home="$(/usr/bin/perl -e 'print((getpwuid($<))[7])')"; tmp="$(/usr/bin/getconf DARWIN_USER_TEMP_DIR)"
    for where in "$bin" "$app/Contents/MacOS/CoreVideoProShell"; do
        (cd "$t/helpers-cwd" && run_hostile 30 "$t/print.out" "$plant" COREVIDEO_SHELL_PRINT_HELPERS=1 -- "$where" --corevideo-print-helpers); rc=$?
        out="$(cat "$t/print.out")"
        [ -e "$marker" ] && die "the release binary ($where) RAN a planted helper under hostile variables"
        if [ $rc -ne 0 ] || ! printf '%s\n' "$out" | grep -qx "print-helpers: shipped build"; then
            printf '%s\n' "$out" | tail -10 >&2; die "the print-helpers mode failed on $where (exit $rc)"
        fi
        res="$(printf '%s\n' "$out" | sed -n 's/^bundle resources: //p')"
        [ -n "$res" ] && [ "$res" != none ] || die "$where printed no bundle resources"
        printf '%s\n' "$out" | grep -qF "$plant" && { printf '%s\n' "$out" | grep -F "$plant" >&2; die "a hostile value reached the printed locations of $where"; }
        # __CF_USER_TEXT_ENCODING is allow-listed and CoreFoundation sets it in every process, so it may appear.
        keys="$(printf '%s\n' "$out" | sed -n 's/^core-env \([^=]*\)=.*/\1/p' | grep -vx __CF_USER_TEXT_ENCODING | sort | tr '\n' ' ' | sed 's/ $//')"
        [ "$keys" = "$(echo $EXPECTED_CORE_KEYS | tr ' ' '\n' | sort | tr '\n' ' ' | sed 's/ $//')" ] \
            || die "$where: the core environment's names are not exactly the allow-list: got [$keys]"
        printf '%s\n' "$out" | grep -q '^core-env [^=]*$' && die "$where: a core variable was printed without its value"
        printf '%s\n' "$out" | grep -qx "core-cwd /" || die "$where: the core's working directory is not /"
        # Fail closed (HelperSignature): this unsigned/ad-hoc shipped binary must refuse to start any helper.
        printf '%s\n' "$out" | grep -q "^signature: This copy of CoreVideo Pro is not signed by its developer and will not start its helpers; reinstall CoreVideo Pro. (code H-self-" \
            || die "$where: an unsigned shipped build did not report that it refuses its helpers (fail-closed self check missing)"
        while IFS= read -r line; do
            case "$line" in
                "helper "*": missing: "*) ;;
                "helper "*) value="${line#*: }"; case "$value" in "$res"/*) ;; *) die "$where: $line is outside the bundle ($res)" ;; esac ;;
                "core-env "*=*)
                    key="${line#core-env }"; key="${key%%=*}"; value="${line#*=}"
                    case "$key" in
                        PATH) [ "$value" = "/usr/bin:/bin:/usr/sbin:/sbin" ] || die "$where: PATH is not the fixed system PATH: $value" ;;
                        HOME) [ "$value" = "$home" ] || die "$where: HOME is not the user's home from the user database: $value" ;;
                        TMPDIR) [ "$value" = "$tmp" ] || die "$where: TMPDIR is not the system's per-user folder: $value" ;;
                        USER) [ "$value" = cvp-verify ] || die "$where: USER was not forwarded as given: $value" ;;
                        LANG) [ "$value" = en_US.UTF-8 ] || die "$where: LANG was not forwarded as given: $value" ;;
                        __CF_USER_TEXT_ENCODING) case "$value" in 0x*:*:*) ;; *) die "$where: unexpected __CF_USER_TEXT_ENCODING: $value" ;; esac ;;
                        COREVIDEO_ZOOM_JOIN_WAIT_MS) case "$value" in *[!0-9]*|"") die "$where: join wait is not a number: $value" ;; esac ;;
                        COREVIDEO_VST3_SCAN_PATH) case "$value" in /Library/Audio/Plug-Ins/VST3|"$home/Library/Audio/Plug-Ins/VST3") ;;
                            *) die "$where: the VST3 scan root is not a standard plug-in folder: $value" ;; esac ;;
                        *) case "$value" in "$res"|"$res"/*) ;; *) die "$where: $line is outside the bundle ($res)" ;; esac ;;
                    esac ;;
            esac
        done <<<"$out"
        echo "hostile helper variables ignored by $where: core environment = exactly the allow-list ($keys), $(printf '%s\n' "$out" | grep -c '^helper .*: missing: ') of 5 helpers missing, bundle $res"
    done
    printf '%s\n' "$out" | grep -qx "helper plugin-host: $app/Contents/Resources/corevideo-plugin-host" \
        || { printf '%s\n' "$out" >&2; die "the stand-in app's own plug-in host was not resolved (positive control)"; }
    (cd "$t/helpers-cwd" && run_hostile 120 "$t/selfcheck.out" "$plant" COREVIDEO_SHELL_SELFCHECK=1 -- "$app/Contents/MacOS/CoreVideoProShell" --corevideo-noninteractive); rc=$?
    [ -e "$marker" ] && die "the self-check RAN a planted helper under hostile variables"
    [ $rc -eq 0 ] || { tail -10 "$t/selfcheck.out" >&2; die "the self-check failed under hostile variables (exit $rc)"; }
    echo "self-check under hostile helper variables: passed, no planted helper ran"
}

# Both binaries say what they were built as (argument only; each exits before anything else runs).
require_policy() {  # require_policy <bin> <expected line prefix> <what>
    local out
    out="$(bounded 20 "$1" --corevideo-print-policy 2>/dev/null | head -1)"
    case "$out" in
        "$2 policy=shipped"*) echo "policy: $3 answers \"$out\"" ;;
        *) die "$3 at $1 is not a shipped build: it answers \"${out:-nothing}\" to --corevideo-print-policy (want \"$2 policy=shipped ...\")" ;;
    esac
}

# The child guard to be bundled must be the PRODUCTION guard: the test guard (corevideo-child-guard-test, built
# into the same build directory for ctest) carries the "--require-requirement" seam, which takes any requirement.
check_guard() {  # check_guard <guard>
    [ -f "$1" ] || die "no child guard at $1 to check"
    local marker
    # Read the whole stream so an early match cannot give strings a broken pipe.
    marker="$(strings -a "$1" | awk '/require-requirement/ { found = 1 } END { print found + 0 }')" \
        || die "could not inspect the child guard at $1"
    if [ "$marker" = 1 ]; then
        die "the child guard at $1 is the TEST child guard (it carries the --require-requirement seam); refusing"
    fi
    echo "child guard: production ($1)"
}

verify() {  # verify <bin> [extra-root] [core] [guard]
    local bin="$1" extra="${2:-}" core="${3:-}" guard="${4:-}" t rc out var lines left
    [ -x "$bin" ] || die "no shell binary at $bin"
    [ -z "$guard" ] || check_guard "$guard"
    require_policy "$bin" CoreVideoProShell "the shell"
    if [ -n "$core" ]; then
        [ -x "$core" ] || die "no media core at $core to check"
        require_policy "$core" corevideo-native "the media core"
    fi
    t="$(mktemp -d "${TMPDIR:-/tmp}/cvp-release-verify.XXXXXX")"; t="$(cd "$t" && pwd -P)"
    VERIFY_TMP="$t"; trap 'rm -rf "$VERIFY_TMP"' EXIT

    # Every run of the binary gets an explicit isolated state root and a FAKE home (HOME and
    # CFFIXED_USER_HOME), so even a regression in StateRoot.swift cannot reach the operator's real
    # ~/Library; the fake home must still be empty at the end.
    mkdir -p "$t/selfcheck" "$t/home" "$t/state"
    local real_home="$HOME"
    export COREVIDEO_STATE_ROOT="$t/state" CFFIXED_USER_HOME="$t/home" HOME="$t/home"
    # A shipped build runs a non-interactive mode only with --corevideo-noninteractive (a variable alone is
    # ignored, so a stray login variable cannot stop the app opening): the checks pass it.
    out="$(cd "$t/selfcheck" && COREVIDEO_SHELL_SELFCHECK=1 bounded 120 "$bin" --corevideo-noninteractive 2>&1)"; rc=$?
    printf '%s\n' "$out" | grep "self-check:" | tail -1
    [ $rc -eq 0 ] || { printf '%s\n' "$out" | tail -20 >&2; die "the self-check failed on the release binary (exit $rc)"; }

    # The headless export with the argument: it runs on an explicit state root and exits.
    mkdir -p "$t/export"
    out="$(cd "$t/selfcheck" && COREVIDEO_SHELL_EXPORT_BUNDLE="$t/export" bounded 120 "$bin" --corevideo-noninteractive 2>&1)"; rc=$?
    [ $rc -eq 0 ] || { printf '%s\n' "$out" | tail -5 >&2; die "the headless export did not exit 0 on the release binary (exit $rc)"; }
    [ -n "$(find "$t/export" -type f | head -1)" ] || die "the headless export exited but wrote no bundle file under $t/export"
    echo "export: the headless support-bundle export ran and exited"

    for var in "${HARNESS_ENTRY_POINTS[@]}"; do
        rm -rf "$t/cwd"; mkdir -p "$t/cwd/a/b/c/d"
        out="$(cd "$t/cwd/a/b/c/d" && export "$var=$t/cwd/out" && bounded 30 "$bin" --corevideo-noninteractive 2>&1)"; rc=$?
        lines="$(printf '%s\n' "$out" | sed '/^$/d' | wc -l | tr -d ' ')"
        left="$(find "$t/cwd" -mindepth 1 -not -path "$t/cwd/a" -not -path "$t/cwd/a/b" -not -path "$t/cwd/a/b/c" -not -path "$t/cwd/a/b/c/d" | head -3)"
        if [ $rc -ne 2 ] || [ "$lines" != 1 ] || [ -n "$left" ]; then
            printf '%s\n' "$out" | head -5 >&2
            die "$var on the release binary: exit $rc (want 2), $lines output lines (want 1)${left:+, wrote $left}"
        fi
        echo "refused $var (exit 2): $out"
    done

    verify_helpers "$bin" "$t" || exit 1
    left="$(find "$t/home" -mindepth 1 | head -3)"
    [ -z "$left" ] || die "the release binary wrote under the (fake) home folder: $left"
    echo "state: every run used an isolated state root; nothing was written under the home folder"

    cp "$bin" "$t/CoreVideoProShell" && strip_debug "$t/CoreVideoProShell" CoreVideoProShell || die "strip -S of a copy failed"
    scripts/check-macos-no-build-paths.sh ${extra:+--root "$extra"} --root "$ROOT" --home "$real_home" "$t/CoreVideoProShell" \
        || die "the stripped release binary embeds a build-machine path"
    echo "release configuration verified: $bin"
}

SCRATCH=""; PRODUCT=""; DO_VERIFY=0; VERIFY_ONLY=""; EXTRA_ROOT=""; CORE_BIN=""; GUARD_BIN=""
while [ $# -gt 0 ]; do
    case "$1" in
        --print-swift-flags) swift_flags "${2:-$ROOT}" "${3:-$HOME}"; exit $? ;;
        --scratch-path) SCRATCH="${2:?--scratch-path needs a directory}"; shift 2 ;;
        --product) PRODUCT="${2:?--product needs a name}"; shift 2 ;;
        --verify) DO_VERIFY=1; shift ;;
        --verify-only) VERIFY_ONLY="${2:?--verify-only needs a binary}"; shift 2 ;;
        --extra-root) EXTRA_ROOT="${2:?--extra-root needs a directory}"; shift 2 ;;
        --core) CORE_BIN="${2:?--core needs a binary}"; shift 2 ;;
        --guard) GUARD_BIN="${2:?--guard needs a binary}"; shift 2 ;;
        --check-guard) check_guard "${2:?--check-guard needs a binary}"; exit $? ;;
        *) echo "error: unknown argument '$1'" >&2; exit 2 ;;
    esac
done
if [ -n "$VERIFY_ONLY" ]; then verify "$VERIFY_ONLY" "$EXTRA_ROOT" "$CORE_BIN" "$GUARD_BIN"; exit $?; fi
[ -n "$SCRATCH" ] || { echo "usage: $0 --scratch-path DIR [--product NAME] [--verify] | --verify-only BIN | --print-swift-flags" >&2; exit 2; }

FLAGS=()
while IFS= read -r flag; do FLAGS+=(-Xswiftc "$flag"); done < <(swift_flags "$ROOT" "$HOME")
[ ${#FLAGS[@]} -gt 0 ] || die "no release flags"
start=$SECONDS
swift build -c release --package-path mac-shell --scratch-path "$SCRATCH" ${PRODUCT:+--product "$PRODUCT"} "${FLAGS[@]}" \
    || die "swift build (release configuration) failed"
echo "release-configuration build: $((SECONDS - start)) s"
if [ "$DO_VERIFY" = 1 ]; then
    mkdir -p "$SCRATCH"
    verify "$SCRATCH/release/CoreVideoProShell" "$(cd "$SCRATCH" && pwd -P)" "$CORE_BIN" "$GUARD_BIN"
fi
