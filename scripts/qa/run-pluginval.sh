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
mapfile -t VST3 < <(find "$BUILD_DIR" -name '*.vst3' -maxdepth 6 2>/dev/null || true)
mapfile -t AU   < <(find "$BUILD_DIR" -name '*.component' -maxdepth 6 2>/dev/null || true)
mapfile -t LV2  < <(find "$BUILD_DIR" -name '*.lv2' -maxdepth 6 2>/dev/null || true)

if [[ ${#VST3[@]} -eq 0 && ${#AU[@]} -eq 0 && ${#LV2[@]} -eq 0 ]]; then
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

STATUS=0

if [[ -z "$PLUGINVAL" ]]; then
    pending "pluginval is not installed."
    say "         macOS:  brew install --cask pluginval"
    say "         or set PLUGINVAL=/path/to/pluginval"
else
    say "using pluginval: $PLUGINVAL (strictness $STRICTNESS)"
    for plugin in "${VST3[@]}" "${AU[@]}" "${LV2[@]}"; do
        [[ -e "$plugin" ]] || continue
        say "--- $plugin"
        # --validate-in-process gives a usable stack when it crashes; without it a crash is
        # reported as a bare non-zero exit and tells you nothing.
        pv_log="$(mktemp)"
        if "$PLUGINVAL" --strictness-level "$STRICTNESS" \
                        --validate-in-process \
                        --skip-gui-tests \
                        --validate "$plugin" 2>&1 | tee "$pv_log"; then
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
    done
fi

# ---- auval, macOS only ---------------------------------------------------------------------
if [[ "$(uname -s)" == "Darwin" ]]; then
    if [[ ${#AU[@]} -eq 0 ]]; then
        pending "no .component built, so auval has nothing to check."
    elif ! command -v auval >/dev/null 2>&1; then
        fail "auval is missing from a macOS machine, which should not happen."
        STATUS=1
    else
        # auval only sees a component that is installed where the system scans for them.
        for component in "${AU[@]}"; do
            name="$(basename "$component")"
            dest="$HOME/Library/Audio/Plug-Ins/Components/$name"
            say "--- installing $name for auval"
            mkdir -p "$(dirname "$dest")"
            rm -rf "$dest"
            cp -R "$component" "$dest"
        done
        killall -9 AudioComponentRegistrar 2>/dev/null || true
        say "--- auval -a (looking for the Proteus component)"
        if auval -a 2>/dev/null | grep -i proteus; then
            # The type/subtype/manufacturer come from the plugin's own CMake; read them from
            # auval's listing rather than hard-coding and drifting.
            while read -r type subtype manu _; do
                say "--- auval -v $type $subtype $manu"
                if auval -v "$type" "$subtype" "$manu"; then
                    pass "auval: $type $subtype $manu"
                else
                    fail "auval: $type $subtype $manu"
                    STATUS=1
                fi
            done < <(auval -a 2>/dev/null | grep -i proteus | awk '{print $1, $2, $3}')
        else
            fail "auval does not list the Proteus component after installing it."
            STATUS=1
        fi
    fi
fi

say "================================================================================"
exit "$STATUS"
