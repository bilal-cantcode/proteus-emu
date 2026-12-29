#!/usr/bin/env bash
# The host rig, per docs/11-live-performance.md §3, §4 and §5.
#
#   scripts/qa/run-host-checks.sh [--build-dir build-plugin] [--soak-seconds N] [--out <json>]
#                                 [all|rates|device|state|panic|denormals|cpu|soak|ui]
#
# WHAT THIS IS
# ------------
# Fifteen lines of the acceptance bar could not be answered from a unit test, because each one is
# about what happens to the plugin INSIDE A HOST: the buffer size changing, the interface being
# unplugged, a session reloading, an hour of playing. `tools/hostrig` drives the plugin through
# the exact `juce::AudioProcessor` contract a DAW uses and measures what comes out. This script
# finds that binary and runs it.
#
# WHAT IT IS NOT
# --------------
# It does not go through the VST3/AU/LV2 wrapper. `scripts/qa/run-pluginval.sh` does, on the built
# binaries, at strictness 10. The two are complementary and docs/11 §5 lists both: the rig reaches
# scenarios pluginval has no vocabulary for, and pluginval reaches wrapper code the rig never
# links. Neither is a substitute for the other, and a release needs both.
#
# Exit 0 when nothing FAILED. A PENDING line does not fail the run — it is printed with its
# reason, because the whole point is that an unmeasured thing cannot look measured.
set -uo pipefail

BUILD_DIR="build-plugin"
SOAK_SECONDS=""
OUT=""
COMMAND="all"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)    BUILD_DIR="$2"; shift 2 ;;
        --soak-seconds) SOAK_SECONDS="$2"; shift 2 ;;
        --out)          OUT="$2"; shift 2 ;;
        -h|--help)      sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*)             echo "unknown argument: $1" >&2; exit 2 ;;
        *)              COMMAND="$1"; shift ;;
    esac
done

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$REPO_ROOT"

# juce_add_console_app puts the binary under <target>_artefacts/<config>/, and which config
# depends on the generator, so it is found rather than spelled out.
RIG=""
while IFS= read -r candidate; do
    [[ -x "$candidate" && -f "$candidate" ]] && { RIG="$candidate"; break; }
done < <(find "$BUILD_DIR" -name 'proteus_hostrig' -type f 2>/dev/null | sort)

if [[ -z "$RIG" ]]; then
    printf 'PENDING  the host rig is not built under %s.\n' "$BUILD_DIR"
    printf '         Build it with:\n'
    printf '           cmake -B %s -DPROTEUS_BUILD_PLUGIN=ON -DCMAKE_BUILD_TYPE=Release\n' "$BUILD_DIR"
    printf '           cmake --build %s --target proteus_hostrig -j\n' "$BUILD_DIR"
    printf '         It needs JUCE, which is why it is not in the fast core-only build.\n'
    exit 0
fi

args=("$COMMAND")
[[ -n "$SOAK_SECONDS" ]] && args+=(--soak-seconds "$SOAK_SECONDS")
[[ -n "$OUT" ]] && args+=(--out "$OUT")

printf 'using host rig: %s\n' "$RIG"
"$RIG" "${args[@]}"
