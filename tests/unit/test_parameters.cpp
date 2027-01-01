// Tests for the frozen parameter contract.
//
// These are not style checks. Parameter ids are the public contract: once a player has saved a
// set, a duplicated or renamed id silently empties an automation lane and there is no way to tell
// them (CLAUDE.md rule 4). So the properties that make the contract safe are asserted here, and a
// change that breaks one of them fails the build rather than a gig.
//
// JUCE-free, like everything in src/core, so this runs headlessly in CI with no display.

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <set>
#include <string>
#include <vector>

#include "proteus/ArpPattern.h"
#include "proteus/ModMatrix.h"
#include "proteus/ParameterIds.h"

using namespace proteus;
namespace p = proteus::params;

namespace {

struct Entry {
    std::string id;
    const p::Spec* spec;
    std::string groupKey;  ///< the group this parameter lands in, as the APVTS layout builds it
};

/// Walks the whole contract exactly as `buildParameterLayout` does, so the test and the plugin
/// cannot drift apart: if one enumerates a parameter the other does not, the count assertion below
/// catches it.
std::vector<Entry> enumerateAll()
{
    std::vector<Entry> out;

    const auto collect = [&out](const p::Spec* specs, std::size_t n, int part, int layer, int index,
                                const std::string& scopeKey) {
        for (std::size_t i = 0; i < n; ++i)
            out.push_back({ p::makeId(specs[i], part, layer, index), &specs[i],
                            scopeKey + "/" + specs[i].group });
    };

    collect(p::kGlobalSpecs, p::kNumGlobalSpecs, 0, 0, 0, "global");
    collect(p::kFxSpecs, p::kNumFxSpecs, 0, 0, 0, "fx");
    collect(p::kSeqSpecs, p::kNumSeqSpecs, 0, 0, 0, "seq");

    for (int part = 1; part <= p::kNumParts; ++part)
        collect(p::kPartSpecs, p::kNumPartSpecs, part, 0, 0, "part" + std::to_string(part));

    for (int part = 1; part <= p::kDeepEditParts; ++part)
        for (int layer = 1; layer <= p::kNumLayers; ++layer) {
            const auto key = "part" + std::to_string(part) + "l" + std::to_string(layer);
            collect(p::kLayerSpecs, p::kNumLayerSpecs, part, layer, 0, key);
            for (int cord = 1; cord <= p::kNumCords; ++cord)
                collect(p::kCordSpecs, p::kNumCordSpecs, part, layer, cord,
                        key + "/cord" + std::to_string(cord));
        }

    for (int m = 1; m <= p::kNumMacros; ++m)
        collect(p::kMacroSpecs, p::kNumMacroSpecs, 0, 0, m, "rt" + std::to_string(m));

    collect(p::kPerformanceSpecs, p::kNumPerformanceSpecs, 0, 0, 0, "perf");

    return out;
}

const p::Spec* layerSpec(const char* section, const char* control)
{
    return p::findSpec(p::kLayerSpecs, p::kNumLayerSpecs, section, control);
}

}  // namespace

TEST_CASE("every parameter id is unique", "[parameters]")
{
    const auto all = enumerateAll();
    std::map<std::string, int> seen;
    for (const auto& e : all) ++seen[e.id];

    std::vector<std::string> duplicates;
    for (const auto& [id, count] : seen)
        if (count > 1) duplicates.push_back(id + " x" + std::to_string(count));

    INFO("duplicated ids: " << duplicates.size());
    for (const auto& d : duplicates) INFO(d);
    REQUIRE(duplicates.empty());
    REQUIRE(seen.size() == all.size());
}

TEST_CASE("the enumerated count matches the declared count", "[parameters]")
{
    // If these disagree, either the layout builder is creating parameters the document does not
    // list, or the other way round.
    REQUIRE(static_cast<int>(enumerateAll().size()) == p::totalParameterCount());
}

