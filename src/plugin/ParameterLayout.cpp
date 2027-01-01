#include "ParameterLayout.h"

#include <map>
#include <memory>
#include <vector>

#include "FilterTypeNames.h"
#include "proteus/ArpPattern.h"

namespace proteus::ui {
namespace {

namespace p = params;

bool sectionIs(const p::Spec& s, const char* section, const char* control)
{
    return juce::String(s.section) == section && juce::String(s.control) == control;
}

juce::StringArray midiChannelChoices()
{
    juce::StringArray out;
    out.add("Off");
    for (int i = 1; i <= 16; ++i) out.add(juce::String(i));
    return out;
}

juce::StringArray fromTable(const char* const* items, std::size_t n)
{
    juce::StringArray out;
    // Some of the names carry a plus-minus sign, and a bare `const char*` is read as ASCII.
    for (std::size_t i = 0; i < n; ++i) out.add(juce::String::fromUTF8(items[i]));
    return out;
}

/// The arp resolution and the per-step DUR field share the hardware's 19-entry note-value table.
/// It is read from `ArpPattern.h`, which owns it, rather than copied: indices 1..19 there, offset
/// by one here because a choice parameter is zero-based.
juce::StringArray arpResolutionChoices()
{
    juce::StringArray out;
    for (std::size_t i = kArpDurMin; i <= kArpDurMax; ++i) out.add(kArpDurationNames[i]);
    return out;
}

/// Formats a value for a host's generic UI and for our own readouts. One formatter, so a number
/// never reads differently in two places.
/// An envelope rate is stored 0..1 and shown as the front panel's 0..127 (ADR 0003 part 2).
bool isEnvRate(const p::Spec& spec)
{
    return spec.type == p::Type::Float && spec.unit == p::Unit::Raw && spec.maxValue == 1.0f;
}

juce::String formatValue(const p::Spec& spec, float value)
{
    if (isEnvRate(spec)) return juce::String(p::envRateDisplay(value));
    switch (spec.unit) {
        case p::Unit::Decibels:
            return value <= spec.minValue + 0.01f
                       ? juce::String("-inf dB")
                       : juce::String(value, 1) + " dB";
        case p::Unit::Pan: {
            const int v = juce::roundToInt(value);
            if (v == 0) return "C";
            return (v < 0 ? "L" : "R") + juce::String(std::abs(v));
        }
        case p::Unit::Percent:      return juce::String(value, value < 10.0f ? 1 : 0) + " %";
        case p::Unit::Semitones:    return juce::String(juce::roundToInt(value)) + " st";
        case p::Unit::Cents:        return juce::String(juce::roundToInt(value)) + " ct";
        case p::Unit::Milliseconds: return juce::String(value, value < 10.0f ? 2 : 0) + " ms";
        case p::Unit::Seconds:      return juce::String(value, 2) + " s";
        case p::Unit::Hertz:        return juce::String(value, 2) + " Hz";
        case p::Unit::Bpm:          return juce::String(value, 1) + " BPM";
        case p::Unit::Raw:
        case p::Unit::Index:
        case p::Unit::None:         break;
    }
    return juce::String(juce::roundToInt(value));
}

std::unique_ptr<juce::RangedAudioParameter> makeParameter(const p::Spec& spec, const juce::String& id,
                                                          float defaultOverride, bool hasOverride)
{
    const juce::ParameterID pid{ id, 1 };
    const float def = hasOverride ? defaultOverride : spec.defaultValue;

    // The label a generic host UI shows. For note-on-latched values the label is the only place a
    // warning can live, because a generic UI renders nothing but name, value and a slider.
    const juce::String name{ spec.name };

    switch (spec.type) {
        case p::Type::Bool:
            return std::make_unique<juce::AudioParameterBool>(
                pid, name, def >= 0.5f,
                juce::AudioParameterBoolAttributes().withLabel(spec.group));

        case p::Type::Choice: {
            const auto choices = choicesFor(spec);
            const int defIndex = juce::jlimit(0, choices.size() - 1, juce::roundToInt(def));
            return std::make_unique<juce::AudioParameterChoice>(
                pid, name, choices, defIndex,
                juce::AudioParameterChoiceAttributes().withLabel(spec.group));
        }

        case p::Type::Int:
            return std::make_unique<juce::AudioParameterInt>(
                pid, name, juce::roundToInt(spec.minValue), juce::roundToInt(spec.maxValue),
                juce::roundToInt(def),
                juce::AudioParameterIntAttributes()
                    .withLabel(spec.group)
                    .withStringFromValueFunction([spec](int v, int) {
                        return formatValue(spec, static_cast<float>(v));
                    }));

        case p::Type::Float: {
            juce::NormalisableRange<float> range{ spec.minValue, spec.maxValue };
            if (p::hasSkew(spec)) range.setSkewForCentre(spec.skewCentre);
            return std::make_unique<juce::AudioParameterFloat>(
                pid, name, range, def,
                juce::AudioParameterFloatAttributes()
                    .withLabel(spec.group)
                    .withStringFromValueFunction([spec](float v, int) {
                        return formatValue(spec, v);
                    })
                    .withValueFromStringFunction([spec](const juce::String& text) {
                        const float v = text.getFloatValue();
                        return isEnvRate(spec) ? v / 127.0f : v;
                    }));
        }
    }

    jassertfalse;
    return nullptr;
}

/// Collects the specs of one scope into `AudioProcessorParameterGroup`s, one per `Spec::group`,
/// preserving table order so a host's page order matches the document's table order.
void addGrouped(juce::AudioProcessorParameterGroup& parent, const p::Spec* specs, std::size_t count,
                int part, int layer, int index, const juce::String& groupIdPrefix,
                const std::map<juce::String, float>* defaultOverrides = nullptr)
{
    juce::String currentGroup;
    juce::AudioProcessorParameterGroup* group = nullptr;

    for (std::size_t i = 0; i < count; ++i) {
        const auto& spec = specs[i];

        if (group == nullptr || currentGroup != spec.group) {
            currentGroup = spec.group;
            auto id = groupIdPrefix + "_" + currentGroup.toLowerCase().replaceCharacter(' ', '_');
            auto owned = std::make_unique<juce::AudioProcessorParameterGroup>(
                id, groupIdPrefix.isEmpty() ? currentGroup : groupIdPrefix + " " + currentGroup, "|");
            group = owned.get();
            parent.addChild(std::move(owned));
        }

        const auto id = p::makeId(spec, part, layer, index);
        float over = 0.0f;
        bool hasOver = false;
        if (defaultOverrides != nullptr) {
            const auto it = defaultOverrides->find(juce::String(id));
            if (it != defaultOverrides->end()) { over = it->second; hasOver = true; }
        }
        group->addChild(makeParameter(spec, id, over, hasOver));
    }
}

}  // namespace

juce::StringArray choicesFor(const p::Spec& spec)
{
    if (sectionIs(spec, "filter", "type")) return filterTypeChoices();
    if (sectionIs(spec, "engine", "midi_mode")) return fromTable(p::kMidiModes, p::kNumMidiModes);
    if (sectionIs(spec, "engine", "mode")) return fromTable(p::kEngineModes, p::kNumEngineModes);
    if (sectionIs(spec, "engine", "velocity_curve"))
        return fromTable(p::kVelocityCurves, p::kNumVelocityCurves);
    if (sectionIs(spec, "arp", "mode")) return fromTable(p::kArpModes, p::kNumArpModes);
    if (sectionIs(spec, "arp", "resolution")) return arpResolutionChoices();
    if (sectionIs(spec, "sync", "source")) return fromTable(p::kSyncSources, p::kNumSyncSources);
    if (sectionIs(spec, "sync", "route")) return fromTable(p::kArpRoutes, p::kNumArpRoutes);
    if (sectionIs(spec, "sync", "midi_channel")) return midiChannelChoices();
    if (sectionIs(spec, "setup", "channel")) return midiChannelChoices();
    if (sectionIs(spec, "mix", "output")) return fromTable(p::kOutputBuses, p::kNumOutputBuses);
    if (sectionIs(spec, "cord", "source")) return fromTable(p::kModSources, p::kNumModSources);
    if (sectionIs(spec, "cord", "dest")) return fromTable(p::kModDests, p::kNumModDests);
    if (juce::String(spec.control) == "shape") return fromTable(p::kLfoShapes, p::kNumLfoShapes);

    // A choice spec with no list is a contract bug, not something to paper over at runtime.
    jassertfalse;
    return { "?" };
}

bool isNoteOnLatchedId(const juce::String& parameterId)
{
    static const auto latched = [] {
        std::vector<juce::String> ids;

        const auto collect = [&ids](const p::Spec* specs, std::size_t n, int part, int layer,
                                   int index) {
            for (std::size_t i = 0; i < n; ++i)
                if (p::isNoteOnLatched(specs[i]))
                    ids.emplace_back(p::makeId(specs[i], part, layer, index));
        };

        collect(p::kGlobalSpecs, p::kNumGlobalSpecs, 0, 0, 0);
        collect(p::kFxSpecs, p::kNumFxSpecs, 0, 0, 0);
        collect(p::kSeqSpecs, p::kNumSeqSpecs, 0, 0, 0);
        for (int part = 1; part <= p::kNumParts; ++part)
            collect(p::kPartSpecs, p::kNumPartSpecs, part, 0, 0);
        for (int part = 1; part <= p::kDeepEditParts; ++part)
            for (int layer = 1; layer <= p::kNumLayers; ++layer) {
                collect(p::kLayerSpecs, p::kNumLayerSpecs, part, layer, 0);
                for (int cord = 1; cord <= p::kNumCords; ++cord)
                    collect(p::kCordSpecs, p::kNumCordSpecs, part, layer, cord);
            }
        for (int m = 1; m <= p::kNumMacros; ++m)
            collect(p::kMacroSpecs, p::kNumMacroSpecs, 0, 0, m);
        collect(p::kPerformanceSpecs, p::kNumPerformanceSpecs, 0, 0, 0);

        return ids;
    }();

    for (const auto& id : latched)
        if (id == parameterId) return true;
    return false;
}

juce::AudioProcessorValueTreeState::ParameterLayout buildParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    // --- Global ---------------------------------------------------------------------------
    {
        auto g = std::make_unique<juce::AudioProcessorParameterGroup>("global", "Global", "|");
        addGrouped(*g, p::kGlobalSpecs, p::kNumGlobalSpecs, 0, 0, 0, "global");
        layout.add(std::move(g));
    }

