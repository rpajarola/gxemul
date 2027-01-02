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
#   1  FAIL (timeout, emulator failure, or a guest file which could change
#      the assets or use the host's network; log saved to
#      test/out/<guest>.log, if the emulator was started)
#  77  SKIP (assets missing or $GXEMUL_ASSETS not set)
#
# The emulator runs in a private temporary directory, which has everything it
# may write to. See test/guests/README.md.
#

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
GXEMUL="${GXEMUL:-$REPO_ROOT/gxemul}"
GUESTS_DIR="$SCRIPT_DIR/guests"
OUT_DIR="$SCRIPT_DIR/out"

# The guest's clock starts with this date (UTC), unless the guest file sets
# another, so that the result doesn't depend on the day. See "The Date" in
# test/guests/README.md before changing it: OSF/1 1.0 fails half of the time.
GUEST_DATE="2026-12-26T14:00:00"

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
            README*|*.md|*.txt|*.bak|*.json|.*) continue ;;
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

    if [ $((pass_count + fail_count + skip_count)) -eq 0 ]; then
        echo "FAIL: no guest files in $GUESTS_DIR" >&2
        exit 1
    fi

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
GUEST_DIR="$(cd "$(dirname "$GUEST_FILE")" && pwd)"
GUEST_FILE="$GUEST_DIR/$GUEST_NAME"
mkdir -p "$OUT_DIR"
LOGFILE="$OUT_DIR/${GUEST_NAME}.log"

