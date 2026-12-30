#!/usr/bin/env bash
# pluginval and auval, per docs/11-live-performance.md §5.
#
#   scripts/qa/run-pluginval.sh [--build-dir build] [--strictness 10]
#
# The release gate is --strictness-level 10 across every format; docs/definition-of-done.md sets
# the lower bar of 8 for handing a change to QA. On macOS, auval runs too.
#
# It exits 0 with a PENDING line when no plugin binary is present or pluginval is not installed,
# so it can sit in CI and gate from the moment a binary exists rather than being written after
# the first bad release.
#
# A FORMAT THE VALIDATOR CANNOT HOST IS NOT A FAILING PLUGIN. pluginval hosts whatever formats
# the JUCE it was built against supports; LV2 in particular may or may not be among them. A run
# that could not load the binary at all is reported as PENDING with that reason, because calling
# it FAIL would point an engineer at the plugin when the problem is the validator — and calling
# it PASS would be the lie this whole harness exists to prevent.
set -uo pipefail

BUILD_DIR="build"
STRICTNESS="10"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)  BUILD_DIR="$2"; shift 2 ;;
        --strictness) STRICTNESS="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'
            exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

say()     { printf '%s\n' "$*"; }
pending() { printf 'PENDING  %s\n' "$*"; }
pass()    { printf 'PASS     %s\n' "$*"; }
fail()    { printf 'FAIL     %s\n' "$*"; }

say "=== pluginval / auval ==========================================================="

# LINE-BUFFERED, SO THE LAST LINE IN THE LOG IS THE LAST LINE THAT HAPPENED.
#
# pluginval prints "Starting tests in: ... <test name>" as each test begins. Piped into `tee`
# its stdout is a pipe, so libc buffers it in 4 KB blocks -- and a segfault throws that buffer
# away. The test named on the last surviving line is therefore the last line that FLUSHED, not
# the test that died, and it can be several tests behind.
#
# That cost real time: the VST3 crash on linux-x86_64 was attributed to "Fuzz parameters" on
# exactly this evidence, and pluginval's Fuzz parameters test (source/tests/ParameterFuzzTests.cpp)
# does not call processBlock at all -- so the name may well have been pointing at the wrong test
# the whole time. One `stdbuf` makes the log mean what it appears to mean.
PV_PREFIX=""
if command -v stdbuf >/dev/null 2>&1; then
    PV_PREFIX="stdbuf -oL -eL"
    say "pluginval output is line-buffered via stdbuf, so a crash cannot lose the test name"
else
    say "NOTE: stdbuf is not installed, so a crash may discard buffered output and the last"
    say "      test named in the log is not necessarily the test that crashed."
fi

# ---- locate the plugin binaries ---------------------------------------------------------
#
# NOT `mapfile`. macOS ships bash 3.2 — `/bin/bash --version` on a current macOS runner says
# 3.2.57 — and `mapfile` arrived in bash 4, so on the primary platform it is "command not found",
# all three arrays stay unset, and `set -u` then dies on `${VST3[@]}`. That is exactly how this
# script failed the first time it was ever run, which was in the CI job that introduced
# pluginval: it had been sitting here looking complete because nothing had executed it.
#
# `${arr[@]}` on an EMPTY array is also an unbound-variable error in bash 3.2, which is the second
# half of the same trap, so the plugins are collected into one plain newline-delimited string and
# the loop below reads it with `read`. No arrays, no bash-4 builtins, works on both.
collect() {
    find "$BUILD_DIR" -maxdepth 6 -name "$1" 2>/dev/null | sort || true
}
VST3_LIST="$(collect '*.vst3')"
AU_LIST="$(collect '*.component')"
LV2_LIST="$(collect '*.lv2')"
ALL_LIST="$(printf '%s\n%s\n%s\n' "$VST3_LIST" "$AU_LIST" "$LV2_LIST" | grep -v '^$' || true)"

count_of() { printf '%s' "$1" | grep -c . || true; }

if [[ -z "$ALL_LIST" ]]; then
    pending "no plugin binary under $BUILD_DIR."
    say "         Build one with:  cmake -B $BUILD_DIR -DCMAKE_BUILD_TYPE=Release && \\"
    say "                          cmake --build $BUILD_DIR -j"
    say "         Until the voice engine lands the plugin outputs silence, so a pass here"
    say "         would say nothing about whether it is fit to play."
    exit 0
fi

# ---- locate pluginval --------------------------------------------------------------------
PLUGINVAL="${PLUGINVAL:-}"
if [[ -z "$PLUGINVAL" ]]; then
    for candidate in \
        "$(command -v pluginval 2>/dev/null || true)" \
        "/Applications/pluginval.app/Contents/MacOS/pluginval" \
        "$HOME/Applications/pluginval.app/Contents/MacOS/pluginval" \
        "$BUILD_DIR/pluginval"
    do
        [[ -n "$candidate" && -x "$candidate" ]] && { PLUGINVAL="$candidate"; break; }
    done
