// PluginProcessor.cpp — the JUCE shell around proteus_core's voice engine.
//
// This is the only file in this change that knows JUCE exists (ADR 0001). It owns
// three things and nothing else: the host contract, the MIDI-to-note translation,
// and the loader thread. All the DSP is in src/core.
//
// WHERE THE BANK COMES FROM. A shipped build must not have a path to anybody's
// E-MU data compiled into it, and this pass has no browser or state yet, so the
// bank is named by the environment:
//
//   PROTEUS_BANK    a .exb file, or a directory holding one (searched one level
//                   deep, so either a bank directory or a banks/exb root works)
//   PROTEUS_PRESET  preset index within that bank, default 0
//
// With neither set the plugin loads, validates, passes auval and renders silence.
// That is deliberate: a missing bank is not an error, it is an empty instrument.
// The browser and persisted state replace this in a later pass; the engine side of
// it — `publishPreset` off the audio thread, an atomic pointer read on it — is
// already the final design and does not change when the UI arrives.
//
// WHAT processBlock IS ALLOWED TO DO (docs/11). It reads one atomic pointer, splits
// the block at MIDI event positions and renders. It does not allocate, lock, open a
// file, join a thread or throw. The bank is loaded on a std::thread and published
// with a release store; the Bank object itself is owned here and outlives every
// voice that can reference it, because it is only destroyed in this destructor,
// after the host has stopped calling processBlock.
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>

#include "proteus/Bank.h"
#include "proteus/VoiceEngine.h"

namespace {

/// Resolves PROTEUS_BANK to an actual .exb. Loader thread only — this touches the
/// file system.
juce::File findBankFile() {
    const char* env = std::getenv("PROTEUS_BANK");
    if (env == nullptr || *env == '\0') return {};

    const juce::File given(juce::String::fromUTF8(env));
    if (given.existsAsFile()) return given;
    if (!given.isDirectory()) return {};

    // A bank directory, or a root holding bank directories.
    auto direct = given.findChildFiles(juce::File::findFiles, false, "*.exb");
    if (!direct.isEmpty()) return direct[0];
    auto nested = given.findChildFiles(juce::File::findFiles, true, "*.exb");
    return nested.isEmpty() ? juce::File{} : nested[0];
}

int presetIndexFromEnvironment() {
    const char* env = std::getenv("PROTEUS_PRESET");
    if (env == nullptr || *env == '\0') return 0;
    const int n = std::atoi(env);
    return n > 0 ? n : 0;
}

}  // namespace

class ProteusEmuProcessor : public juce::AudioProcessor {
public:
    ProteusEmuProcessor()
        : AudioProcessor(BusesProperties().withOutput("Out", juce::AudioChannelSet::stereo(),
                                                      true)) {
        startLoaderIfConfigured();
    }

    ~ProteusEmuProcessor() override {
        // Joined here, never on the audio thread. By the time the destructor runs the
        // host has stopped calling processBlock, so the Bank that voices point into
        // is safe to release.
        if (loader_.joinable()) loader_.join();
    }

    // -----------------------------------------------------------------------
    void prepareToPlay(double sampleRate, int samplesPerBlock) override {
        engine_.prepare(sampleRate);
        // The second channel a mono host does not give us. Sized here, on the
        // message thread, and never resized on the audio thread: if a host ever
        // hands us a longer block than it promised, processBlock slices instead of
        // reallocating.
        scratchRight_.setSize(1, juce::jmax(samplesPerBlock, 512), false, false, true);
        // docs/11: sample-rate and buffer-size changes mid-session must not leave a
        // voice behind at the old rate.
        engine_.allNotesOff();
    }

    void releaseResources() override { engine_.allNotesOff(); }

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override {
        const auto& out = layouts.getMainOutputChannelSet();
        return out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono();
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
        // Belt and braces over the engine's own ScopedFlushDenormals: JUCE restores
        // the host's FP mode on scope exit too, and one denormal storm mid-set is
        // indistinguishable from a crash (docs/11).
        const juce::ScopedNoDenormals noDenormals;

        const int numSamples = buffer.getNumSamples();
        const int numChannels = buffer.getNumChannels();
        if (numSamples <= 0 || numChannels <= 0) return;

        float* const left = buffer.getWritePointer(0);
        float* const right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;

        // Split the block at every MIDI event so notes land on the sample they were
        // sent on, not on the block boundary. docs/03: "events sample-accurate
        // within the block".
        int cursor = 0;
        for (const juce::MidiMessageMetadata metadata : midi) {
            const int at = juce::jlimit(0, numSamples, metadata.samplePosition);
            if (at > cursor) {
                renderSpan(left + cursor, right != nullptr ? right + cursor : nullptr,
                           at - cursor);
                cursor = at;
            }
            handle(metadata.getMessage());
        }
        if (cursor < numSamples)
            renderSpan(left + cursor, right != nullptr ? right + cursor : nullptr,
                       numSamples - cursor);

        for (int ch = 2; ch < numChannels; ++ch) buffer.clear(ch, 0, numSamples);

        // The engine plays the internal voices; MIDI out belongs to the sequencer
        // pass. Clearing it keeps the host from echoing our input back out.
        midi.clear();
    }

