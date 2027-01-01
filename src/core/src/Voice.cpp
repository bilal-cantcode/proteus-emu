#include "proteus/Voice.h"

#include <cmath>

#include "proteus/PresetParams.h"   // noteValueBeats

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
    rng_ = kRngSeed;      // the same notes after a reset are the same sound
}

// ---------------------------------------------------------------------------
// Filter parameters. Model and Q are stored and latched by the next note-on; Freq
// goes straight through to both banks for every lane.
// ---------------------------------------------------------------------------
template <int Lanes>
void VoiceGroup<Lanes>::setFilterType(int modelIndex) noexcept {
    filterType_ = (modelIndex < 0 || modelIndex > kNumFilterTypes) ? 0 : modelIndex;
}

template <int Lanes>
void VoiceGroup<Lanes>::setFilterQ01(float q01) noexcept {
    if (!(q01 > 0.0f)) q01 = 0.0f;              // also catches NaN
    filterQ01_ = q01 > 1.0f ? 1.0f : q01;
}

template <int Lanes>
void VoiceGroup<Lanes>::setFilterFreq01(float freq01) noexcept {
    if (!(freq01 > 0.0f)) freq01 = 0.0f;        // also catches NaN
    if (freq01 > 1.0f) freq01 = 1.0f;
    filterFreq01_ = freq01;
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
    waitSamples_[lane] = 0;
    keyUpWaiting_[lane] = false;
    glideAt_[lane] = glideLength_[lane] = 0;
    sample_[lane]      = nullptr;
    editGain_[lane]    = 1.0f;
    cordsEdited_[lane] = false;
    lfoRateMoved_[0][lane] = lfoRateMoved_[1][lane] = false;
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

    usesClock_[lane] = usesTriggers_[lane] = false;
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
    silent_[lane] = !bindSample(lane, sample, rootKey, note);
    env_.noteOn(lane, envShape);
}

template <int Lanes>
bool VoiceGroup<Lanes>::bindSample(int lane, const SampleRef* sample, std::uint8_t rootKey,
                                   std::uint8_t note) noexcept {
    sample_[lane] = sample;
    if (sample == nullptr || !sample->valid() || sample->sampleRate == 0) return false;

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
    return true;
}

template <int Lanes>
void VoiceGroup<Lanes>::applyLayerTuning(int lane, std::uint8_t rootKey, std::uint8_t note) noexcept {
    const LayerProgram& program = *program_[lane];
    // Transpose moves the keyboard, so a layer the keyboard does not control ignores it, along with the
    // key. Coarse and fine tune the sample itself and always apply.
    const double keyboard = program.nonTranspose
                                ? static_cast<double>(rootKey) - static_cast<double>(note)
                                : static_cast<double>(program.transposeSemis);
    const double detune = keyboard + static_cast<double>(program.coarseTuneSemis)
                        + static_cast<double>(program.fineTuneCents) / 100.0
                        + (edits_[lane] != nullptr ? static_cast<double>(edits_[lane]->coarseSemis) : 0.0);
    if (detune == 0.0 || baseInc_[lane] == 0) return;
    double ratio = std::exp2(detune / 12.0);
    if (!(ratio > 0.0)) ratio = 1.0;
    double scaled = static_cast<double>(baseInc_[lane]) * ratio;
    const double ceiling = kMaxPlaybackRatio * kPhaseOne;
    if (scaled > ceiling) scaled = ceiling;
    baseInc_[lane] = static_cast<std::uint64_t>(scaled + 0.5);
    if (baseInc_[lane] == 0) baseInc_[lane] = 1;
    inc_[lane] = baseInc_[lane];
}

template <int Lanes>
void VoiceGroup<Lanes>::startGlide(int lane, float fromSemitones) noexcept {
    glideAt_[lane] = glideLength_[lane] = 0;
    glideFrom_[lane] = fromSemitones;
    if (program_[lane] == nullptr || fromSemitones == 0.0f || program_[lane]->nonTranspose) return;
    float perOctave = program_[lane]->glideSecondsPerOctave;
    if (const float mod = cordSum(lane, ModDest::Glide); mod != 0.0f)
        perOctave = glideSecondsFromRate(glideRateFromSeconds(perOctave) + 127.0f * mod);
    const double samples = static_cast<double>(perOctave) * std::fabs(static_cast<double>(fromSemitones))
                         / 12.0 * sampleRate_;
    glideLength_[lane] = static_cast<int>(samples < 1.0e9 ? samples : 1.0e9);
}

