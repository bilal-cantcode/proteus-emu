#!/usr/bin/env bash
# The long soak, per docs/11-live-performance.md §4 and §5: "Soak for hours, not minutes."
#
#   scripts/qa/run-soak.sh [--hours 4] [--banks <dir>] [--build-dir build]
#                          [--plugin-build-dir build-plugin] [--loader-only] [--host-only]
#
# TWO HALVES, RUN AT THE SAME TIME
#
#   LOADER   tests/probes/proteus_soak_probe: map the container, validate the TOC, decode the
#            sample pool, resolve every zone, tear it down, repeat. That runs every time somebody
#            changes bank on stage, and a leak there creeps exactly as badly as a leak in a voice.
#            It needs no JUCE, so it runs in the fast core-only build.
#
#   HOST     tools/hostrig soak: the plugin inside a host. Random note storms up to the full
#            64-voice pool, preset changes under a held chord, transport start/stop, buffer-size
#            changes, continuous controls moving, with a panic-and-listen stuck-note check
#            throughout. RSS and per-block CPU load sampled every ten seconds. This is the half
#            docs/11 §4 actually asks for and it did not exist until the host rig did.
#
# They are separate processes measuring their own footprints, so they run concurrently rather
# than one after the other — a 4-hour gate should take four hours, not eight.
#
# The loader half's gate is the SETTLED RSS figure: resident memory measured with no bank loaded.
# Sampling it while a bank is live reads the mmap'd pool's resident pages, which is 5 MB for the
# smallest bank and 150 MB for the largest, and tells you only which bank was loaded last.
set -uo pipefail

HOURS=4
BANKS=""
BUILD_DIR="build"
PLUGIN_BUILD_DIR="build-plugin"
MAX_GROWTH_MB=32
RUN_LOADER=1
RUN_HOST=1

while [[ $# -gt 0 ]]; do
    case "$1" in
        --hours)            HOURS="$2"; shift 2 ;;
        --banks)            BANKS="$2"; shift 2 ;;
        --build-dir)        BUILD_DIR="$2"; shift 2 ;;
        --plugin-build-dir) PLUGIN_BUILD_DIR="$2"; shift 2 ;;
        --max-growth-mb)    MAX_GROWTH_MB="$2"; shift 2 ;;
        --loader-only)      RUN_HOST=0; shift ;;
        --host-only)        RUN_LOADER=0; shift ;;
        -h|--help)          sed -n '2,26p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$REPO_ROOT"

SECONDS_BUDGET=$(awk -v h="$HOURS" 'BEGIN { printf "%d", h * 3600 }')
printf '=== soak: %s hours ==============================================\n' "$HOURS"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

loader_pid=""
host_pid=""

# ---- loader half ---------------------------------------------------------------------------
PROBE="$BUILD_DIR/tests/proteus_soak_probe"
if [[ $RUN_LOADER -eq 1 ]]; then
    if [[ ! -x "$PROBE" ]]; then
        printf 'FAIL     %s is not built.\n' "$PROBE"
        exit 2
    fi
    args=(--seconds "$SECONDS_BUDGET" --max-growth-mb "$MAX_GROWTH_MB")
    if [[ -n "$BANKS" ]]; then
        args+=(--banks "$BANKS")
        printf 'loader corpus: %s\n' "$BANKS"
    else
        printf 'loader corpus: synthetic (pass --banks <dir> to soak the real banks)\n'
    fi
    "$PROBE" "${args[@]}" > "$WORK/loader.log" 2>&1 &
    loader_pid=$!
fi

# ---- host half -----------------------------------------------------------------------------
if [[ $RUN_HOST -eq 1 ]]; then
    printf 'host rig: %s (synthetic banks; the rig generates and deletes its own corpus)\n' \
           "$PLUGIN_BUILD_DIR"
    scripts/qa/run-host-checks.sh --build-dir "$PLUGIN_BUILD_DIR" \
        --soak-seconds "$SECONDS_BUDGET" soak > "$WORK/host.log" 2>&1 &
    host_pid=$!
fi

loader_rc=0
host_rc=0
[[ -n "$loader_pid" ]] && { wait "$loader_pid"; loader_rc=$?; }
[[ -n "$host_pid" ]]   && { wait "$host_pid";   host_rc=$?; }

status=0

if [[ $RUN_LOADER -eq 1 ]]; then
    printf '\n--- loader half ---------------------------------------------------------------\n'
    cat "$WORK/loader.log"
    if [[ $loader_rc -eq 0 ]]; then
        printf 'PASS     soak (loader): settled RSS stayed within %s MB over %s hours\n' \
               "$MAX_GROWTH_MB" "$HOURS"
    else
        printf 'FAIL     soak (loader): see the growth figure above\n'
        status=1
    fi
fi

if [[ $RUN_HOST -eq 1 ]]; then
    printf '\n--- host half -----------------------------------------------------------------\n'
    cat "$WORK/host.log"
    # The rig prints its own PASS/FAIL/PENDING per requirement. An absent verdict means the rig
    # was not built, and that must read as "not measured", never as a pass.
    if grep -q '^RESULT soak-host  *FAIL' "$WORK/host.log"; then
        printf 'FAIL     soak (host): see the figure above\n'
        status=1
    elif grep -q '^RESULT soak-host  *PASS' "$WORK/host.log"; then
        printf 'PASS     soak (host): %s hours of note storms, preset changes and transport, flat\n' \
               "$HOURS"
    else
        printf 'PENDING  soak (host): the host rig did not run. Build it with\n'
        printf '           cmake -B %s -DPROTEUS_BUILD_PLUGIN=ON -DCMAKE_BUILD_TYPE=Release\n' \
               "$PLUGIN_BUILD_DIR"
        printf '           cmake --build %s --target proteus_hostrig -j\n' "$PLUGIN_BUILD_DIR"
    fi
    [[ $host_rc -ne 0 ]] && status=1
fi

printf '================================================================================\n'
exit "$status"