    // --- Sequencer ------------------------------------------------------------------------
    // Placed before the parts because the arpeggiator is the feature this instrument is for, and
    // a host's parameter list is read top-down.
    {
        auto g = std::make_unique<juce::AudioProcessorParameterGroup>("seq", "Sequencer", "|");
        addGrouped(*g, p::kSeqSpecs, p::kNumSeqSpecs, 0, 0, 0, "seq");
        layout.add(std::move(g));
    }

    // --- FX -------------------------------------------------------------------------------
    {
        auto g = std::make_unique<juce::AudioProcessorParameterGroup>("fx", "FX", "|");
        addGrouped(*g, p::kFxSpecs, p::kNumFxSpecs, 0, 0, 0, "fx");
        layout.add(std::move(g));
    }

    // --- Macros -----------------------------------------------------------------------------
    {
        auto g = std::make_unique<juce::AudioProcessorParameterGroup>("rt", "Performance", "|");
        for (int m = 1; m <= p::kNumMacros; ++m) {
            auto knob = std::make_unique<juce::AudioProcessorParameterGroup>(
                "rt_knob" + juce::String(m), "Macro " + juce::String(m), "|");
            for (std::size_t i = 0; i < p::kNumMacroSpecs; ++i) {
                const auto& spec = p::kMacroSpecs[i];
                const auto id = p::makeId(spec, 0, 0, m);
                const bool isCc = juce::String(spec.control) == "cc";
                knob->addChild(makeParameter(spec, id,
                                             static_cast<float>(p::kMacroDefaultCc[m - 1]), isCc));
            }
            g->addChild(std::move(knob));
        }
        layout.add(std::move(g));
    }

