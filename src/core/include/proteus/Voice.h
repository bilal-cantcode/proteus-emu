// Voice.h — `Lanes` sample-playback voices, processed as one batch.
//
// WHY THIS IS A BATCH AND NOT A VOICE.
// docs/05-zplane-research.md measured the 12-pole filter at ~4.6% of a 1.5 GHz
// Cortex-A72 core for 32 voices when voices are processed SIMD-interleaved, against
// ~25% of a core for the same work one voice at a time: "the serial dependency chain
// dominates". That is a 5x difference and it is not recoverable by optimising a
// scalar voice later — it is a consequence of the data layout. So there is no
// `Voice` class with its own `process()`. There is a VoiceGroup of `Lanes` voices in
// structure-of-arrays, exactly the shape SvfSection<Lanes> and ZPlaneVoiceFilter<Lanes>
// already use, and the engine owns a fixed array of groups. Lanes == 4 is the shipping
// width; Lanes == 1 exists so the tests can prove the two agree sample for sample.
//
// THE INNER LOOP IS DELIBERATELY TWO PASSES PER CHUNK:
//   pass 1  per lane, fill srcL/srcR with interpolated sample data. This is a gather
//           (every lane reads a different sample at a different rate) and cannot
//           vectorise; nothing will make it.
//   pass 2  lanes-inner: apply the envelope and accumulate into the stereo bus.
//           Branch-free and vectorises across lanes.
// The voice filter drops in between the two passes with no change to either, which
// is the point: ZPlaneVoiceFilter<Lanes>::process() already takes exactly the
// lane-pointer block that pass 1 produces.
//
// THE FILTER IS NOW IN THE PATH. It runs between the two passes, in place, on the
// pointer block, at chunk granularity — kChunk is 32 and so is
// ZPlaneVoiceFilter::kControlBlock, so one chunk is exactly one control block and
// there is no second scratch buffer anywhere.
//
// ORDER: sample -> filter -> amplitude envelope, which is the hardware's order
// (filter, then DCA) and not an arbitrary one. It also means a lane that retires
// cannot leave a resonant tail ringing after the envelope has closed, because the
// envelope gates the filter's OUTPUT.
//
// TWO FILTER BANKS, L AND R, and only the one that is needed runs. A stereo sample
// plays in one lane here, so its two channels need two independent filter states;
// the hardware instead spends two voices on a stereo sample and gives each its own
// filter. The right-hand bank is therefore configured identically to the left and
// processed only while some lane in the group is actually stereo. A mono lane's
// right channel is a copy of its filtered left channel, never the right bank's
// output, so a mono voice can never hear the right bank's state at all and the cost
// of stereo is paid only by groups that contain a stereo voice.
//
// WHAT "NO FILTER" MEANS. Model index 0 is not a placeholder: it is a real,
// bit-exact bypass, and roughly half of the factory presets store the hardware's
// bypass code (ADR 0003). A bypassed lane's buffers are not handed to the filter at
// all — its pointer in the block is swapped for a scratch buffer — so its output is
// bit-for-bit what it was before the filter existed, even when it shares a group
// with three filtered lanes. A group nobody has configured is in this state, which
// is why wiring the filter changed no existing measurement.
//
// INTERPOLATION: cubic Hermite, 4-point, as docs/02-dsp-spec.md requires ("linear is
// audibly wrong on transposed one-shots"). Catmull-Rom tangents, Horner form:
//     c0 = y1
//     c1 = 0.5 (y2 - y0)
//     c2 = y0 - 2.5 y1 + 2 y2 - 0.5 y3
//     c3 = 0.5 (y3 - y0) + 1.5 (y1 - y2)
//     y  = ((c3 t + c2) t + c1) t + c0
//
// LOOPING is sample-accurate, on the loop points SamplePool already validated, and
// the Hermite taps wrap *through* the loop join: at a position one frame before
// loopEnd the +1 and +2 taps come from loopStart and loopStart+1, and the -1 tap at
// loopStart comes from loopEnd-1 once the loop has wrapped at least once. Without
// that the interpolator reads the sample's post-loop tail across the join and the
// loop clicks once per cycle, which is the classic version of this bug.
//
// PHASE is 32.32 fixed point. The integer half addresses frames: the longest sample
// in the corpus is 315,493 frames, so 32 bits is four orders of magnitude of
// headroom. The fractional half gives a pitch resolution of 2^-32 of a frame, which
// at the corpus's worst case (a 2,001 Hz sample played at 192 kHz) is far below the
// 16-bit noise floor. Floating-point phase would lose precision as the position
// grows; fixed point does not, and the wrap is an integer subtract.
//
// NULL / MALFORMED SAMPLES: a lane started with a null SampleRef is a live voice
// that renders silence. 201 of the ids this corpus declares resolve to nothing
// (docs in Bank.h), and docs/11 is explicit that those are "silence for that zone,
// never a crash or a load failure". It must still occupy a slot and still run its
// envelope, or note-off tracking goes wrong and the note sticks — and a stuck note
// is graded as severely as a crash.
//
// Real-time contract (docs/11): no allocation, no locks, no file IO, no exceptions.
// Everything is fixed-size and lives in the object; starting a voice copies a
// SampleRef (48 trivially-copyable bytes) and an EnvShape and does nothing else.
#pragma once

