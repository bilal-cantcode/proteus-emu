#!/usr/bin/env bash
# The per-release fuzz run, per docs/11-live-performance.md §5.
#
#   scripts/qa/run-fuzz.sh [--minutes 60] [--build-dir build] [--corpus .fuzz-corpus]
#
# Uses the coverage-guided libFuzzer binary when the toolchain built one, and falls back to the
# portable driver otherwise. Both run the same targets, so a reproducer from either replays in
# the other. Findings are left in the corpus directory, which is gitignored.
#
# AppleClang does not ship -fsanitize=fuzzer, so on a stock macOS machine this takes the portable
# path. For the coverage-guided run install LLVM (brew install llvm) and configure with
# -DCMAKE_CXX_COMPILER=$(brew --prefix llvm)/bin/clang++, or run it on Linux, where CI does.
set -uo pipefail

MINUTES=60
BUILD_DIR="build"
CORPUS=".fuzz-corpus"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --minutes)   MINUTES="$2"; shift 2 ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --corpus)    CORPUS="$2"; shift 2 ;;
        -h|--help)   sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

SECONDS_BUDGET=$(( MINUTES * 60 ))
LIBFUZZER="$BUILD_DIR/tests/fuzz/proteus_fuzz"
STANDALONE="$BUILD_DIR/tests/fuzz/proteus_fuzz_standalone"

printf '=== fuzz run: %s minutes ========================================\n' "$MINUTES"

if [[ -x "$LIBFUZZER" ]]; then
    mkdir -p "$CORPUS"
    printf 'driver: libFuzzer (coverage-guided, ASan + UBSan)\n'
    printf 'corpus: %s\n' "$CORPUS"
    # -print_final_stats gives the execs/sec and coverage figures that belong in a release note.
    "$LIBFUZZER" "$CORPUS" \
        -max_total_time="$SECONDS_BUDGET" \
        -rss_limit_mb=4096 \
        -max_len=1048576 \
        -print_final_stats=1
    status=$?
    if [[ $status -ne 0 ]]; then
        printf 'FAIL     libFuzzer exited %d. Reproducers are in the working directory as\n' "$status"
        printf '         crash-*/timeout-*/oom-*. Replay one with:\n'
        printf '           %s crash-<hash>\n' "$LIBFUZZER"
        printf '           %s --replay crash-<hash>\n' "$STANDALONE"
        exit "$status"
    fi
    printf 'PASS     libFuzzer: no new crash in %s minutes\n' "$MINUTES"
    exit 0
fi

if [[ ! -x "$STANDALONE" ]]; then
    printf 'FAIL     no fuzz binary under %s. Configure and build first.\n' "$BUILD_DIR"
    exit 2
fi

printf 'driver: portable (no -fsanitize=fuzzer on this toolchain)\n'
printf 'NOTE     this driver has no coverage feedback, so it explores far less per second.\n'
printf '         Treat it as a smoke run; the release gate wants the libFuzzer path.\n'

# The portable driver takes an iteration count, not a time budget: run successive seeds until
# the wall clock runs out, so every batch explores somewhere the last one did not.
deadline=$(( $(date +%s) + SECONDS_BUDGET ))
seed=1
batches=0
while [[ $(date +%s) -lt $deadline ]]; do
    if ! "$STANDALONE" --iterations 200000 --seed "$seed" --quiet; then
        printf 'FAIL     portable driver crashed on seed %s. Reproduce with:\n' "$seed"
        printf '           %s --iterations 200000 --seed %s\n' "$STANDALONE" "$seed"
        exit 1
    fi
    seed=$(( seed + 1 ))
    batches=$(( batches + 1 ))
done
printf 'PASS     portable driver: %d batches of 200k inputs, seeds 1..%d, no crash\n' \
       "$batches" "$(( seed - 1 ))"