# The emulator runs in another directory, so these must be absolute:
case "$GXEMUL" in
    /*) ;;
    *)  GXEMUL="$(pwd)/$GXEMUL" ;;
esac
case "$GXEMUL_ASSETS" in
    ""|/*) ;;
    *)  GXEMUL_ASSETS="$(pwd)/$GXEMUL_ASSETS" ;;
esac

# Everything that belongs to this run is in its own directory.
RUN_DIR="$(mktemp -d "${TMPDIR:-/tmp}/gxemul-boot.XXXXXX")"
EMU_PID=""
CTL_PID=""

stop_emulator() {
    if [ -n "$CTL_PID" ]; then
        kill "$CTL_PID" 2>/dev/null || true
        CTL_PID=""
    fi
    if [ -n "$EMU_PID" ]; then
        # Ask first, so that buffers are flushed
        "$GXEMUL" --ctl unix:sock quit >/dev/null 2>&1 &
        quit_pid=$!
        tries=0
        while [ "$tries" -lt 20 ] && kill -0 "$EMU_PID" 2>/dev/null; do
            sleep 0.1
            tries=$((tries + 1))
        done
        kill -KILL "$EMU_PID" "$quit_pid" 2>/dev/null || true
        wait "$EMU_PID" 2>/dev/null || true
        EMU_PID=""
    fi
}

cleanup() {
    trap '' HUP INT TERM
    stop_emulator
    cd /
    rm -rf "$RUN_DIR"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

cd "$RUN_DIR"
RUN_DIR="$(pwd)"
mkdir nvram home

# The emulator keeps settings and patched ROM images in the home directory,
# and disk overlays in $TMPDIR.
HOME="$RUN_DIR/home"
XDG_CONFIG_HOME="$HOME/.config"
XDG_CACHE_HOME="$HOME/.cache"
TMPDIR="$RUN_DIR"
export HOME XDG_CONFIG_HOME XDG_CACHE_HOME TMPDIR
unset GXEMUL_ROM_PATH

# Phase 1: Parse variables, refuse unsafe guests, and verify assets
expect() { :; }
send() { :; }

NAME=""
MACHINE=""
MACHINE_JSON=""
NVRAM=""
ASSETS=""
DISKS=""
EXTRA_FLAGS=""
ARGS=""

# shellcheck disable=SC1090
. "$GUEST_FILE"

refuse() {
    echo "FAIL: $GUEST_NAME (refused: $1)"
    exit 1
}

# asset_path <name>: Absolute file name of an asset
asset_path() {
    case "$1" in
        /*) printf '%s\n' "$1" ;;
        *)  printf '%s\n' "$GXEMUL_ASSETS/$1" ;;
    esac
}

# need_asset <name>: The guest is skipped without this file
need_asset() {
    printf '%s\n' "$1" >> needed
}

# convert_json <machine.json>:
#
# Reads a machine configuration, and writes the one the emulator uses to
# standard output: with absolute file names, and the NVRAM in the private
# directory. The names of the assets in it are added to "needed", and what is
# wrong with it goes to "refused".
#
# This parses all of the file, and only passes on what is known to be safe, so
# another spelling or layout can't hide anything: what it doesn't know is
# refused. (Strings can't have backslashes.)
convert_json() {
    LC_ALL=C ASSET_DIR="$GXEMUL_ASSETS" NVRAM_DIR="$RUN_DIR/nvram" awk '
    function refuse(msg) {
        if (!failed)
            print msg > "refused"
        failed = 1
        exit 1
    }

    # The next token: sets tok to its type ({ } [ ] : , or string, int, bool,
    # null, end) and val to its text
    function next_token() {
        sub(/^[ \t\r\n]+/, "", text)
        val = ""
        if (text == "") {
            tok = "end"
            return
        }
        if (match(text, /^[][{}:,]/))
            tok = substr(text, 1, 1)
        else if (match(text, /^"[^"]*"/)) {
            tok = "string"
            val = substr(text, 2, RLENGTH - 2)
            if (val ~ /[^ -~]/ || index(val, "\\"))
                refuse("a string with a backslash or special character: \"" val "\"")
        } else if (match(text, /^-?[0-9]+/))
            tok = "int"
        else if (match(text, /^(true|false)/))
            tok = "bool"
        else if (match(text, /^null/))
            tok = "null"
        else
            refuse("JSON syntax error at: " substr(text, 1, 30))
        if (tok != "string")
            val = substr(text, 1, RLENGTH)
        text = substr(text, RLENGTH + 1)
        if (tok ~ /^(int|bool|null)$/ && text ~ /^[^] \t\r\n,}]/)
            refuse("JSON syntax error at: " val substr(text, 1, 30))
    }

    function want(t) {
        if (tok != t)
            refuse("JSON syntax error: \"" t "\" expected before: " val substr(text, 1, 30))
    }

    function quote(s) {
        gsub(/\\/, "\\\\", s)
        gsub(/"/, "\\\"", s)
        return "\"" s "\""
    }

    # An asset, as an absolute file name (prefix: "address:" in "load")
    function asset(name, prefix) {
        if (name == "")
            return quote("")
        if (name ~ /^\// || ("/" name "/") ~ /\/\.\.\//)
            refuse("file names must be relative to $GXEMUL_ASSETS, without \"..\": \"" name "\"")
        print name >> "needed"
        return quote(prefix ENVIRON["ASSET_DIR"] "/" name)
    }

    # Checks the value of a key, and returns it as it is written
    function scalar(path, kind,    prefix) {
        if (path ~ /^slots\.[0-9]+$/)
            kind = "file"
        if (kind == "null" && tok == "null")
            return "null"
        if (kind == "null")
            kind = "string"
        if (kind == "dip_switches") {
            if (tok == "int")
                return val
            if (tok == "string") {
                if (val != "" && val !~ /^(0[xX][0-9a-fA-F]+|[0-9]+)$/)
                    refuse("bad value of \"" path "\"")
                return quote(val)
            }
            refuse("bad value of \"" path "\"")
        }
        if (kind == "threads") {
            if (tok == "int") {
                if (val + 0 < 0 || val + 0 > 64)
                    refuse("bad value of \"" path "\"")
                return val
            }
            if (tok == "string") {
                if (val != "" && tolower(val) != "auto" && tolower(val) != "default")
                    refuse("bad value of \"" path "\"")
                return quote(val)
            }
            refuse("bad value of \"" path "\"")
        }
        if (tok != (kind ~ /^(file|load|nvram|date)$/ ? "string" : kind == "false" ? "bool" : kind))
            refuse("bad value of \"" path "\"")
        if (kind == "false" && val != "false")
            refuse("\"" path "\" must be false")
        if (kind == "file")
            return asset(val, "")
        if (kind == "load") {
            prefix = ""
            if (match(val, /^([0-9][0-9a-fA-FxX]*:)+/)) {
                prefix = substr(val, 1, RLENGTH)
                val = substr(val, RLENGTH + 1)
            }
            return asset(val, prefix)
        }
        if (kind == "nvram") {
            if (val == "")
                return quote("")
            if (val !~ /^[A-Za-z0-9_][A-Za-z0-9._-]*$/)
                refuse("\"boot.nvram\" must be the name of the private copy, without a directory (see NVRAM in test/guests/README.md): \"" val "\"")
            print val > "nvram_name"
            return quote(ENVIRON["NVRAM_DIR"] "/" val)
        }
        if (kind == "date") {
            if (val == "")
                refuse("\"boot.date\" is empty; leave it out for the usual date")
            print val > "json_date"
            return quote(val)
        }
        return kind == "string" ? quote(val) : val
    }

    function check_drive(    kind) {
        kind = drive["kind"] == "" ? "disk" : drive["kind"]
        if (kind !~ /^(disk|cdrom|tape|floppy)$/)
            refuse("unknown drive kind \"" kind "\"")
        if (kind != "cdrom" && drive["file"] != "" &&
            drive["overlay"] != "true" && drive["readonly"] != "true")
            refuse("the " kind " \"" drive["file"] "\" needs \"overlay\": true or \"readonly\": true")
    }

    function value(path,    out, key, sub_path, sep, kind, orig) {
        kind = known[path]
        if (tok == "{") {
            if (kind !~ /object/)
                refuse("bad value of \"" path "\"")
            if (path == "drives[]")
                split("", drive)
            out = "{"
            sep = ""
            next_token()
            while (tok != "}") {
                want("string")
                key = val
                if (key !~ /^[a-z0-9_]+$/)
                    refuse("unknown key \"" key "\"")
                sub_path = (path == "" ? "" : path ".") key
                if (sub_path ~ /^network\./ && !(sub_path in known))
                    refuse("the network must be NAT without forwards, or off: \"" sub_path "\"")
                if (!(sub_path in known) && sub_path !~ /^slots\.[0-9]+$/)
                    refuse("unknown key \"" sub_path "\"")
                # (Each drive has its own keys)
                if (path == "drives[]" ? key in drive : sub_path in seen)
                    refuse("\"" sub_path "\" is there twice")
                seen[sub_path] = 1
                next_token()
                want(":")
                next_token()
                orig = val
                out = out sep quote(key) ": " value(sub_path)
                if (path == "drives[]")
                    drive[key] = orig
                sep = ", "
                next_token()
                if (tok == ",") {
                    next_token()
                    want("string")
                } else
                    want("}")
            }
            if (path == "drives[]")
                check_drive()
            return out "}" (path ~ /\./ ? "" : "\n")
        }
        if (tok == "[") {
            if (kind != "list")
                refuse("bad value of \"" path "\"")
            out = "["
            sep = ""
            next_token()
            while (tok != "]") {
                if (!((path "[]") in known))
                    refuse("\"" path "\" must be empty")
                out = out sep value(path "[]")
                sep = ", "
                next_token()
                if (tok == ",") {
                    next_token()
                    if (tok == "]")
                        refuse("JSON syntax error: \",\" before \"]\"")
                } else
                    want("]")
            }
            return out "]"
        }
        if (kind == "bool or object")
            kind = "bool"
        return scalar(path, kind)
    }

    function add(kind, names,    n, a, i) {
        n = split(names, a, " ")
        for (i = 1; i <= n; i++)
            known[a[i]] = kind
    }

    BEGIN {
        # The keys that machine_config.c knows, and which are safe:
        known[""] = "object"
        add("object", "machine boot drives[] display serial slots network")
        add("list", "drives devices boot.load")
        add("int", "gxemul machine.cpus machine.memory_mb machine.emulated_hz")
        add("int", "machine.serial_nr drives[].id display.scale display.cards")
        add("string", "name machine.type machine.model machine.cpu")
        add("string", "machine.byte_order boot.bootname network.mac")
        add("string", "network.nat.net network.nat.gateway network.nat.bootfile drives[].kind")
        add("string", "drives[].bus drives[].vendor drives[].product")
        add("string", "drives[].revision serial.terminal serial.theme serial.size")
        add("bool", "machine.random_memory machine.random_bootstrap_cpu")
        add("bool", "boot.prom_emulation boot.netboot boot.start_paused")
        add("bool", "boot.skip_failing_tests boot.populate_ecu serial.vt100 serial.backspace_del")
        add("bool", "drives[].readonly drives[].overlay drives[].boot")
        add("bool", "network.enabled network.nat.enabled")
        known["network.nat"] = "bool or object"
        known["boot.bootarg"] = "null"          # a string, or null
        add("file", "boot.rom drives[].file network.nat.tftp")
        known["boot.load[]"] = "load"
        known["boot.nvram"] = "nvram"
        known["boot.date"] = "date"
        known["machine.dip_switches"] = "dip_switches"
        known["machine.threads"] = "threads"
        add("false", "display.enabled serial.telnet serial.window")
    }

    { text = text $0 "\n" }

    END {
        if (failed)
            exit 1
        next_token()
        want("{")
        out = value("")
        next_token()
        want("end")
        printf "%s", out
    }
    ' "$1"
}

# Words are split below, but aren't file name patterns
set -f

: > needed
for asset in $ASSETS; do
    need_asset "$asset"
done

# Options: only those which can't open a file, a window or a port. (The
# emulator looks for options that start with "--" everywhere, also in the
# place of another option's value.)
check_options() {
    option_value=""
    for word in $2; do
        case "$word" in
            --vt100) [ -z "$option_value" ] && continue ;;
            --date)
                if [ -z "$option_value" ]; then
                    option_value="$word"
                    option_date=1
                    continue
                fi
                ;;
            --*)     ;;
            *)
                if [ -n "$option_value" ]; then
                    option_value=""
                    continue
                fi
                case "$word" in
                    -[CEeIjkMnopZ])     option_value="$word"; continue ;;
                    -[CEeIjkMnopZ]?*)   continue ;;
                    -[7DiJNOQRrSTtv])   continue ;;
                esac
                ;;
        esac
        refuse "\"$word\" isn't allowed in $1"
    done
    [ -z "$option_value" ] || refuse "\"$option_value\" in $1 needs a value"
}
option_date=""
check_options MACHINE "$MACHINE"
check_options EXTRA_FLAGS "$EXTRA_FLAGS"

if [ -n "$MACHINE_JSON" ]; then
    case "$MACHINE_JSON" in
        */*) refuse "MACHINE_JSON must be in the same directory as the guest file, without a directory name" ;;
    esac
    [ -z "$MACHINE$DISKS$ARGS" ] || refuse "MACHINE, DISKS and ARGS can't be used with MACHINE_JSON"
    [ -f "$GUEST_DIR/$MACHINE_JSON" ] || refuse "$MACHINE_JSON not found"
    if ! convert_json "$GUEST_DIR/$MACHINE_JSON" > machine.json; then
        refuse "$MACHINE_JSON: $(cat refused 2>/dev/null || echo "could not be read")"
    fi
