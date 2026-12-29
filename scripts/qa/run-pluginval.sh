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

        # AN LV2 BUNDLE IS ADDRESSED AS A URI, AND THIS PRODUCT'S NAME HAS A SPACE IN IT.
        # lilv cannot map a path containing one, so every LV2 bundle this project builds fails
        # the scan before the plugin is even loaded:
        #
        #   error: attempt to map invalid URI `.../LV2/Proteus Emu.lv2'
        #   !!! Test 1 failed: No types found.
        #
        # That is not a broken plugin and it must not be reported as one -- but it is not
        # "pluginval cannot host this format" either, so widening the cannot-host patterns below
        # would hide a real LV2 failure for ever after. Validate a space-free COPY instead: a
        # bundle's manifest references its binary relatively, so a renamed bundle is the same
        # plugin, and an LV2 failure after this is a real one.
        target="$plugin"
        lv2_tmp=""
        case "$plugin" in
            *.lv2)
                if [[ "$plugin" == *" "* ]]; then
                    lv2_tmp="$(mktemp -d)"
                    safe="$(basename "$plugin" | tr ' ' '_')"
                    cp -R "$plugin" "$lv2_tmp/$safe"
                    target="$lv2_tmp/$safe"
                    say "    LV2 path contains a space, which is not a mappable URI;"
                    say "    validating a copy at $target"
                fi
                ;;
        esac

        if "$PLUGINVAL" --strictness-level "$STRICTNESS" \
                        --validate-in-process \
                        --skip-gui-tests \
                        --validate "$target" 2>&1 | tee "$pv_log"; then
            pass "pluginval strictness $STRICTNESS: $plugin"
        elif grep -qiE 'unable to load|no plug-?ins found|not a valid|unknown format|could not open' \
                  "$pv_log"; then
            # The validator could not host this format at all. See the note at the top.
            pending "pluginval cannot host $plugin on this machine: $(grep -im1 -E 'unable to load|no plug-?ins found|not a valid|unknown format|could not open' "$pv_log" | head -c 120)"
        else
            fail "pluginval strictness $STRICTNESS: $plugin"
            STATUS=1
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