#include <cstdint>

#include "proteus/Envelope.h"
#include "proteus/FilterTypeCode.h"
#include "proteus/LayerProgram.h"
#include "proteus/Lfo.h"
#include "proteus/ModMatrix.h"
#include "proteus/SamplePool.h"
#include "proteus/ZPlaneFilter.h"

namespace proteus {

/// Loops shorter than this are played as one-shots. A 4-point interpolator needs
/// four frames to read; below that the loop cannot be interpolated and wrapping it
/// would read outside the loop anyway. Measured over the whole corpus: of 12,307
/// resolvable samples 7,888 loop, and exactly ONE has a loop shorter than four
/// frames (length 3). So this guard costs one sample's loop in 12,307 and removes a
/// whole class of out-of-range arithmetic.
inline constexpr std::uint32_t kMinLoopFrames = 4;

/// Playback ratio ceiling. The corpus runs 2,001 Hz to 192,000 Hz; at a 44.1 kHz
/// host transposed four octaves up that is 69.7, so 256 is a hard safety rail and
/// never a musical limit. It exists so a corrupt root key cannot produce an
/// increment that walks the phase accumulator into nonsense.
inline constexpr double kMaxPlaybackRatio = 256.0;

/// How long a one-shot takes to fade once it has run past its last frame. Short
/// enough to be inaudible as a release, long enough that the step from the final
/// frame's value to silence is a ramp rather than an edge.
inline constexpr float kOneShotTailSeconds = 0.002f;

template <int Lanes>
class VoiceGroup {
public:
    static_assert(Lanes >= 1 && Lanes <= 16, "lane count out of range");
    static constexpr int kLanes = Lanes;
    /// Render granularity. 32 matches ZPlaneVoiceFilter::kControlBlock, so when the
    /// filter is wired in the two agree without a second scratch buffer.
    static constexpr int kChunk = 32;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    /// Starts a note on `lane`. `sample` may be null — the lane is then a live voice
    /// that renders silence (see the header). `velocityGain` is linear amplitude.
    void start(int lane, const SampleRef* sample, std::uint8_t rootKey,
               std::uint8_t note, float velocityGain, const EnvShape& env) noexcept;

    /// Starts a note from a compiled layer program: the preset's own three envelopes, two LFOs,
    /// filter, amplifier and patch cords, instead of the engine's single default envelope and the
    /// player's filter page.
    ///
    /// `program` may be null, in which case this is exactly `start()` with the default envelope —
    /// which is what keeps a bank whose parameters did not parse playable.
    ///
    /// `velocity` is the raw MIDI 1..127, because the matrix needs the controller reading and not
    /// only the gain it implies. `extraGain` is the engine's own headroom and crossfade factor;
    /// the layer's own volume comes from the program.
    ///
    /// THE FILTER LATCH STILL HAPPENS HERE, and now it latches the preset's Q rather than the
    /// page's: type, Q and the starting Freq are fixed for the note and only Freq moves after.
    void startModulated(int lane, const SampleRef* sample, std::uint8_t rootKey,
                        std::uint8_t note, std::uint8_t velocity, float extraGain,
                        const LayerProgram* program, const EnvShape& fallbackEnv) noexcept;