    // --- Parts ------------------------------------------------------------------------------
    for (int part = 1; part <= p::kNumParts; ++part) {
        auto g = std::make_unique<juce::AudioProcessorParameterGroup>(
            "part" + juce::String(part), "Part " + juce::String(part), "|");

        // Each part defaults to its own MIDI channel, which is what 16-part multitimbral means to
        // a player: part 3 answers channel 3 without being told.
        const auto* channelSpec = p::findSpec(p::kPartSpecs, p::kNumPartSpecs, "setup", "channel");
        jassert(channelSpec != nullptr);
        const std::map<juce::String, float> overrides{
            { juce::String(p::makeId(*channelSpec, part)), static_cast<float>(part) },
        };
        addGrouped(*g, p::kPartSpecs, p::kNumPartSpecs, part, 0, 0,
                   "part" + juce::String(part), &overrides);

        // Only the deep-edit parts carry layers. See kDeepEditParts.
        if (part <= p::kDeepEditParts) {
            for (int layer = 1; layer <= p::kNumLayers; ++layer) {
                auto lg = std::make_unique<juce::AudioProcessorParameterGroup>(
                    "part" + juce::String(part) + "_l" + juce::String(layer),
                    "Part " + juce::String(part) + " Layer " + juce::String(layer), "|");

                // Layer 1 on, 2-4 off: one layer sounding is what a player expects from a fresh
                // instance, and four layers at full level is four times the CPU for no reason.
                const auto* enableSpec =
                    p::findSpec(p::kLayerSpecs, p::kNumLayerSpecs, "layer", "enable");
                jassert(enableSpec != nullptr);
                const std::map<juce::String, float> layerOverrides{
                    { juce::String(p::makeId(*enableSpec, part, layer)), layer == 1 ? 1.0f : 0.0f },
                };
                addGrouped(*lg, p::kLayerSpecs, p::kNumLayerSpecs, part, layer, 0,
                           "p" + juce::String(part) + "l" + juce::String(layer), &layerOverrides);

                auto cords = std::make_unique<juce::AudioProcessorParameterGroup>(
                    "part" + juce::String(part) + "_l" + juce::String(layer) + "_cords",
                    "Part " + juce::String(part) + " Layer " + juce::String(layer) + " Cords", "|");
                for (int cord = 1; cord <= p::kNumCords; ++cord) {
                    auto cg = std::make_unique<juce::AudioProcessorParameterGroup>(
                        "p" + juce::String(part) + "l" + juce::String(layer) + "cord"
                            + juce::String(cord),
                        "Cord " + juce::String(cord), "|");
                    for (std::size_t i = 0; i < p::kNumCordSpecs; ++i) {
                        const auto& spec = p::kCordSpecs[i];
                        cg->addChild(makeParameter(spec, p::makeId(spec, part, layer, cord),
                                                   0.0f, false));
                    }
                    cords->addChild(std::move(cg));
                }
                lg->addChild(std::move(cords));
                g->addChild(std::move(lg));
            }
        }

        layout.add(std::move(g));
    }

    // --- Performance strip envelopes --------------------------------------------------------
    // LAST, so that no parameter that existed before them changes its place in a host's list.
    {
        auto g = std::make_unique<juce::AudioProcessorParameterGroup>("perf", "Performance Envelopes", "|");
        addGrouped(*g, p::kPerformanceSpecs, p::kNumPerformanceSpecs, 0, 0, 0, "perf");
        layout.add(std::move(g));
    }

    return layout;
}

}  // namespace proteus::ui