template <int Lanes>
void VoiceGroup<Lanes>::legato(int lane, const SampleRef* sample, std::uint8_t rootKey,
                               std::uint8_t note, bool glide) noexcept {
    if (!active_[lane] || program_[lane] == nullptr) return;
    const float from = soundingKey(lane) - static_cast<float>(note);
    const bool  same = sample == sample_[lane] && looping_[lane];
    const std::uint64_t phase = phase_[lane];
    const bool wrapped = wrapped_[lane];

    silent_[lane]  = !bindSample(lane, sample, rootKey, note);
    ended_[lane]   = false;
    wrapped_[lane] = false;
    if (same) { phase_[lane] = phase; wrapped_[lane] = wrapped; }
    else if (looping_[lane]) phase_[lane] = static_cast<std::uint64_t>(loopStart_[lane]) << 32;
    applyLayerTuning(lane, rootKey, note);

    noteNumber_[lane] = note;
    mod_.setPolarityGroup(lane, ModSource::KeyPlus, static_cast<float>(note) * (1.0f / 127.0f));
    startGlide(lane, glide ? from : 0.0f);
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

    // THE LAYER'S OWN FILTER, always. Type and Q latch for this note; Freq is the live axis.
    // The engine-wide filter below is only for voices with no program, so it is put back after.
    const int   savedType = filterType_;
    const float savedQ    = filterQ01_;
    const float savedFreq = filterFreq01_;

    const LayerEdits*       edits = edits_[lane];
    const PerformanceEdits* all   = allEdits_[lane];
    const FilterTypeInfo type = filterTypeForCode(program->filterTypeCode);
    filterType_   = type.modelIndex;            // 0 for bypass
    filterQ01_    = program->filterQ01;
    filterFreq01_ = program->filterFreq01;
    if (edits != nullptr) {
        if (edits->filterType > 0) filterType_ = edits->filterType;
        filterQ01_ = clampf(filterQ01_ + edits->filterQ01, 0.0f, 1.0f);
    }
    // A layer with no filter and a player closing the cutoff: give them one to close.
    if (filterType_ == 0) {
        bool wantsOne = all != nullptr && all->filterEnvAmount < 0.0f;
        if (edits != nullptr) {
            wantsOne = wantsOne || edits->filterFreq01 < 0.0f || edits->filterEnvAmount < 0.0f;
            if (edits->anyCord)
                for (const CordEdit& c : edits->cord)
                    wantsOne = wantsOne || c.dest == static_cast<int>(ModDest::FilterFreq);
        }
        if (wantsOne) filterType_ = 2;   // Classic
    }
    const float presetFreq01 = filterFreq01_;

    // The amplitude envelope is the preset's volume envelope; the layer's own volume and the
    // engine's headroom multiply into the gain.
    // A layer that rises from the floor gets its whole level in `updateModulation`.
    // One the player switched on from the floor has no level of its own to go back to, so it gets 0 dB.
    const bool raised = edits != nullptr && edits->enable > 0 && program->volumeDb <= -96.0f;
    const float layerGain = program->risesFromSilence || raised ? 1.0f : dbToGain(program->volumeDb);
    start(lane, sample, rootKey, note, extraGain * layerGain,
          program->hasVolumeEnvelope ? program->env[static_cast<int>(ProgramEnv::Volume)]
                                     : fallbackEnv);
    velocity01_[lane] = static_cast<float>(velocity) * (1.0f / 127.0f);

    filterType_   = savedType;
    filterQ01_    = savedQ;
    filterFreq01_ = savedFreq;

    baseFreq01_[lane] = presetFreq01;
    laneFreq01_[lane] = presetFreq01;
    basePan_[lane]    = static_cast<float>(program->pan) + panTrim_[lane];

    program_[lane]     = program;
    applyLayerTuning(lane, rootKey, note);
    fallbackEnv_[lane] = fallbackEnv;
    editGain_[lane]    = edits != nullptr ? (edits->enable < 0 ? 0.0f : edits->gain) : 1.0f;
    anyModulated_      = true;

    const float stored = program->startDelayDivision > 0
                             ? static_cast<float>(noteValueBeats(program->startDelayDivision) * beatSeconds_)
                             : program->startDelaySeconds;
    const float wait = stored + (edits != nullptr ? edits->startDelaySeconds : 0.0f);
    if (wait > 0.0f) {
        waitSamples_[lane] = static_cast<int>(static_cast<double>(wait) * sampleRate_);
        env_.arm(lane);
        return;
    }
    beginSounding(lane);
}