    /// The program `lane` started with, or null for a lane started through `start()`.
    [[nodiscard]] const LayerProgram* program(int lane) const noexcept { return program_[lane]; }

    /// The matrix, for tests and for the UI's cord page. Not for the audio path.
    [[nodiscard]] const ModMatrix<Lanes>& modMatrix() const noexcept { return mod_; }

    // --- the voice filter ---------------------------------------------------
    //
    // MODEL AND Q ARE LATCHED AT NOTE-ON; FREQ IS THE ONLY LIVE AXIS. That split is
    // the hardware's (docs/05: "The Q parameter can be modulated only at note-on
    // time"), and ZPlaneVoiceFilter enforces it structurally by having no setQ() at
    // all — Q is an argument to its noteOn(). So setFilterType() and setFilterQ01()
    // set what the NEXT note-on on a lane will latch and never touch a sounding
    // voice, while setFilterFreq01() moves every lane immediately.
    //
    // `modelIndex` is 1..kNumFilterTypes, numbered as docs/07 numbers them, which is
    // also the order of the filter-type parameter's own choice list. 0 is no filter.
    //
    // Freq is routed PER BLOCK, not per sample: the filter recomputes coefficients
    // once per 32-sample control block and ramps (g, k) between boundaries, so a
    // per-sample Freq would be thrown away. Call this once per render block.

    /// The length of a quarter note, for the settings a preset gives as a note value. Read when a note
    /// starts, so a tempo change reaches the next one.
    void setBeatSeconds(double seconds) noexcept { beatSeconds_ = seconds; }
    /// Where the song is, in quarter notes. The clock sources are square waves off it.
    void setBeat(double beats) noexcept { beat_ = beats; }

    void setFilterType(int modelIndex) noexcept;   ///< latched at the next note-on
    void setFilterQ01(float q01) noexcept;         ///< latched at the next note-on
    void setFilterFreq01(float freq01) noexcept;   ///< live, every lane, per block

    // The three above are the filter of a voice that has NO layer program. A preset's layers bring
    // their own; what the player adds to those arrives through `setLaneContext`.

    int   filterType() const noexcept { return filterType_; }
    float filterQ01() const noexcept { return filterQ01_; }
    float filterFreq01() const noexcept { return filterFreq01_; }
    /// The model `lane` latched when it started. 0 == this voice is unfiltered.
    int   laneFilterType(int lane) const noexcept { return laneModel_[lane]; }

    /// The pitch the NEXT note on `lane` glides from, in semitones away from the note itself; 0 for no
    /// glide. How long that takes is the layer's Glide Rate, moved by any cord into Glide.
    void setLaneGlideFrom(int lane, float semitones) noexcept { glideFrom_[lane] = semitones; }

    /// Moves a sounding voice to another key without restarting it: a legato note in a solo mode. The
    /// envelopes, the LFOs and the filter carry on. "Samples start at the loop or the beginning if
    /// unlooped", except that a looped sample that is still the same one is left where it is, because
    /// that is the same sound without the click.
    void legato(int lane, const SampleRef* sample, std::uint8_t rootKey, std::uint8_t note, bool glide) noexcept;
    /// The key a voice is sounding at right now, part way through a glide or not.
    [[nodiscard]] float soundingKey(int lane) const noexcept {
        return static_cast<float>(noteNumber_[lane]) + glideOffset(lane);
    }

    void release(int lane) noexcept;                   ///< key-up
    void fadeOut(int lane, float seconds) noexcept;    ///< voice stealing
    void kill(int lane) noexcept;                      ///< panic: silence now

