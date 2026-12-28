#!/bin/sh
#
# docs/ref/convert.sh - Convert reference PDFs to greppable text
#
# Usage:
#   docs/ref/convert.sh    Convert every PDF in $GXEMUL_ASSETS/ref/ to
#                          docs/ref/<same name>.txt (existing ones are replaced)
#
# Exit codes:
#   0  all PDFs converted, or there were none
#   1  setup problem, or at least one PDF gave no text
#

set -e

OUT_DIR="$(cd "$(dirname "$0")" && pwd)"

if [ $# -ne 0 ]; then
    echo "Usage: $0" >&2
    exit 1
fi

if [ -z "$GXEMUL_ASSETS" ]; then
    echo "Error: \$GXEMUL_ASSETS is not set (see docs/assets.md)." >&2
    exit 1
fi

REF_DIR="$GXEMUL_ASSETS/ref"
if [ ! -d "$REF_DIR" ]; then
    echo "Error: directory '$REF_DIR' not found (see docs/assets.md)." >&2
    exit 1
fi

if ! command -v pdftotext >/dev/null 2>&1; then
    echo "Error: pdftotext not found (package poppler-utils or poppler)." >&2
    exit 1
fi

# Convert to a temporary file, so a failure never leaves a truncated .txt.
TMP="$OUT_DIR/.convert.$$.tmp"
ERR="$OUT_DIR/.convert.$$.err"
trap 'rm -f "$TMP" "$ERR"' EXIT
trap 'exit 1' HUP INT TERM

ok_count=0
fail_count=0

for pdf in "$REF_DIR"/*.[Pp][Dd][Ff]; do
    [ ! -f "$pdf" ] && continue
    name="$(basename "$pdf")"
    txt="${name%.*}.txt"

    rc=0
    pdftotext -layout "$pdf" "$TMP" 2>"$ERR" || rc=$?

    # pdftotext skips damaged pages with only a "Syntax Error" message and
    # still exits with 0, so check for that too.
    if [ "$rc" -ne 0 ] || grep -q 'Syntax Error' "$ERR"; then
        cat "$ERR" >&2
        echo "FAIL: $name (damaged PDF? pdftotext exit status $rc)" >&2
        fail_count=$((fail_count + 1))
    elif ! grep -q '[[:alnum:]]' "$TMP"; then
        echo "FAIL: $name (no text in it; a scan that needs OCR?)" >&2
        fail_count=$((fail_count + 1))
    else
        mv -f "$TMP" "$OUT_DIR/$txt"
        echo "OK: $name -> docs/ref/$txt"
        ok_count=$((ok_count + 1))
    fi
done

if [ $((ok_count + fail_count)) -eq 0 ]; then
    echo "No PDFs in '$REF_DIR'; nothing to do."
    exit 0
fi

echo "Summary: $ok_count converted, $fail_count failed"
[ "$fail_count" -eq 0 ]