template <int Lanes>
void VoiceGroup<Lanes>::beginSounding(int lane) noexcept {
    const LayerProgram& program = *program_[lane];
    const LayerEdits*   edits   = edits_[lane];
    waitSamples_[lane] = 0;

    for (int n = 0; n < 2; ++n) {
        LfoSettings s = program.lfo[n];
        if (s.rateDivision > 0)
            s.rateHz = static_cast<float>(1.0 / (noteValueBeats(s.rateDivision) * beatSeconds_));
        if (s.delayDivision > 0)
            s.delaySeconds = static_cast<float>(noteValueBeats(s.delayDivision) * beatSeconds_);
        baseLfoHz_[n][lane]    = s.rateHz;
        baseLfoIndex_[n][lane] = lfoIndexFromRate(s.rateHz);
        if (edits != nullptr) {
            const auto& e = edits->lfo[n];
            if (e.shape >= 0) s.shapeIndex = static_cast<std::uint8_t>(e.shape);
            s.delaySeconds += e.delaySeconds;
            s.variation = clampf(s.variation + e.variation, 0.0f, 1.0f);
        }
        (n == 0 ? lfo1_ : lfo2_).noteOn(lane, s);
    }

    applyNoteOnModulation(lane, program);
    startGlide(lane, glideFrom_[lane]);

    // The envelopes start LAST, because their rates are modulation destinations: "Attack" and
    // "Dcy/Rls" are knobs on most factory presets and velocity into attack is common.
    env_.noteOn(lane, shapeFor(lane, program, 0));
    filtEnv_.noteOn(lane, shapeFor(lane, program, 1));
    auxEnv_.noteOn(lane, shapeFor(lane, program, 2));
}

template <int Lanes>
float VoiceGroup<Lanes>::cordSum(int lane, ModDest dest) const noexcept {
    float sum = 0.0f;
    for (std::size_t i = 0; i < mod_.cordCount(lane); ++i) {
        const ModCord& c = mod_.cord(lane, i);
        if (c.dest == dest && c.source != ModSource::Off)
            sum += mod_.sourceValue(lane, c.source) * mod_.effectiveAmount(lane, i);
    }
    return sum;
}

template <int Lanes>
EnvShape VoiceGroup<Lanes>::shapeFor(int lane, const LayerProgram& program,
                                     int slot) const noexcept {
    // A layer whose volume envelope did not read plays the engine's. Its page shows the parameter
    // defaults, so those are the rates a turn of the knob moves from.
    static constexpr float kStockRates[kEnvSegments] = { 0.0f, 0.0f, 0.503937f, 0.0f, 0.251969f, 0.0f };
    const bool   stock = slot == 0 && !program.hasVolumeEnvelope;
    const float* rates = stock ? kStockRates : program.envRate01[slot];
    EnvShape shape = stock ? fallbackEnv_[lane] : program.env[slot];

    static constexpr ModDest kRates[3][4] = {
        { ModDest::VolEnvRates, ModDest::VolEnvAttack, ModDest::VolEnvDecay, ModDest::VolEnvRelease },
        { ModDest::FilEnvRates, ModDest::FilEnvAttack, ModDest::FilEnvDecay, ModDest::FilEnvRelease },
        { ModDest::AuxEnvRates, ModDest::AuxEnvAttack, ModDest::AuxEnvDecay, ModDest::AuxEnvRelease },
    };
    // The cord moves the RATE, so a positive amount is FASTER and the stored number, where larger
    // is slower, goes down. That is the only reading under which the factory "Attack" knob does
    // anything: it is patched negative, and the attacks it is patched to are mostly already zero.
    const float all = stock ? 0.0f : cordSum(lane, kRates[slot][0]);
    float byStage[3] = {};
    for (int p = 0; p < 3 && !stock; ++p) byStage[p] = all + cordSum(lane, kRates[slot][p + 1]);

    // The layer's own page and the performance strip, added together.
    float edit[5] = {};
    for (int k = 0; k < 5; ++k) {
        if (edits_[lane] != nullptr) edit[k] += edits_[lane]->env[slot][k];
        if (allEdits_[lane] != nullptr && slot < 2) edit[k] += allEdits_[lane]->env[slot][k];
    }
    // Which of attack, hold, decay, sustain, release the player's knob moves each stage by. Decay
    // and Release each cover both of their stages: many presets do all their decaying in the second.
    static constexpr int kEditFor[kEnvSegments] = { 0, 1, 2, 2, 4, 4 };

    for (int s = 0; s < kEnvSegments; ++s) {
        const float moved = edit[kEditFor[s]];
        const float shift = moved - byStage[s / 2] * modscale::kEnvRateSpanAtFullScale;
        if (shift == 0.0f) continue;        // exactly the compiled stage, including skipped ones
        // A second stage that holds the first one's level is a skipped stage on the hardware. The
        // player's knob brings back the stage it is named for, and only that one.
        const bool skipped = s > 0 && shape.level[s] == shape.level[s - 1];
        if (skipped && (moved == 0.0f || s == 3 || s == 5)) continue;
        shape.seconds[s] = envTimeFromRate01(clampf(rates[s] + shift, 0.0f, 1.0f));
    }
    if (edit[3] != 0.0f) {
        const float floor = slot == 0 ? 0.0f : -1.0f;
        shape.level[2] = shape.level[3] = clampf(shape.level[3] + edit[3], floor, 1.0f);
        // A decay that was skipped because it went nowhere now has somewhere to go.
        if (shape.seconds[2] == 0.0f && shape.level[2] != shape.level[1])
            shape.seconds[2] = envTimeFromRate01(clampf(rates[2] + edit[2], 0.0f, 1.0f));
    }
    return shape;
}