TEST_CASE("ids follow the frozen naming scheme", "[parameters]")
{
    for (const auto& e : enumerateAll()) {
        INFO("id: " << e.id);

        // Lower snake case only. An upper-case letter or a space in an id breaks hosts that use
        // the id as a filename or an LV2 symbol.
        for (const char c : e.id) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
            INFO("offending character: '" << c << "'");
            REQUIRE(ok);
        }

        REQUIRE(e.id.front() != '_');
        REQUIRE(e.id.back() != '_');
        REQUIRE(e.id.find("__") == std::string::npos);

        // One of the declared scope prefixes, and nothing else.
        const bool prefixed = e.id.rfind("global_", 0) == 0 || e.id.rfind("fx_", 0) == 0
                           || e.id.rfind("seq_", 0) == 0 || e.id.rfind("part", 0) == 0
                           || e.id.rfind("rt_", 0) == 0;
        REQUIRE(prefixed);
    }
}

TEST_CASE("layer and cord ids carry their part and layer", "[parameters]")
{
    // The part index is in the id of a part-1-only parameter on purpose: it is what lets
    // kDeepEditParts be raised later without renaming anything.
    const auto* freq = layerSpec("filter", "freq");
    REQUIRE(freq != nullptr);
    REQUIRE(p::makeId(*freq, 1, 2) == "part1_l2_filter_freq");
    REQUIRE(p::makeId(*freq, 7, 4) == "part7_l4_filter_freq");

    // Cord numbers are zero-padded so a host's alphabetical parameter list shows them in play
    // order rather than 1, 10, 11, 2.
    const auto* amount = p::findSpec(p::kCordSpecs, p::kNumCordSpecs, "cord", "amount");
    REQUIRE(amount != nullptr);
    REQUIRE(p::makeId(*amount, 1, 1, 7) == "part1_l1_cord07_amount");
    REQUIRE(p::makeId(*amount, 1, 1, 24) == "part1_l1_cord24_amount");
}

TEST_CASE("filter Q is latched at note-on and Freq is not", "[parameters][filter]")
{
    // This is the finding from docs/05-zplane-research.md, and it is the single thing in the whole
    // contract most likely to be "fixed" by someone who does not know why it is there. The
    // hardware latches Q: both manuals state it twice and the modulation destination list confirms
    // it. If ours becomes smoothly modulatable we are more modulatable than the machine, and wrong
    // in a way nobody can diagnose from the sound.
    const auto* q = layerSpec("filter", "q");
    REQUIRE(q != nullptr);
    REQUIRE(q->latch == p::Latch::NoteOn);
    REQUIRE(p::isNoteOnLatched(*q));

    // Freq is the morph axis and MUST stay continuous. It is the one coefficient axis that moves
    // per sample; latching it would freeze the morph.
    const auto* freq = layerSpec("filter", "freq");
    REQUIRE(freq != nullptr);
    REQUIRE(freq->latch == p::Latch::Smooth);
    REQUIRE_FALSE(p::isNoteOnLatched(*freq));

    // The hardware's own ranges, not ours.
    REQUIRE(freq->minValue == 0.0f);
    REQUIRE(freq->maxValue == 255.0f);
    REQUIRE(q->minValue == 0.0f);
    REQUIRE(q->maxValue == 127.0f);

    // The label is the only warning a generic host UI can show, so it has to carry one.
    REQUIRE(std::string(q->name).find("note-on") != std::string::npos);
}

TEST_CASE("the modulation destination marked note-on is the one the manual marks", "[parameters]")
{
    // The names are now the manual's own PatchCord-screen abbreviations rather than our prose, so
    // the destination reads "FiltRes" and not "Filter Res (note-on)". The note-on fact therefore
    // has to come from the engine instead of from the string -- which is better, because the UI
    // reads it from there too and the two can no longer disagree.
    REQUIRE(p::kModDestFilterRes < static_cast<int>(p::kNumModDests));
    const std::string dest = p::kModDests[p::kModDestFilterRes];
    REQUIRE(dest == "FiltRes");
    REQUIRE(proteus::isLatchedDest(
        static_cast<proteus::ModDest>(p::kModDestFilterRes)));
    REQUIRE(proteus::modDestName(proteus::ModDest::FilterRes) == dest);
}

