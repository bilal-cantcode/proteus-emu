// The host side of the rig: everything that is about *driving* the plugin rather than about any
// one requirement. The requirements themselves are in Checks.cpp.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginProcessor.h"

namespace proteus::rig {

// ---------------------------------------------------------------------------------------------
// Reporting
//
// Every check ends in one of three words and a measurement. PENDING is never a pass: it means
// nothing was measured, and the reason is printed beside it so it cannot hide. That distinction
// is the whole design of scripts/qa/live-bar.sh and this rig keeps it.
// ---------------------------------------------------------------------------------------------
enum class Verdict { Pass, Fail, Pending };

struct Result {
    std::string id;        ///< stable identifier; scripts/qa/live-bar.sh greps for it
    Verdict     verdict{ Verdict::Pending };
    std::string detail;    ///< the measured number, or the reason there is not one
};

class Report {
public:
    void add(std::string id, Verdict v, std::string detail);
    void pass(std::string id, std::string detail)    { add(std::move(id), Verdict::Pass,    std::move(detail)); }
    void fail(std::string id, std::string detail)    { add(std::move(id), Verdict::Fail,    std::move(detail)); }
    void pending(std::string id, std::string detail) { add(std::move(id), Verdict::Pending, std::move(detail)); }

    /// A line of context that is not a verdict — a measured figure worth recording either way.
    void note(const std::string& text);

    [[nodiscard]] int  failures() const noexcept { return failures_; }
    [[nodiscard]] int  pendings() const noexcept { return pendings_; }
    [[nodiscard]] const std::vector<Result>& results() const noexcept { return results_; }

    void writeJson(const juce::File& file) const;

private:
    std::vector<Result> results_;
    int failures_{ 0 };
    int pendings_{ 0 };
};

// ---------------------------------------------------------------------------------------------
// A play head the rig owns, so transport start/stop is something a check can actually do. The
// processor reads getIsPlaying, getPpqPosition and getBpm; those are what this supplies.
// ---------------------------------------------------------------------------------------------
class RigPlayHead final : public juce::AudioPlayHead {
public:
    juce::Optional<PositionInfo> getPosition() const override;
    bool canControlTransport() override { return true; }
    void transportPlay(bool shouldStartPlaying) override { playing = shouldStartPlaying; }

    /// Advances the position by one block. Called by Rig::renderBlocks.
    void advance(int numSamples, double sampleRate) noexcept;

    bool   playing{ false };
    double bpm{ 120.0 };
    double ppq{ 0.0 };
    std::int64_t samplePosition{ 0 };
};

// ---------------------------------------------------------------------------------------------
// What one run of blocks produced. Everything here is a measurement, not an impression.
// ---------------------------------------------------------------------------------------------
struct RenderStats {
    int    blocks{ 0 };
    int    samples{ 0 };
    float  peak{ 0.0f };            ///< largest absolute sample seen
    int    nonFinite{ 0 };          ///< NaN or Inf samples
    int    subnormal{ 0 };          ///< subnormal samples: a denormal that was not flushed
    double worstBlockSeconds{ 0.0 };
    double totalSeconds{ 0.0 };
    int    silentBlocks{ 0 };       ///< blocks whose peak was exactly zero
    int    lastNonZeroSample{ -1 }; ///< index, within this run, of the last non-zero sample
    /// Sum of v*v over every sample of every channel, and how many were summed. A PEAK CANNOT
    /// TELL A NOTE FROM A CLICK: a 1 ms transient and a 100 ms note can reach the same peak and
    /// only one of them is music. RMS is the shortest honest measure of how much of the time
    /// anything was sounding, and `rms() / peak` reads as a crude duty cycle.
    double sumSquares{ 0.0 };
    long long sumCount{ 0 };
    /// The same sum kept per channel for the first two channels. A PAN CONTROL IS INVISIBLE TO
    /// TOTAL RMS: moving a voice from centre to hard left takes the same energy out of one
    /// channel as it puts into the other, so `rms()` does not move and a working pan knob
    /// measures as a dead one. This is what makes a stereo change measurable.
    double sumSquaresCh[2]{ 0.0, 0.0 };
    long long sumCountCh[2]{ 0, 0 };

    void merge(const RenderStats& other) noexcept;
    /// Render time as a fraction of real time: 1.0 means the block took exactly as long to
    /// compute as it takes to play, which is a dropout at the next interruption.
    [[nodiscard]] double worstLoad(double sampleRate, int blockSize) const noexcept;
    [[nodiscard]] double meanLoad(double sampleRate) const noexcept;
    /// Root mean square over every sample rendered. 0 when nothing was rendered.
    [[nodiscard]] double rms() const noexcept;
    /// Left-minus-right as a fraction of the total: 0 is centred, +1 hard left, -1 hard right.
    /// 0 when nothing was rendered or the run was silent.
    [[nodiscard]] double balance() const noexcept;
};

// ---------------------------------------------------------------------------------------------
// Synthetic corpus. CLAUDE.md rule 1 forbids anything derived from banks/ reaching this
// repository, so every bank the rig plays is generated here from the format description.
// ---------------------------------------------------------------------------------------------
class SyntheticCorpus {
public:
    /// Writes `count` distinct playable banks, each in its own directory, under `root`.
    /// Each bank has real sample data so the engine actually makes sound.
    explicit SyntheticCorpus(const juce::File& root, int count = 4);
    ~SyntheticCorpus();