template <int Lanes>
void VoiceGroup<Lanes>::setClockSources(int lane) noexcept {
    // Octal whole note down to sixteenth, in the order the sources are declared. High for the first half.
    double beats = 32.0;
    for (int i = 0; i < 8; ++i, beats *= 0.5) {
        const double at = beat_ / beats;
        mod_.setSource(lane, static_cast<ModSource>(static_cast<int>(ModSource::ClockOctalWhole) + i),
                       at - std::floor(at) < 0.5 ? 1.0f : 0.0f);
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::fireTriggers(int lane) noexcept {
    for (int t = 0; t < kNumTriggers; ++t) {
        const bool high = cordSum(lane, kTriggers[t]) > 0.0f;
        const bool rose = high && !triggerHigh_[t][lane], fell = !high && triggerHigh_[t][lane];
        triggerHigh_[t][lane] = high;
        const LayerProgram& program = *program_[lane];
        switch (t) {
            case 0: if (rose) { phase_[lane] = 0; wrapped_[lane] = false; } break;
            case 1: if (rose && !env_.released(lane)) filtEnv_.noteOn(lane, shapeFor(lane, program, 1)); break;
            case 2: if (rose && !env_.released(lane)) auxEnv_.noteOn(lane, shapeFor(lane, program, 2)); break;
            case 3: if (fell) lfo1_.retrigger(lane); break;
            case 4: if (fell) lfo2_.retrigger(lane); break;
        }
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::setControllerSources(int lane) noexcept {
    const PartControllers* c = controls_[lane];
    if (c == nullptr) return;
    mod_.setSource(lane, ModSource::PitchWheel, c->pitchWheel);
    mod_.setSource(lane, ModSource::ModWheel, c->modWheel);
    mod_.setSource(lane, ModSource::Pressure, c->pressure);
    mod_.setSource(lane, ModSource::Pedal, c->pedal);
    mod_.setSource(lane, ModSource::MidiVolume, c->volume);
    mod_.setSource(lane, ModSource::MidiPan, c->pan);
    for (int i = 0; i < 3; ++i) {
        mod_.setSource(lane, static_cast<ModSource>(static_cast<int>(ModSource::FootSwitch1) + i), c->foot[i]);
        mod_.setSource(lane, static_cast<ModSource>(static_cast<int>(ModSource::FootSwitchFlipFlop1) + i),
                       c->footFlip[i]);
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::setAuxSources(int lane) noexcept {
    mod_.setPolarityGroup(lane, ModSource::AuxEnvPlus, auxEnv_.level(lane));
    if (edits_[lane] == nullptr || edits_[lane]->auxEnvAmount == 0.0f) return;
    for (ModSource s : { ModSource::AuxEnvPlus, ModSource::AuxEnvBipolar, ModSource::AuxEnvLess })
        mod_.setSource(lane, s, mod_.sourceValue(lane, s) * (1.0f + edits_[lane]->auxEnvAmount));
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
    for (int k = 0; k < kNumRealtimeControllers; ++k)
        mod_.setSource(lane, realtimeControllerSource(k), program.controller01[k]);
    mod_.setSource(lane, ModSource::CrossfadeRandom, nextRandom01());
    mod_.setSource(lane, ModSource::KeyRandom1, 2.0f * nextRandom01() - 1.0f);
    mod_.setSource(lane, ModSource::KeyRandom2, 2.0f * nextRandom01() - 1.0f);
    setControllerSources(lane);
    setClockSources(lane);

    // The envelopes and LFOs are at their starting values, which is what a cord from one of them
    // into a latched destination sees. That is the hardware's behaviour too: a filter envelope
    // patched to Filter Resonance sets the resonance from its level at note-on and no later.
    mod_.setPolarityGroup(lane, ModSource::VolEnvPlus, env_.level(lane));
    mod_.setPolarityGroup(lane, ModSource::FilEnvPlus, filtEnv_.level(lane));
    setAuxSources(lane);
    mod_.setBipolarGroup(lane, ModSource::Lfo1Plus, lfo1_.value(lane));
    mod_.setBipolarGroup(lane, ModSource::Lfo2Plus, lfo2_.value(lane));

    const LayerEdits* edits = edits_[lane];
    if (edits != nullptr && edits->anyCord) {
        LayerCords cords = program.cords;
        if (cords.count < static_cast<std::size_t>(kUserCordCount))
            cords.count = static_cast<std::size_t>(kUserCordCount);
        for (int k = 0; k < kUserCordCount; ++k)
            cords.cord[k] = editedCord(program.cords.cord[k], edits->cord[k]);
        mod_.noteOn(lane, cords);
        cordsEdited_[lane] = true;
    } else {
        mod_.noteOn(lane, program.cords);
    }

    usesClock_[lane] = usesTriggers_[lane] = false;
    for (std::size_t i = 0; i < mod_.cordCount(lane); ++i) {
        const ModCord& c = mod_.cord(lane, i);
        usesClock_[lane] = usesClock_[lane] || (c.source >= ModSource::ClockOctalWhole
                                                && c.source <= ModSource::ClockSixteenth);
        for (const ModDest t : kTriggers) usesTriggers_[lane] = usesTriggers_[lane] || c.dest == t;
    }
    // Whatever is high already has just happened: it is the note starting.
    for (int t = 0; t < kNumTriggers; ++t)
        triggerHigh_[t][lane] = usesTriggers_[lane] && cordSum(lane, kTriggers[t]) > 0.0f;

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

    // SAMPLE START is the other note-on destination the manual marks: an offset on top of the layer's
    // own, in the manual's 0..127 Sound Start Offset units. It moves the phase the voice begins at.
    const float startMod = program.startOffset01
                         + mod_.latchedValue(lane, ModDest::SampleStart)
                               * (modscale::kSampleStartUnitsAtFullScale / 127.0f);
    if (startMod > 0.0f && frames_[lane] > 0) {
        const double frac = static_cast<double>(startMod);
        const double offset = frac * static_cast<double>(frames_[lane]);
        if (offset > 0.0 && offset < static_cast<double>(frames_[lane]))
            phase_[lane] = static_cast<std::uint64_t>(offset) << 32;
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::release(int lane) noexcept {
    if (!active_[lane]) return;
    // The key came up during the layer's start delay. The note still plays, on time, and releases as
    // soon as it starts. ASSUMED: the manual does not say, and the other reading loses the delayed
    // layer of every short note, which is how arpeggios and echo presets are played.
    if (waitSamples_[lane] > 0 && env_.stage(lane) == EnvStage::Sustain) {
        keyUpWaiting_[lane] = true;
        return;
    }
    env_.noteOff(lane);
    // All three have release stages. The filter and auxiliary ones used to sit at their sustain level
    // until the voice ended, so a programmed filter release was never heard.
    filtEnv_.noteOff(lane);
    auxEnv_.noteOff(lane);
    mod_.setSource(lane, ModSource::Gate, 0.0f);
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
        setAuxSources(l);
        mod_.setBipolarGroup(l, ModSource::Lfo1Plus, lfo1_.value(l));
        mod_.setBipolarGroup(l, ModSource::Lfo2Plus, lfo2_.value(l));
        const float noise = 2.0f * nextRandom01() - 1.0f;
        mod_.setSource(l, ModSource::White, noise);
        mod_.setSource(l, ModSource::Pink, 0.95f * mod_.sourceValue(l, ModSource::Pink)
                                               + 0.3f * noise);
        setControllerSources(l);
        mod_.setSource(l, ModSource::KeyGlide, soundingKey(l) * (1.0f / 127.0f));
        if (usesClock_[l]) setClockSources(l);
    }

    // The patch-cord page's amounts, under a held note.
    for (int l = 0; l < Lanes; ++l) {
        const LayerEdits* e = edits_[l];
        const bool edited = e != nullptr && e->anyCord;
        if (program_[l] == nullptr || waitSamples_[l] > 0 || (!edited && !cordsEdited_[l])) continue;
        for (int k = 0; k < kUserCordCount; ++k) {
            const ModCord& stored = program_[l]->cords.cord[k];
            mod_.setCordAmount(l, static_cast<std::size_t>(k),
                               edited ? editedCord(stored, e->cord[k]).amount01 : stored.amount01);
        }
        cordsEdited_[l] = edited;
    }

    mod_.updateBlock();
    for (int l = 0; l < Lanes; ++l)
        if (usesTriggers_[l] && waitSamples_[l] <= 0 && program_[l] != nullptr) fireTriggers(l);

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
        // The pitch wheel's own range is a layer setting and is wired whether or not a cord is.
        // -1 in the record means "the master setting", which is two semitones.
        const float wheel  = controls_[l] != nullptr ? controls_[l]->pitchWheel : 0.0f;
        const float stored = wheel < 0.0f ? program_[l]->pitchBendDownSemis : program_[l]->pitchBendSemis;
        const float bendSemis = wheel * (stored < 0.0f ? 2.0f : stored);
        const float semis = modv(l, ModDest::Pitch) * modscale::kPitchSemitonesAtFullScale
                          + modv(l, ModDest::FinePitch)
                                * modscale::kFinePitchCentsAtFullScale * 0.01f
                          + bendSemis
                          + (edits_[l] != nullptr ? edits_[l]->fineCents * 0.01f : 0.0f)
                          + glideOffset(l);
        if (glideLength_[l] > 0 && waitSamples_[l] <= 0) {
            glideAt_[l] += len;
            if (glideAt_[l] >= glideLength_[l]) glideAt_[l] = glideLength_[l] = 0;
        }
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
        float freqSum = baseFreq01_[l]
                      + modv(l, ModDest::FilterFreq) * modscale::kFilterFreqSpanAtFullScale;
        const LayerEdits* e = edits_[l];
        float envDepth = allEdits_[l] != nullptr ? allEdits_[l]->filterEnvAmount : 0.0f;
        if (e != nullptr) {
            // Turning the cutoff DOWN starts from what is heard. A layer whose stored cutoff plus
            // its filter knob comes to more than fully open would otherwise eat the first part of
            // the turn and the control would feel dead.
            if (e->filterFreq01 < 0.0f && freqSum > 1.0f) freqSum = 1.0f;
            freqSum += e->filterFreq01;
            envDepth += e->filterEnvAmount;
        }
        freqSum += envDepth * filtEnv_.level(l);
        const float freq = clampf(freqSum, 0.0f, 1.0f);
        laneFreq01_[l] = freq;
        if (laneModel_[l] > 0) {
            filtL_.setFreq01(l, freq);
            filtR_.setFreq01(l, freq);
        }

        // --- amplifier ----------------------------------------------------------------------
        const float volMod = modv(l, ModDest::AmpVolume);
        const float panMod = modv(l, ModDest::AmpPan);
        float gain = baseGain_[l];
        if (program_[l]->risesFromSilence)
            gain *= dbToGain(clampf(program_[l]->volumeDb + 96.0f * volMod, -96.0f, 10.0f));
        else if (volMod != 0.0f)
            gain *= clampf(1.0f + volMod * modscale::kAmpVolumeGainOffsetAtFullScale,
                           0.0f, modscale::kAmpVolumeGainCeiling);
        // Level and On/Off, ramped over a few milliseconds so a switch does not click.
        const float wanted = e == nullptr ? 1.0f : (e->enable < 0 ? 0.0f : e->gain);
        editGain_[l] += clampf(wanted - editGain_[l], -0.1f, 0.1f);
        gain *= editGain_[l];
        const float pan = basePan_[l] + panMod * modscale::kAmpPanUnitsAtFullScale
                        + (e != nullptr ? e->pan : 0.0f);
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
        for (int n = 0; n < 2; ++n) {
            const float cords = modv(l, n == 0 ? ModDest::Lfo1Rate : ModDest::Lfo2Rate);
            const float knob  = e != nullptr ? e->lfo[n].rateIndex : 0.0f;
            const bool  moved = cords != 0.0f || knob != 0.0f;
            // Back to the preset's own rate once nothing is moving it, or the macro knob's last
            // position would stay in the sound after the knob is centred again.
            if (moved || lfoRateMoved_[n][l])
                (n == 0 ? lfo1_ : lfo2_).setRateHz(
                    l, moved ? lfoRateFromIndex(baseLfoIndex_[n][l] + knob
                                                + cords * modscale::kLfoRateIndexAtFullScale)
                             : baseLfoHz_[n][l]);
            lfoRateMoved_[n][l] = moved;
        }
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::renderChunk(int len) noexcept {
    // Modulation first: it moves the playback increment, the filter frequency and the lane gains
    // that the two passes below are about to use. A group with no modulated voice does none of
    // this and renders exactly as it did before the matrix existed.
    if (anyModulated_) updateModulation(len);

    for (int l = 0; l < Lanes; ++l) {
        // `Sustain` is where `arm` parked it: a steal has moved it on, and then the note must never
        // start. A key-up leaves it there; see `release`.
        if (active_[l] && waitSamples_[l] > 0 && env_.stage(l) == EnvStage::Sustain) {
            // Waiting out the layer's start delay. Counted in chunks, so the note can start up to
            // 0.7 ms late and never early.
            waitSamples_[l] -= len;
            for (int n = 0; n < len; ++n) { srcL_[l][n] = 0.0f; srcR_[l][n] = 0.0f; }
            if (waitSamples_[l] <= 0) {
                beginSounding(l);
                if (keyUpWaiting_[l]) { keyUpWaiting_[l] = false; release(l); }
            }
            continue;
        }
        if (!active_[l] || silent_[l] || waitSamples_[l] > 0) {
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
void VoiceGroup<Lanes>::addToSends(float* const* sends, int at, int len, int numBuses) noexcept {
    for (int l = 0; l < Lanes; ++l) {
        if (!active_[l] || laneSends_[l] == nullptr) continue;
        if (laneBus_[l] != 0 && laneBus_[l] < numBuses) continue;      // out on a Sub: not effected
        for (int i = 0; i < 2; ++i) {
            const float level = laneSends_[l][i];
            if (!(level > 0.0f)) continue;
            const float gl = level * gainL_[l], gr = level * gainR_[l];
            float* const outL = sends[2 * i] + at;
            float* const outR = sends[2 * i + 1] + at;
            for (int n = 0; n < len; ++n) {
                outL[n] += srcL_[l][n] * envBuf_[l][n] * gl;
                outR[n] += srcR_[l][n] * envBuf_[l][n] * gr;
            }
        }
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::addToBus(float* left, float* right, int numSamples,
                                 float* const* sends) noexcept {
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
        if (sends != nullptr) addToSends(sends, done, len, 1);

        done += len;

        for (int l = 0; l < Lanes; ++l)
            if (active_[l] && !env_.active(l)) retire(l);
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::addToBuses(float* const* busL, float* const* busR, int numBuses,
                                   int numSamples, float* const* sends) noexcept {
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
        addToBus(busL[uniform], busR[uniform], numSamples, uniform == 0 ? sends : nullptr);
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
        if (sends != nullptr) addToSends(sends, done, len, numBuses);

        done += len;

        for (int l = 0; l < Lanes; ++l)
            if (active_[l] && !env_.active(l)) retire(l);
    }
}

template class VoiceGroup<1>;
template class VoiceGroup<4>;

}  // namespace proteus