fi

# The NVRAM and its other parts ("<nvram>.flash") are copied to nvram/
if [ -n "$NVRAM" ]; then
    [ -f nvram_name ] || refuse "NVRAM needs a MACHINE_JSON with \"nvram\""
    nvram_name="$(cat nvram_name)"
    for seed in $NVRAM; do
        case "${seed##*/}" in
            "$nvram_name"|"$nvram_name".*) need_asset "$seed" ;;
            *) refuse "NVRAM: the name of $seed isn't \"$nvram_name\", as in $MACHINE_JSON" ;;
        esac
    done
fi

# Disks: see diskimage_add() in src/disk/diskimage.c. Letters in the geometry
# and offset aren't prefixes there. "V" is a writable overlay file, and "t"
# (tape) takes precedence over "c" (CD-ROM, never written).
for disk in $DISKS; do
    prefix="${disk%%:*}"
    flags="$(printf '%s\n' "$prefix" | sed 's/g[0-9][0-9]*;[0-9][0-9]*;/b/g; s/o[0-9][0-9]*;/b/g')"
    case "$disk" in
        *:*) ;;
        *)   flags="" ;;
    esac
    case "$flags" in
        *[!0-7bcdfirstR]*) refuse "disk \"$disk\": bad prefix" ;;
        *R*|*r*) ;;
        *t*) refuse "disk \"$disk\" needs an R or r prefix" ;;
        *c*) ;;
        *)   refuse "disk \"$disk\" needs an R, r or c prefix" ;;
    esac
    # (An empty CD-ROM or tape drive has no file.)
    [ -z "${disk#*:}" ] || need_asset "${disk#*:}"
