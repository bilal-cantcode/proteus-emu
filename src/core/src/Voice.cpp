#include "proteus/Voice.h"

#include <cmath>

#include "proteus/SvfSection.h"   // ScopedFlushDenormals, scrubDenormal

namespace proteus {

namespace {

constexpr double kPhaseOne = 4294967296.0;   // 2^32
constexpr std::uint64_t kFracMask = 0xFFFFFFFFull;
constexpr float kInt16Scale = 1.0f / 32768.0f;

/// Catmull-Rom cubic Hermite, Horner form. docs/02: "cubic Hermite (4-point) for
/// pitched playback".
inline float hermite(float y0, float y1, float y2, float y3, float t) noexcept {
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

/// Equal-power pan. The hardware's own display is "64L to 0 (left) and 0 to 63R (right)", so the
/// parameter is -64..+63 and the law has to be chosen; equal power is the one that keeps a voice
/// at a constant perceived loudness as it crosses the image, which is what a pan modulated by an
/// LFO needs or the sweep pumps. ASSUMED: neither manual states a pan law.
inline void panGains(float pan64, float& l, float& r) noexcept {
    const float p = pan64 < -64.0f ? -64.0f : (pan64 > 63.0f ? 63.0f : pan64);
    const float a = (p / 64.0f + 1.0f) * 0.78539816339f;   // 0 .. pi/2
    l = std::cos(a);
    r = std::sin(a);
}

inline float dbToGain(float db) noexcept {
    if (db == 0.0f) return 1.0f;
    if (db <= -96.0f) return 0.0f;
    return std::pow(10.0f, db * 0.05f);
}

constexpr float clampf(float v, float lo, float hi) noexcept {
    if (!(v >= lo)) return lo;   // also catches NaN
    return v > hi ? hi : v;
}

}  // namespace

template <int Lanes>
void VoiceGroup<Lanes>::prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    env_.prepare(sampleRate_);
    filtEnv_.prepare(sampleRate_);
    auxEnv_.prepare(sampleRate_);
    lfo1_.prepare(sampleRate_);
    lfo2_.prepare(sampleRate_);
    mod_.prepare(sampleRate_);
    filtL_.prepare(sampleRate_);
    filtR_.prepare(sampleRate_);
    for (int l = 0; l < Lanes; ++l) {
        envPtr_[l]     = envBuf_[l];
        modEnvPtrF_[l] = modEnvF_[l];
        modEnvPtrA_[l] = modEnvA_[l];
    }
    reset();
    // The filter's own prepare() parks every lane mid-range; push the group's Freq so
    // the two agree before a note is ever started.
    setFilterFreq01(filterFreq01_);
    playerFilterOverride_ = false;   // prepare() is not the player touching the filter
}

template <int Lanes>
void VoiceGroup<Lanes>::reset() noexcept {
    for (int l = 0; l < Lanes; ++l) {
        envPtr_[l]     = envBuf_[l];
        modEnvPtrF_[l] = modEnvF_[l];
        modEnvPtrA_[l] = modEnvA_[l];
        kill(l);
    }
    filtL_.reset();
    filtR_.reset();
    filtEnv_.reset();
    auxEnv_.reset();
    lfo1_.reset();
    lfo2_.reset();
    mod_.reset();
    anyModulated_ = false;
    filterFaults_ = 0;
}

// ---------------------------------------------------------------------------
// Filter parameters. Model and Q are stored and latched by the next note-on; Freq
// goes straight through to both banks for every lane.
// ---------------------------------------------------------------------------
template <int Lanes>
void VoiceGroup<Lanes>::setFilterType(int modelIndex) noexcept {
    filterType_ = (modelIndex < 0 || modelIndex > kNumFilterTypes) ? 0 : modelIndex;
    playerFilterOverride_ = true;
}

template <int Lanes>
void VoiceGroup<Lanes>::setFilterQ01(float q01) noexcept {
    if (!(q01 > 0.0f)) q01 = 0.0f;              // also catches NaN
    filterQ01_ = q01 > 1.0f ? 1.0f : q01;
    playerFilterOverride_ = true;
}

namespace {

/// Does anything in this layer modulate the filter's cutoff?
///
/// WHY A VOICE HAS TO ASK. A stored Freq of 0 is the commonest value in the library, and on the
/// hardware Freq winds down to silence (`reference/manuals/xl7.txt:19094`). A layer that stores 0
/// therefore only makes a sound if something OPENS the filter, and the only thing that can is a
/// PatchCord into Filter Frequency (xl7.txt:13684). So "Freq is 0" and "nothing moves Freq" are
/// one question, not two, and the answer decides whether the preset plays or disappears.
[[nodiscard]] bool anythingReachesFilterFreq(const LayerCords& cords) noexcept {
    for (std::size_t i = 0; i < cords.count; ++i)
        if (cords.cord[i].dest == ModDest::FilterFreq && cords.cord[i].isActive()) return true;
    return false;
}

}  // namespace

template <int Lanes>
void VoiceGroup<Lanes>::setFilterFreq01(float freq01) noexcept {
    if (!(freq01 > 0.0f)) freq01 = 0.0f;        // also catches NaN
    if (freq01 > 1.0f) freq01 = 1.0f;
    filterFreq01_ = freq01;
    playerFilterOverride_ = true;
    for (int l = 0; l < Lanes; ++l) {
        filtL_.setFreq01(l, freq01);
        filtR_.setFreq01(l, freq01);
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::retire(int lane) noexcept {
    active_[lane]  = false;
    silent_[lane]  = false;
    ended_[lane]   = false;
    looping_[lane] = false;
    stereo_[lane]  = false;
    wrapped_[lane] = false;
    data0_[lane]   = nullptr;
    data1_[lane]   = nullptr;
    frames_[lane]  = 0;
    loopStart_[lane] = 0;
    loopEnd_[lane]   = 0;
    phase_[lane]   = 0;
    inc_[lane]     = 0;
    gainL_[lane]   = 0.0f;
    gainR_[lane]   = 0.0f;

    // The lane leaves the filter as well. Its states are zeroed so a reused lane can
    // never start inside another note's resonance, and laneModel_ going to 0 is what
    // takes it out of the filter block, so a group with no live filtered voice does
    // no filter work at all.
    laneModel_[lane] = 0;
    laneQ01_[lane]   = filterQ01_;
    filtL_.resetLane(lane);
    filtR_.resetLane(lane);

    // The modulation sources leave with the voice. A reused lane must not inherit the previous
    // note's envelope level or cord list, or its first block is modulated by a note that ended.
    program_[lane] = nullptr;
    filtEnv_.kill(lane);
    auxEnv_.kill(lane);
    mod_.clear(lane);
    baseInc_[lane]    = 0;
    baseFreq01_[lane] = filterFreq01_;
    baseGain_[lane]   = 0.0f;
    basePan_[lane]    = 0.0f;
    laneFreq01_[lane] = filterFreq01_;
    baseLfoIndex_[0][lane] = 0.0f;
    baseLfoIndex_[1][lane] = 0.0f;

    anyModulated_ = false;
    for (int l = 0; l < Lanes; ++l) anyModulated_ = anyModulated_ || program_[l] != nullptr;
}

template <int Lanes>
void VoiceGroup<Lanes>::kill(int lane) noexcept {
    retire(lane);
    wraps_[lane] = 0;
    env_.kill(lane);
}

template <int Lanes>
void VoiceGroup<Lanes>::start(int lane, const SampleRef* sample, std::uint8_t rootKey,
                              std::uint8_t note, float velocityGain,
                              const EnvShape& envShape) noexcept {
    retire(lane);
    wraps_[lane] = 0;
    active_[lane] = true;
    noteNumber_[lane] = note;

    // THE FILTER LATCHES HERE. Model, Q and the Freq the voice starts from are fixed
    // for this note; only Freq moves afterwards. Both banks get the same call, so the
    // two channels of a stereo sample sit on identical coefficients. A silent or
    // malformed lane latches too: it is a live voice, and if the type changes while
    // it is held, it must still be playing the type it started with.
    laneModel_[lane] = filterType_;
    laneQ01_[lane]   = filterQ01_;
    if (filterType_ > 0) {
        filtL_.noteOn(lane, filterType_, filterQ01_, filterFreq01_);
        filtR_.noteOn(lane, filterType_, filterQ01_, filterFreq01_);
    }

    if (velocityGain < 0.0f) velocityGain = 0.0f;
    gainL_[lane] = velocityGain;
    gainR_[lane] = velocityGain;
    baseGain_[lane]   = velocityGain;
    // The part's pan is the baseline a program-less voice pans from; startModulated() overwrites
    // this with the program's pan plus the same trim.
    basePan_[lane]    = panTrim_[lane];
    baseFreq01_[lane] = filterFreq01_;
    laneFreq01_[lane] = filterFreq01_;

    // A missing or malformed sample is a live, silent voice — never a skipped
    // note-on, or the matching note-off has nothing to release (docs/11).
    if (sample == nullptr || !sample->valid() || sample->sampleRate == 0) {
        silent_[lane] = true;
        env_.noteOn(lane, envShape);
        return;
    }

    data0_[lane]  = sample->data[0];
    data1_[lane]  = sample->data[1] != nullptr ? sample->data[1] : sample->data[0];
    stereo_[lane] = sample->channels >= 2 && sample->data[1] != nullptr
                    && sample->data[1] != sample->data[0];
    frames_[lane] = sample->frames;

    // Loop points come from SamplePool, which has already validated them against the
    // sample extent and cross-checked them against the EXLZ MARK record. Re-checked
    // here anyway: this is the audio thread, and the cost of being wrong is a stage.
    const bool loopSane = sample->loopEnabled
                          && sample->loopEnd > sample->loopStart
                          && sample->loopEnd <= sample->frames
                          && (sample->loopEnd - sample->loopStart) >= kMinLoopFrames;
    looping_[lane]   = loopSane;
    loopStart_[lane] = loopSane ? sample->loopStart : 0;
    loopEnd_[lane]   = loopSane ? sample->loopEnd : sample->frames;

    // Pitch. The sample carries its own rate (the corpus runs 2,001 Hz to 192 kHz),
    // so the ratio is rate-conversion times transposition from the zone's root key.
    // exp2 here is once per note-on, never per sample.
    const double semis = static_cast<double>(note) - static_cast<double>(rootKey);
    double ratio = (static_cast<double>(sample->sampleRate) / sampleRate_)
                   * std::exp2(semis / 12.0);
    if (!(ratio > 0.0)) ratio = 1.0;                       // also catches NaN
    if (ratio > kMaxPlaybackRatio) ratio = kMaxPlaybackRatio;

    phase_[lane] = 0;
    inc_[lane]   = static_cast<std::uint64_t>(ratio * kPhaseOne + 0.5);
    if (inc_[lane] == 0) inc_[lane] = 1;                   // never stall a voice
    baseInc_[lane] = inc_[lane];

    env_.noteOn(lane, envShape);
}

// ---------------------------------------------------------------------------
// A note with the preset's own modulation
// ---------------------------------------------------------------------------
template <int Lanes>
void VoiceGroup<Lanes>::startModulated(int lane, const SampleRef* sample, std::uint8_t rootKey,
                                       std::uint8_t note, std::uint8_t velocity, float extraGain,
                                       const LayerProgram* program,
                                       const EnvShape& fallbackEnv) noexcept {
    if (lane < 0 || lane >= Lanes) return;

    if (program == nullptr || !program->valid) {
        // No parsed parameters for this layer: play it the way the engine played everything
        // before this existed. A bank whose parameter chunks did not read must still play.
        start(lane, sample, rootKey, note, extraGain, fallbackEnv);
        return;
    }

    // THE Q AND THE TYPE THE PRESET ASKS FOR, latched by `start()` below for this note only.
    // Freq is set here as the lane's baseline and is the one axis modulation may move.
    const int   savedType = filterType_;
    const float savedQ    = filterQ01_;
    const float savedFreq = filterFreq01_;

    // ADR 0003 part 1: the stored type code is carried, not reinterpreted.
    //
    // THREE CASES, AND THE MIDDLE ONE IS THE INTERESTING ONE.
    //   * The bypass code is settled (51,648 of 104,329 layers), so the layer plays unfiltered.
    //   * A code whose model is known selects it. No code is, yet.
    //   * A code whose model is UNKNOWN leaves the engine's current filter type alone, which is
    //     whatever the player has selected on the filter page. It does not force bypass. Forcing
    //     bypass would take the filter away from half the library AND make the player's own
    //     filter control do nothing on a loaded preset, which is a worse answer than "we do not
    //     know which of the fifty this is, so your selection stands". The preset's Freq and Q
    //     apply either way, and both of those are PROVEN.
    const FilterTypeInfo type = filterTypeForCode(program->filterTypeCode);
    const bool presetOwnsFilter = !playerFilterOverride_;
    if (presetOwnsFilter) {
        if (type.bypass) filterType_ = 0;
        else if (type.known) filterType_ = type.modelIndex;
    }
    // else: leave filterType_ as the engine set it.

    // AND LEAVE FREQ AND Q STANDING TOO, for the same reason the type is left standing.
    //
    // This used to apply the preset's Freq and Q unconditionally, even to a layer whose filter
    // type we had just refused to guess. That is the same guess ADR 0003 forbids, arrived at one
    // field later, and it is why half the library sounded wrong:
    //
    //   * 1,133 of Xtreme Lead-1's 1,146 layers (98.9%) carry a filter code with no established
    //     model -- only 13 are the settled bypass code and none resolve to one of the fifty.
    //   * 741 of those 1,133 (65.4%) store `filterFreq01 == 0.000`.
    //
    // On the hardware a layer whose filter is bypassed is not filtering, so its stored Freq is
    // dead data and 0 is a perfectly ordinary thing to leave there. We were taking that dead 0,
    // handing it to a live Z-plane model as a cutoff, and near-muting two thirds of the library.
    // Measured over eleven presets it is a perfect split: every preset that sounded quiet stores
    // Freq 0 on every layer, every preset that sounded loud stores a non-zero one. Through the
    // amplifier alone the "quiet" ones are LOUDER -- `bas:ReedBass` at -1.8 dB came out 55x above
    // `hit:Guit Hits` at +10 dB purely on filter gain, which is the inversion that made the
    // amplifier look broken when it was behaving exactly as `volumeDb` says.
    //
    // Freq is also the MORPH axis, not a cutoff (docs/05), so 0 is an ordinary position on it and
    // nothing about the stored value says "closed". Resolving the codes and the Freq axis is one
    // piece of work and the same measurement; until it lands, a layer we cannot identify keeps
    // the player's own filter settings, whole.
    // THE OPEN-FILTER GUARD. Measured, not assumed: `reference/audio/ours` holds renders of two
    // presets from the real XL-1, and on both of them the HARDWARE IS BRIGHTER THAN OUR
    // UNFILTERED OUTPUT -- p004 'arp:X-light' 5,993 Hz spectral centroid against our 4,470, and
    // 'syn:Super Saw' 4,265 against our 3,051. Those were measured with this table empty, so no
    // filter of ours was running at all. Whatever the hardware does with Freq, it cannot be
    // shutting these layers: we are already too dark with the filter out of the circuit.
    //
    // So a layer that stores Freq 0 AND has nothing patched into Filter Frequency gets an OPEN
    // filter, not a shut one. It still gets its resolved MODEL and its Q, so presets differ from
    // one another by filter character as they should -- what it does not get is a cutoff of zero,
    // which is the one value the hardware renders prove wrong.
    //
    // This is a GUARD, not the Freq axis. It is deliberately the conservative half of the
    // unknown: it can only ever make a layer brighter, never silent, and silence is the failure
    // a player cannot work around. It comes out the day the axis is calibrated against a render
    // -- see docs/WORKING-LOG.md O.12 for the two points already in hand.
    //
    // It also explains why switching this table on has twice looked like a 26x regression: of
    // ORiON's four layers, every one stores Freq 0, every cord that reaches Filter Frequency has
    // amount 0.000, and TEN MORE CORDS PER LAYER WERE DROPPED for an unrecognised source or
    // destination byte. One of those ten may well be what opens it on the hardware. Until the
    // cord map is complete, dropping a cord must not be allowed to mute a preset.
    if (presetOwnsFilter && (type.bypass || type.known)) {
        filterQ01_ = program->filterQ01;
        const bool shutWithNothingToOpenIt =
            !(program->filterFreq01 > 0.0f) && !anythingReachesFilterFreq(program->cords);
        filterFreq01_ = shutWithNothingToOpenIt ? 1.0f : program->filterFreq01;
    }

    // The amplitude envelope is the preset's volume envelope; the layer's own volume and the
    // engine's headroom multiply into the gain.
    const float layerGain = dbToGain(program->volumeDb);
    start(lane, sample, rootKey, note, extraGain * layerGain,
          program->hasVolumeEnvelope ? program->env[static_cast<int>(ProgramEnv::Volume)]
                                     : fallbackEnv);
    velocity01_[lane] = static_cast<float>(velocity) * (1.0f / 127.0f);

    filterType_   = savedType;
    filterQ01_    = savedQ;
    filterFreq01_ = savedFreq;

    // `start()` set the lane's baselines from the engine-wide Freq; correct them to the preset's
    // ONLY under the same test the latch above makes.
    //
    // THIS LINE IS WHY GUARDING THE LATCH CHANGED NOTHING. `start()` latched the player's Freq
    // and then these two lines handed the stored Freq straight back, from where the very first
    // `updateModulation()` of the render pushes it into the live filter with
    // `filtL_.setFreq01(l, baseFreq01_[l] + mod)`. The stored 0 arrived one control block later
    // by a second road, so the measured levels did not move by a single sample. Measured over
    // 7,331 presets: with the latch guarded alone, mean peak 1.068; with this guarded too, 1.449.
    if (presetOwnsFilter && (type.bypass || type.known)) {
        // Same guard as above, and it has to be repeated here for the reason the comment above
        // this block gives: `start()` latched the player's Freq and these two lines hand the
        // stored one back, from where the first `updateModulation()` pushes it into the live
        // filter. Guarding one road and not the other moved the measured levels by nothing.
        const bool shutWithNothingToOpenIt =
            !(program->filterFreq01 > 0.0f) && !anythingReachesFilterFreq(program->cords);
        const float freq = shutWithNothingToOpenIt ? 1.0f : program->filterFreq01;
        baseFreq01_[lane] = freq;
        laneFreq01_[lane] = freq;
    }
    basePan_[lane]    = static_cast<float>(program->pan) + panTrim_[lane];

    // Pitch: transpose shifts the keyboard assignment without resampling, so it is already in the
    // note `VoiceEngine` passed; coarse and fine DO resample and multiply the increment.
    const double detune = static_cast<double>(program->coarseTuneSemis)
                        + static_cast<double>(program->fineTuneCents) / 100.0;
    if (detune != 0.0 && baseInc_[lane] != 0) {
        double ratio = std::exp2(detune / 12.0);
        if (!(ratio > 0.0)) ratio = 1.0;
        double scaled = static_cast<double>(baseInc_[lane]) * ratio;
        const double ceiling = kMaxPlaybackRatio * kPhaseOne;
        if (scaled > ceiling) scaled = ceiling;
        baseInc_[lane] = static_cast<std::uint64_t>(scaled + 0.5);
        if (baseInc_[lane] == 0) baseInc_[lane] = 1;
        inc_[lane] = baseInc_[lane];
    }

    // The two modulation envelopes start with the voice.
    // An unwritten filter-envelope record drives nothing. See `LayerProgram::hasFilterEnvelope`:
    // pinned at full scale it would pull every negative cord into Filter Frequency down with it.
    static constexpr EnvShape kInertEnv{ {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f},
                                         {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f} };
    filtEnv_.noteOn(lane, program->hasFilterEnvelope
                              ? program->env[static_cast<int>(ProgramEnv::Filter)]
                              : kInertEnv);
    auxEnv_.noteOn(lane, program->env[static_cast<int>(ProgramEnv::Auxiliary)]);
    lfo1_.noteOn(lane, program->lfo[0]);
    lfo2_.noteOn(lane, program->lfo[1]);
    baseLfoIndex_[0][lane] = lfoIndexFromRate(program->lfo[0].rateHz);
    baseLfoIndex_[1][lane] = lfoIndexFromRate(program->lfo[1].rateHz);

    program_[lane] = program;
    anyModulated_  = true;

    applyNoteOnModulation(lane, *program);
}

template <int Lanes>
void VoiceGroup<Lanes>::applyNoteOnModulation(int lane, const LayerProgram& program) noexcept {
    // The note-on sources, sampled now and held for the voice's life: "Note-on modulation
    // sources, such as key, velocity and gate output a single value at note-on time."
    mod_.clear(lane);
    mod_.setPolarityGroup(lane, ModSource::KeyPlus,
                          static_cast<float>(noteNumber_[lane]) * (1.0f / 127.0f));
    mod_.setPolarityGroup(lane, ModSource::VelocityPlus, velocity01_[lane]);
    mod_.setSource(lane, ModSource::Gate, 1.0f);

    // The envelopes and LFOs are at their starting values, which is what a cord from one of them
    // into a latched destination sees. That is the hardware's behaviour too: a filter envelope
    // patched to Filter Resonance sets the resonance from its level at note-on and no later.
    mod_.setPolarityGroup(lane, ModSource::VolEnvPlus, env_.level(lane));
    mod_.setPolarityGroup(lane, ModSource::FilEnvPlus, filtEnv_.level(lane));
    mod_.setPolarityGroup(lane, ModSource::AuxEnvPlus, auxEnv_.level(lane));
    mod_.setBipolarGroup(lane, ModSource::Lfo1Plus, lfo1_.value(lane));
    mod_.setBipolarGroup(lane, ModSource::Lfo2Plus, lfo2_.value(lane));

    mod_.noteOn(lane, program.cords);

    // FILTER RESONANCE IS THE LATCH. It is summed once, here, into the Q the filter already took
    // at `start()`, and `updateModulation` can never reach it because it writes only the live
    // half of the matrix. Re-latching the filter with the modulated Q is the one place the
    // note-on value is consumed.
    const float resMod = mod_.latchedValue(lane, ModDest::FilterRes);
    if (resMod != 0.0f && laneModel_[lane] > 0) {
        // Summed into the Q THIS LANE LATCHED, not into the preset's stored Q: for a layer whose
        // filter code did not resolve the stored Q is dead data, exactly as the stored Freq is,
        // and the lane is running the player's model with the player's Q.
        const float q = clampf(laneQ01_[lane] + resMod * modscale::kFilterResSpanAtFullScale,
                               0.0f, 1.0f);
        laneQ01_[lane] = q;
        filtL_.noteOn(lane, laneModel_[lane], q, baseFreq01_[lane]);
        filtR_.noteOn(lane, laneModel_[lane], q, baseFreq01_[lane]);
    }

    // SAMPLE START is the other note-on destination the manual marks. The offset is in the
    // manual's 0..127 Sound Start Offset units; the record's own start offset field is not yet
    // decoded (docs/12 §8), so this is the only way a preset can move it, and it moves the phase
    // the voice begins at.
    const float startMod = mod_.latchedValue(lane, ModDest::SampleStart);
    if (startMod > 0.0f && frames_[lane] > 0) {
        const double frac = static_cast<double>(startMod * modscale::kSampleStartUnitsAtFullScale)
                          / 127.0;
        const double offset = frac * static_cast<double>(frames_[lane]);
        if (offset > 0.0 && offset < static_cast<double>(frames_[lane]))
            phase_[lane] = static_cast<std::uint64_t>(offset) << 32;
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::release(int lane) noexcept {
    if (active_[lane]) env_.noteOff(lane);
}

template <int Lanes>
void VoiceGroup<Lanes>::fadeOut(int lane, float seconds) noexcept {
    if (active_[lane]) env_.fadeOut(lane, seconds);
}

template <int Lanes>
bool VoiceGroup<Lanes>::anyActive() const noexcept {
    for (int l = 0; l < Lanes; ++l)
        if (active_[l]) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Tap index. Branches, but on values that stay the same for thousands of samples,
// so it predicts perfectly; correctness across the loop join comes first and there
// is nothing measured yet to trade it against.
// ---------------------------------------------------------------------------
template <int Lanes>
std::int64_t VoiceGroup<Lanes>::tapIndex(int lane, std::int64_t i) const noexcept {
    const std::int64_t n = static_cast<std::int64_t>(frames_[lane]);

    if (looping_[lane]) {
        const std::int64_t ls  = static_cast<std::int64_t>(loopStart_[lane]);
        const std::int64_t le  = static_cast<std::int64_t>(loopEnd_[lane]);
        const std::int64_t len = le - ls;

        if (i >= le) {
            // Forward taps crossing the join read the loop's continuation, which is
            // what makes the join seamless. The position itself is wrapped every
            // sample, so i overshoots by at most a few frames and this subtracts
            // once; the loop is a guard against a pathological increment, not the
            // normal path, and never divides.
            do { i -= len; } while (i >= le);
            return i;
        }
        if (i < ls) {
            // Before the first wrap this is genuine pre-loop data. After it, the
            // frame before loopStart is loopEnd-1, and reading the pre-loop tail
            // instead puts a small step in the signal once per loop cycle.
            if (!wrapped_[lane]) return i < 0 ? 0 : i;
            do { i += len; } while (i < ls);
            return i;
        }
        return i;
    }

    if (i < 0) return 0;
    if (i >= n) return n > 0 ? n - 1 : 0;
    return i;
}

// ---------------------------------------------------------------------------
// Pass 1: interpolate one lane into srcL_/srcR_. A gather by nature.
// ---------------------------------------------------------------------------
template <int Lanes>
void VoiceGroup<Lanes>::fillLane(int lane, int len) noexcept {
    const std::int16_t* const d0 = data0_[lane];
    const std::int16_t* const d1 = data1_[lane];
    const bool stereo = stereo_[lane];
    const std::uint64_t inc = inc_[lane];
    const std::int64_t end = static_cast<std::int64_t>(looping_[lane] ? loopEnd_[lane]
                                                                     : frames_[lane]);

    for (int n = 0; n < len; ++n) {
        const std::int64_t pos = static_cast<std::int64_t>(phase_[lane] >> 32);

        if (!looping_[lane] && pos >= end && !ended_[lane]) {
            // A one-shot has run off its last frame. Do NOT jump to zero: the final
            // frame can be anywhere in the waveform, and a jump from it to silence
            // is a click. tapIndex() clamps reads to the last frame, so holding the
            // position and handing the envelope a short fade takes the level down
            // from wherever the waveform ended. Most E-MU samples end on or near
            // zero (Sine A2's last frame is exactly 0) and for those the fade is
            // inaudible either way; the ones that do not are why it is here.
            ended_[lane] = true;
            env_.fadeOut(lane, kOneShotTailSeconds);
        }

        const float t = static_cast<float>(
                            static_cast<std::uint32_t>(phase_[lane] & kFracMask))
                        * (1.0f / 4294967296.0f);

        const std::int64_t im1 = tapIndex(lane, pos - 1);
        const std::int64_t i0  = tapIndex(lane, pos);
        const std::int64_t ip1 = tapIndex(lane, pos + 1);
        const std::int64_t ip2 = tapIndex(lane, pos + 2);

        srcL_[lane][n] = hermite(static_cast<float>(d0[im1]) * kInt16Scale,
                                 static_cast<float>(d0[i0])  * kInt16Scale,
                                 static_cast<float>(d0[ip1]) * kInt16Scale,
                                 static_cast<float>(d0[ip2]) * kInt16Scale, t);
        srcR_[lane][n] = stereo
                             ? hermite(static_cast<float>(d1[im1]) * kInt16Scale,
                                       static_cast<float>(d1[i0])  * kInt16Scale,
                                       static_cast<float>(d1[ip1]) * kInt16Scale,
                                       static_cast<float>(d1[ip2]) * kInt16Scale, t)
                             : srcL_[lane][n];

        phase_[lane] += inc;
        if (looping_[lane]
            && static_cast<std::int64_t>(phase_[lane] >> 32) >= end) {
            const std::uint64_t lenQ =
                static_cast<std::uint64_t>(loopEnd_[lane] - loopStart_[lane]) << 32;
            do { phase_[lane] -= lenQ; } while (static_cast<std::int64_t>(phase_[lane] >> 32)
                                                >= end);
            wrapped_[lane] = true;
            ++wraps_[lane];
        }
    }
}

// ---------------------------------------------------------------------------
// The filter, between the two passes, in place, on the block pass 1 produced.
// ---------------------------------------------------------------------------
template <int Lanes>
void VoiceGroup<Lanes>::filterChunk(int len) noexcept {
    int filtered = 0;
    bool stereoAny = false;

    for (int l = 0; l < Lanes; ++l) {
        if (laneModel_[l] > 0) {
            filtPtrL_[l] = srcL_[l];
            filtPtrR_[l] = srcR_[l];
            stereoAny = stereoAny || stereo_[l];
            ++filtered;
        } else {
            // Bypassed: the filter is one bank across all lanes and does not skip, so
            // this lane is pointed at scratch and its real buffers are left exactly
            // as pass 1 wrote them. Zeroed first so the bank sees a defined input.
            for (int n = 0; n < len; ++n) bypass_[l][n] = 0.0f;
            filtPtrL_[l] = bypass_[l];
            filtPtrR_[l] = bypass_[l];
        }
    }

    if (filtered == 0) return;

    filtL_.process(filtPtrL_, filtPtrL_, len);

    if (stereoAny) {
        // Some lane in this group really is two channels. The right bank is
        // configured identically to the left, so a stereo lane's two channels are the
        // same filter with two states.
        filtR_.process(filtPtrR_, filtPtrR_, len);
    }

    // A mono lane's right channel is its filtered left channel, always — never the
    // right bank's output. Pass 1 made srcR a copy of srcL for a mono lane, and the
    // filter has just moved srcL out from under it, so the copy is renewed here. It
    // also means the right bank's state is invisible to every mono voice, which is
    // what makes "only run it when some lane is stereo" safe rather than a race
    // between a cold bank and a warm one.
    for (int l = 0; l < Lanes; ++l) {
        if (laneModel_[l] > 0 && !stereo_[l])
            for (int n = 0; n < len; ++n) srcR_[l][n] = srcL_[l][n];
    }

    guardFinite(len);
}

// ---------------------------------------------------------------------------
// Finiteness. Checked on EVERY chunk of every render, for every filtered lane, not
// at one probe point: docs/11 grades a NaN in the audio path with a crash, because
// that is what it sounds like. A 12-pole bank at high Q is the only thing in this
// file that can produce one, so this runs with the filter and not without it — the
// sample data is int16 and the envelope is bounded by construction.
//
// Summing |x| over the chunk and testing the sum once per lane is what makes this
// affordable: NaN and infinity both propagate through addition, so one test catches
// anything anywhere in the chunk for 2*kChunk adds instead of 2*kChunk branches.
// ---------------------------------------------------------------------------
template <int Lanes>
void VoiceGroup<Lanes>::guardFinite(int len) noexcept {
    for (int l = 0; l < Lanes; ++l) {
        if (laneModel_[l] <= 0) continue;

        float sum = 0.0f;
        for (int n = 0; n < len; ++n) sum += std::fabs(srcL_[l][n]) + std::fabs(srcR_[l][n]);
        if (std::isfinite(sum)) continue;

        // Silence for this chunk and a clean filter for the next one. The note stays
        // alive and its envelope keeps running: a dropped voice is a stuck note
        // waiting to happen, and docs/11 grades that with a crash too.
        ++filterFaults_;
        for (int n = 0; n < len; ++n) { srcL_[l][n] = 0.0f; srcR_[l][n] = 0.0f; }
        // noteOn() zeroes the lane's section states and rebuilds its coefficients from
        // the model it latched — the same call start() makes, so nothing here is on a
        // path the audio thread does not already take.
        // The lane's OWN latched Q and its current morph position, not the group's live pair:
        // rebuilding a voice from whatever the player has since moved the filter page to is a
        // second, quieter way for a preset to be handed settings it never asked for.
        filtL_.noteOn(l, laneModel_[l], laneQ01_[l], laneFreq01_[l]);
        filtR_.noteOn(l, laneModel_[l], laneQ01_[l], laneFreq01_[l]);
    }
}

// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// The modulation update. Once per chunk == once per filter control block.
// ---------------------------------------------------------------------------
template <int Lanes>
void VoiceGroup<Lanes>::updateModulation(int len) noexcept {
    // Advance the sources. The two modulation envelopes and the amplitude envelope all run
    // `EnvelopeBank<Lanes>::process`, which vectorises across lanes; the LFOs advance by the
    // chunk length in one step each. Only the value at the chunk boundary is read, because the
    // matrix runs per block.
    filtEnv_.process(modEnvPtrF_, len);
    auxEnv_.process(modEnvPtrA_, len);
    lfo1_.advance(len);
    lfo2_.advance(len);

    for (int l = 0; l < Lanes; ++l) {
        if (program_[l] == nullptr) continue;
        // The amplitude envelope's level is read from its own buffer, which `renderChunk` fills
        // after this returns; `env_.level()` is still last block's value at this point, which is
        // the correct one-block-latency reading for a control signal and is what the hardware's
        // own block-rate matrix does.
        mod_.setPolarityGroup(l, ModSource::VolEnvPlus, env_.level(l));
        mod_.setPolarityGroup(l, ModSource::FilEnvPlus, filtEnv_.level(l));
        mod_.setPolarityGroup(l, ModSource::AuxEnvPlus, auxEnv_.level(l));
        mod_.setBipolarGroup(l, ModSource::Lfo1Plus, lfo1_.value(l));
        mod_.setBipolarGroup(l, ModSource::Lfo2Plus, lfo2_.value(l));
    }

    mod_.updateBlock();

    // THE MATRIX VALUE PLUS THE MACRO KNOBS. Every read below goes through this instead of
    // `mod_.value` directly, so a macro lands on every layer of the patch at once and does not
    // have to find a free patch cord to do it. A preset with all 24 cords patched still answers
    // the knobs, which is the whole point of a macro being a macro.
    const auto modv = [&](int lane, ModDest dest) noexcept {
        const float m = mod_.value(lane, dest);
        const float* macro = macroOffsets_[lane];
        return macro != nullptr ? m + macro[static_cast<std::size_t>(dest)] : m;
    };

    for (int l = 0; l < Lanes; ++l) {
        if (program_[l] == nullptr) continue;

        // --- pitch -------------------------------------------------------------------------
        // `kPitchSemitonesAtFullScale` comes from the manual's own PatchCord Amount Chart; Fine
        // Pitch is in cents. Guarded, because exp2 is the one transcendental on this path.
        const float semis = modv(l, ModDest::Pitch) * modscale::kPitchSemitonesAtFullScale
                          + modv(l, ModDest::FinePitch)
                                * modscale::kFinePitchCentsAtFullScale * 0.01f;
        if (semis != 0.0f && baseInc_[l] != 0) {
            double ratio = std::exp2(static_cast<double>(semis) / 12.0);
            if (!(ratio > 0.0)) ratio = 1.0;
            double scaled = static_cast<double>(baseInc_[l]) * ratio;
            const double ceiling = kMaxPlaybackRatio * kPhaseOne;
            if (scaled > ceiling) scaled = ceiling;
            inc_[l] = static_cast<std::uint64_t>(scaled + 0.5);
            if (inc_[l] == 0) inc_[l] = 1;
        } else {
            inc_[l] = baseInc_[l];
        }

        // --- filter frequency: THE MORPH AXIS, and the one live filter control ---------------
        const float freqMod = modv(l, ModDest::FilterFreq);
        const float freq = clampf(baseFreq01_[l] + freqMod * modscale::kFilterFreqSpanAtFullScale,
                                  0.0f, 1.0f);
        laneFreq01_[l] = freq;
        if (laneModel_[l] > 0) {
            filtL_.setFreq01(l, freq);
            filtR_.setFreq01(l, freq);
        }

        // --- amplifier ----------------------------------------------------------------------
        const float volMod = modv(l, ModDest::AmpVolume);
        const float panMod = modv(l, ModDest::AmpPan);
        float gain = baseGain_[l];
        if (volMod != 0.0f)
            gain *= clampf(1.0f + volMod * modscale::kAmpVolumeGainOffsetAtFullScale,
                           0.0f, modscale::kAmpVolumeGainCeiling);
        const float pan = basePan_[l] + panMod * modscale::kAmpPanUnitsAtFullScale;
        if (pan != 0.0f) {
            float pl = 1.0f, pr = 1.0f;
            panGains(pan, pl, pr);
            // Equal-power pan is 0.707 at centre; scaled back up so a centred voice is unity and
            // panning costs nothing in level, which is what the hardware's own centre does.
            gainL_[l] = gain * pl * 1.41421356f;
            gainR_[l] = gain * pr * 1.41421356f;
        } else {
            gainL_[l] = gain;
            gainR_[l] = gain;
        }

        // --- LFO rates ------------------------------------------------------------------------
        // The cord moves the hardware's rate INDEX, not the frequency: the index-to-Hz curve is
        // exponential, so a fixed amount has to mean a fixed interval at both ends of the range.
        const float r1 = modv(l, ModDest::Lfo1Rate);
        if (r1 != 0.0f)
            lfo1_.setRateHz(l, lfoRateFromIndex(baseLfoIndex_[0][l]
                                                + r1 * modscale::kLfoRateIndexAtFullScale));
        const float r2 = modv(l, ModDest::Lfo2Rate);
        if (r2 != 0.0f)
            lfo2_.setRateHz(l, lfoRateFromIndex(baseLfoIndex_[1][l]
                                                + r2 * modscale::kLfoRateIndexAtFullScale));
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::renderChunk(int len) noexcept {
    // Modulation first: it moves the playback increment, the filter frequency and the lane gains
    // that the two passes below are about to use. A group with no modulated voice does none of
    // this and renders exactly as it did before the matrix existed.
    if (anyModulated_) updateModulation(len);

    for (int l = 0; l < Lanes; ++l) {
        if (!active_[l] || silent_[l]) {
            for (int n = 0; n < len; ++n) { srcL_[l][n] = 0.0f; srcR_[l][n] = 0.0f; }
            continue;
        }
        fillLane(l, len);
    }

    // The voice filter: ZPlaneVoiceFilter<Lanes>::process() takes exactly this
    // lane-pointer block, in place, and kChunk == its kControlBlock.
    filterChunk(len);

    env_.process(envPtr_, len);
}

template <int Lanes>
void VoiceGroup<Lanes>::addToBus(float* left, float* right, int numSamples) noexcept {
    if (!anyActive()) return;

    // FTZ/DAZ for the whole render, restored on scope exit. ZPlaneVoiceFilter sets it
    // for its own process() already; setting it here as well covers the interpolator,
    // the envelope multiply and the bus accumulate, which is where a 12-pole tail at
    // high Q leaves subnormals once the envelope has taken the signal far enough down.
    // docs/11: "One denormal storm mid-set is indistinguishable from a crash."
    ScopedFlushDenormals flush;

    int done = 0;
    while (done < numSamples) {
        const int len = (numSamples - done) < kChunk ? (numSamples - done) : kChunk;
        renderChunk(len);

        // Pass 2: lanes inner, branch-free, vectorises across lanes.
        for (int n = 0; n < len; ++n) {
            float sumL = 0.0f;
            float sumR = 0.0f;
            for (int l = 0; l < Lanes; ++l) {
                const float e = envBuf_[l][n];
                sumL += srcL_[l][n] * e * gainL_[l];
                sumR += srcR_[l][n] * e * gainR_[l];
            }
            left[done + n]  += scrubDenormal(sumL);
            right[done + n] += scrubDenormal(sumR);
        }

        done += len;

        for (int l = 0; l < Lanes; ++l)
            if (active_[l] && !env_.active(l)) retire(l);
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::addToBuses(float* const* busL, float* const* busR, int numBuses,
                                   int numSamples) noexcept {
    if (!anyActive() || numBuses <= 0) return;

    // Every ACTIVE lane on one bus is the ordinary case: a single-part session, a
    // single-output host layout, or simply four voices of the same part. Take the same
    // accumulate addToBus() takes, so the common path keeps its measured cost and the
    // scatter below is only paid when a group genuinely straddles buses.
    int uniform = -1;
    for (int l = 0; l < Lanes; ++l) {
        if (!active_[l]) continue;
        const int b = laneBus_[l] < numBuses ? laneBus_[l] : 0;
        if (uniform < 0) uniform = b;
        else if (uniform != b) { uniform = -1; break; }
    }
    if (uniform >= 0) {
        addToBus(busL[uniform], busR[uniform], numSamples);
        return;
    }

    ScopedFlushDenormals flush;

    int done = 0;
    while (done < numSamples) {
        const int len = (numSamples - done) < kChunk ? (numSamples - done) : kChunk;
        renderChunk(len);

        for (int n = 0; n < len; ++n) {
            float sumL[kNumBuses] = {};
            float sumR[kNumBuses] = {};
            for (int l = 0; l < Lanes; ++l) {
                const float e = envBuf_[l][n];
                const int   b = laneBus_[l] < numBuses ? laneBus_[l] : 0;
                sumL[b] += srcL_[l][n] * e * gainL_[l];
                sumR[b] += srcR_[l][n] * e * gainR_[l];
            }
            for (int b = 0; b < numBuses && b < kNumBuses; ++b) {
                busL[b][done + n] += scrubDenormal(sumL[b]);
                busR[b][done + n] += scrubDenormal(sumR[b]);
            }
        }

        done += len;

        for (int l = 0; l < Lanes; ++l)
            if (active_[l] && !env_.active(l)) retire(l);
    }
}

template class VoiceGroup<1>;
template class VoiceGroup<4>;

}  // namespace proteus