TEST_CASE("the contract's choice lists are the engine's own enumerations", "[parameters]")
{
    // The choice index IS the enumerator. If these ever drift, a cord the player patches points
    // at a different destination from the one the UI shows them, which is the kind of bug that
    // reads as "the emulation is off" rather than as a bug.
    REQUIRE(p::kNumModSources == proteus::kNumModSources);
    REQUIRE(p::kNumModDests == proteus::kNumModDests);

    for (std::size_t i = 0; i < p::kNumModSources; ++i) {
        INFO("source index " << i);
        REQUIRE(std::string(p::kModSources[i])
                == proteus::modSourceName(static_cast<proteus::ModSource>(i)));
    }
    for (std::size_t i = 0; i < p::kNumModDests; ++i) {
        INFO("destination index " << i);
        REQUIRE(std::string(p::kModDests[i])
                == proteus::modDestName(static_cast<proteus::ModDest>(i)));
    }

    // The cord parameters' choice ranges have to cover the whole list, or the last sources and
    // destinations are unselectable.
    const auto* src = p::findSpec(p::kCordSpecs, p::kNumCordSpecs, "cord", "source");
    const auto* dst = p::findSpec(p::kCordSpecs, p::kNumCordSpecs, "cord", "dest");
    REQUIRE(src != nullptr);
    REQUIRE(dst != nullptr);
    REQUIRE(src->maxValue == static_cast<float>(p::kNumModSources - 1));
    REQUIRE(dst->maxValue == static_cast<float>(p::kNumModDests - 1));
}

TEST_CASE("defaults sit inside their ranges", "[parameters]")
{
    for (const auto& e : enumerateAll()) {
        INFO("id: " << e.id);
        REQUIRE(e.spec->minValue <= e.spec->maxValue);
        REQUIRE(e.spec->defaultValue >= e.spec->minValue);
        REQUIRE(e.spec->defaultValue <= e.spec->maxValue);

        if (e.spec->type == p::Type::Choice) {
            // Choice parameters are stored by index, so the range must start at zero or a saved
            // index means a different option than it did.
            REQUIRE(e.spec->minValue == 0.0f);
        }

        if (p::hasSkew(*e.spec)) {
            REQUIRE(e.spec->skewCentre > e.spec->minValue);
            REQUIRE(e.spec->skewCentre < e.spec->maxValue);
        }
    }
}

TEST_CASE("no group holds more than four parameters", "[parameters][grouping]")
{
    // Hosts render a group as a page, and that is what makes a generic Linux or Pi host usable
    // with no plugin window open: one group is one page of four rotary encoders. The AHDSR
    // envelopes are split A/H/D/S + R to stay inside this rather than being cut at an arbitrary
    // boundary, so the limit holds everywhere with no exception.
    std::map<std::string, int> sizes;
    for (const auto& e : enumerateAll()) ++sizes[e.groupKey];

    for (const auto& [group, count] : sizes) {
        INFO("group: " << group << " holds " << count);
        REQUIRE(count <= 4);
    }
    REQUIRE_FALSE(sizes.empty());
}

TEST_CASE("choice option lists are non-empty and have no blanks", "[parameters]")
{
    const auto check = [](const char* const* items, std::size_t n, const char* what) {
        INFO("list: " << what);
        REQUIRE(n > 0);
        std::set<std::string> unique;
        for (std::size_t i = 0; i < n; ++i) {
            INFO("index " << i);
            REQUIRE(items[i] != nullptr);
            REQUIRE(std::string(items[i]).length() > 0);
            // A duplicated option label is indistinguishable in a host's dropdown.
            REQUIRE(unique.insert(items[i]).second);
        }
    };

    check(p::kModSources, p::kNumModSources, "kModSources");
    check(p::kModDests, p::kNumModDests, "kModDests");
    check(p::kLfoShapes, p::kNumLfoShapes, "kLfoShapes");
    check(p::kArpModes, p::kNumArpModes, "kArpModes");
    check(p::kArpRoutes, p::kNumArpRoutes, "kArpRoutes");
    check(p::kSyncSources, p::kNumSyncSources, "kSyncSources");
    check(p::kMidiModes, p::kNumMidiModes, "kMidiModes");
    check(p::kVelocityCurves, p::kNumVelocityCurves, "kVelocityCurves");

    // "Off" must be index 0 wherever it exists, so a zeroed or defaulted state is inert rather
    // than routing something unexpected into the filter.
    REQUIRE(std::string(p::kModSources[0]) == "Off");
    REQUIRE(std::string(p::kModDests[0]) == "Off");
}

