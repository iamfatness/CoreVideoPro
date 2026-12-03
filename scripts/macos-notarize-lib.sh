# Notarization for the macOS release scripts. Sourced by
# scripts/release-macos.sh and scripts/make-macos-shell-bundle.sh --notarize.
#
# The rule this file exists for: a submission counts as notarized ONLY when the
# notary's own answer says exactly "Accepted" and names a submission id. Every
# other outcome (Invalid, Rejected, still In Progress, an HTTP 403 agreement
# error, a locked keychain, no network, no answer, an unreadable answer, a
# notarytool that never returns) prints one sentence saying what failed and
# what the operator does next, and returns 1. Nothing here calls `exit`: the
# caller decides what stops, so the functions can be tested in-process
# (scripts/tests/test-macos-notarize-lib.sh, with a fake xcrun).
#
# Caller sets:
#   PROFILE         notarytool keychain profile (required)
#   NOTARY_LOG_DIR  where Apple's per-submission log is saved (default: a temp dir)
#   XCRUN           the xcrun to run. The release scripts pin it (/usr/bin/xcrun)
#                   and never take it from the environment; the lib's own test
#                   sets it to a fake.
# Optional:
#   NOTARY_KEEP_DIR              on a refused submission, Apple's log (and only
#                                that file) is copied here and that path is
#                                printed: a caller that deletes NOTARY_LOG_DIR
#                                on exit sets it
#   NOTARY_WAIT_MINUTES          notarytool --wait --timeout, default 120
#   NOTARY_HARD_TIMEOUT_SECONDS  wall clock after which a notarytool or stapler
#                                call that has not returned is stopped and
#                                counted as a failure; default NOTARY_WAIT_MINUTES
#                                plus 5 minutes for a submit, 5 minutes otherwise
#
# Functions:
#   notary_preflight             0, or one reason on stderr and 1
#   notarize_submit <file> <label>
#                                stdout: the submission id, rc 0, only for Accepted
#   notarize_staple <path>       stapler staple, then stapler validate
#   notary_reason <output>       the operator sentence for a notarytool failure
#
# bash 3.2 (macOS /bin/bash): no associative arrays, no ${var,,}, no `timeout`.

: "${XCRUN:=/usr/bin/xcrun}"
# The system perl by absolute path (it starts notarytool in its own process
# group); a perl earlier on PATH is not trusted to do that.
_NOTARY_PERL=/usr/bin/perl
[ -x "$_NOTARY_PERL" ] || _NOTARY_PERL="$(command -v perl)"
: "${NOTARY_WAIT_MINUTES:=120}"

# True when <text> reports HTTP status <code> as a status, not as digits that
# happen to appear in, say, a submission id ("HTTP status code: 403",
# "HTTP 403", "status code 401", "403 Forbidden", "401 Unauthorized").
_notary_http_status() {  # _notary_http_status <code> <text>
    printf '%s\n' "$2" | grep -Eiq "(status code|http( status)?( code)?)[:= ]+$1([^0-9a-z-]|\$)|(^|[^0-9a-z-])$1 (forbidden|unauthorized)"
}