    [[nodiscard]] const std::vector<juce::File>& bankDirs() const noexcept { return dirs_; }
    /// The loader's own message for the last bank brought up, recorded so a silent check can be
    /// told apart from a bank that never resolved its samples.
    [[nodiscard]] juce::File dir(int i) const { return dirs_[static_cast<std::size_t>(i % static_cast<int>(dirs_.size()))]; }

private:
    juce::File root_;
    std::vector<juce::File> dirs_;
};

// ---------------------------------------------------------------------------------------------
// The rig.
// ---------------------------------------------------------------------------------------------
class Rig {
public:
    /// `bankDir` is loaded through the PROTEUS_BANK startup hook, which is the path the plugin
    /// already offers a harness (src/plugin/PluginProcessor.cpp). Pass an empty File for an
    /// instance with no bank, which is what the state checks want.
    explicit Rig(const juce::File& bankDir);
    ~Rig();

    [[nodiscard]] proteus::ui::ProteusEmuProcessor& processor() noexcept { return *proc_; }

    /// Waits until the loader thread has published a bank, pumping the message loop meanwhile.
    /// Returns false on timeout, with the loader's own message in `message`.
    bool waitForBank(int timeoutMs, juce::String& message);

    void prepare(double sampleRate, int blockSize);
    void release();

    /// Renders `blocks` blocks, delivering whatever is in the MIDI queue at its queued offset.
    RenderStats renderBlocks(int blocks);
    /// When set, every rendered sample is appended here, left then right of each block. Two runs can
    /// then be subtracted, which sees a change of pitch or phase that a level measurement cannot.
    std::vector<float>* capture{ nullptr };

    /// Queues MIDI for the next block. `offset` is the sample within that block.
    void noteOn(int note, int velocity, int offset = 0);
    void noteOff(int note, int offset = 0);
    void cc(int controller, int value, int offset = 0);

    /// The same, on a named MIDI channel 1..16. A 16-part multitimbral instrument cannot be
    /// tested at all through a rig that only ever sends on channel 1 -- every check here did,
    /// which is why nothing noticed that fifteen of the sixteen parts were unreachable from the
    /// UI and that the per-part input channel was read by nothing.
    void noteOnCh(int channel, int note, int velocity, int offset = 0);
    void noteOffCh(int channel, int note, int offset = 0);
    void ccCh(int channel, int controller, int value, int offset = 0);

    /// Holds a chord of `count` notes starting at `lowest`.
    void chordOn(int lowest, int count, int velocity = 100);
    void chordOff(int lowest, int count);
    void chordOnCh(int channel, int lowest, int count, int velocity = 100);
    void chordOffCh(int channel, int lowest, int count);

    /// Sets a parameter by its frozen id. Returns false if there is no such parameter.
    bool setParam(const juce::String& id, float value01);
    /// The same, in the parameter's OWN units -- dB, semitones, a choice index -- rather than
    /// normalised. Several of the per-part controls are skewed or signed (level is -60..+6 dB
    /// with a skew centre, pan is -64..+63), so computing the 0..1 position by hand at the call
    /// site is how a check ends up measuring a value nobody asked for.
    bool setParamValue(const juce::String& id, float value);
    [[nodiscard]] float getParam(const juce::String& id) const;

    [[nodiscard]] int activeVoices() const;
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] int blockSize() const noexcept { return blockSize_; }

    [[nodiscard]] RigPlayHead& playHead() noexcept { return playHead_; }

    /// Pumps the message loop for `ms`, so loader-thread results and timers land.
    static void pump(int ms);

    /// Wall-clock seconds for every block of the last renderBlocks call, in order. The worst
    /// case is the budget (docs/11 §2), and a worst case is only meaningful next to the
    /// distribution it came out of — so the whole distribution is kept, not a summary of it.
    std::vector<double> blockTimes;

private:
    std::unique_ptr<proteus::ui::ProteusEmuProcessor> proc_;
    juce::AudioBuffer<float> buffer_;
    juce::MidiBuffer         pending_;
    RigPlayHead              playHead_;
    double sampleRate_{ 48000.0 };
    int    blockSize_{ 256 };
};

/// Resident set size in bytes, or 0 when it cannot be read. Same measurement as
/// tests/probes/soak_probe.cpp, deliberately: the two numbers have to be comparable.
[[nodiscard]] std::size_t residentBytes();

/// What machine this is, for the record beside every CPU figure.
///
/// `juce::SystemStats::getCpuModel()` returns an EMPTY STRING on Linux ARM — the first CI run of
/// the rig reported "measured on  only" and "exceeded real time on ." on the linux-arm64 job. A
/// CPU number whose machine is a blank is a CPU number nobody can act on, so this falls back to
/// the OS name and the architecture.
[[nodiscard]] juce::String machineDescription();

}  // namespace proteus::rig