    // -----------------------------------------------------------------------
    juce::AudioProcessorEditor* createEditor() override {
        return new juce::GenericAudioProcessorEditor(*this);
    }
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Proteus Emu"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return false; }
    /// The default amp release is 120 ms; a quarter second covers it with room.
    double getTailLengthSeconds() const override { return 0.25; }

    // Programs stay at one until the preset browser and the frozen parameter set
    // exist (docs/01). A bank's presets are not exposed as host programs yet
    // precisely because the count would then change under a host that has cached it.
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Proteus Emu"; }
    void changeProgramName(int, const juce::String&) override {}

    // No parameters are frozen yet, so there is nothing to persist. The version tag
    // goes in now so the first real schema can be migrated from it rather than
    // guessed at (docs/11: "State save and restore must never fail").
    void getStateInformation(juce::MemoryBlock& destination) override {
        juce::ValueTree state("ProteusEmuState");
        state.setProperty("version", 1, nullptr);
        juce::MemoryOutputStream stream(destination, false);
        state.writeToStream(stream);
    }

    void setStateInformation(const void* data, int sizeInBytes) override {
        if (data == nullptr || sizeInBytes <= 0) return;
        const juce::ValueTree state =
            juce::ValueTree::readFromData(data, static_cast<std::size_t>(sizeInBytes));
        // An unknown or unreadable field must never abort a load.
        juce::ignoreUnused(state);
    }

private:
    void handle(const juce::MidiMessage& message) noexcept {
        if (message.isNoteOn()) {
            engine_.noteOn(static_cast<std::uint8_t>(message.getNoteNumber()),
                           static_cast<std::uint8_t>(message.getVelocity()));
        } else if (message.isNoteOff()) {
            engine_.noteOff(static_cast<std::uint8_t>(message.getNoteNumber()));
        } else if (message.isAllNotesOff() || message.isAllSoundOff()
                   || message.isResetAllControllers()) {
            // docs/11: "MIDI panic: all-notes-off clears every voice ...
            // immediately. A stuck note is a bug of the same severity as a crash."
            engine_.allNotesOff();
        }
    }

    /// Renders `count` samples. `right` is null on a mono host, in which case the
    /// stereo render goes into the pre-sized scratch channel and is folded down —
    /// sliced to the scratch size so nothing is ever reallocated here.
    void renderSpan(float* left, float* right, int count) noexcept {
        if (right != nullptr) {
            engine_.render(left, right, count);
            return;
        }
        float* scratch = scratchRight_.getWritePointer(0);
        const int capacity = juce::jmax(1, scratchRight_.getNumSamples());
        for (int offset = 0; offset < count;) {
            const int len = juce::jmin(capacity, count - offset);
            engine_.render(left + offset, scratch, len);
            for (int n = 0; n < len; ++n)
                left[offset + n] = 0.5f * (left[offset + n] + scratch[n]);
            offset += len;
        }
    }

    void startLoaderIfConfigured() {
        if (std::getenv("PROTEUS_BANK") == nullptr) return;
        loader_ = std::thread([this] {
            const juce::File exb = findBankFile();
            if (exb == juce::File{}) return;
            auto bank = std::make_unique<proteus::Bank>();
            std::string error;
            if (!bank->load(exb.getFullPathName().toStdString(), error)) {
                // A bank that fails validation is rejected; whatever was live stays
                // live. Nothing is half-built (docs/11).
                juce::Logger::writeToLog("Proteus Emu: " + juce::String(error));
                return;
            }
            const int wanted = presetIndexFromEnvironment();
            const int index = wanted < static_cast<int>(bank->presets().size()) ? wanted : 0;
            bank_ = std::move(bank);
            // Release store: the audio thread sees a fully-built bank or no bank.
            engine_.publishPreset(bank_.get(), static_cast<std::uint16_t>(index));
        });
    }

    proteus::VoiceEngine engine_;
    std::unique_ptr<proteus::Bank> bank_;
    std::thread loader_;
    juce::AudioBuffer<float> scratchRight_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProteusEmuProcessor)
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ProteusEmuProcessor(); }
