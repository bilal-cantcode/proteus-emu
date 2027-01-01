// The synth page. Everything visible at once.
//
// The owner was explicit: no switching categories to do sound design. Oscillator, filter, all
// three AHDSR envelopes, both LFOs and the patch-cord matrix are on screen together. Density is
// wanted. The four layer tabs choose which layer the panels edit; they are not a parameter,
// because automating "which tab is open" would change nothing audible.
#pragma once

#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

#include "Panels.h"
#include "StepGrid.h"
#include "Widgets.h"

namespace proteus::ui {

class ProteusEmuProcessor;

/// The condensed step editor that sits above the performance strip: 16 steps, a 2x2 field switch,
/// bipolar bars, and the selected step's four values. The owner chose this over a plain on/off
/// row, and it is the same `StepGrid` the arp page uses, so the two never disagree.
class ArpStrip : public juce::Component {
public:
    explicit ArpStrip(ProteusEmuProcessor&);

    void resized() override;
    void paint(juce::Graphics&) override;
    void setUiScale(float);

    void refresh();
    void setPlayheadStep(int step);

    /// Kept in step with the arp page's own grid, so a selection made in one shows in the other.
    void setSelectedStep(int step);
    std::function<void(int)> onSelectionChanged;

    [[nodiscard]] StepGrid& grid() noexcept { return stepGrid; }

private:
    ProteusEmuProcessor& processor;
    SegmentedControl fieldSwitch{ stepFieldNames(), 2 };  // 2x2
    StepGrid stepGrid;
    StepValuePanel valuePanel;
    SegmentedControl pageSwitch{ { "1-16", "17-32" } };
    float uiScale{ 1.0f };
};

class SynthPage : public juce::Component {
public:
    explicit SynthPage(ProteusEmuProcessor&);

    void resized() override;
    void setUiScale(float);

    /// Called from the editor's timer with the values read out of `Telemetry`.
    void updateTelemetry();

    void refreshPattern();
    void setPlayheadStep(int step);
    void setSelectedStep(int step);
    std::function<void(int)> onStepSelectionChanged;

    [[nodiscard]] int getLayer() const noexcept { return layerTabs.getSelected() + 1; }
    void setLayer(int layer1Based);
    std::function<void(int)> onLayerChanged;

    /// Turns the sound-design block on or off, and says which part it belongs to when it is off.
    ///
    /// `kDeepEditParts` is 1 (ADR 0004): only part 1 has layer, filter, envelope, LFO and cord
    /// parameters, and raising that number would add thousands of ids to a frozen contract. So
    /// when the player selects part 7 these panels still edit part 1, and the only honest thing
    /// to do is stop pretending otherwise -- they go insensitive and a line across the top names
    /// the part they actually belong to. The mixer controls in the top bar DO follow the
    /// selection; this is the half that cannot.
    void setDeepEditEnabled(bool enabled, int selectedPart1Based);

private:
    void applyLayer(int layer);
    /// Lays the eight sound-design panels out inside `designHolder`, which is either exactly the
    /// viewport's size (nothing scrolls) or taller than it (it scrolls).
    void layoutDesignPanels(juce::Rectangle<int> area);

    ProteusEmuProcessor& processor;
    float uiScale{ 1.0f };

    SegmentedControl layerTabs{ { "L1", "L2", "L3", "L4" } };

    /// Shown across the top of the sound-design block while it is insensitive. See
    /// `setDeepEditEnabled`.
    juce::Label deepEditNotice;
    bool deepEditEnabled{ true };
    int  selectedPart{ 1 };
    /// What the panels can and cannot do for the layer on screen. Cheap enough for the editor's timer.
    void refreshNotices();

    /// The sound-design block. Everything is on one page and nothing is behind a category switch;
    /// when the window is too short to show it all at a usable size, this scrolls rather than
    /// shrinking the knobs until they cannot be grabbed. See theme::kSoundDesignMinHeight.
    juce::Viewport designView;
    juce::Component designHolder;

    OscPanel osc;
    FilterPanel filter;
    EnvelopePanel volEnv, filtEnv, auxEnv;
    LfoPanel lfo1, lfo2;
    ModMatrixPanel matrix;
    ArpStrip arpStrip;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SynthPage)
};

}  // namespace proteus::ui
