#!/usr/bin/env bash
# Classify every job in a workflow run, and decide whether the run should pass.
#
# WHY THIS EXISTS, and why it is not simply `needs.<job>.result`.
#
# Two completely different things both arrive as the conclusion "cancelled", and the gate used to
# fail the run for either one:
#
#   1. A runner label that cannot be satisfied. `macos-14` was one. The job is cancelled in about
#      A SECOND with no runner and zero steps, and nothing is checking that platform at all. This
#      is a configuration bug, it hid for the repository's whole history, and the gate exists to
#      make sure the next version of it cannot hide. It must keep failing the run.
#
#   2. macOS capacity on this account. Measured on 2026-12-29 over ~20 jobs and again on
#      2026-12-30: a macOS job that is not given a runner within about FIFTEEN MINUTES is
#      cancelled, also with no runner and zero steps. Roughly half of them get one. Nothing is
#      wrong with the code, the workflow or the label -- GitHub simply never provided a machine.
#
# Failing a pull request for (2) taught everyone to ignore a red gate, which is exactly how (1)
# went unnoticed in the first place. So this tells them apart by how long the job waited, and
# reports (2) as NOT MEASURED rather than as a failure. It is not a pass either: on a push to
# main it still fails, because main is where the platform guarantee has to hold.
#
# Deliberately NOT special-cased to macOS. The question is whether GitHub staffed the job, and
# any runner pool can run dry. A Linux label that stops resolving gets caught by rule (1) with no
# further change here.
#
# Usage:  check-jobs.sh <jobs.json> <event_name>
#   jobs.json    the Actions API's jobs-for-a-run payload
#   event_name   $GITHUB_EVENT_NAME -- "push" is strict, anything else tolerates rule (2)
set -uo pipefail

jobs_json="${1:?usage: check-jobs.sh <jobs.json> <event_name>}"
event="${2:?usage: check-jobs.sh <jobs.json> <event_name>}"

# A job cancelled this quickly never queued for capacity: its label did not resolve.
UNSATISFIABLE_LABEL_SECONDS=120

status=0
summary=""
seen=0

# NOT tab: tab is IFS whitespace, so bash collapses runs of it and one empty field would
# shift every later field left -- which it did, reporting a job's wait as its step count.
while IFS='|' read -r name conclusion runner steps seconds; do
    case "$name" in
        gate*) continue ;;   # the gate does not judge itself
    esac

    verdict=""
    case "$conclusion" in
        success)
            printf 'ok            %s\n' "$name"
            verdict='`success`'
            ;;
        cancelled|skipped)
            if [ "$steps" = "0" ] && [ "$runner" = "-" ] \
               && [ "$seconds" -ge "$UNSATISFIABLE_LABEL_SECONDS" ]; then
                printf 'NOT MEASURED  %s: GitHub never assigned a runner (waited %ss).\n' \
                       "$name" "$seconds"
                printf '              Not a code failure and not a pass. Re-run the job to\n'
                printf '              get a verdict for this platform.\n'
                verdict='`no runner` — **not measured**'
                if [ "$event" = "push" ]; then
                    printf '              FAILING anyway: this is a push to main, where the\n'
                    printf '              platform guarantee has to hold.\n'
                    status=1
                    verdict='`no runner` — **not measured, and required here**'
                fi
            else
                printf 'FAIL          %s: %s after only %ss with no runner and %s steps.\n' \
                       "$name" "$conclusion" "$seconds" "$steps"
                printf '              That is a runner label that does not resolve, not a\n'
                printf '              capacity wait. Nothing is checking this platform.\n'
                status=1
                verdict='`'"$conclusion"'` — **label does not resolve**'
            fi
            ;;
        *)
            printf 'FAIL          %s: %s\n' "$name" "$conclusion"
            status=1
            verdict='`'"$conclusion"'`'
            ;;
    esac
    seen=$((seen + 1))
    summary="${summary}| ${name} | ${verdict} |
"
done < <(
    jq -r '
      .jobs[]
      | [ .name,
          (.conclusion // "null"),
          (if (.runner_name // "") == "" then "-" else .runner_name end),
          (.steps | length | tostring),
          ( if .started_at and .completed_at
            then ((.completed_at | fromdateiso8601) - (.started_at | fromdateiso8601) | tostring)
            else "0" end )
        ]
      | join("|")' "$jobs_json"
)

# An empty or malformed payload must never pass. A gate that reports "all clear" because it
# could not see any jobs is the same bug it was built to catch, one level up.
if [ "$seen" = "0" ]; then
    printf 'FAIL          no jobs were found in %s. The gate could not see this run, so it\n' \
           "$jobs_json"
    printf '              cannot say anything passed.\n'
    status=1
    summary="| (none) | **the gate saw no jobs** |
"
fi

if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
    {
        echo "### Gate"
        echo
        echo "| job | result |"
        echo "| --- | --- |"
        printf '%s' "$summary"
        echo
        if [ "$status" != "0" ]; then
            echo "**This run did not pass.**"
        else
            echo "Every job that GitHub staffed succeeded."
        fi
    } >> "$GITHUB_STEP_SUMMARY"
fi

exit "$status"
