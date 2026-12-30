#!/usr/bin/env bash
# Tests for check-jobs.sh. Run it: scripts/ci/test-check-jobs.sh
#
# The gate decides whether anything in this repository is considered verified, so its own logic
# gets tests. Every fixture below is the shape the Actions API really returns -- the starved-macOS
# one is run 52786839291 on PR #25, where `build (macOS-arm64)` was cancelled after 903 seconds
# with `runner_name: ""` and zero steps while every Linux job succeeded.
set -uo pipefail
cd "$(dirname "$0")"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# BOTH timestamps are derived from one epoch, so the elapsed time a fixture claims is the elapsed
# time check-jobs.sh computes. Writing started_at as a fixed literal and completed_at from an
# unrelated epoch is how the first version of this file silently gave every fixture a 15-minute
# wait, which made the two fixtures that test SHORT cancellations pass for the wrong reason.
iso() {   # $1 seconds after the base
    date -u -r "$((1767110400 + $1))" +%Y-%m-%dT%H:%M:%SZ 2>/dev/null \
        || date -u -d "@$((1767110400 + $1))" +%Y-%m-%dT%H:%M:%SZ
}

# A job entry. $1 name, $2 conclusion, $3 runner, $4 step count, $5 seconds elapsed.
job() {
    local steps="" i
    for ((i = 0; i < $4; i++)); do steps="${steps}${steps:+,}{\"name\":\"s$i\"}"; done
    printf '{"name":"%s","conclusion":"%s","runner_name":"%s","steps":[%s],' "$1" "$2" "$3" "$steps"
    printf '"started_at":"%s","completed_at":"%s"}' "$(iso 0)" "$(iso "$5")"
}

write() { printf '{"jobs":[%s]}' "$(printf '%s' "$1")" > "$tmp/$2"; }

green_linux="$(job 'build (linux-x86_64)' success 'GH 1' 14 240),$(job 'fuzz' success 'GH 2' 9 380)"

write "$green_linux,$(job 'build (macOS-arm64)' cancelled '' 0 903)"  starved.json
write "$green_linux,$(job 'build (macOS-arm64)' cancelled '' 0 1)"    unsatisfiable.json
write "$green_linux,$(job 'build (macOS-arm64)' failure 'GH 3' 7 420)" realfail.json
write "$green_linux,$(job 'build (macOS-arm64)' skipped '' 0 0)"      skipped.json
write "$green_linux,$(job 'build (macOS-arm64)' success 'GH 3' 14 900)" allgreen.json
write "" empty.json
# The gate must not judge itself: a run where the gate is still 'in_progress' must still pass.
write "$green_linux,$(job 'gate (every job must have actually run)' '' '' 0 0)" selfonly.json

pass=0; fail=0
expect() {   # $1 fixture, $2 event, $3 wanted exit, $4 description
    ./check-jobs.sh "$tmp/$1" "$2" >/dev/null 2>&1
    local got=$?
    if [ "$got" = "$3" ]; then
        printf 'ok    %s\n' "$4"; pass=$((pass + 1))
    else
        printf 'FAIL  %s (wanted exit %s, got %s)\n' "$4" "$3" "$got"; fail=$((fail + 1))
    fi
}

# The whole point: GitHub not staffing a job is not a code failure on a branch...
expect starved.json       pull_request 0 "macOS starved of a runner does not fail a pull request"
# ...but it is not a pass either, and main is where the platform guarantee has to hold.
expect starved.json       push         1 "macOS starved of a runner does fail a push to main"
# The original bug this gate was built for. A label that does not resolve cancels in about a
# second, and must keep failing everywhere -- otherwise nothing checks that platform, silently.
expect unsatisfiable.json pull_request 1 "a runner label that does not resolve still fails a PR"
expect unsatisfiable.json push         1 "a runner label that does not resolve still fails main"
# Real failures are untouched: this change must not make macOS regressions invisible.
expect realfail.json      pull_request 1 "a genuine macOS failure still fails a pull request"
expect skipped.json       pull_request 1 "a skipped job still fails"
expect allgreen.json      push         0 "a fully green run passes"
expect selfonly.json      pull_request 0 "the gate does not judge itself"
# A gate that reports all-clear because it could not see the run is this gate's own bug, one
# level up. It has to fail.
expect empty.json         pull_request 1 "an empty payload fails rather than passing vacuously"

echo
echo "$pass passed, $fail failed"
[ "$fail" = "0" ]
