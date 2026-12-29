// The plugin wrapper.
//
// SCOPE, stated plainly because it is easy to mistake this for more than it is: this branch builds
// the parameter contract and the editor. The voice engine, the Z-plane filter and the arpeggiator's
// note output are being written separately. `processBlock` therefore produces silence. Everything
// the editor shows is either a real parameter value, real pattern data read from the player's own
// banks, or a real host transport position — nothing on screen is invented to look busy.
#pragma once

#include <array>
#include <atomic>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

#include "ArpLibrary.h"
#include "UiTelemetry.h"
#include "proteus/ArpPattern.h"
#include "proteus/ParameterIds.h"

namespace proteus::ui {

class ProteusEmuProcessor : public juce::AudioProcessor {
public:
    ProteusEmuProcessor();
    ~ProteusEmuProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout&) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Proteus Emu"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock&) override;
    void setStateInformation(const void*, int) override;

    // --- what the editor needs ----------------------------------------------------------------
    [[nodiscard]] juce::AudioProcessorValueTreeState& getState() noexcept { return apvts; }
    [[nodiscard]] Telemetry& getTelemetry() noexcept { return telemetry; }
    [[nodiscard]] ArpLibrary& getArpLibrary() noexcept { return arpLibrary; }

    /// The pattern the editor edits. Message thread only.
    [[nodiscard]] const ArpPattern& getEditPattern() const noexcept { return editPattern; }

    /// Replaces the edited pattern and publishes it to the audio thread. Message thread only.
    void setEditPattern(const ArpPattern&);

    /// Edits one field of one step and republishes. Message thread only.
    void setStep(int stepIndex, const ArpStep&);

    /// Called when the editor changes the pattern, so other open views refresh.
    std::function<void()> onPatternChanged;

    /// Where the player's banks live. Persisted in the plugin state, so a reloaded session finds
    /// the same patterns without being asked again.
    [[nodiscard]] juce::File getBanksRoot() const;
    void setBanksRoot(const juce::File&);

    /// Last load message, for the top bar. Empty when nothing has been loaded.
    [[nodiscard]] juce::String getLoadMessage() const;

    /// Editor-local view state that must survive the editor being closed and reopened: the
    /// selected page, layer, step and browser facets. Not parameters — automating "which tab is
    /// open" would change nothing audible, and a host would rightly show it as noise.
    [[nodiscard]] juce::ValueTree& getViewState() noexcept { return viewState; }

private:
    juce::AudioProcessorValueTreeState apvts;
    Telemetry telemetry;
    ArpLibrary arpLibrary;

    // The edited pattern, and the copy the audio thread reads.
    //
    // Two fixed slots and an index, so publishing is a store and the audio thread's read is a
    // load. `docs/11-live-performance.md`: preset and bank changes are published atomically, the
    // audio thread reads a pointer and keeps going, and nothing is freed under it. Nothing here
    // allocates, so there is nothing to reclaim later either.
    ArpPattern editPattern{};
    std::array<ArpPattern, 2> publishedSlots{};
    std::atomic<int> liveSlot{ 0 };

    juce::ValueTree viewState{ "view" };

    mutable juce::CriticalSection pathLock;  ///< guards the strings below; message thread only
    juce::File banksRoot;
    juce::String loadMessage;

    void publishPattern();
    static ArpPattern makeDefaultPattern();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProteusEmuProcessor)
};

}  // namespace proteus::ui