# The operator sentence for a failed notarytool call, from what it printed.
notary_reason() {  # notary_reason <captured output>
    local text="$1" first kind=""
    first="$(printf '%s\n' "$text" | sed -n '/[^[:space:]]/{s/^[[:space:]]*//;p;q;}')"
    if _notary_http_status 403 "$text"; then kind=agreement
    elif _notary_http_status 401 "$text"; then kind=credentials
    fi
    case "$kind:$text" in
        agreement:*|*"required agreement"*|*"agreement is missing"*|*"agreement has expired"*)
            echo "Apple refused the notarization request (403). Sign in at developer.apple.com, accept the updated developer agreement, wait a few minutes, and run the release again." ;;
        *"No Keychain password item found"*)
            echo "The notary credentials could not be read. Unlock this Mac's screen and run the release again."
            echo "If the screen was already unlocked, the keychain profile \"$PROFILE\" does not exist: create it once with xcrun notarytool store-credentials \"$PROFILE\"." ;;
        credentials:*|*"Unable to authenticate"*|*"nvalid credentials"*)
            echo "Apple did not accept the notary credentials in keychain profile \"$PROFILE\" (401). Store them again with xcrun notarytool store-credentials \"$PROFILE\", then run the release again." ;;
        *NSURLErrorDomain*|*"offline"*|*"ould not connect"*|*"etwork"*|*"onnection"*|*"timed out"*|*"host"*)
            echo "Could not reach Apple's notary service (${first}). Check this Mac's internet connection, then run the release again." ;;
        :)
            echo "No answer from the notary." ;;
        *)
            echo "notarytool failed: ${first}. Fix that, then run the release again." ;;
    esac
}

# Seconds as words, for the timeout sentence.
_notary_duration() {  # _notary_duration <seconds>
    if [ "$1" -ge 120 ]; then echo "$(( $1 / 60 )) minutes"; else echo "$1 seconds"; fi
}

# Run a command with a wall-clock bound. Its stdout and stderr go to two files.
# Returns the command's exit status, or 124 when the bound stopped it.
_notary_run_bounded() {  # _notary_run_bounded <seconds> <stdout-file> <stderr-file> <cmd...>
    local secs="$1" out="$2" err="$3" pid wd rc=0 marker
    shift 3
    marker="$err.timed-out"
    rm -f "$marker"
    # Its own process group (perl setpgrp, then exec: same pid), so a timeout
    # stops notarytool AND anything it started, not just the top process.
    "$_NOTARY_PERL" -e 'setpgrp(0, 0); exec { $ARGV[0] } @ARGV or die "cannot run $ARGV[0]: $!\n"' "$@" \
        >"$out" 2>"$err" </dev/null &
    pid=$!
    # The watchdog's own output goes nowhere: a sleep left holding the
    # caller's stdout would keep a $(...) around this call open for hours.
    (
        sp=""
        trap '[ -z "$sp" ] || kill "$sp" 2>/dev/null; exit 0' TERM
        sleep "$secs" & sp=$!
        wait "$sp"
        : >"$marker"
        kill -TERM -- "-$pid" 2>/dev/null || kill -TERM "$pid" 2>/dev/null
        sleep 5 & sp=$!
        wait "$sp"
        kill -KILL -- "-$pid" 2>/dev/null || kill -KILL "$pid" 2>/dev/null
    ) >/dev/null 2>&1 </dev/null &
    wd=$!
    wait "$pid" 2>/dev/null || rc=$?
    kill -TERM "$wd" 2>/dev/null
    wait "$wd" 2>/dev/null || true
    if [ -e "$marker" ]; then
        rm -f "$marker"
        # Whatever the group still holds goes too (the watchdog's grace may
        # have been cut short when the leader exited on TERM).
        kill -KILL -- "-$pid" 2>/dev/null || true
        return 124
    fi
    return "$rc"
}

_notary_tmpdir() {
    if [ -n "${NOTARY_LOG_DIR:-}" ]; then
        mkdir -p "$NOTARY_LOG_DIR" && echo "$NOTARY_LOG_DIR"
    else
        mktemp -d "${TMPDIR:-/tmp}/cvp-notary.XXXXXX"
    fi
}

