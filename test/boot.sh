#!/bin/sh
#
# test/boot.sh - Headless boot test harness for GXemul
#
# Usage:
#   test/boot.sh <guest-file>    Run a single guest test
#   test/boot.sh --all           Run all guests in test/guests/
#
# Exit codes:
#   0  PASS (all milestones succeeded)
#   1  FAIL (timeout or emulator failure; log saved to test/out/<guest>.log)
#  77  SKIP (assets missing or $GXEMUL_ASSETS not set)
#

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
GXEMUL="${GXEMUL:-$REPO_ROOT/gxemul}"
GUESTS_DIR="$SCRIPT_DIR/guests"
OUT_DIR="$SCRIPT_DIR/out"

usage() {
    echo "Usage: $0 <guest-file>" >&2
    echo "       $0 --all" >&2
    exit 1
}

if [ $# -eq 0 ]; then
    usage
fi

if [ ! -x "$GXEMUL" ]; then
    echo "Error: GXemul executable not found at '$GXEMUL'." >&2
    echo "Please build gxemul first (e.g., ./configure && make)." >&2
    exit 1
fi

# Run all guests in test/guests/
if [ "$1" = "--all" ]; then
    mkdir -p "$OUT_DIR"
    pass_count=0
    fail_count=0
    skip_count=0

    for g in "$GUESTS_DIR"/*; do
        [ ! -f "$g" ] && continue
        b="$(basename "$g")"
        case "$b" in
            README*|*.md|*.txt|*.bak|.*) continue ;;
        esac

        set +e
        "$0" "$g"
        rc=$?
        set -e

        case $rc in
            0)  pass_count=$((pass_count + 1)) ;;
            77) skip_count=$((skip_count + 1)) ;;
            *)  fail_count=$((fail_count + 1)) ;;
        esac
    done

    echo "========================================"
    echo "Summary: $pass_count passed, $fail_count failed, $skip_count skipped"
    echo "========================================"

    if [ "$fail_count" -gt 0 ]; then
        exit 1
    elif [ "$pass_count" -eq 0 ] && [ "$skip_count" -gt 0 ]; then
        exit 77
    else
        exit 0
    fi
fi

# Single guest mode
GUEST_ARG="$1"
if [ -f "$GUEST_ARG" ]; then
    GUEST_FILE="$GUEST_ARG"
elif [ -f "$GUESTS_DIR/$GUEST_ARG" ]; then
    GUEST_FILE="$GUESTS_DIR/$GUEST_ARG"
else
    echo "Error: Guest file '$GUEST_ARG' not found." >&2
    exit 1
fi

GUEST_NAME="$(basename "$GUEST_FILE")"
mkdir -p "$OUT_DIR"

# Phase 1: Parse variables and verify assets
expect() { :; }
send() { :; }

NAME=""
MACHINE=""
MACHINE_JSON=""
ASSETS=""
DISKS=""
EXTRA_FLAGS=""
ARGS=""

# shellcheck disable=SC1090
. "$GUEST_FILE"

# Asset existence check
if [ -n "$ASSETS" ]; then
    if [ -z "$GXEMUL_ASSETS" ]; then
        echo "SKIP: $GUEST_NAME (\$GXEMUL_ASSETS is not set)"
        exit 77
    fi
    for asset in $ASSETS; do
        if [ ! -e "$GXEMUL_ASSETS/$asset" ]; then
            echo "SKIP: $GUEST_NAME (missing asset: $asset)"
            exit 77
        fi
    done
fi

# Phase 2: Build emulator arguments
EMU_CMD_ARGS=""

if [ -n "$MACHINE_JSON" ]; then
    case "$MACHINE_JSON" in
        /*) JSON_PATH="$MACHINE_JSON" ;;
        *)
            if [ -f "$GUESTS_DIR/$MACHINE_JSON" ]; then
                JSON_PATH="$GUESTS_DIR/$MACHINE_JSON"
            elif [ -n "$GXEMUL_ASSETS" ] && [ -f "$GXEMUL_ASSETS/$MACHINE_JSON" ]; then
                JSON_PATH="$GXEMUL_ASSETS/$MACHINE_JSON"
            else
                JSON_PATH="$MACHINE_JSON"
            fi
            ;;
    esac
    EMU_CMD_ARGS="$EMU_CMD_ARGS --config $JSON_PATH"
elif [ -n "$MACHINE" ]; then
    EMU_CMD_ARGS="$EMU_CMD_ARGS $MACHINE"
fi

if [ -n "$DISKS" ]; then
    for disk in $DISKS; do
        case "$disk" in
            *:*)
                prefix="${disk%%:*}"
                relpath="${disk#*:}"
                ;;
            *)
                prefix="R"
                relpath="$disk"
                ;;
        esac

        # Ensure prefix protects original asset from being modified
        case "$prefix" in
            *R*|*r*|*c*) ;;
            *) prefix="R$prefix" ;;
        esac

        case "$relpath" in
            /*) fullpath="$relpath" ;;
            *)  fullpath="$GXEMUL_ASSETS/$relpath" ;;
        esac

        EMU_CMD_ARGS="$EMU_CMD_ARGS -d ${prefix}:${fullpath}"
    done
fi

if [ -n "$EXTRA_FLAGS" ]; then
    EMU_CMD_ARGS="$EMU_CMD_ARGS $EXTRA_FLAGS"
fi

if [ -n "$ARGS" ]; then
    EMU_CMD_ARGS="$EMU_CMD_ARGS $ARGS"
fi

# Phase 3: Setup runtime environment, temporary files, and cleanup trap
UNIQUE_ID="$$"
SOCK="$OUT_DIR/sock.${UNIQUE_ID}"
TMPLOG="$OUT_DIR/tmp.${UNIQUE_ID}.log"
LOGFILE="$OUT_DIR/${GUEST_NAME}.log"

rm -f "$SOCK" "$TMPLOG"

EMU_PID=""
cleanup() {
    if [ -n "$EMU_PID" ] && kill -0 "$EMU_PID" 2>/dev/null; then
        "$GXEMUL" --ctl "unix:$SOCK" quit >/dev/null 2>&1 || true
        sleep 0.1
        if kill -0 "$EMU_PID" 2>/dev/null; then
            kill -TERM "$EMU_PID" 2>/dev/null || true
            sleep 0.1
            kill -KILL "$EMU_PID" 2>/dev/null || true
        fi
        wait "$EMU_PID" 2>/dev/null || true
    fi
    rm -f "$SOCK" "$TMPLOG"
}
trap cleanup EXIT INT TERM

# Start GXemul headlessly with control socket
# -q: quiet (no startup banner)
# -A: disable colorized output
# No -X: no framebuffer windows
# shellcheck disable=SC2086
"$GXEMUL" --control "unix:$SOCK" -q -A $EMU_CMD_ARGS > "$TMPLOG" 2>&1 &
EMU_PID=$!

# Wait for control socket to become available
sock_wait=0
while [ ! -S "$SOCK" ]; do
    if ! kill -0 "$EMU_PID" 2>/dev/null; then
        mv "$TMPLOG" "$LOGFILE"
        echo "FAIL: $GUEST_NAME (emulator exited prematurely during startup)"
        exit 1
    fi
    sleep 0.05
    sock_wait=$((sock_wait + 1))
    if [ "$sock_wait" -ge 100 ]; then
        kill -9 "$EMU_PID" 2>/dev/null || true
        mv "$TMPLOG" "$LOGFILE"
        echo "FAIL: $GUEST_NAME (timed out waiting for control socket to appear)"
        exit 1
    fi
done

# Phase 4: Execute guest expect/send steps
last_offset=0
accum_data=""

on_step_fail() {
    fail_reason="$1"
    # Quit emulator cleanly so buffers flush
    "$GXEMUL" --ctl "unix:$SOCK" quit >/dev/null 2>&1 || true
    sleep 0.2
    if kill -0 "$EMU_PID" 2>/dev/null; then
        kill -TERM "$EMU_PID" 2>/dev/null || true
        sleep 0.1
        kill -KILL "$EMU_PID" 2>/dev/null || true
    fi
    wait "$EMU_PID" 2>/dev/null || true
    EMU_PID=""
    mv "$TMPLOG" "$LOGFILE"
    rm -f "$SOCK"
    echo "FAIL: $GUEST_NAME ($fail_reason)"
    exit 1
}

expect() {
    pattern="$1"
    timeout="${2:-60}"

    case "$pattern" in
        *[\*\+\?\{\}\(\)\[\]\^\$\|\\]*)
            # Regex pattern matching via console_read polling
            "$GXEMUL" --ctl "unix:$SOCK" continue >/dev/null 2>&1 || true
            start_sec=$(date +%s)
            matched=0
            while [ $(($(date +%s) - start_sec)) -le "$timeout" ]; do
                if ! kill -0 "$EMU_PID" 2>/dev/null; then
                    on_step_fail "emulator terminated unexpectedly while waiting for regex '$pattern'"
                fi
                resp=$("$GXEMUL" --ctl "unix:$SOCK" console_read "$last_offset" 2>/dev/null || true)
                data=$(printf '%s\n' "$resp" | awk '
                    BEGIN { RS="\"data\":\""; FS="\",\"start\":" }
                    NR > 1 {
                        s = $1
                        gsub(/\\r/, "\r", s)
                        gsub(/\\n/, "\n", s)
                        gsub(/\\t/, "\t", s)
                        gsub(/\\\\/, "\\", s)
                        printf "%s", s
                    }
                ')
                new_off=$(printf '%s\n' "$resp" | sed -n 's/.*"offset":\([0-9]*\).*/\1/p')
                [ -n "$new_off" ] && last_offset="$new_off"
                accum_data="$accum_data$data"
                if printf '%s\n' "$accum_data" | grep -E -q "$pattern"; then
                    matched=1
                    "$GXEMUL" --ctl "unix:$SOCK" pause >/dev/null 2>&1 || true
                    accum_data=""
                    break
                fi
                sleep 0.1
            done
            if [ "$matched" -eq 0 ]; then
                on_step_fail "timed out waiting for regex '$pattern' after ${timeout}s"
            fi
            ;;
        *)
            # Plain string matching via run_until
            set +e
            ctl_out=$("$GXEMUL" --ctl "unix:$SOCK" --wait --timeout "$timeout" run_until "$pattern" 2>&1)
            rc=$?
            set -e
            if [ $rc -ne 0 ]; then
                if [ $rc -eq 3 ]; then
                    on_step_fail "timed out waiting for string '$pattern' after ${timeout}s"
                else
                    on_step_fail "run_until failed (rc=$rc) while waiting for '$pattern'"
                fi
            fi
            new_off=$(printf '%s\n' "$ctl_out" | sed -n 's/.*"console_offset":\([0-9]*\).*/\1/p' | tail -n 1)
            [ -n "$new_off" ] && last_offset="$new_off"
            ;;
    esac
}

send() {
    text="$1"
    hex=$(printf '%b' "$text" | od -An -tx1 | tr -d ' \n')
    "$GXEMUL" --ctl "unix:$SOCK" console_write "{\"data\": \"$hex\", \"encoding\": \"hex\"}" >/dev/null 2>&1 || true
}

# Run the steps in the guest file
# shellcheck disable=SC1090
. "$GUEST_FILE"

# All steps succeeded
"$GXEMUL" --ctl "unix:$SOCK" quit >/dev/null 2>&1 || true
sleep 0.1
if kill -0 "$EMU_PID" 2>/dev/null; then
    kill -TERM "$EMU_PID" 2>/dev/null || true
    wait "$EMU_PID" 2>/dev/null || true
fi
EMU_PID=""

rm -f "$SOCK" "$TMPLOG" "$LOGFILE"
echo "PASS: $GUEST_NAME"
exit 0
