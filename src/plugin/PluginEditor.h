// The editor shell: top bar, page switch, and the timer that reads UI telemetry.
//
// Resizable with a `ComponentBoundsConstrainer`, legible down to 800x480 and up to Retina.
// Bank loading is `FileChooser::launchAsync` and nothing else — a modal dialog freezes the host,
// and `docs/11-live-performance.md` forbids anything that blocks the UI thread waiting for IO.
#pragma once

#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

#include "gui/ArpPage.h"
#include "gui/ProteusLookAndFeel.h"
#include "gui/SynthPage.h"
#include "gui/Widgets.h"

namespace proteus::ui {

class ProteusEmuProcessor;

class ProteusEmuEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit ProteusEmuEditor(ProteusEmuProcessor&);
    ~ProteusEmuEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void showPage(int page);
    void chooseBank();
    void applyScale();

    /// Works out which step the host transport is currently on, from the ppq position the audio
    /// thread stored and the pattern's own durations. Done here, on the UI thread, because it is a
    /// branchy walk over 32 steps that has no business anywhere near `processBlock`.
    [[nodiscard]] int playheadStepFromTransport() const;

    ProteusEmuProcessor& proteus;
    ProteusLookAndFeel lookAndFeel;
    juce::ComponentBoundsConstrainer constrainer;
    juce::TooltipWindow tooltips{ this, 600 };

    // --- top bar -------------------------------------------------------------------------
    SegmentedControl pageTabs{ { "SYNTH", "ARP" } };
    juce::TextButton loadBankButton{ "LOAD BANK" };
    juce::ComboBox partSelector;
    juce::Label patternName, statusLine, voiceReadout;
    LevelMeter meter;
    std::unique_ptr<ParamKnob> masterVolume;
    std::unique_ptr<juce::FileChooser> fileChooser;

    SynthPage synthPage;
    ArpPage arpPage;

    juce::Rectangle<int> topBarArea;
    float uiScale{ 1.0f };
    int currentPage{ 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProteusEmuEditor)
};

}  // namespace proteus::ui