notary_preflight() {
    local dir rc=0 secs="${NOTARY_HARD_TIMEOUT_SECONDS:-300}" text
    [ -n "${PROFILE:-}" ] || { echo "internal: PROFILE (the notarytool keychain profile) is not set" >&2; return 1; }
    # Its own temp dir, removed after: nothing here is worth keeping.
    dir="$(mktemp -d "${TMPDIR:-/tmp}/cvp-notary-preflight.XXXXXX")" \
        || { echo "cannot create a directory for the notary output" >&2; return 1; }
    _notary_run_bounded "$secs" "$dir/out" "$dir/err" \
        "$XCRUN" notarytool history --keychain-profile "$PROFILE" || rc=$?
    text="$(cat "$dir/err" "$dir/out" 2>/dev/null)"
    rm -rf "$dir"
    if [ "$rc" = 124 ]; then
        echo "The notary did not answer within $(_notary_duration "$secs"), so the check was stopped. Check this Mac's internet connection and Apple's system status, then run the release again." >&2
        return 1
    fi
    if [ "$rc" != 0 ]; then
        echo "The notary check (xcrun notarytool history --keychain-profile \"$PROFILE\") failed:" >&2
        notary_reason "$text" >&2
        return 1
    fi
    return 0
}

notarize_submit() {  # notarize_submit <file> <label>
    local file="$1" label="$2" dir out err rc=0 parsed id status secs log text
    [ -n "${PROFILE:-}" ] || { echo "internal: PROFILE (the notarytool keychain profile) is not set" >&2; return 1; }
    [ -f "$file" ] || { echo "internal: nothing to notarize at $file" >&2; return 1; }
    dir="$(_notary_tmpdir)" || { echo "cannot create a directory for the notary output" >&2; return 1; }
    out="$dir/notary-submit-$label.json"
    err="$dir/notary-submit-$label.err"
    secs="${NOTARY_HARD_TIMEOUT_SECONDS:-$(( NOTARY_WAIT_MINUTES * 60 + 300 ))}"
    echo "submitting $label to Apple notary ($(du -h "$file" | cut -f1))..." >&2
    _notary_run_bounded "$secs" "$out" "$err" \
        "$XCRUN" notarytool submit "$file" --keychain-profile "$PROFILE" \
        --wait --timeout "${NOTARY_WAIT_MINUTES}m" --output-format json || rc=$?
    if [ "$rc" = 124 ]; then
        echo "$label: the notary did not answer within $(_notary_duration "$secs"), so the wait was stopped. Check this Mac's internet connection and Apple's system status (xcrun notarytool history --keychain-profile \"$PROFILE\" lists what Apple received), then run the release again." >&2
        return 1
    fi

    # Read the answer: exactly one JSON object with a UUID id and a status.
    # "id status" on one line; "-" for a field that is absent or malformed;
    # nothing at all when stdout was empty; "garbage" when it was not JSON.
    parsed="$(python3 -I -c '
import json, re, sys
raw = sys.stdin.read().strip()
if not raw:
    sys.exit(0)
try:
    d = json.loads(raw)
except Exception:
    print("garbage"); sys.exit(0)
if not isinstance(d, dict):
    print("garbage"); sys.exit(0)
i = d.get("id")
s = d.get("status")
ok_id = isinstance(i, str) and re.fullmatch(r"[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}", i)
ok_s = isinstance(s, str) and re.fullmatch(r"[A-Za-z ]{1,40}", s)
print((i if ok_id else "-") + "\t" + (s.replace(" ", "_") if ok_s else "-"))
' <"$out" 2>/dev/null)" || parsed="garbage"
    text="$(cat "$err" "$out" 2>/dev/null)"

    case "$parsed" in
        "")
            if [ "$rc" != 0 ]; then
                echo "$label: notarytool exited $rc." >&2
                notary_reason "$text" >&2
            else
                echo "$label: No answer from the notary." >&2
            fi
            return 1 ;;
        garbage)
            if [ "$rc" != 0 ]; then
                echo "$label: notarytool exited $rc." >&2
                notary_reason "$text" >&2
            else
                echo "$label: the notary's answer could not be read ($(head -1 "$out" | cut -c1-200)). Run the release again; if it repeats, check xcrun notarytool history --keychain-profile \"$PROFILE\"." >&2
            fi
            return 1 ;;
    esac
    id="${parsed%%	*}"
    status="${parsed#*	}"; status="$(printf '%s' "$status" | tr '_' ' ')"

    # Apple's log for this submission, when there is an id to ask about.
    if [ "$id" != "-" ]; then
        log="$dir/notary-$label.json"
        _notary_run_bounded "${NOTARY_HARD_TIMEOUT_SECONDS:-300}" "$log" "$dir/notary-log-$label.err" \
            "$XCRUN" notarytool log "$id" --keychain-profile "$PROFILE" || rm -f "$log"
    fi

    if [ "$status" = "Accepted" ] && [ "$id" != "-" ] && [ "$rc" = 0 ]; then
        echo "$label: submission $id -> Accepted" >&2
        echo "$id"
        return 0
    fi
    if [ "$status" = "Accepted" ] && [ "$id" = "-" ]; then
        echo "$label: the notary said Accepted but gave no valid submission id, so the result cannot be checked. Run the release again." >&2
        return 1
    fi
    if [ "$status" = "Accepted" ]; then
        echo "$label: the notary said Accepted for $id but notarytool exited $rc. Not counted as notarized; check xcrun notarytool info $id --keychain-profile \"$PROFILE\" and run the release again." >&2
        return 1
    fi
    if [ "$status" = "In Progress" ]; then
        echo "$label: the notary had not finished after ${NOTARY_WAIT_MINUTES} minutes (notarization In Progress, submission $id). Check it with xcrun notarytool info $id --keychain-profile \"$PROFILE\", then run the release again." >&2
        return 1
    fi
    if [ "$status" != "-" ]; then
        echo "$label: Apple did not accept it: notarization $status (submission $id)." >&2
        if [ -s "$dir/notary-$label.json" ]; then
            log="$dir/notary-$label.json"
            if [ -n "${NOTARY_KEEP_DIR:-}" ] && mkdir -p "$NOTARY_KEEP_DIR" \
                    && cp "$log" "$NOTARY_KEEP_DIR/notary-$label-$id.json"; then
                log="$NOTARY_KEEP_DIR/notary-$label-$id.json"
            fi
            echo "Apple's log, which names every problem, is at $log:" >&2
            cat "$log" >&2
        else
            echo "Read Apple's log with xcrun notarytool log $id --keychain-profile \"$PROFILE\"." >&2
        fi
        echo "Fix what the log names, then run the release again." >&2
        return 1
    fi
    if [ "$rc" != 0 ]; then
        echo "$label: notarytool exited $rc." >&2
        notary_reason "$text" >&2
        return 1
    fi
    echo "$label: the notary's answer has no status ($(head -1 "$out" | cut -c1-200)). Run the release again." >&2
    return 1
}

notarize_staple() {  # notarize_staple <path>
    local path="$1" dir rc step secs="${NOTARY_HARD_TIMEOUT_SECONDS:-300}"
    dir="$(_notary_tmpdir)" || { echo "cannot create a directory for the stapler output" >&2; return 1; }
    for step in staple validate; do
        rc=0
        _notary_run_bounded "$secs" "$dir/stapler-$step.out" "$dir/stapler-$step.err" \
            "$XCRUN" stapler "$step" "$path" || rc=$?
        cat "$dir/stapler-$step.out" >&2 2>/dev/null || true
        if [ "$rc" = 124 ]; then
            echo "stapler $step did not finish within $(_notary_duration "$secs") for $path. Check this Mac's internet connection, then run the release again." >&2
            return 1
        fi
        if [ "$rc" != 0 ]; then
            echo "stapler $step failed for $path (exit $rc): $(sed -n '/[^[:space:]]/{p;q;}' "$dir/stapler-$step.err" "$dir/stapler-$step.out" 2>/dev/null | head -1). Apple's ticket can take a few minutes to appear after Accepted; wait, then run the release again." >&2
            return 1
        fi
    done
    return 0
}
