#!/usr/bin/env bash
# Everything CI would tell you, on this machine, before you push.
#
# WHY THIS EXISTS. GitHub rations macOS runners: measured over ~20 jobs on 2026-12-29 and again
# on 2026-12-30, about HALF of macOS jobs are never given a machine and are cancelled after
# fifteen minutes having run nothing. So on roughly every other pull request the macOS plugin
# build -- the one that proves the thing a host actually loads still links -- is simply not
# checked, and you find out fifteen minutes after pushing, if at all.
#
# This machine is an Apple Silicon Mac. It can run that check in a few minutes, for free, and it
# is the machine the plugin is actually played on. CLAUDE.md rule 6 already says to verify the
# build before committing; this is what "verify" means, concretely, so it stops meaning "the core
# compiled" and nothing more.
#
#   scripts/qa/preflight.sh                      core + tests + every plugin format
#   scripts/qa/preflight.sh --fast               skip the plugin build (core + tests only)
#   scripts/qa/preflight.sh --banks ~/banks      also run the corpus tests against real banks
#
# It does NOT replace CI: Linux, the Raspberry Pi target, the sanitiser fuzz job and pluginval
# still only run there. It covers the gap that macOS capacity leaves.
set -uo pipefail

repo_root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$repo_root"

jobs="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"
banks=""
fast=0
# Fetching JUCE takes minutes and every worktree would do it again. Reuse a sibling checkout's
# copy when there is one; --juce overrides, and with neither, CMake fetches it as usual.
juce="${PROTEUS_JUCE_SRC:-}"

while [ $# -gt 0 ]; do
    case "$1" in
        --fast)   fast=1; shift ;;
        --banks)  banks="${2:?--banks needs a directory}"; shift 2 ;;
        --juce)   juce="${2:?--juce needs a directory}"; shift 2 ;;
        --jobs)   jobs="${2:?--jobs needs a number}"; shift 2 ;;
        -h|--help) sed -n '2,24p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$juce" ]; then
    for candidate in "$repo_root/build-plugin/_deps/juce-src" \
                     "$HOME/Documents/repos/proteus-emu/build-plugin/_deps/juce-src"; do
        if [ -d "$candidate" ]; then juce="$candidate"; break; fi
    done
fi

failed=""
step() { printf '\n──── %s\n' "$1"; }
note() { printf '     %s\n' "$1"; }

run() {   # $1 label, rest: the command
    local label="$1"; shift
    local started; started="$(date +%s)"
    if "$@" > "$repo_root/.preflight-$label.log" 2>&1; then
        note "ok      $label  ($(( $(date +%s) - started ))s)"
        return 0
    fi
    note "FAILED  $label  ($(( $(date +%s) - started ))s)  see .preflight-$label.log"
    tail -25 "$repo_root/.preflight-$label.log" | sed 's/^/       | /'
    failed="${failed}${failed:+, }${label}"
    return 1
}

step "Core and tests (Release)"
core_args=(-B build-preflight -DCMAKE_BUILD_TYPE=Release -DPROTEUS_BUILD_PLUGIN=OFF)
[ -n "$banks" ] && core_args+=("-DPROTEUS_TEST_BANKS=$banks")
[ -n "$banks" ] && note "corpus tests ON, banks: $banks" || note "corpus tests OFF (pass --banks to include them)"
run configure-core cmake "${core_args[@]}" \
  && run build-core cmake --build build-preflight --parallel "$jobs" \
  && run ctest ctest --test-dir build-preflight --output-on-failure

if [ "$fast" = "1" ]; then
    step "Plugin"
    note "skipped (--fast)"
else
    step "Plugin, every format (Release)"
    note "this is the check GitHub's macOS runner misses about half the time"
    plugin_args=(-B build-preflight-plugin -DCMAKE_BUILD_TYPE=Release)
    if [ -n "$juce" ]; then
        plugin_args+=("-DFETCHCONTENT_SOURCE_DIR_JUCE=$juce")
        note "reusing JUCE at $juce"
    else
        note "no local JUCE found; CMake will fetch it (slow, once)"
    fi
    if run configure-plugin cmake "${plugin_args[@]}" \
       && run build-plugin cmake --build build-preflight-plugin \
                                 --target ProteusEmuPlugin_All --parallel "$jobs"; then
        artefacts="build-preflight-plugin/src/plugin/ProteusEmuPlugin_artefacts/Release"
        expected=("VST3/Proteus Emu.vst3" "LV2/Proteus Emu.lv2")
        [ "$(uname -s)" = "Darwin" ] && expected+=("AU/Proteus Emu.component")
        for f in "${expected[@]}"; do
            if [ -e "$artefacts/$f" ]; then note "ok      produced $f"
            else note "FAILED  $f was not produced"; failed="${failed}${failed:+, }$f"; fi
        done
    fi
fi

step "Verdict"
if [ -n "$failed" ]; then
    note "NOT READY — $failed"
    note "Do not push this. CI would tell you the same thing fifteen minutes later."
    exit 1
fi
note "Ready to push. Checked on $(uname -s) $(uname -m)."
note "Still only covered by CI: Linux, Linux ARM64 (the Pi target), the ASan/UBSan"
note "fuzz job, and pluginval. This is not a substitute for a green run."