    bool  active(int lane)   const noexcept { return active_[lane]; }
    bool  released(int lane) const noexcept { return env_.released(lane) || keyUpWaiting_[lane]; }
    /// Sounding, or waiting to, with no key-up yet. Not simply "not released": a voice whose release has
    /// no length is finished at once and is neither.
    bool  held(int lane)     const noexcept {
        const EnvStage s = env_.stage(lane);
        return active_[lane] && !keyUpWaiting_[lane] && s >= EnvStage::Atk1 && s <= EnvStage::Sustain;
    }
    float level(int lane)    const noexcept { return env_.level(lane); }
    /// The two modulation envelopes' current levels, for tests and telemetry.
    float filterEnvLevel(int lane) const noexcept { return filtEnv_.level(lane); }
    float auxEnvLevel(int lane)    const noexcept { return auxEnv_.level(lane); }
    float lfoValue(int which, int lane) const noexcept {
        return which == 0 ? lfo1_.value(lane) : lfo2_.value(lane);
    }
    /// The per-lane values modulation last produced. `laneFreq01` is what the filter is actually
    /// tracking, which is the base Freq plus every cord into Filter Freq.
    float laneFreq01(int lane) const noexcept { return laneFreq01_[lane]; }
    float laneGainL(int lane)  const noexcept { return gainL_[lane]; }
    float laneGainR(int lane)  const noexcept { return gainR_[lane]; }
    EnvStage stage(int lane) const noexcept { return env_.stage(lane); }
    bool  anyActive() const noexcept;

    /// The hardware's three programmable stereo pairs: Main, Sub 1, Sub 2 (ADR 0004 decision 1).
    /// A lane's bus is latched when the note starts, like its filter type and Q, so a part
    /// re-routed mid-note finishes where it began rather than jumping buses under the player.
    static constexpr int kNumBuses = 3;

    /// The part's own pan, in the hardware's -64..+63 units, ADDED to whatever pan the layer
    /// program carries and then modulated as usual. Composes rather than overrides: a preset
    /// panned hard left on a part panned hard right ends up centred, which is what a mixer does.
    /// Read when the next note starts, like the bus.
    void setLanePanTrim(int lane, float pan64) noexcept { panTrim_[lane] = pan64; }
    [[nodiscard]] float lanePanTrim(int lane) const noexcept { return panTrim_[lane]; }

    /// Routes the NEXT note-on on `lane` to `bus`. Out-of-range values select bus 0, because a
    /// voice on no bus is a silently dropped note and silence is the one failure docs/11 grades
    /// with a crash.
    void setLaneBus(int lane, int bus) noexcept {
        laneBus_[lane] = static_cast<std::uint8_t>((bus >= 0 && bus < kNumBuses) ? bus : 0);
    }
    [[nodiscard]] int laneBus(int lane) const noexcept { return laneBus_[lane]; }

    /// Adds every active lane into the stereo bus. Does not clear it. Every lane goes to this
    /// one pair whatever its `laneBus`, which is what the single-output host layout wants.
    /// `sends` is four buffers, processor A's stereo pair then B's, or null for no effects.
    void addToBus(float* left, float* right, int numSamples, float* const* sends = nullptr) noexcept;

    /// Adds every active lane into the bus its lane was routed to. `busL` and `busR` are
    /// `numBuses` channel pointers each and none may be null. Does not clear them.
    ///
    /// When every active lane shares one bus — the ordinary case, and the only case in a
    /// single-part or single-output session — this takes the same branch-free accumulate
    /// `addToBus` does, so docs/05's measured per-voice cost is unchanged there. The scatter
    /// only appears once one group really does hold voices bound for different buses, which a
    /// SHARED voice pool makes possible and a per-part pool would not (ADR 0004).
    void addToBuses(float* const* busL, float* const* busR, int numBuses,
                    int numSamples, float* const* sends = nullptr) noexcept;

    /// The two send levels of the part a lane belongs to. Same lifetime rule as the lane's other
    /// pointers: it outlives the group and is rewritten in place, so a held note follows it.
    void setLaneSends(int lane, const float* levels) noexcept { laneSends_[lane] = levels; }

