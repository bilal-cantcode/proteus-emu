// The plugin wrapper: the host contract, MIDI-to-note translation, and the bank loader.
//
// SCOPE. This file owns the JUCE side and nothing else (ADR 0001). All the DSP is in src/core;
// this class slices the block, feeds `proteus::VoiceEngine` and gets out of the way.
//
// WHAT IS CONNECTED AND WHAT IS NOT is listed at the top of PluginProcessor.cpp.
//
// WHAT processBlock IS ALLOWED TO DO (docs/11-live-performance.md). It reads atomics, splits the
// block at MIDI event positions, renders, applies a smoothed gain and stores telemetry. It does
// not allocate, lock, open a file, log, join a thread or throw. Banks are loaded on a dedicated
// loader thread and published with a release store; a Bank is never destroyed while a voice could
// still point into it.
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "ArpLibrary.h"
#include "UiTelemetry.h"
#include "proteus/ArpPattern.h"
#include "proteus/ArpPlayer.h"
#include "proteus/PresetArp.h"
#include "proteus/Bank.h"
#include "proteus/PresetTree.h"
#include "proteus/DumpPreset.h"
#include "proteus/Effects.h"
#include "proteus/OutputLimiter.h"
#include "proteus/PresetLevels.h"
#include "proteus/Envelope.h"
#include "proteus/ParameterIds.h"
#include "proteus/VoiceEngine.h"