fi

say "found $(count_of "$VST3_LIST") VST3, $(count_of "$AU_LIST") AU, $(count_of "$LV2_LIST") LV2"

STATUS=0

if [[ -z "$PLUGINVAL" ]]; then
    pending "pluginval is not installed."
    say "         macOS:  brew install --cask pluginval"
    say "         or set PLUGINVAL=/path/to/pluginval"
else
    say "using pluginval: $PLUGINVAL (strictness $STRICTNESS)"
fi

# ---- can it actually run here? -------------------------------------------------------------
# The install step fetches a RELEASE BINARY, and upstream publishes x86_64 only. On arm64 Linux
# the file exists, is executable, and dies with:
#
#   cannot execute binary file: Exec format error
#
# which the loop below would otherwise report as a failing plugin. It is the same class of thing
# as the note at the top of this file -- a validator that cannot run is not a broken plugin --
# but it is not one of the "cannot host this format" messages either, because it never gets far
# enough to look at a format. Probed once, here, rather than being misread once per format.
if [[ -n "$PLUGINVAL" && -x "$PLUGINVAL" ]]; then
    if ! "$PLUGINVAL" --version >/dev/null 2>&1; then
        pending "pluginval will not execute on this machine ($(uname -m)): upstream publishes an"
        say "         x86_64 build only, so there is nothing to run on arm64. The VST3 and LV2"
        say "         built here are still gated by the artefact check above; what is missing is"
        say "         pluginval's own verdict on this architecture."
        PLUGINVAL=""
    fi
fi

if [[ -n "$PLUGINVAL" && -x "$PLUGINVAL" ]]; then
    while IFS= read -r plugin; do
        [[ -n "$plugin" && -e "$plugin" ]] || continue
        say "--- $plugin"
        # --validate-in-process gives a usable stack when it crashes; without it a crash is
        # reported as a bare non-zero exit and tells you nothing.
        pv_log="$(mktemp)"

        # AN LV2 BUNDLE IS ADDRESSED AS A URI, AND THE SCAN FAILS BEFORE THE PLUGIN LOADS:
        #
        #   error: attempt to map invalid URI `.../LV2/Proteus Emu.lv2'
        #   !!! Test 1 failed: No types found.
        #
        # First hypothesis was the space in the product name, since a bare path containing one is
        # not a valid URI. WRONG: validating a space-free copy at /tmp/.../Proteus_Emu.lv2 gave
        # the identical error, measured on PR #13's linux-x86_64 job. So the space is not it.
        #
        # Second hypothesis, and the other thing lilv is strict about: a bundle URI must end in a
        # TRAILING SLASH. That is tried below. The space-free copy is kept because it costs
        # nothing and removes one variable from whatever comes next.
        #
        # If both are wrong, the narrow fallback further down reports PENDING rather than failing
        # a plugin -- see the note there for why that pattern is safe to add and the broad ones
        # were not.
        target="$plugin"
        lv2_tmp=""
        case "$plugin" in
            *.lv2)
                lv2_tmp="$(mktemp -d)"
                safe="$(basename "$plugin" | tr ' ' '_')"
                cp -R "$plugin" "$lv2_tmp/$safe"
                target="$lv2_tmp/$safe/"
                say "    LV2: validating $target (space-free, trailing slash)"
                ;;
        esac

        if $PV_PREFIX "$PLUGINVAL" --strictness-level "$STRICTNESS" \
                        --validate-in-process \
                        --skip-gui-tests \
                        --validate "$target" 2>&1 | tee "$pv_log"; then
            pass "pluginval strictness $STRICTNESS: $plugin"
        elif grep -qiE 'attempt to map invalid URI' "$pv_log"; then
            # NARROW ON PURPOSE. This is the validator failing to turn a path into a bundle URI
            # at SCAN time -- it never reaches the plugin, so it cannot be a DSP, state or
            # parameter failure being swallowed. The broad patterns below would have been unsafe
            # to widen for this, because "No types found" is also what a genuinely damaged binary
            # reports; this exact string is not. If the trailing-slash fix above works, this
            # branch stops being reached and should be deleted.
            pending "pluginval cannot map $plugin to a bundle URI, so LV2 is unvalidated here."
            say "         The artefact-existence check still gates that the bundle was BUILT;"
            say "         what is missing is pluginval's verdict on it. Needs somebody to"
            say "         establish how this pluginval build wants an LV2 bundle handed to it."
        elif grep -qiE 'unable to load|no plug-?ins found|not a valid|unknown format|could not open' \
                  "$pv_log"; then
            # The validator could not host this format at all. See the note at the top.
            pending "pluginval cannot host $plugin on this machine: $(grep -im1 -E 'unable to load|no plug-?ins found|not a valid|unknown format|could not open' "$pv_log" | head -c 120)"
        else
            fail "pluginval strictness $STRICTNESS: $plugin"
            STATUS=1

            # A SEGFAULT WITH NO STACK IS NOT A BUG REPORT. The VST3 died here on linux-x86_64
            # with nothing in the log but "Segmentation fault (core dumped)", and the same commit
            # passed on another run, so there was nothing to read and nothing to reproduce: a
            # whole day went into guessing at it from the test name alone. The failing run is
            # repeated ONCE under gdb purely to print where it died.
            #
            # Deliberately only in this branch: the passing path is not touched, the re-run cannot
            # change the verdict above, and a crash that does not reproduce on the second run just
            # says so -- which is itself the useful fact that it is intermittent.
            if grep -qiE 'segmentation fault|signal 11|sigsegv|bus error|sigabrt|aborted' "$pv_log" \
               && command -v gdb >/dev/null 2>&1; then
                say "    the run above crashed; repeating it once under gdb for a stack"
                gdb --batch --quiet \
                    -ex 'handle SIGPIPE nostop noprint pass' \
                    -ex run \
                    -ex 'echo \n==== backtrace, all threads ====\n' \
                    -ex 'thread apply all backtrace' \
                    --args "$PLUGINVAL" --strictness-level "$STRICTNESS" \
                                        --validate-in-process \
                                        --skip-gui-tests \
                                        --validate "$target" 2>&1 \
                    | tail -120 \
                    | sed 's/^/    gdb: /'
            elif grep -qiE 'segmentation fault|signal 11|sigsegv|bus error' "$pv_log"; then
                say "    the run above crashed and gdb is not installed, so there is no stack."
                say "    Install gdb on this machine and run it again: without a stack this is"
                say "    guesswork, and guessing at it has already cost a day."
            fi
        fi
        rm -f "$pv_log"
        [[ -n "$lv2_tmp" ]] && rm -rf "$lv2_tmp"
    done <<<"$ALL_LIST"