    // --- diagnostics, not on the audio path ---
    std::uint64_t phase(int lane) const noexcept { return phase_[lane]; }
    std::uint32_t loopWraps(int lane) const noexcept { return wraps_[lane]; }
    /// Chunks in which the filter handed back a non-finite sample, and the lane was
    /// silenced for that chunk and its filter reinitialised. Expected to be zero
    /// forever; it exists so "never" is a number somebody can read rather than a
    /// claim. docs/11 grades a NaN in the audio path with a crash.
    unsigned long long filterFaults() const noexcept { return filterFaults_; }
    void clearFilterFaults() noexcept { filterFaults_ = 0; }

private:
    void renderChunk(int len) noexcept;
    /// Advances every modulation source, re-evaluates the matrix and pushes the result into the
    /// playback state. Once per chunk, which is once per 32 samples and once per filter control
    /// block; see ModMatrix.h for why there is no per-sample path.
    void updateModulation(int len) noexcept;

public:
    /// Points this group at the engine's macro offsets, one per `ModDest`. Not copied: the array
    /// outlives the group and is rewritten once a block on the audio thread.
    /// PER LANE, because a voice group is a SIMD batch of four voices and its lanes can belong to
    /// four different parts (ADR 0004's shared pool). A single pointer for the whole group would
    /// make the macro knobs reach a part they were never aimed at. Set where `setLanePanTrim` is,
    /// from the part the note was played on. nullptr means "no macro offsets", not zero offsets.
    void setLaneMacroOffsets(int lane, const float* perDest) noexcept
    {
        macroOffsets_[lane] = perDest;
    }
    /// Same lifetime rule: all three outlive the voice. `edits` is null for a layer with no tab,
    /// `all` for a part the editor's knobs do not reach.
    void setLaneContext(int lane, const LayerEdits* edits, const PerformanceEdits* all,
                        const PartControllers* controls) noexcept
    {
        edits_[lane]    = edits;
        allEdits_[lane] = all;
        controls_[lane] = controls;
    }

private:
    /// Starts the LFOs, the matrix and the envelopes of a lane whose sample is ready. At note-on,
    /// or later when the layer has a start delay.
    void beginSounding(int lane) noexcept;
    /// Points a lane at a sample and sets the speed that plays it at `note`. False when there is no
    /// playable sample, and then the lane is a live, silent voice.
    bool bindSample(int lane, const SampleRef* sample, std::uint8_t rootKey, std::uint8_t note) noexcept;
    /// The layer's own transpose and tuning, and the player's Coarse, on top of that speed.
    void applyLayerTuning(int lane, std::uint8_t rootKey, std::uint8_t note) noexcept;
    void startGlide(int lane, float fromSemitones) noexcept;
    [[nodiscard]] float glideOffset(int lane) const noexcept {
        return glideLength_[lane] > 0
                   ? glideFrom_[lane] * glideRemaining(static_cast<float>(glideAt_[lane])
                                                           / static_cast<float>(glideLength_[lane]),
                                                       program_[lane] != nullptr ? program_[lane]->glideCurve : 0)
                   : 0.0f;
    }
    /// What the lane's cords add to one destination, from the sources as they stand.
    [[nodiscard]] float cordSum(int lane, ModDest dest) const noexcept;
    /// Applies one lane's note-on-latched destinations while the voice is being started.
    void applyNoteOnModulation(int lane, const LayerProgram& program) noexcept;
    /// The eight clock divisions onto their sources.
    void setClockSources(int lane) noexcept;
    /// The cords that do something at a moment rather than set a value: restart the sample, an envelope
    /// or an LFO. "Envelopes are triggered on the positive going edge of the clock. LFOs are triggered on
    /// the negative going edge." The sample goes with the envelopes.
    void fireTriggers(int lane) noexcept;
    static constexpr int     kNumTriggers = 5;
    static constexpr ModDest kTriggers[kNumTriggers] = {
        ModDest::SampleRetrigger, ModDest::FilEnvTrigger, ModDest::AuxEnvTrigger,
        ModDest::Lfo1Trigger, ModDest::Lfo2Trigger };
    /// The part's wheels, pedals and switches onto their sources.
    void setControllerSources(int lane) noexcept;
    /// The auxiliary envelope's level onto its three sources, scaled by the page's Amount.
    void setAuxSources(int lane) noexcept;
    /// One envelope as this note plays it: the preset's, moved by its cords and the player.
    EnvShape shapeFor(int lane, const LayerProgram& program, int slot) const noexcept;
    /// Runs the filter over the chunk pass 1 just produced. Returns with srcL_/srcR_
    /// holding the filtered block for every filtered lane and the untouched block for
    /// every bypassed one.
    void filterChunk(int len) noexcept;
    /// Non-finite sweep over the whole chunk, every filtered lane. A lane that fails
    /// is zeroed for the chunk and its filter state reinitialised.
    void guardFinite(int len) noexcept;
    void fillLane(int lane, int len) noexcept;
    /// Maps a tap index onto a real frame, wrapping through the loop. Returns the
    /// frame to read; always inside [0, frames).
    std::int64_t tapIndex(int lane, std::int64_t i) const noexcept;
    void retire(int lane) noexcept;