namespace proteus::ui {

class ProteusEmuProcessor : public juce::AudioProcessor,
                            private juce::Timer {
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
    /// Derived from the volume envelope's release parameter, with the old wiring's 0.25 s as a
    /// floor so a host never truncates a short release. Message thread; reads one atomic.
    double getTailLengthSeconds() const override;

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
    /// The patch a part is on, by name. For the host rig. Message thread.
    [[nodiscard]] std::string partPresetNameForTest(int part) const
    {
        const std::lock_guard<std::recursive_mutex> bankLock(bankMutex);
        const int i = partPresetIndex(part);
        return liveBank != nullptr && i >= 0 ? liveBank->presets()[static_cast<std::size_t>(i)].name
                                             : std::string{};
    }
    /// What the engine currently believes the player has changed. For the host rig.
    [[nodiscard]] const proteus::PlayerEdits& playerEditsForTest() const noexcept
    {
        return engine.playerEdits();
    }

    /// Voices whose key is down, or held by the pedal. For the host rig: once every key and the pedal are
    /// up this is zero, or a note is stuck.
    [[nodiscard]] int heldVoicesForTest() const noexcept { return engine.heldVoiceCount(); }

    std::function<void()> onPatternChanged;

    /// How many layers part 1's preset has, and so how many of the Synth page's tabs have something
    /// to edit. Kits can have over ninety; the tabs are the first four.
    [[nodiscard]] int editableLayerCount() const noexcept { return layerCount.load(std::memory_order_relaxed); }
    /// True when one of a layer's patch cords takes one of these sources somewhere. An LFO or an
    /// envelope no cord uses makes no sound however it is set, and its panel says so.
    [[nodiscard]] bool anyCordUses(int layer1Based, std::initializer_list<proteus::ModSource>) const noexcept;

    /// What the selected preset's own arpeggiator block says, and where it came from. Empty when
    /// no preset is selected or no `.syx` dump for it was found. Message thread only; the Arp
    /// page reads it to tell the player which preset the current pattern belongs to.
    struct StockArp {
        bool          found{ false };     ///< a `.syx` dump for this preset was located at all
        bool          patternLoaded{ false };  ///< its pattern was in the archive and is loaded
        juce::String  presetName;
        juce::String  rom;
        juce::String  patternName;
        PresetArpSettings settings{};
    };
    [[nodiscard]] StockArp getStockArp() const { return stockArp; }

    /// Re-applies the selected preset's own arpeggiator settings, discarding any master-control
    /// edits made since. The hardware has no such button -- it has the main screen's Arp field,
    /// which is a parameter we may not add (CLAUDE.md rule 4) -- so this is how a player gets
    /// back to the patch's own phrase without reselecting the patch. Message thread.
    void reapplyStockArp();

    /// Where the player's banks live. Persisted in the plugin state, so a reloaded session finds
    /// the same patterns without being asked again.
    [[nodiscard]] juce::File getBanksRoot() const;
    void setBanksRoot(const juce::File&);

    /// Last load message, for the top bar. Empty when nothing has been loaded.
    [[nodiscard]] juce::String getLoadMessage() const;

    /// The live bank's presets grouped ROM -> category -> preset, for the picker. Returns a COPY,
    /// because `liveBank` belongs to the loader thread and the editor must not hold a pointer into
    /// something the loader can retire under it. Built once per load, not per repaint -- 1,000
    /// presets is a tree worth building once. Empty until a bank is loaded.
    [[nodiscard]] proteus::PresetTree getPresetTree() const;

    /// Bumped once every time `uiTree` is replaced. The editor's timer runs at 40 Hz and used to
    /// deep-copy the whole tree on every tick -- 7,331 presets of std::string, under `pathLock`,
    /// which the loader thread also holds while it builds. That is why expanding a ROM or a
    /// category took several clicks to register: the message thread was spending its time copying
    /// a tree nobody had asked for and dropping the clicks in between. Read this first and copy
    /// only when it moves.
    [[nodiscard]] std::uint64_t getPresetTreeVersion() const noexcept
    { return treeVersion.load(std::memory_order_acquire); }

    /// Every ROM under the banks folder that could be loaded, and which one is loaded now.
    /// Scanned on the loader thread when a banks folder becomes known, not per repaint.
    [[nodiscard]] std::vector<proteus::RomEntry> getRoms() const;
    /// As `getPresetTreeVersion`, for the ROM list and which one is loaded.
    [[nodiscard]] std::uint64_t getRomsVersion() const noexcept
    { return romsVersion.load(std::memory_order_acquire); }
    [[nodiscard]] juce::String getLoadedRomPath() const;
    /// The ROM being loaded right now, or empty.
    [[nodiscard]] juce::String getLoadingRomPath() const;
    /// Loads one of them, on this preset. Message thread; returns immediately, the loader does the
    /// work. Asking again while it loads changes which preset it will open on and starts nothing twice;
    /// asking for another ROM abandons the one in progress.
    void chooseRom(const juce::String& exbPath, int presetIndex = 0);
    /// What a click on a preset in the picker means: the part goes to it at once if its ROM is the loaded
    /// one. For part 1 another ROM is loaded on that preset, which moves every part to it; for the others
    /// that is refused with a message. True when it has already happened.
    bool choosePreset(const juce::String& exbPath, int part, int presetIndex);
    /// Leaves both effects processors out. For the host rig, where a check is about when notes stop.
    void setEffectsOffForTest(bool off) noexcept { effectsOff.store(off, std::memory_order_relaxed); }
    /// False while presets are still being measured for loudness in the background. For the host rig.
    [[nodiscard]] bool levelsSettledForTest() const noexcept { return levelsSettled.load(std::memory_order_acquire); }

    /// Editor-local view state that must survive the editor being closed and reopened: the
    /// selected page, layer, step and browser facets. Not parameters — automating "which tab is
    /// open" would change nothing audible, and a host would rightly show it as noise.
    [[nodiscard]] juce::ValueTree& getViewState() noexcept { return viewState; }

private:
    juce::AudioProcessorValueTreeState apvts;
    Telemetry telemetry;
    ArpLibrary arpLibrary;

    // --- the engine ---------------------------------------------------------------------------
    proteus::VoiceEngine engine;

    /// The second channel a mono host does not give us. Sized in prepareToPlay, on the message
    /// thread, and never resized on the audio thread: if a host hands us a longer block than it
    /// promised, renderSpan slices instead of reallocating.
    juce::AudioBuffer<float> scratchRight;

    /// The two effects processors, set up from part 1's preset, and what the twelve fx_ parameters add.
    proteus::EffectsRack     effects;
    juce::AudioBuffer<float> sendBuffer;                       ///< A's stereo pair, then B's
    std::array<std::atomic<float>*, params::kNumFxSpecs> fxParams{};
    void latchEffects() noexcept;
    std::atomic<bool> effectsOff{ false };
    /// One per stereo output, after the master volume.
    std::array<proteus::OutputLimiter, proteus::VoiceEngine::kNumBuses> limiters;
    /// ROOM FOR A CHORD. Presets are levelled so one note peaks just under full scale, so six notes peak
    /// at twice it or more. This is how far under full scale the instrument sits with the master volume
    /// at 0 dB, so the limiter stays a safety net and not part of the sound.
    static constexpr float kHeadroomDb = -9.0f;

    /// Master volume as a linear gain, ramped. A hard jump on a 64-voice pad is a click, and
    /// docs/11 ranks clicks with dropouts.
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> masterGain;

    /// Raw parameter pointers, resolved once on the message thread. `getRawParameterValue` does a
    /// hash lookup on a string, which has no business on the audio thread.
    struct EngineParams {
        std::atomic<float>* masterVolume{ nullptr };
        std::atomic<float>* masterTranspose{ nullptr };
        /// `rt_knob1..6_value`. The six macro knobs, read every block and pushed into the engine
        /// so they move a held note. Not patch cords: see `VoiceEngine::kMacroDest`.
        std::atomic<float>* macro[proteus::VoiceEngine::kNumMacros]{};
        /// `rt_knob1..6_cc`. Which incoming CC drives each macro; 0 means unassigned.
        std::atomic<float>* macroCc[proteus::VoiceEngine::kNumMacros]{};
        std::atomic<float>* voiceLimit{ nullptr };
        /// Classic (0) or Modern (1); see ADR 0006. Read on the message thread when the arp
        /// settings are assembled and when macro scope is latched, never dereferenced raw on the
        /// audio thread without the usual null check.
        std::atomic<float>* engineMode{ nullptr };
        std::atomic<float>* volAttack{ nullptr };
        std::atomic<float>* volHold{ nullptr };
        std::atomic<float>* volDecay{ nullptr };
        std::atomic<float>* volSustain{ nullptr };
        std::atomic<float>* volRelease{ nullptr };
        std::atomic<float>* filterType{ nullptr };
        std::atomic<float>* filterFreq{ nullptr };
        std::atomic<float>* filterQ{ nullptr };
    };
    EngineParams engineParams{};

    // --- the Synth page's edits (ADR 0007) ------------------------------------------------------
    //
    // Every control of every layer tab, and the value each one has when the preset is untouched. The
    // engine is given the DIFFERENCE, so loading a preset, which moves these knobs, is not mistaken
    // for the player turning them.

    /// One layer's controls in their own units, in `kLayerSpecs` order, then its 24 cord rows.
    struct LayerPanel {
        std::array<float, params::kNumLayerSpecs> control{};
        struct Cord { float source{ 0.0f }, dest{ 0.0f }, amount{ 0.0f }; };
        std::array<Cord, params::kNumCords> cord{};
    };
    template <typename T> struct LayerStore {
        std::array<T, params::kNumLayerSpecs> control{};
        std::array<std::array<T, 3>, params::kNumCords> cord{};    ///< source, dest, amount
    };
    std::array<LayerStore<std::atomic<float>*>, params::kNumLayers> layerParam{};
    std::array<LayerStore<std::atomic<float>>, params::kNumLayers>  layerBaseline{};
    std::array<std::atomic<float>*, params::kNumPerformanceSpecs>   performanceParam{};
    std::atomic<int> layerCount{ 0 };

    /// What a layer's page shows when nothing has been touched. THE ONE PLACE that turns a preset into
    /// knob positions: both the knobs and the baselines are written from it, so they cannot disagree.
    [[nodiscard]] static LayerPanel panelFor(const proteus::LayerProgram*, int layer1Based);
    /// The preset's layer, or null when it has no such layer or its record did not read.
    [[nodiscard]] const proteus::LayerProgram* layerOf(int presetIndex, int layer1Based) const;
    /// Calls `fn(parameter, atomic baseline, value)` for every control on all four tabs.
    template <typename Fn> void forEachLayerControl(int presetIndex, Fn&& fn);
    void publishEditBaseline(int presetIndex);
    /// A reloaded session keeps the knob positions it was saved with, and against its preset's own
    /// values those are the player's edits. An older session's are converted first.
    void adoptRestoredKnobs();
    /// What the knobs say the player has changed. Audio thread; reads atomics only.
    [[nodiscard]] proteus::PlayerEdits readPlayerEdits() const noexcept;

    /// Held while knobs and baselines are being rewritten and so disagree. The audio thread leaves the
    /// edits alone meanwhile, and starts a clean set for the new preset when it sees the generation move.
    struct EditPublish {
        explicit EditPublish(ProteusEmuProcessor& p) : owner(p)
        {
            owner.editPublishers.fetch_add(1, std::memory_order_acq_rel);
            owner.editGeneration.fetch_add(1, std::memory_order_acq_rel);
        }
        ~EditPublish() { owner.editPublishers.fetch_sub(1, std::memory_order_acq_rel); }
        ProteusEmuProcessor& owner;
    };
    std::atomic<int>           editPublishers{ 0 };
    std::atomic<std::uint32_t> editGeneration{ 0 };
    std::uint32_t              seenEditGeneration{ 0 };   ///< audio thread only
    /// False until a preset's values are in the baselines, and again while a restored session waits
    /// for its bank: until then there is nothing to measure an edit against.
    std::atomic<bool> editsValid{ false };
    /// The session just restored was saved before the layers could be edited one at a time.
    std::atomic<bool> legacyKnobs{ false };

    /// Per-part parameter pointers, resolved once in the constructor for the same reason
    /// `engineParams` is: `getRawParameterValue` hashes a string and has no business on the audio
    /// thread. Twelve per part, sixteen parts.
    struct PartParams {
        std::atomic<float>* level{ nullptr };
        std::atomic<float>* pan{ nullptr };
        std::atomic<float>* mute{ nullptr };
        std::atomic<float>* solo{ nullptr };
        std::atomic<float>* transpose{ nullptr };
        std::atomic<float>* keyLow{ nullptr };
        std::atomic<float>* keyHigh{ nullptr };
        std::atomic<float>* velLow{ nullptr };
        std::atomic<float>* velHigh{ nullptr };
        std::atomic<float>* output{ nullptr };
        std::atomic<float>* sendA{ nullptr };
        std::atomic<float>* sendB{ nullptr };
        /// `part<N>_setup_channel`. A CHOICE over "Off, 1..16", defaulting to N, so the index IS
        /// the MIDI channel and 0 means the part listens to nothing. This is the parameter that
        /// makes a stack or a split reachable: set part 2 to channel 1 and one key plays both.
        std::atomic<float>* channel{ nullptr };
    };
    std::array<PartParams, proteus::VoiceEngine::kNumParts> partParams{};

    // --- audio-thread-only state --------------------------------------------------------------
    //
    // Which note each played key is actually sounding. Master Transpose is latched at note-on, so a
    // key pressed at +12 and released at 0 must still release the note it started: without this map
    // the note sticks, and a stuck note is graded as severely as a crash. 0xFF means "not
    // sounding". Written and read only on the audio thread.
    static constexpr std::uint8_t kNotSounding = 0xFF;
    /// Per PART, because two parts can hold the same key at once and a shared table would make
    /// one part's key-up release the other's voice. Sixteen channels of 128 bytes is 2 KiB,
    /// which is cheaper than the bug.
    std::array<std::array<std::uint8_t, 128>, proteus::VoiceEngine::kNumParts> sounding{};

    /// Which parts listen on each MIDI channel, as a bitmask of part indices. Index 0 is MIDI
    /// channel 1. Rebuilt once a block in `latchParameters` from `part<N>_setup_channel`, read by
    /// `handleMidi`; both are the audio thread, so there is nothing to synchronise.
    ///
    /// A MASK AND NOT ONE PART, because that is the whole point of a per-part input channel: two
    /// parts set to the same channel both answer one key, which is how two factory patches get
    /// stacked without editing either of them (ADR 0005 §2, option (a)). A channel no part claims
    /// receives nothing, which is what "Off" has to mean to be worth having.
    std::array<std::uint16_t, 16> channelParts{};

    /// The envelope rates last pushed into the engine, so the shape is rebuilt only when a value
    /// moves. Audio thread only.
    /// The last AHDSR values latched, so the shape is only rebuilt when one moves. Four
    /// normalised rates plus sustain, which is a level in 0..127 -- floats, because ADR 0003
    /// made the rates `Type::Float` and an int here silently truncated them.
    std::array<float, 5> lastEnvRates{ { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f } };

    /// The filter-type choice index last pushed into the engine, so a type that has not moved
    /// does not walk all 16 voice groups on every block. Audio thread only. -1 forces the first
    /// push, which is what connects the filter on the very first block rather than the second.
    int lastFilterType{ -1 };   // the program-less fallback filter; presets bring their own

    /// Master Transpose, latched per block and applied at note-on. Audio thread only.
    int transposeSemitones{ 0 };

    /// The dB value the master volume spec calls its minimum, read from the contract once rather
    /// than written here as a number that could drift from it. Used as the gain's -inf point, so
    /// the bottom of the control is silence and not -60 dB of audible signal.
    float masterVolumeFloorDb{ -60.0f };

    /// Blocks rendered. Lets the loader thread tell that the audio thread has moved on past a
    /// retired bank. Stored relaxed; only ever compared for "has it advanced".
    std::atomic<std::uint64_t> blockCount{ 0 };

    /// Blocks that have RUN TO COMPLETION. `blockCount` above moves at the TOP of `processBlock`,
    /// so it rising past a retired bank's stamp proved only that a block had STARTED -- the audio
    /// thread could be inside that very block, holding a selection that names the bank, which is
    /// how a bank was freed under `VoiceEngine::noteOn`. This one moves on the way out, by a
    /// scope guard so every early return counts, and is the only clock `reclaimRetiredBanks`
    /// trusts.
    std::atomic<std::uint64_t> blocksCompleted{ 0 };

    // --- bank loading, off the audio thread -----------------------------------------------------
    //
    // One long-lived loader thread with a request slot, rather than a thread per load: joining a
    // previous loader from the message thread would block the UI on file IO, which docs/11 forbids.
    void loaderThreadMain();
    /// Asks the loader to find and load a bank under `fileOrDir`. Returns immediately; the
    /// filesystem walk happens on the loader thread, not here.
    void requestBankLoad(const juce::File& fileOrDir, int presetIndex);
    /// Frees retired banks the audio thread can no longer be inside. Loader/message threads only.
    void reclaimRetiredBanks(bool force);

    /// The loaded bank. The loader replaces it; the message thread reads it to change a part's preset.
    /// Both hold `bankMutex` while they do. Never the audio thread, which goes by what was published.
    std::unique_ptr<proteus::Bank> liveBank;
    mutable std::recursive_mutex   bankMutex;
    std::uint64_t liveBankStamp{ 0 };                     ///< loader only: the file's size and time

    /// The `.syx` dumps the presets' own settings come from, read once per folder. Loader thread only.
    proteus::DumpLibrary dumps;
    juce::String         dumpsFolder;
    juce::File           romsFolder;                      ///< loader only: the folder `uiRoms` lists

    /// LEVELS. A preset is measured the moment it is chosen, if it has not been, and the rest of the bank
    /// behind the player's back. `stopLevels` MUST be called before `liveBank` is retired: the thread
    /// works on that bank. Answers are kept on disk, so a ROM is only ever measured once.
    void startLevels();
    void stopLevels();
    static proteus::CalibrationState levelState();
    static juce::File levelFile(std::uint64_t key);
    std::thread       levelThread;
    std::atomic<bool> levelsStop{ false };
    std::atomic<bool> levelsSettled{ true };
    std::uint64_t     levelKey{ 0 };                      ///< loader only
    /// A retired bank and the completed-block count at which it becomes safe to free; 0 means
    /// "not eligible yet", which is the state it returns to whenever a part names it again.
    std::vector<std::pair<std::unique_ptr<proteus::Bank>, std::uint64_t>> retiredBanks;
    std::mutex retiredMutex;                              ///< guards retiredBanks; never on audio

    std::thread loaderThread;
    std::mutex loaderMutex;
    std::condition_variable loaderCv;
    std::string requestedPath;                            ///< guarded by loaderMutex
    int requestedPreset{ 0 };                             ///< guarded by loaderMutex; -1 leaves part 1 alone
    bool requestedAll{ true };                            ///< guarded by loaderMutex; every part, or only part 1
    std::string picksPath;                                ///< guarded by loaderMutex; the ROM `partPicks` is about
    std::array<int, proteus::VoiceEngine::kNumParts> partPicks{};   ///< guarded by loaderMutex; -1 is none
    std::atomic<bool> loaderStop{ false };
    std::atomic<bool> stockArpWanted{ false };            ///< the loaded preset's arpeggiator is still to be applied
    bool requestPending{ false };                         ///< guarded by loaderMutex
    bool loaderQuit{ false };                             ///< guarded by loaderMutex
    bool loaderBusy{ false };                             ///< guarded by loaderMutex; a request is being carried out

    // The edited pattern, and the copy the audio thread reads.
    //
    // Two fixed slots and an index, so publishing is a store and the audio thread's read is a
    // load. `docs/11-live-performance.md`: preset and bank changes are published atomically, the
    // audio thread reads a pointer and keeps going, and nothing is freed under it. Nothing here
    // allocates, so there is nothing to reclaim later either.
    // THE PATTERN HANDOVER, which used to be here and is now `ArpPlayer`'s own.
    //
    // There were two defects in the old two-slot scheme and both are gone with it. First,
    // `runArp` called `setPattern` and `collectRetired` from the AUDIO thread, against the
    // contract stated in ArpPlayer.h ("prepare / reset / setPattern / collectRetired ... message
    // thread") -- `collectRetired` writes `bufferFree_`, which the message thread also writes
    // inside `setPattern`, so that was a live data race on every pattern change. Second, the
    // slot index flipped 0 -> 1 -> 0, so TWO selections between two audio blocks left the index
    // back where the audio thread had last seen it and the second pattern was never picked up:
    // click two rows in the browser quickly and you kept playing the first.
    //
    // `ArpPlayer` already owns a correct three-buffer handover (pending / active / retired) that
    // is built for exactly this, so the message thread now publishes into it directly and the
    // audio thread does nothing but play. `arpPatternPlayable` replaces the audio thread's old
    // peek at `publishedSlots[slot]`.
    ArpPattern editPattern{};
    std::atomic<bool> arpPatternPlayable{ false };
    /// Set when `setPattern` found no free buffer; the timer retries. Message thread only.
    bool patternPublishPending{ false };
    /// `ArpSettings::keyStart` is NOT a frozen parameter, so the preset's Sync field is carried
    /// here rather than through the APVTS. Audio thread reads it once a block.
    std::atomic<std::uint8_t> arpKeyStart{ static_cast<std::uint8_t>(ArpKeyStart::KeySync) };

    StockArp stockArp;   ///< message thread only

    /// Writes the preset's own arpeggiator block into the master controls and loads its pattern.
    /// Message thread; called from `setPartPreset`.
    void applyPresetArp(int presetIndex);
    /// The half of that which touches the frozen `seq_*` parameters. Message thread.
    void writeArpSettingsToParameters(const PresetArpSettings&);

    /// 20 Hz, and it does almost nothing: it takes back retired pattern buffers and retries a
    /// publish that found none free. Both are message-thread work that used to be done on the
    /// audio thread.
    void timerCallback() override;

    /// Reads one MIDI message and, if it is a Control Change a macro is assigned to,
    /// leaves its value in `macroCcInbox`. Audio thread; stores only.
    void captureMacroCc(const std::uint8_t* data, int numBytes) noexcept;

    /// A MIDI controller's last value for each macro, 0..127, or -1 for "nothing since the last
    /// time the timer looked".
    ///
    /// WHY IT IS NOT WRITTEN STRAIGHT INTO THE PARAMETER: `setValueNotifyingHost` is a message
    /// -thread call -- it can allocate and it can take the host's lock -- and docs/11 rule 3 says
    /// the audio thread does neither. So the audio thread leaves the value here, which is one
    /// relaxed store, and the 20 Hz timer below moves it into the parameter. The knob on screen
    /// follows, the host can record the move, and nothing blocks the render.
    std::atomic<float> macroCcInbox[proteus::VoiceEngine::kNumMacros]{};

    juce::ValueTree viewState{ "view" };

    mutable juce::CriticalSection pathLock;  ///< guards the strings below. Never the audio thread.
    juce::File banksRoot;
    juce::String loadMessage;   ///< the arp dump scan
    juce::String bankMessage;   ///< the .exb load, written by the loader thread
    /// Guarded by `pathLock`, like the messages beside it: written by the loader thread, read by
    /// the message thread, never touched on the audio thread.
    proteus::PresetTree uiTree;
    /// Bumped after each `uiTree` / `uiRoms` store. Atomic, not guarded: the whole point is to be
    /// readable without taking `pathLock`.
    std::atomic<std::uint64_t> treeVersion{ 0 };
    std::atomic<std::uint64_t> romsVersion{ 0 };
    /// Guarded by `pathLock` with the rest of the UI-facing state.
    std::vector<proteus::RomEntry> uiRoms;
    juce::String                   loadedRomPath;
    juce::String                   loadingRomPath;
    /// Finds every `.exb` under a banks folder. Loader thread; a directory walk is file IO and
    /// docs/11 keeps that off the message thread.
    void scanRoms(const juce::File& banksFolder);
    /// The half of `setBanksRoot` that does not load a bank: remembers the folder and scans its arps.
    void adoptBanksFolder(const juce::File&);

    void publishPattern();
    static ArpPattern makeDefaultPattern();

    /// MIDI for one message, as raw bytes. Audio thread.
    ///
    /// Bytes rather than `juce::MidiMessage` on purpose: constructing a MidiMessage copies a
    /// message longer than four bytes onto the heap, and a single SysEx arriving in the buffer
    /// would then allocate on the audio thread. docs/11 says zero allocation, "not nearly zero".
    void handleMidi(const std::uint8_t* data, int numBytes) noexcept;
    /// The body of the above, for ONE part that has claimed the message's channel. Audio thread.
    void handleMidiForPart(int part, const std::uint8_t* data, int numBytes) noexcept;
    /// Key-up for a played note number on one part, releasing whatever it is actually sounding.
    /// Audio thread.
    void releaseKey(int part, int playedNote) noexcept;
    /// Key-up for EVERY played key on every part, whatever it is sounding. Audio thread.
    ///
    /// This exists for one moment: the instant the arpeggiator takes the keys over. From that
    /// block on, `runArp` swallows note-offs and re-emits only what the pattern makes, so the
    /// key-up for anything already sounding is destroyed before it can reach the engine and that
    /// note hangs for the rest of the session. Selecting a preset whose patch turns the arp on is
    /// enough to reach it, which is the ordinary way a player meets this.
    void releaseAllPlayedKeys() noexcept;
    /// The same for one part, its pedal included. For a part that has just left its MIDI channel, whose
    /// key-ups and pedal release will now never reach it. Audio thread.
    void releasePart(int part) noexcept;
    /// The sustain pedal came up while the arpeggiator has the keys. Audio thread.
    void liftArpPedal(int offset) noexcept;
    /// Each part's channel as of the last block, -1 before the first. Audio thread only.
    std::array<int, proteus::VoiceEngine::kNumParts> lastChannel{};
    /// While the arpeggiator has the keys, the pedal holds them for it: keys let go with the pedal down
    /// stay in the arp until it lifts. Audio thread only.
    bool arpPedalDown{ false };
    std::array<bool, 128> arpKeysOnPedal{};
    /// Renders `count` samples. `right` is null on a mono host. Audio thread.
/// Renders every part into the buses, and the effects into the first of them. Any length.
    void renderSpan(float* const* left, float* const* right, int buses, int count) noexcept;

public:
    /// Points one part at one preset of the live bank. Message thread: it validates the index and
    /// publishes atomically, exactly as the bank loader does, so a part can be re-pointed under a
    /// held chord and the voices already sounding finish from where they started.
    ///
    /// Returns false and changes nothing when there is no bank, or the index is not one the bank
    /// has. A part keeps whatever it had rather than falling silent on a bad index.
    bool setPartPreset(int part, int presetIndex);
    /// The preset index each part is pointed at, or -1 when none has been published to it.
    [[nodiscard]] int partPresetIndex(int part) const noexcept;
    /// Per-part mixer and gates, straight through to the engine.
    void setPartState(int part, const proteus::VoiceEngine::PartState& state) noexcept;
    [[nodiscard]] const proteus::VoiceEngine::PartState& partStateOf(int part) const noexcept;

    // --- the on-screen keyboard ----------------------------------------------------------------
    //
    // NOT `juce::MidiKeyboardState`. Its `processNextMidiBuffer` takes a `ScopedLock`, and rule 3
    // of CLAUDE.md -- no allocation, locks or file IO on the audio thread -- is not negotiable for
    // an instrument that `docs/11-live-performance.md` says gets played on stage. The usual JUCE
    // wiring would put a mutex between a key press and the speakers.
    //
    // So: a lock-free single-producer/single-consumer queue. The editor is the only producer and
    // `processBlock` the only consumer, which is exactly what `juce::AbstractFifo` is for. Events
    // are three bytes, so the whole queue is 1.5 kB and never allocates after construction.
    //
    // Overflow drops the event rather than blocking or growing. A dropped key is a missed note;
    // a blocked audio thread is a dropout, and that is the worse failure of the two. 512 events
    // is far beyond what ten fingers and a mouse can generate inside one block.
    struct KeyEvent {
        std::uint8_t status{ 0 };    ///< 0x90 note on, 0x80 note off
        std::uint8_t note{ 0 };
        std::uint8_t velocity{ 0 };
    };
    static constexpr int kKeyQueueCapacity = 512;

    /// Queues one key event from the editor. Message thread. Never blocks; returns false if the
    /// queue was full, which the caller may ignore.
    bool pushKeyEvent(std::uint8_t status, int note, int velocity) noexcept;

    /// The MIDI channel the on-screen keyboard plays on, 1..16, or 0 for "do not emit".
    ///
    /// THE KEYBOARD IS A CONTROLLER, NOT A BACK DOOR. It goes through exactly the same channel
    /// routing a hardware keyboard does, so what the player hears from the on-screen keys is what
    /// they would hear from a controller on that channel -- including the stack when two parts
    /// share it. The editor points this at whichever part the part selector has chosen, which is
    /// what makes auditioning a patch on part 7 possible at all.
    ///
    /// 0 is a real state: a part whose MIDI Channel is Off receives nothing, and the editor says
    /// so rather than letting the keys look broken.
    void setKeyboardChannel(int channel1to16) noexcept {
        keyboardChannel.store(static_cast<std::uint8_t>(juce::jlimit(0, 16, channel1to16)),
                              std::memory_order_relaxed);
    }
    [[nodiscard]] int getKeyboardChannel() const noexcept {
        return keyboardChannel.load(std::memory_order_relaxed);
    }

    /// Which part the macro knobs are aimed at in Classic mode -- the editor's selected part,
    /// the hardware's "Basic Channel". The editor sets it; a session with no window open keeps
    /// part 0, which is the only part such a session can be playing on its own. In Modern mode
    /// this is ignored and the knobs reach every part. ADR 0006.
    /// True when the player has chosen Modern. ADR 0006. Reads the parameter directly, so it is
    /// safe on either thread, and a missing parameter reads as Classic -- a build or a test that
    /// never created it behaves like the hardware rather than like our deviation.
    [[nodiscard]] bool isModernMode() const noexcept {
        if (engineParams.engineMode == nullptr) return false;
        return engineParams.engineMode->load(std::memory_order_relaxed) >= 0.5f;
    }

    void setMacroScopePart(int part0Based) noexcept {
        macroScopePart.store(static_cast<std::uint8_t>(
                                 juce::jlimit(0, proteus::VoiceEngine::kNumParts - 1, part0Based)),
                             std::memory_order_relaxed);
    }

    // --- the arpeggiator -----------------------------------------------------------------------
    //
    // `proteus::ArpPlayer` has been built, tested and decoded for a while, and until now it
    // appeared NOWHERE in this wrapper: the library scanned patterns, the page listed them, the
    // processor published the selected one by pointer swap -- and nothing ever played it. The
    // host rig has carried `midi-panic-sequencer` as PENDING for exactly that reason.
    //
    // Deliberately a PLAYER-CHOSEN pattern, not a preset-assigned one. A preset that never had a
    // riff in the ROM can be given any pattern in the library, because the arp here is a
    // performance control like the front panel's, not a property of the preset.
    [[nodiscard]] bool isArpEnabled() const noexcept {
        return arpEnabled.load(std::memory_order_relaxed);
    }
    /// Message thread. Turning it off releases anything the arp is holding on the next block.
    void setArpEnabled(bool shouldBeOn) noexcept;

    /// Recomputes `arpEnabled` from the player's switch and the patch's claim.
    void refreshArpEnabled() noexcept;

    /// Writes the chosen preset's own layer values into the editor's parameters, so the knobs
    /// show the patch instead of a set of defaults that has nothing to do with it. Message
    /// thread, called from `setPartPreset`. Part 0 only: `kDeepEditParts` is 1, so only part 0
    /// has per-layer parameters to write into.
    ///
    /// What the player changes afterwards reaches the engine as the difference from these values.
    void publishPresetToParameters(int presetIndex);

private:
    /// Drains the key queue into `buffer` at sample 0. Audio thread; lock-free, no allocation.
    void drainKeyEvents(juce::MidiBuffer& buffer) noexcept;

    /// Turns the arp's output into engine notes. A member, not a local: `processBlock` may not
    /// allocate, and a sink built per block would.
    struct EngineArpSink : proteus::ArpSink {
        void arpNoteOn(int, int note, int velocity, proteus::ArpDest dest) noexcept override;
        void arpNoteOff(int, int note, proteus::ArpDest dest) noexcept override;
        ProteusEmuProcessor* owner{ nullptr };
        /// Where this block's generated notes go. Set once per block by `runArp`.
        juce::MidiBuffer* out{ nullptr };
        /// The channel the arp emits on -- `seq_sync_midi_channel`, which was ignored while this
        /// was hardcoded to 1. Channel decides the PART downstream, so hardcoding it moved an
        /// external keyboard's notes off its own part.
        int channel{ 1 };
    };

    /// Pulls the player's own keys out of `midi`, feeds them to the arp, and puts the arp's
    /// notes back in their place at the right sample offsets -- so everything downstream, the
    /// chunked render included, stays sample-accurate and needs no knowledge of the arp.
    void runArp(juce::MidiBuffer& midi, int numSamples) noexcept;

    /// Scratch for `runArp`. A member so the swap never allocates; sized in prepareToPlay.
    juce::MidiBuffer arpScratch;

    /// True when PROTEUS_BANK named a bank at startup. A restored session then does NOT get to
    /// load a bank over it: the variable is an explicit instruction from whoever started this
    /// process, and restored state is a remembered preference. Letting the preference win meant a
    /// standalone that had ever seen a banks folder reloaded that folder's FIRST bank on every
    /// start, silently replacing the one it was told to open.
    bool bankNamedByEnvironment{ false };

    /// The Arp page's MASTER SETTINGS, which were bound to real parameters in the editor and read
    /// by nothing: `setSettings` was called once at startup with hardcoded values and never
    /// again, so every control on that page did nothing at all. Resolved once, like
    /// `engineParams`, because hashing a string has no business on the audio thread.
    struct ArpParams {
        std::atomic<float>* mode{ nullptr };
        std::atomic<float>* octaveRange{ nullptr };
        std::atomic<float>* resolution{ nullptr };
        std::atomic<float>* gate{ nullptr };
        std::atomic<float>* swing{ nullptr };
        std::atomic<float>* hold{ nullptr };
        std::atomic<float>* syncSource{ nullptr };
        std::atomic<float>* tempo{ nullptr };
        std::atomic<float>* midiChannel{ nullptr };
        std::atomic<float>* route{ nullptr };
    };
    ArpParams arpParams;

    proteus::ArpPlayer arpPlayer;
    EngineArpSink      arpSink;
    /// THE ARP IS ON FOR ONE OF TWO REASONS AND THEY DO NOT BEHAVE THE SAME.
    ///
    /// `arpEnabledByPlayer` is the ARP button: the player's own choice, and nothing but another
    /// press takes it away. `arpEnabledByPreset` is a patch arriving with its own enabled
    /// arpeggiator, and it belongs to that patch -- it is cleared on every preset change before
    /// the new patch gets to set it.
    ///
    /// Collapsing the two into one flag is what made the preset sweep clip 847 presets instead
    /// of 27: the first `arp:` patch in a ROM switched the arp on and NOTHING switched it off
    /// again, so every patch browsed after it was heard, and measured, with an arpeggiator
    /// playing over the top. Measured in Mo'Phatt: zero clipping before index 48, which is
    /// `arp:SupermanSaw`, and twenty-two from there on.
    std::atomic<bool>  arpEnabledByPlayer{ false };
    std::atomic<bool>  arpEnabledByPreset{ false };
    std::atomic<bool>  arpEnabled{ false };   ///< the OR of the two, what processBlock reads
    bool arpWasEnabled{ false };

    juce::AbstractFifo keyFifo{ kKeyQueueCapacity };
    std::array<KeyEvent, static_cast<std::size_t>(kKeyQueueCapacity)> keyQueue{};

    /// See `setKeyboardChannel`. 1 by default, which is where the on-screen keys have always
    /// gone and which is part 1 under the default channel map.
    std::atomic<std::uint8_t> keyboardChannel{ 1 };

    /// See `setMacroScopePart`. Part 0 by default.
    std::atomic<std::uint8_t> macroScopePart{ 0 };

    /// Per-part preset selections restored from a saved session and not yet applied, because the
    /// bank they index into is still loading. -1 is "nothing waiting".
    ///
    /// WHY IT HAS TO WAIT. The loader publishes ONE preset index to all sixteen parts when a bank
    /// comes up (see `loaderThreadMain`), so applying a restored selection before the load would
    /// be overwritten by it and applying it during the load has nothing to index into. The
    /// message thread fills this, the loader drains it immediately after it publishes, and it is
    /// consumed once: a later ROM change is a deliberate reset to one preset everywhere, not a
    /// second chance to restore a session.
    std::array<std::atomic<int>, proteus::VoiceEngine::kNumParts> pendingPartPreset{};
    /// Publishes a preset to one part and records it, WITHOUT the part-0 side effects
    /// (`publishPresetToParameters`, `applyPresetArp`). Restoring a session must not do those:
    /// the parameters and the pattern have just been loaded from the file and they win.
    bool publishPartPreset(int part, int presetIndex);
    /// Applies and clears anything `pendingPartPreset` is holding. Loader/message threads.
    void applyPendingPartPresets();

    /// Which preset each part is pointed at. Written under `bankMutex`; -1 means "nothing published".
    std::array<std::atomic<int>, proteus::VoiceEngine::kNumParts> partPreset{};   ///< filled with -1 in the constructor
    /// Pushes the note-on-latched parameters into the engine. Audio thread ONLY — the engine's
    /// default envelope is read by noteOn() on this same thread, so writing it here is ordered
    /// against every reader and is not a race. Doing it from the message thread would be.
    void latchParameters() noexcept;

    /// Converts a version 1 APVTS tree in place, per ADR 0003. Message thread only; see the
    /// comment on the definition for what moved and why loading it raw would be worse than
    /// failing.
    static void migrateStateToV2(juce::ValueTree& params);
    /// ADR 0006: force Classic into a tree written before the mode parameter existed.
    static void migrateStateToClassicMode(juce::ValueTree& params);
    /// ADR 0007: the parameters a session older than version 4 has never heard of.
    static void migrateStateToLayerEdits(juce::ValueTree& params);
    /// Master volume as a linear gain. Reads one atomic; safe from any thread.
    [[nodiscard]] float currentMasterGain() const noexcept;
    /// The voice-limit parameter, for the UI readout. Reads one atomic; safe from any thread.
    [[nodiscard]] int latchedVoiceLimit() const noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProteusEmuProcessor)
};

}  // namespace proteus::ui