done

# Files to load, with an optional "address:" prefix as on the command line
file_part() {
    printf '%s\n' "$1" | LC_ALL=C sed 's/^\([0-9][0-9a-fA-FxX]*:\)*//'
}
for word in $ARGS; do
    file="$(file_part "$word")"
    case "$file" in
        ""|-*) refuse "\"$word\" in ARGS isn't a file name" ;;
        *.[Jj][Ss][Oo][Nn]) refuse "\"$word\" in ARGS: use MACHINE_JSON" ;;
    esac
    need_asset "$file"
done

# Asset existence check
if [ -s needed ]; then
    if [ -z "$GXEMUL_ASSETS" ]; then
        echo "SKIP: $GUEST_NAME (\$GXEMUL_ASSETS is not set)"
        exit 77
    fi
    while IFS= read -r asset; do
        if [ ! -e "$(asset_path "$asset")" ]; then
            echo "SKIP: $GUEST_NAME (missing asset: $asset)"
            exit 77
        fi
    done < needed
fi

# Phase 2: Build emulator arguments
# shellcheck disable=SC2086
set -- $MACHINE
if [ -n "$MACHINE_JSON" ]; then
    set -- "$@" --config "$RUN_DIR/machine.json"
fi
if [ -z "$option_date" ] && [ ! -f json_date ]; then
    set -- "$@" --date "$GUEST_DATE"