    double sampleRate_  = 48000.0;
    double beatSeconds_ = 0.5;        ///< 120 BPM until somebody says otherwise
    double beat_        = 0.0;

    EnvelopeBank<Lanes> env_{};

    // --- per-lane playback state, structure of arrays ---
    const std::int16_t* data0_[Lanes]{};
    const std::int16_t* data1_[Lanes]{};
    std::uint32_t frames_[Lanes]{};
    std::uint32_t loopStart_[Lanes]{};
    std::uint32_t loopEnd_[Lanes]{};
    std::uint64_t phase_[Lanes]{};
    std::uint64_t inc_[Lanes]{};
    std::uint32_t wraps_[Lanes]{};
    float gainL_[Lanes]{};
    float gainR_[Lanes]{};
    const float* laneSends_[Lanes]{};
    void addToSends(float* const* sends, int at, int len, int numBuses) noexcept;
    std::uint8_t laneBus_[Lanes]{};   ///< latched at note-on; see setLaneBus()
    float        panTrim_[Lanes]{};   ///< the part's pan, added to the program's; see above
    bool  looping_[Lanes]{};
    bool  stereo_[Lanes]{};
    bool  wrapped_[Lanes]{};
    bool  active_[Lanes]{};
    bool  silent_[Lanes]{};      ///< live voice, no sample: envelope only
    bool  ended_[Lanes]{};       ///< one-shot has passed its last frame

    // --- the voice filter, structure of arrays like everything else ---------
    //
    // Two banks, left and right. Both are configured identically at note-on, so a
    // lane's two channels sit on the same coefficients and differ only in state,
    // which is what two channels of one sample need.
    ZPlaneVoiceFilter<Lanes> filtL_{};
    ZPlaneVoiceFilter<Lanes> filtR_{};

    // --- modulation ---------------------------------------------------------------------
    //
    // Lane-interleaved like everything else. The two extra envelope banks are the FILTER and
    // AUXILIARY envelopes, which exist only as modulation sources: the hardware has three
    // six-stage generators per layer and only the first drives the DCA.
    ModMatrix<Lanes>    mod_{};
    EnvelopeBank<Lanes> filtEnv_{};
    EnvelopeBank<Lanes> auxEnv_{};
    LfoBank<Lanes>      lfo1_{};
    LfoBank<Lanes>      lfo2_{};

    const LayerProgram* program_[Lanes]{};
    /// The note and velocity the lane started with, kept because the matrix needs the controller
    /// readings themselves and not only the gain they implied.
    std::uint8_t noteNumber_[Lanes]{};
    float        velocity01_[Lanes]{};
    /// Set while any lane has a program, so a group of unmodulated voices does no matrix work at
    /// all and behaves bit-for-bit as it did before this existed.
    bool  anyModulated_ = false;