TEST_CASE("choice specs cover the lists they point at", "[parameters]")
{
    // A choice spec's maxValue is the last valid index. If a list grows and the spec does not, the
    // new options are unreachable; if the spec grows and the list does not, the parameter offers
    // an index that resolves to nothing.
    const auto expectRange = [](const p::Spec* spec, std::size_t listSize, const char* what) {
        INFO(what);
        REQUIRE(spec != nullptr);
        REQUIRE(spec->maxValue == static_cast<float>(listSize - 1));
    };

    expectRange(p::findSpec(p::kCordSpecs, p::kNumCordSpecs, "cord", "source"),
                p::kNumModSources, "cord source");
    expectRange(p::findSpec(p::kCordSpecs, p::kNumCordSpecs, "cord", "dest"),
                p::kNumModDests, "cord dest");
    expectRange(layerSpec("lfo1", "shape"), p::kNumLfoShapes, "lfo1 shape");
    expectRange(layerSpec("lfo2", "shape"), p::kNumLfoShapes, "lfo2 shape");
    expectRange(p::findSpec(p::kSeqSpecs, p::kNumSeqSpecs, "arp", "mode"),
                p::kNumArpModes, "arp mode");
    expectRange(p::findSpec(p::kSeqSpecs, p::kNumSeqSpecs, "sync", "route"),
                p::kNumArpRoutes, "arp route");
    expectRange(p::findSpec(p::kSeqSpecs, p::kNumSeqSpecs, "sync", "source"),
                p::kNumSyncSources, "sync source");
    expectRange(p::findSpec(p::kGlobalSpecs, p::kNumGlobalSpecs, "engine", "midi_mode"),
                p::kNumMidiModes, "midi mode");
    expectRange(p::findSpec(p::kGlobalSpecs, p::kNumGlobalSpecs, "engine", "velocity_curve"),
                p::kNumVelocityCurves, "velocity curve");

    // The filter type choice spans the 50 Z-plane types from docs/07-filter-types.md.
    const auto* filterType = layerSpec("filter", "type");
    REQUIRE(filterType != nullptr);
    REQUIRE(filterType->maxValue == static_cast<float>(p::kFilterTypeCount - 1));

    // Arp resolution and the per-step DUR field share the hardware's 19-entry note-value table,
    // which ArpPattern.h owns. The spec is zero-based over the same 19 entries.
    const auto* resolution = p::findSpec(p::kSeqSpecs, p::kNumSeqSpecs, "arp", "resolution");
    REQUIRE(resolution != nullptr);
    REQUIRE(resolution->maxValue == static_cast<float>(kArpDurMax - kArpDurMin));
    REQUIRE(p::kArpResolutionCount == static_cast<int>(kArpDurMax));

    // MIDI channel choices are Off then 1..16.
    const auto* channel = p::findSpec(p::kPartSpecs, p::kNumPartSpecs, "setup", "channel");
    REQUIRE(channel != nullptr);
    REQUIRE(channel->maxValue == 16.0f);
    REQUIRE(p::kNumMidiChannelChoices == 17);
}

TEST_CASE("the arp pattern parameter spans the measured corpus", "[parameters][arp]")
{
    // docs/04-sysex-format.md: 4,200 files reduce to 604 distinct patterns by step content, 603 of
    // them non-empty. The selector has to reach all of them.
    const auto* pattern = p::findSpec(p::kSeqSpecs, p::kNumSeqSpecs, "arp", "pattern");
    REQUIRE(pattern != nullptr);
    REQUIRE(pattern->minValue == 0.0f);
    REQUIRE(pattern->maxValue >= 603.0f);
}

TEST_CASE("macro CC defaults are legal CC numbers", "[parameters]")
{
    for (int i = 0; i < p::kNumMacros; ++i) {
        INFO("macro " << (i + 1));
        REQUIRE(p::kMacroDefaultCc[i] >= 0);
        REQUIRE(p::kMacroDefaultCc[i] <= 127);
    }
    // EVERY MACRO MUST BE REACHABLE FROM A KEYBOARD. 5 and 6 used to default to 0 -- unassigned
    // -- because the hardware has no fifth or sixth real-time controller to copy. A macro no
    // controller can reach is not a macro, and a player with six knobs expects six to work, so
    // they now continue the same general-purpose block as 21-24.
    for (int i = 0; i < p::kNumMacros; ++i) {
        INFO("macro " << (i + 1) << " must be assigned to a controller");
        REQUIRE(p::kMacroDefaultCc[i] != 0);
    }

    // And no two macros may share one, or moving one knob would move two.
    for (int i = 0; i < p::kNumMacros; ++i)
        for (int j = i + 1; j < p::kNumMacros; ++j) {
            INFO("macros " << (i + 1) << " and " << (j + 1) << " share a CC");
            REQUIRE(p::kMacroDefaultCc[i] != p::kMacroDefaultCc[j]);
        }
}