fi
for seed in $NVRAM; do
    cat "$(asset_path "$seed")" > "nvram/${seed##*/}"
done
for disk in $DISKS; do
    file="${disk#*:}"
    [ -z "$file" ] || file="$(asset_path "$file")"
    set -- "$@" -d "${disk%%:*}:$file"
done
# shellcheck disable=SC2086
set -- "$@" $EXTRA_FLAGS
for word in $ARGS; do
    file="$(file_part "$word")"
    path="$(asset_path "$file")"
    # The emulator takes a file that starts with "{" for a machine.json
    if [ "$(LC_ALL=C tr -d ' \t\r\n\000' < "$path" | dd bs=1 count=1 2>/dev/null)" = "{" ]; then
        refuse "\"$word\" in ARGS: use MACHINE_JSON"
    fi
    set -- "$@" "${word%"$file"}$path"
done
set +f

# Phase 3: Start GXemul headlessly with control socket
# -q: quiet (no startup banner)
# -A: disable colorized output
# No -X: no framebuffer windows
rm -f "$LOGFILE"
"$GXEMUL" --control unix:sock -q -A "$@" > console.log 2>&1 &
EMU_PID=$!

# save_log: Keeps the console output, and that of the last control client
save_log() {
    {
        cat console.log
        if [ -s ctl.out ]; then
            printf '\n--- Output of the last gxemul --ctl: ---\n'
            cat ctl.out
        fi
    } > "$LOGFILE.$$"
    mv "$LOGFILE.$$" "$LOGFILE"
}

# Wait for control socket to become available
sock_wait=0
while [ ! -S sock ]; do
    if ! kill -0 "$EMU_PID" 2>/dev/null; then
        save_log
        echo "FAIL: $GUEST_NAME (emulator exited prematurely during startup)"
        exit 1
    fi
    sleep 0.05
    sock_wait=$((sock_wait + 1))
    if [ "$sock_wait" -ge 100 ]; then
        save_log
        echo "FAIL: $GUEST_NAME (timed out waiting for control socket to appear)"
        exit 1
    fi
done

# Phase 4: Execute guest expect/send steps
last_offset=0
accum_data=""

on_step_fail() {
    # Quit emulator cleanly so buffers flush
    stop_emulator
    save_log
    echo "FAIL: $GUEST_NAME ($1)"
    exit 1
}