    /// THE MACRO KNOBS, as one offset per modulation destination, owned by `VoiceEngine` and
    /// pointed at here so a group reads it without a copy. Added to the matrix's own value in
    /// `updateModulation`, which is why a macro reaches EVERY layer of the patch at once and
    /// costs no patch-cord slot: a preset using all 24 of its cords still answers the knobs.
    /// Null until the engine sets it, and a null pointer simply means no macro contribution.
    const float* macroOffsets_[Lanes]{};
    const LayerEdits*       edits_[Lanes]{};
    const PerformanceEdits* allEdits_[Lanes]{};
    EnvShape fallbackEnv_[Lanes]{};      ///< for a layer with no volume envelope of its own
    bool     usesClock_[Lanes]{}, usesTriggers_[Lanes]{};   ///< some cord does; most voices have none
    bool     triggerHigh_[kNumTriggers][Lanes]{};
    float    glideFrom_[Lanes]{};        ///< semitones away from the note, where the glide began
    int      glideAt_[Lanes]{}, glideLength_[Lanes]{};   ///< samples; a length of 0 is no glide
    const SampleRef* sample_[Lanes]{};
    bool     keyUpWaiting_[Lanes]{};     ///< the key came up during the start delay
    int      waitSamples_[Lanes]{};      ///< start delay still to run; the lane is silent until 0
    float    editGain_[Lanes]{};         ///< Level and On/Off as heard now, ramped to where they are set
    bool     cordsEdited_[Lanes]{};      ///< the running cords differ from the preset's
    bool     lfoRateMoved_[2][Lanes]{};  ///< the running rate differs from the preset's
    const PartControllers* controls_[Lanes]{};
    static constexpr std::uint32_t kRngSeed = 0x9E3779B9u;
    std::uint32_t rng_ = kRngSeed;      ///< note-on random sources and noise; never zero
    float nextRandom01() noexcept {
        rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
        return static_cast<float>(rng_ >> 8) * (1.0f / 16777216.0f);
    }

    // The unmodulated values a lane started from. Modulation is an offset from these, recomputed
    // every block, so a cord that returns to zero returns the voice exactly to the preset.
    std::uint64_t baseInc_[Lanes]{};
    float baseFreq01_[Lanes]{};
    float baseGain_[Lanes]{};
    float basePan_[Lanes]{};
    float baseLfoIndex_[2][Lanes]{};
    float baseLfoHz_[2][Lanes]{};
    float laneFreq01_[Lanes]{};

    int   filterType_   = 0;      ///< what the next note-on latches; 0 == no filter
    float filterQ01_    = 0.0f;   ///< ditto
    float filterFreq01_ = 1.0f;   ///< live; 1.0 == wide open, the parameter's default
    int   laneModel_[Lanes]{};    ///< what each lane actually latched
    float laneQ01_[Lanes]{};      ///< and the Q it latched with, which the group's may no longer be
    unsigned long long filterFaults_ = 0;

    // --- chunk scratch. Fixed size, lives in the object, never allocated. ---
    float envBuf_[Lanes][kChunk]{};
    float srcL_[Lanes][kChunk]{};
    float srcR_[Lanes][kChunk]{};
    /// Where a BYPASSED lane's pointer in the filter block points instead of at its
    /// real buffer. The filter still runs over every lane — it is one SIMD bank and
    /// there is no per-lane skip, nor should there be — so a bypassed lane has to be
    /// given somewhere harmless to be written. Zeroed before each use, so nothing
    /// a bypassed lane sees can feed back into itself across chunks.
    float bypass_[Lanes][kChunk]{};
    float* envPtr_[Lanes]{};
    /// The lane-pointer block handed to the filter: per lane, either that lane's own
    /// srcL_/srcR_ or, for a bypassed lane, bypass_. Rebuilt per chunk, which is 4
    /// pointer stores against 32 samples of 12-pole filtering.
    float* filtPtrL_[Lanes]{};
    float* filtPtrR_[Lanes]{};
    /// The two modulation envelopes write per-sample buffers like the amplitude envelope does —
    /// `EnvelopeBank` has one `process()` and reusing it is cheaper and better tested than adding
    /// a level-only path. Only the last sample of each chunk is read, because the matrix runs per
    /// block.
    float modEnvF_[Lanes][kChunk]{};
    float modEnvA_[Lanes][kChunk]{};
    float* modEnvPtrF_[Lanes]{};
    float* modEnvPtrA_[Lanes]{};
};

extern template class VoiceGroup<1>;
extern template class VoiceGroup<4>;

using VoiceGroupMono = VoiceGroup<1>;
using VoiceGroupQuad = VoiceGroup<4>;

}  // namespace proteus
