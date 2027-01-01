// The arpeggiator page: the full 32-step editor plus the pattern browser.
//
// Two things on this page are easy to get wrong and would misrepresent the format:
//
//   1. The settings row is MASTER state. Mode, Pattern, Octave Range, Resolution, Note Length
//      (gate), Swing and Hold apply to the whole pattern, not to a step. `ArpPattern.h` says so in
//      as many words. The row is labelled as master, and none of these ever appears per step.
//   2. The browser's facets are Length, Feel, Motion, Velocity and Source ROM, all measured from
//      the step data. There is no Drums / Bass / Poly / Mono menu: that was tested against the
//      corpus and the format does not contain the information. A pattern is a list of key offsets,
//      so what it sounds like depends on the preset and on which keys are held.
#pragma once

#include <memory>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "../ArpLibrary.h"
#include "Panels.h"
#include "StepGrid.h"
#include "Widgets.h"

namespace proteus::ui {

class ProteusEmuProcessor;

/// The faceted pattern browser.
class PatternBrowser : public juce::Component, private juce::ListBoxModel {
public:
    explicit PatternBrowser(ProteusEmuProcessor&);
    ~PatternBrowser() override;

    void resized() override;
    void paint(juce::Graphics&) override;
    void setUiScale(float);

    /// Re-reads the library index and reapplies the facets.
    void refreshIndex();

    /// Fired when the player picks a pattern, with the chosen entry loaded already.
    std::function<void()> onPatternChosen;

private:
    void rebuildFacets();
    void applyFilters();
    void loadSelected();

    int getNumRows() override;
    void paintListBoxItem(int row, juce::Graphics&, int width, int height, bool selected) override;
    void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override;
    void selectedRowsChanged(int lastRow) override;

    ProteusEmuProcessor& processor;
    std::shared_ptr<const PatternIndex> index;
    std::vector<int> filtered;  ///< indices into `index->entries`
    float uiScale{ 1.0f };

    juce::ComboBox lengthFacet, feelFacet, motionFacet, velocityFacet, romFacet;
    juce::Label lengthLabel, feelLabel, motionLabel, velocityLabel, romLabel;
    juce::TextEditor search;
    juce::ListBox list;
    juce::Label summary;
    /// Puts the selected preset's own phrase back after the player has picked another. The
    /// hardware reaches this through its Arp field, which is a parameter we may not add.
    juce::TextButton stockButton{ "PATCH'S OWN" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PatternBrowser)
};

class ArpPage : public juce::Component {
public:
    explicit ArpPage(ProteusEmuProcessor&);

    void resized() override;
    void paint(juce::Graphics&) override;
    void setUiScale(float);

    void refreshPattern();
    void refreshIndex();
    void setPlayheadStep(int step);
    void setSelectedStep(int step);
    std::function<void(int)> onStepSelectionChanged;

private:
    /// Lays the page out inside `holder`, which is either exactly the viewport's size (nothing
    /// scrolls) or taller than it (it scrolls). Same treatment as the synth page, for the same
    /// reason: 480 px of height cannot hold a 32-step editor, its value panel, the master settings
    /// and a pattern browser at a size anybody can use, and squashing them makes the step grid
    /// disappear entirely.
    void layoutContent(juce::Rectangle<int> area);

    ProteusEmuProcessor& processor;
    float uiScale{ 1.0f };

    juce::Viewport contentView;
    juce::Component contentHolder;

    // Master settings row.
    Panel settingsPanel{ "Arpeggiator - master settings" };
    std::unique_ptr<ParamChoice> mode, resolution, route, syncSource;
    std::unique_ptr<ParamKnob> pattern, octaveRange, gate, swing, tempo;
    std::unique_ptr<ParamToggle> hold;

    SegmentedControl fieldSwitch{ stepFieldNames(), 2 };
    SegmentedControl pageSwitch{ { "Steps 1-16", "Steps 17-32" } };
    StepGrid stepGrid;
    StepValuePanel valuePanel;
    PatternBrowser browser;

    juce::Rectangle<int> fieldHintArea;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ArpPage)
};

}  // namespace proteus::ui