TEST_CASE("every macro appears as a modulation source", "[parameters]")
{
    // A macro has no destination of its own: it is routed in the matrix. If the source list did
    // not name them all, some of the knobs would be unroutable and therefore dead.
    //
    // The names are the hardware's: the XL-7 manual says its sixteen real-time knobs are "shown
    // in the PatchCord menu as MIDI A through MIDI P", and a preset carries sixteen controller
    // labels and sixteen initial amounts to match. So macro *n* is MIDI A + n, and there is room
    // for ten more macros than the plugin currently has.
    REQUIRE(p::kNumMacros <= proteus::kNumRealtimeControllers);
    for (int i = 0; i < p::kNumMacros; ++i) {
        const auto source = proteus::realtimeControllerSource(i);
        INFO("macro " << (i + 1) << " -> " << proteus::modSourceName(source));
        REQUIRE(source != proteus::ModSource::Off);
        const auto index = static_cast<std::size_t>(source);
        REQUIRE(index < p::kNumModSources);
        REQUIRE(std::string(p::kModSources[index]) == proteus::modSourceName(source));
    }
}

TEST_CASE("structural parameters are latched, continuous ones are not", "[parameters]")
{
    // Anything that re-initialises filter or playback state is sampled at note-on, because
    // changing it under a sounding voice is a discontinuity.
    for (const auto* control : { "type" }) {
        const auto* spec = layerSpec("filter", control);
        REQUIRE(spec != nullptr);
        REQUIRE(spec->latch == p::Latch::NoteOn);
    }
    REQUIRE(layerSpec("sample", "index")->latch == p::Latch::NoteOn);
    REQUIRE(layerSpec("lfo1", "shape")->latch == p::Latch::NoteOn);

    // And anything a player sweeps during a song is not.
    REQUIRE(layerSpec("layer", "level")->latch == p::Latch::Smooth);
    REQUIRE(layerSpec("layer", "pan")->latch == p::Latch::Smooth);
    REQUIRE(p::findSpec(p::kCordSpecs, p::kNumCordSpecs, "cord", "amount")->latch
            == p::Latch::Smooth);
    REQUIRE(p::findSpec(p::kMacroSpecs, p::kNumMacroSpecs, "knob", "value")->latch
            == p::Latch::Smooth);

    // Mute and solo are ramped, not switched: a hard mute clicks, and a click on stage is a
    // mistake the audience hears.
    REQUIRE(p::findSpec(p::kPartSpecs, p::kNumPartSpecs, "mix", "mute")->latch == p::Latch::Smooth);
    REQUIRE(p::findSpec(p::kPartSpecs, p::kNumPartSpecs, "setup", "solo")->latch
            == p::Latch::Smooth);
}

TEST_CASE("sequencer parameters are master state, never per step", "[parameters][arp]")
{
    // ArpPattern.h: "Gate, Mode, Resolution, Octave, Sync and Pre-Delay are master arpeggiator
    // parameters and are deliberately absent from this record." Presenting any of them per step
    // would misrepresent the format, so they exist exactly once, in the Seq scope.
    for (const auto* pair : { "arp/mode", "arp/resolution", "arp/octave_range", "feel/gate",
                              "feel/swing", "feel/hold" }) {
        const std::string s{ pair };
        const auto slash = s.find('/');
        const auto section = s.substr(0, slash);
        const auto control = s.substr(slash + 1);

        INFO("expected in Seq scope: " << s);
        REQUIRE(p::findSpec(p::kSeqSpecs, p::kNumSeqSpecs, section, control) != nullptr);

        // ...and nowhere in the per-layer or per-cord tables, which are the only tables a
        // per-step editor could reach.
        REQUIRE(p::findSpec(p::kLayerSpecs, p::kNumLayerSpecs, section, control) == nullptr);
        REQUIRE(p::findSpec(p::kCordSpecs, p::kNumCordSpecs, section, control) == nullptr);
    }
}

TEST_CASE("state version is set", "[parameters]")
{
    REQUIRE(p::kStateVersion >= 1);
}
