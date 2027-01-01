// Generates docs/01-parameters.md from proteus/ParameterIds.h.
//
// The document claims to be generated. This is what makes that true. Run:
//
//     cmake --build build --target paramdoc
//     ./build/tools/paramdoc/paramdoc > docs/01-parameters.md
//
// `--check` instead compares stdin to what would be generated and exits non-zero on a mismatch,
// so CI can fail a PR that edits the document by hand or forgets to regenerate it.

#include <cstdio>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "proteus/ArpPattern.h"
#include "proteus/ParameterIds.h"

namespace p = proteus::params;

namespace {

std::string trimTrailingZeros(std::string s)
{
    if (s.find('.') == std::string::npos) return s;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

std::string num(float v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.4f", static_cast<double>(v));
    return trimTrailingZeros(buf);
}

std::string range(const p::Spec& s)
{
    if (s.type == p::Type::Bool) return "off / on";
    if (s.type == p::Type::Choice) {
        return "0.." + num(s.maxValue) + " (" + num(s.maxValue - s.minValue + 1.0f) + " options)";
    }
    return num(s.minValue) + " .. " + num(s.maxValue) + p::unitSuffix(s.unit);
}

std::string defaultOf(const p::Spec& s)
{
    if (s.type == p::Type::Bool) return s.defaultValue >= 0.5f ? "on" : "off";
    return num(s.defaultValue) + p::unitSuffix(s.unit);
}

std::string skewOf(const p::Spec& s)
{
    if (s.type != p::Type::Float) return "-";
    if (!p::hasSkew(s)) return "linear";
    return "centre " + num(s.skewCentre) + p::unitSuffix(s.unit);
}

/// Escapes the pipe characters that would otherwise break the markdown table.
std::string cell(const char* text)
{
    std::string out;
    for (const char* c = text; *c != '\0'; ++c) {
        if (*c == '|') out += "\\|";
        else out += *c;
    }
    return out;
}

void row(std::ostringstream& o, const std::string& id, const p::Spec& s)
{
    o << "| `" << id << "` | " << cell(s.name) << " | " << cell(s.group) << " | "
      << p::typeName(s.type) << " | " << range(s) << " | " << skewOf(s) << " | "
      << defaultOf(s) << " | " << p::latchName(s.latch) << " |\n";
}

void tableHeader(std::ostringstream& o)
{
    o << "| ID | Name | Group | Type | Range | Centre | Default | Modulation |\n"
      << "|---|---|---|---|---|---|---|---|\n";
}

void choiceList(std::ostringstream& o, const char* title, const char* const* items, std::size_t n,
                const char* note)
{
    o << "**" << title << "** (" << n << ", append-only)";
    if (note != nullptr && note[0] != '\0') o << " — " << note;
    o << "\n\n";
    for (std::size_t i = 0; i < n; ++i) {
        o << i << ". " << items[i] << "\n";
    }
    o << "\n";
}

std::string generate()
{
    std::ostringstream o;

    o << "# Parameter contract (FROZEN — changes need an ADR)\n\n"
      << "<!-- GENERATED FILE. Do not edit by hand.\n"
      << "     Source: src/core/include/proteus/ParameterIds.h\n"
      << "     Regenerate: cmake --build build --target paramdoc"
         " && ./build/tools/paramdoc/paramdoc > docs/01-parameters.md -->\n\n"
      << "Every automatable value is an APVTS parameter with a **stable string ID**. IDs are the\n"
         "public contract: once a player has saved a set, changing an ID silently empties that\n"
         "automation lane and there is no way to tell them. Renaming a *label* is free; renaming an\n"
         "*ID* is a breaking change and needs an ADR plus a state migration.\n\n"
      << "Single source of truth: `src/core/include/proteus/ParameterIds.h`. This document is\n"
         "generated from it. `tools/paramdoc --check` fails CI if the two disagree.\n\n";

    o << "## Naming\n\n"
      << "`<scope>_<section>_<control>`, lower snake case.\n\n"
      << "| Scope | Shape | Example |\n|---|---|---|\n"
      << "| Global | `global_<section>_<control>` | `global_master_volume` |\n"
      << "| FX | `fx_<section>_<control>` | `fx_reverb_mix` |\n"
      << "| Sequencer | `seq_<section>_<control>` | `seq_arp_mode` |\n"
      << "| Part N | `part<N>_<section>_<control>` | `part3_mix_level` |\n"
      << "| Part N / Layer M | `part<N>_l<M>_<section>_<control>` | `part1_l2_filter_freq` |\n"
      << "| Patch cord K | `part<N>_l<M>_cord<KK>_<control>` | `part1_l2_cord07_amount` |\n"
      << "| Macro K | `rt_knob<K>_<control>` | `rt_knob4_value` |\n\n"
      << "The layer and cord infixes extend the original three-part scheme, which predates the\n"
         "decision to expose four layers per part. The extension is additive: no ID shape that was\n"
         "already published changes.\n\n";

    o << "## Value spaces\n\n"
      << "Where the hardware has a field, the parameter uses the **hardware's own value space**:\n"
         "Freq 0-255, Q 0-127, Pan -64..+63, envelope rates 0-127, cord amounts -128..+127. Where\n"
         "the parameter is ours and has no hardware counterpart — master volume, the 16-part mixer,\n"
         "the effects — it uses musical units.\n\n"
      << "This is deliberate. `docs/02-dsp-spec.md` says the envelope rate tables come from the\n"
         "manual and they are not transcribed yet. If envelope times were parameters in seconds,\n"
         "every saved session would shift on the day the real table lands. In the hardware's 0-127\n"
         "space the contract cannot move: only the engine's index-to-seconds mapping changes.\n\n";

    o << "## Modulation column\n\n"
      << "| Value | Meaning |\n|---|---|\n"
      << "| `smooth` | continuous, smoothed per block by the engine |\n"
      << "| `block` | re-read once per control block, not interpolated |\n"
      << "| `note-on` | **sampled when a voice starts and held for that voice's life** |\n\n"
      << "`note-on` does not mean the host cannot automate it. A player changing Q between notes is\n"
         "a real and useful thing to do, and the hardware allows it. It means the value must not be\n"
         "smoothed or re-read per sample.\n\n"
      << "**Filter Q is latched because the hardware latches it.** Stated twice in both manuals and\n"
         "confirmed by the modulation destination list, where `FiltFreq` is live and `FiltRes` is\n"
         "marked note-on (`docs/05-zplane-research.md`). If our Q were continuously modulatable we\n"
         "would be more modulatable than the machine, and wrong in a way nobody could diagnose from\n"
         "the sound. Its label carries the warning because a generic host UI shows nothing else.\n\n"
      << "Filter type, LFO shape and the sample index are latched for a weaker reason: they\n"
         "re-initialise state, so changing them under a sounding voice is a discontinuity. That is\n"
         "an engineering decision where the manual is silent, and is marked as such in the header.\n\n";

    o << "## Grouping\n\n"
      << "Hosts render `AudioProcessorParameterGroup` as pages, and that is what makes a generic\n"
         "Linux or Raspberry Pi host usable with no plugin window open at all. Groups are kept to\n"
         "**four parameters**, so one group is one page of four rotary encoders.\n\n"
      << "The AHDSR envelopes are the deliberate exception in spirit: an envelope is one object to\n"
         "a player, so each is split A/H/D/S + R rather than cut at an arbitrary boundary. That\n"
         "gives a page of four and a page of one or two, and never splits attack from decay.\n\n";

    // -------------------------------------------------------------------------------------
    o << "## Counts\n\n"
      << "| Scope | Instances | Parameters each | Total |\n|---|---|---|---|\n";
    o << "| Global | 1 | " << p::kNumGlobalSpecs << " | " << p::kNumGlobalSpecs << " |\n";
    o << "| FX | 1 | " << p::kNumFxSpecs << " | " << p::kNumFxSpecs << " |\n";
    o << "| Sequencer | 1 | " << p::kNumSeqSpecs << " | " << p::kNumSeqSpecs << " |\n";
    o << "| Part | " << p::kNumParts << " | " << p::kNumPartSpecs << " | "
      << p::kNumParts * static_cast<int>(p::kNumPartSpecs) << " |\n";
    o << "| Layer | " << p::kDeepEditParts * p::kNumLayers << " | " << p::kNumLayerSpecs << " | "
      << p::kDeepEditParts * p::kNumLayers * static_cast<int>(p::kNumLayerSpecs) << " |\n";
    o << "| Patch cord | " << p::kDeepEditParts * p::kNumLayers * p::kNumCords << " | "
      << p::kNumCordSpecs << " | "
      << p::kDeepEditParts * p::kNumLayers * p::kNumCords * static_cast<int>(p::kNumCordSpecs)
      << " |\n";
    o << "| Macro | " << p::kNumMacros << " | " << p::kNumMacroSpecs << " | "
      << p::kNumMacros * static_cast<int>(p::kNumMacroSpecs) << " |\n";
    o << "| Performance envelopes | 1 | " << p::kNumPerformanceSpecs << " | " << p::kNumPerformanceSpecs
      << " |\n";
    o << "| **Total** | | | **" << p::totalParameterCount() << "** |\n\n";

    o << "All " << p::kNumParts << " parts have a mixer strip. Only **part "
      << p::kDeepEditParts << "** currently exposes the per-layer deep edit. Giving all "
      << p::kNumParts << " parts the full set would be "
      << p::kNumParts * p::kNumLayers
         * (static_cast<int>(p::kNumLayerSpecs) + p::kNumCords * static_cast<int>(p::kNumCordSpecs))
      << " parameters, which no host handles gracefully and nobody can navigate on four encoders.\n"
         "The IDs already carry the part index, so raising `kDeepEditParts` adds parameters and\n"
         "renames nothing.\n\n";

    // -------------------------------------------------------------------------------------
    o << "## Global\n\n";
    tableHeader(o);
    for (std::size_t i = 0; i < p::kNumGlobalSpecs; ++i)
        row(o, p::makeId(p::kGlobalSpecs[i]), p::kGlobalSpecs[i]);
    o << "\n";

    o << "## FX\n\n";
    tableHeader(o);
    for (std::size_t i = 0; i < p::kNumFxSpecs; ++i)
        row(o, p::makeId(p::kFxSpecs[i]), p::kFxSpecs[i]);
    o << "\n";

    o << "## Sequencer / arpeggiator — master state\n\n"
      << "Every parameter here applies to the **whole pattern**, not to a step. The on-disk arp\n"
         "record holds exactly four editable fields per step (KEY, VEL, DUR, RPT); `ArpPattern.h`\n"
         "states that gate, mode, resolution, octave, sync and pre-delay are master parameters and\n"
         "are deliberately absent from that record. Presenting any of them per step would\n"
         "misrepresent the format to the player, so the UI labels this row as master state.\n\n";
    tableHeader(o);
    for (std::size_t i = 0; i < p::kNumSeqSpecs; ++i)
        row(o, p::makeId(p::kSeqSpecs[i]), p::kSeqSpecs[i]);
    o << "\n";

    o << "### Per-step fields are not parameters\n\n"
      << "KEY, VEL, DUR and RPT are **pattern data**, not automation. They are saved in the plugin\n"
         "state as the original 285-byte SysEx record (which `encodeArp` round-trips byte-for-byte\n"
         "across all 4,200 factory files), not as " << proteus::kArpMaxSteps * 4
      << " parameters. The pattern *selection* is the parameter: `seq_arp_pattern`.\n\n"
      << "| Field | Range | Notes |\n|---|---|---|\n"
      << "| KEY | " << static_cast<int>(proteus::kArpKeyMin) << " .. +"
      << static_cast<int>(proteus::kArpKeyMax) << " semitones, plus Tie / Rest / Skip / End | An"
         " **offset** from each held key, not a note. Polyphony comes from how many keys the player"
         " holds; the pattern itself is monophonic. Drawn bipolar around a centre line. |\n"
      << "| VEL | `ply` (0) or 1..127 | `ply` uses the played velocity. Drawn as a dashed outline,"
         " because there is no fixed value to draw. |\n"
      << "| DUR | 1.." << proteus::kArpDurMax << ", the "
      << proteus::kArpDurMax << "-entry note-value table | Step **length**, not gate. Gate is"
         " master (`seq_feel_gate`). |\n"
      << "| RPT | 1..32 | Stored on disk as rpt-1. |\n\n"
      << "Pattern length is set by the **End** step. Steps past it keep their values and render\n"
         "dimmed; the declared count at offset 0x0C is unreliable and is ignored.\n\n";

    o << "## Part N — all " << p::kNumParts << " parts\n\n"
      << "Shown with N = 1. Every part has the same " << p::kNumPartSpecs << ".\n\n";
    tableHeader(o);
    for (std::size_t i = 0; i < p::kNumPartSpecs; ++i)
        row(o, p::makeId(p::kPartSpecs[i], 1), p::kPartSpecs[i]);
    o << "\n";

    o << "## Part N / Layer M\n\n"
      << "Shown with N = 1, M = 1.\n\n";
    tableHeader(o);
    for (std::size_t i = 0; i < p::kNumLayerSpecs; ++i)
        row(o, p::makeId(p::kLayerSpecs[i], 1, 1), p::kLayerSpecs[i]);
    o << "\n";

    o << "## Patch cords — " << p::kNumCords << " per layer\n\n"
      << "Shown with N = 1, M = 1, K = 1.\n\n";
    tableHeader(o);
    for (std::size_t i = 0; i < p::kNumCordSpecs; ++i)
        row(o, p::makeId(p::kCordSpecs[i], 1, 1, 1), p::kCordSpecs[i]);
    o << "\n";

    o << "## Macros — " << p::kNumMacros << "\n\n"
      << "Shown with K = 1. A macro has no destination of its own: it appears in the modulation\n"
         "source list as `RT Knob N` and the player routes it in the matrix. That is how the\n"
         "hardware does it, and it keeps the macro count out of the routing logic.\n\n";
    tableHeader(o);
    for (std::size_t i = 0; i < p::kNumMacroSpecs; ++i)
        row(o, p::makeId(p::kMacroSpecs[i], 0, 0, 1), p::kMacroSpecs[i]);
    o << "\nDefault CC numbers: ";
    for (int i = 0; i < p::kNumMacros; ++i) {
        o << "knob " << (i + 1) << " = ";
        if (p::kMacroDefaultCc[i] == 0) o << "unassigned";
        else o << "CC " << p::kMacroDefaultCc[i];
        o << (i + 1 < p::kNumMacros ? ", " : ".");
    }
    o << " The hardware has four real-time controllers; macros 5 and 6 are ours and start\n"
         "unassigned. `docs/03-midi-spec.md` lists the CC map as an open question and asks for the\n"
         "controllers to be user-remappable, which `rt_knob<K>_cc` is.\n\n";

    // -------------------------------------------------------------------------------------
    o << "## Performance strip envelopes\n\n"
      << "Offsets that move every layer of part 1's preset alike; 0 is as the preset stores it, and\n"
         "loading a preset puts them back to 0. The Synth page's envelope knobs edit one layer and\n"
         "show the preset's own number. See ADR 0007.\n\n";
    tableHeader(o);
    for (std::size_t i = 0; i < p::kNumPerformanceSpecs; ++i)
        row(o, p::makeId(p::kPerformanceSpecs[i]), p::kPerformanceSpecs[i]);
    o << "\n";

    o << "## Choice option lists\n\n"
      << "Choice parameters are stored by **index**, so these lists are **append-only**. Adding an\n"
         "option at the end is safe; inserting or reordering silently rewrites every saved preset.\n\n";

    choiceList(o, "Modulation sources", p::kModSources, p::kNumModSources,
               "incomplete. This is the subset our own documents name; the hardware's full source "
               "table is in the XL-7 manual and is not transcribed. The gap is that there are "
               "more, not that these are wrong.");
    choiceList(o, "Modulation destinations", p::kModDests, p::kNumModDests,
               "incomplete, as the sources. `Filter Res` is the one destination the manual marks "
               "note-on, which is the same fact that makes `..._filter_q` latched; the UI marks "
               "cord rows pointing at it.");
    choiceList(o, "LFO shapes", p::kLfoShapes, p::kNumLfoShapes,
               "the hardware's seventeen, in the order they were added here rather than its own, "
               "plus `Random Smooth`, which is ours.");
    choiceList(o, "Arp modes", p::kArpModes, p::kNumArpModes,
               "`Pattern` plays a factory pattern's key offsets; the others are generated modes.");
    choiceList(o, "Arp route", p::kArpRoutes, p::kNumArpRoutes,
               "`docs/03-midi-spec.md` asks for this to be decided: both, selectable, is the "
               "answer. `Internal + MIDI` is the default because a player who has configured "
               "nothing expects to hear the plugin.");
    choiceList(o, "Sync source", p::kSyncSources, p::kNumSyncSources, "");
    choiceList(o, "MIDI mode", p::kMidiModes, p::kNumMidiModes, "");
    choiceList(o, "Velocity curve", p::kVelocityCurves, p::kNumVelocityCurves, "");

    o << "**Arp resolution** and the per-step DUR field share the hardware's "
      << proteus::kArpDurMax << "-entry note-value table. It is not duplicated here: the\n"
      << "authoritative table, with its tick values and its one open question at index 14, is\n"
         "`kArpDurationNames` in `proteus/ArpPattern.h`.\n\n";

    o << "**Filter types**: " << p::kFilterTypeCount
      << ", listed with their pole order, class and build-confidence tier in\n"
         "`docs/07-filter-types.md`.\n\n";

    // -------------------------------------------------------------------------------------
    o << "## Rules\n\n"
      << "- Ranges, skews and defaults are defined once, in the header, and used by both the UI and\n"
         "  the engine. Nothing re-derives them.\n"
      << "- Anything the front-panel macros can reach exists as a parameter.\n"
      << "- Choice option lists are append-only.\n"
      << "- Plugin state version is `" << p::kStateVersion << "`, written into\n"
         "  `getStateInformation`. Bump it on any schema change, and keep `setStateInformation`\n"
         "  loading every older version: a session that will not reload is a set that does not\n"
         "  happen (`docs/11-live-performance.md`).\n"
      << "- An unknown field in saved state is skipped, never a load failure.\n";

    return o.str();
}

}  // namespace

int main(int argc, char** argv)
{
    const std::string doc = generate();

    if (argc > 1 && std::strcmp(argv[1], "--check") == 0) {
        std::ostringstream in;
        in << std::cin.rdbuf();
        if (in.str() == doc) {
            std::cerr << "docs/01-parameters.md is up to date (" << p::totalParameterCount()
                      << " parameters).\n";
            return 0;
        }
        std::cerr << "docs/01-parameters.md is STALE or hand-edited.\n"
                     "Regenerate: cmake --build build --target paramdoc"
                     " && ./build/tools/paramdoc/paramdoc > docs/01-parameters.md\n";
        return 1;
    }

    std::cout << doc;
    return 0;
}
