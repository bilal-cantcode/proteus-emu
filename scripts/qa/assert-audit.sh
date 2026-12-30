#!/usr/bin/env bash
# "No assert as error handling in release. No exceptions escaping into the host."
#   — docs/11-live-performance.md §1
#
#   scripts/qa/assert-audit.sh [--build-dir build]
#
# WHY THIS IS A SCRIPT AND NOT A CODE REVIEW
# ------------------------------------------
# The line has two halves and they are checkable in different ways.
#
# The mechanical half is here: a bare C `assert(` anywhere in src/ is a failure outright, because
# in a release build it evaporates and whatever it was guarding then runs on bad data. `jassert`
# is JUCE's and also evaporates under NDEBUG, so every one of those is listed by file and line for
# the record, and the build is checked to actually define NDEBUG in Release — an assert that is
# still live in a shipped build is a different bug, and just as real.
#
# The behavioural half cannot be grepped: whether the code still does the right thing once the
# asserts are gone. That is answered by running the hostile-input suite and the host rig against
# a RELEASE build, where they are gone — which is what CI does on every push. This script says
# so rather than pretending a grep settled it.
#
# Exit 0 when every mechanical check passes.
set -uo pipefail

BUILD_DIR="build"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        -h|--help)   sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$REPO_ROOT"

status=0
pass() { printf 'PASS     %s\n' "$*"; }
fail() { printf 'FAIL     %s\n' "$*"; status=1; }
note() { printf '  note   %s\n' "$*"; }

printf '=== assert / exception audit ====================================================\n'

# ---- 1-3. the source audit: bare assert, throw, and jassert classification ----------------
# In python because two of those need comment-stripped code and a look at the lines around a
# match, and a bash pipeline that does both is unreadable.
if ! python3 "$(dirname "${BASH_SOURCE[0]}")/assert_audit.py"; then
    status=1
fi

# ---- 4. NDEBUG is actually set in Release -------------------------------------------------
if [[ -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    release_flags="$(grep -m1 '^CMAKE_CXX_FLAGS_RELEASE:' "$BUILD_DIR/CMakeCache.txt" || true)"
    build_type="$(grep -m1 '^CMAKE_BUILD_TYPE:' "$BUILD_DIR/CMakeCache.txt" | cut -d= -f2 || true)"
    if grep -q 'DNDEBUG' <<<"$release_flags"; then
        pass "Release defines NDEBUG, so assert and jassert are both gone from a shipped build"
        note "$release_flags"
        note "this build directory is configured as: ${build_type:-<unset>}"
    else
        fail "Release does not define NDEBUG: $release_flags"
    fi
else
    fail "no $BUILD_DIR/CMakeCache.txt — configure a build first, or pass --build-dir"
fi

# ---- 5. the shipped plugin still forbids modal loops ----------------------------------------
# docs/11 §3: "No modal dialogs." src/plugin/CMakeLists.txt enforces that by compiling with
# JUCE_MODAL_LOOPS_PERMITTED=0, which makes the blocking calls a compile error. tools/hostrig and
# tools/uishot set it to 1 for themselves, so this checks the PLUGIN target specifically and that
# a dev tool's setting has not quietly become the project's.
if grep -q 'JUCE_MODAL_LOOPS_PERMITTED=0' src/plugin/CMakeLists.txt; then
    pass "the shipped plugin target compiles with JUCE_MODAL_LOOPS_PERMITTED=0"
    offenders="$(grep -rln 'JUCE_MODAL_LOOPS_PERMITTED=1' --include=CMakeLists.txt . \
                  | grep -v '^./tools/' || true)"
    if [[ -n "$offenders" ]]; then
        fail "JUCE_MODAL_LOOPS_PERMITTED=1 outside tools/: $offenders"
    else
        note "the only targets that permit modal loops are under tools/ (dev tools, not shipped)"
    fi
else
    fail "src/plugin/CMakeLists.txt no longer sets JUCE_MODAL_LOOPS_PERMITTED=0"
fi

printf '\n'
printf 'The half a grep cannot settle: whether the code is still correct once the asserts are\n'
printf 'gone. CI builds Release (NDEBUG) and runs the corrupt/truncated/hostile fixtures, the\n'
printf 'fuzzer and the host rig against that build, which is where that question is answered.\n'
printf '================================================================================\n'
exit "$status"
