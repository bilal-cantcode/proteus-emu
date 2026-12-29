#!/usr/bin/env bash
# The long soak, per docs/11-live-performance.md §4 and §5: "Soak for hours, not minutes."
#
#   scripts/qa/run-soak.sh [--hours 4] [--banks <dir>] [--build-dir build]
#
# WHAT IS SOAKED TODAY, AND WHAT IS NOT
#
#   SOAKED   The load path: map the container, validate the TOC, decode the sample pool, resolve
#            every zone, tear it down. That runs every time someone changes bank on stage, and a
#            leak there creeps exactly as badly as a leak in a voice.
#
#   PENDING  Note storms, random preset changes and transport start/stop. Those need the voice
#            engine. When it exists, extend tests/probes/soak_probe.cpp to drive it alongside
#            the loads — the RSS sampling and the reporting here do not change.
#
# The gate is the settled RSS figure: resident memory measured with no bank loaded. Sampling it
# while a bank is live reads the mmap'd pool's resident pages, which is 5 MB for the smallest
# bank and 150 MB for the largest, and tells you only which bank was loaded last.
set -uo pipefail

HOURS=4
BANKS=""
BUILD_DIR="build"
MAX_GROWTH_MB=32

while [[ $# -gt 0 ]]; do
    case "$1" in
        --hours)         HOURS="$2"; shift 2 ;;
        --banks)         BANKS="$2"; shift 2 ;;
        --build-dir)     BUILD_DIR="$2"; shift 2 ;;
        --max-growth-mb) MAX_GROWTH_MB="$2"; shift 2 ;;
        -h|--help)       sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

PROBE="$BUILD_DIR/tests/proteus_soak_probe"
if [[ ! -x "$PROBE" ]]; then
    printf 'FAIL     %s is not built.\n' "$PROBE"
    exit 2
fi

SECONDS_BUDGET=$(awk -v h="$HOURS" 'BEGIN { printf "%d", h * 3600 }')
printf '=== soak: %s hours ==============================================\n' "$HOURS"

args=(--seconds "$SECONDS_BUDGET" --max-growth-mb "$MAX_GROWTH_MB")
if [[ -n "$BANKS" ]]; then
    args+=(--banks "$BANKS")
    printf 'corpus: %s\n' "$BANKS"
else
    printf 'corpus: synthetic (pass --banks <dir> to soak the real banks)\n'
fi

if "$PROBE" "${args[@]}"; then
    printf 'PASS     soak: settled RSS stayed within %s MB over %s hours\n' \
           "$MAX_GROWTH_MB" "$HOURS"
    printf 'PENDING  note storms, preset changes and transport start/stop: need the voice engine\n'
    exit 0
fi

printf 'FAIL     soak: see the growth figure above\n'
exit 1