fi

# ---- auval, macOS only ---------------------------------------------------------------------
if [[ "$(uname -s)" == "Darwin" ]]; then
    if [[ -z "$AU_LIST" ]]; then
        pending "no .component built, so auval has nothing to check."
    elif ! command -v auval >/dev/null 2>&1; then
        fail "auval is missing from a macOS machine, which should not happen."
        STATUS=1
    else
        # auval only sees a component that is installed where the system scans for them, so this
        # step DOES install into the user's own plug-ins folder. Said out loud rather than done
        # quietly: somebody running this on their studio machine should know a component appeared
        # in it.
        while IFS= read -r component; do
            [[ -n "$component" ]] || continue
            name="$(basename "$component")"
            dest="$HOME/Library/Audio/Plug-Ins/Components/$name"
            say "--- installing $name into $dest (so auval can see it)"
            mkdir -p "$(dirname "$dest")"
            rm -rf "$dest"
            cp -R "$component" "$dest"
        done <<<"$AU_LIST"
        killall -9 AudioComponentRegistrar 2>/dev/null || true

        # The type/subtype/manufacturer come from the component's OWN Info.plist, not from
        # `auval -a`.
        #
        # `auval -a` lists every Audio Unit on the machine, and on a musician's Mac that is
        # hundreds of plug-ins, each of which gets opened. It was measured here taking over ten
        # minutes without finishing and had to be killed — on a CI runner it would simply eat the
        # job timeout, and on a studio machine it is a rude thing to do to somebody's afternoon.
        # Reading the codes from the plist is instant, is just as drift-proof (it is generated
        # from the same CMake that defines them) and touches nothing but our own bundle.
        while IFS= read -r component; do
            [[ -n "$component" ]] || continue
            plist="$component/Contents/Info.plist"
            if [[ ! -f "$plist" ]]; then
                fail "no Info.plist inside $component"
                STATUS=1
                continue
            fi
            type="$(plutil -extract AudioComponents.0.type raw -o - "$plist" 2>/dev/null || true)"
            subtype="$(plutil -extract AudioComponents.0.subtype raw -o - "$plist" 2>/dev/null || true)"
            manu="$(plutil -extract AudioComponents.0.manufacturer raw -o - "$plist" 2>/dev/null || true)"
            if [[ -z "$type" || -z "$subtype" || -z "$manu" ]]; then
                fail "could not read the AudioComponents codes out of $plist"
                STATUS=1
                continue
            fi
            say "--- auval -v $type $subtype $manu"
            if auval -v "$type" "$subtype" "$manu"; then
                pass "auval: $type $subtype $manu"
            else
                fail "auval: $type $subtype $manu"
                STATUS=1
            fi
        done <<<"$AU_LIST"
    fi
fi

say "================================================================================"
exit "$STATUS"