# ctl <arguments>: Runs the control client, with its output in ctl.out. (In
# the background, as signals aren't handled during a foreground command.)
ctl() {
    "$GXEMUL" --ctl unix:sock "$@" > ctl.out 2>&1 &
    CTL_PID=$!
    ctl_rc=0
    wait "$CTL_PID" || ctl_rc=$?
    CTL_PID=""
    return "$ctl_rc"
}

expect() {
    pattern="$1"
    timeout="${2:-60}"

    case "$pattern" in
        *[\*\+\?\{\}\(\)\[\]\^\$\|\\]*)
            # Regex pattern matching via console_read polling
            ctl continue || true
            start_sec=$(date +%s)
            matched=0
            while [ $(($(date +%s) - start_sec)) -le "$timeout" ]; do
                if ! kill -0 "$EMU_PID" 2>/dev/null; then
                    on_step_fail "emulator ended while waiting for regex '$pattern'"
                fi
                ctl console_read "$last_offset" || true
                resp=$(cat ctl.out)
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
                if printf '%s\n' "$accum_data" | grep -E -q -e "$pattern"; then
                    matched=1
                    ctl pause || true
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
            # Plain string matching via run_until, from the end of the last
            # match on. The client's exit code is also 0 when the machine
            # stopped for another reason, or when the emulator ended, so only
            # the event itself says that the string was there.
            json_pattern=$(printf '%s' "$pattern" | sed 's/[\\"]/\\&/g')
            rc=0
            ctl --wait --timeout "$timeout" run_until \
                "{\"console\": {\"pattern\": \"$json_pattern\", \"since\": $last_offset}}" || rc=$?
            if [ "$rc" -eq 3 ]; then
                on_step_fail "timed out waiting for string '$pattern' after ${timeout}s"
            elif grep -q '^{"event":"exited"' ctl.out || [ "$rc" -eq 2 ]; then
                on_step_fail "emulator ended while waiting for string '$pattern'"
            elif [ "$rc" -ne 0 ]; then
                on_step_fail "the control client failed (exit code $rc) while waiting for string '$pattern'"
            elif ! grep -q '^{"event":"stopped","reason":"run_until",.*"condition":"console"' ctl.out; then
                on_step_fail "machine stopped while waiting for string '$pattern'"
            fi
            new_off=$(sed -n 's/^{"event":"stopped".*"console_offset":\([0-9]*\).*/\1/p' ctl.out)
            [ -n "$new_off" ] && last_offset="$new_off"
            ;;
    esac
}

send() {
    text="$1"
    timeout="${2:-60}"
    # (Without -v, od prints "*" for lines which are like the one before.)
    hex=$(printf '%b' "$text" | od -An -v -tx1 | tr -d ' \n')
    start_sec=$(date +%s)
    resumed=0
    while :; do
        ctl console_write "{\"data\": \"$hex\", \"encoding\": \"hex\"}" ||
            on_step_fail "could not send '$text'"

        # Only as many characters are taken as there is room for in the queue.
        # The guest has to run (it is paused after an expect) and read some of
        # them, before the rest can follow.
        written=$(sed -n 's/.*"written":\([0-9]*\).*/\1/p' ctl.out)
        [ -n "$written" ] || on_step_fail "could not send '$text'"
        hex=$(printf '%s\n' "$hex" | cut -c "$((2 * written + 1))-")
        [ -n "$hex" ] || break
        if [ $(($(date +%s) - start_sec)) -gt "$timeout" ]; then
            on_step_fail "timed out sending after ${timeout}s, with $((${#hex} / 2)) characters left"
        fi
        ctl continue || on_step_fail "could not send '$text'"
        if grep -q '"already_running":false' ctl.out; then
            resumed=1
        fi
        sleep 0.1
    done
    if [ "$resumed" -eq 1 ]; then
        ctl pause || true
    fi
}

# Run the steps in the guest file
# shellcheck disable=SC1090
. "$GUEST_FILE"

# All steps succeeded (the emulator is stopped by the EXIT trap)
echo "PASS: $GUEST_NAME"
exit 0
