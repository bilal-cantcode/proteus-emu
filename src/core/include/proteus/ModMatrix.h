// ModMatrix.h — the patch bay. Sources into destinations, summed algebraically, `Lanes` voices
// at a time.
//
// =============================================================================================
// WHY THIS FILE EXISTS
// =============================================================================================
// Until now the engine played a Proteus preset's *samples* with a Proteus preset's *filter* and
// nothing moved. These presets are built on movement: the manual's own description of the
// instrument is "the digital patch bay, with 24 cords per layer (and 12 more cords per preset)
// lets you connect modulation sources to 64 destinations in any imaginable way". A sampler that
// plays the data without the cords sounds like a sampler playing Proteus samples, which is a
// different instrument.
//
// =============================================================================================
// THE HARDWARE'S RULES, AND WHICH ARE STRUCTURAL HERE
// =============================================================================================
//
// 1. DESTINATIONS ARE SUMMING NODES. The manual: "you can connect as many modulation sources as
//    you want to an input (such as Pitch or AmpVol). Modulation sources are simply added
//    algebraically — connecting two knobs, one set to -100 and the other set to +100" cancels.
//    So `apply()` accumulates with `+=` and there is no last-writer-wins anywhere.
//
// 2. FILTER Q IS LATCHED AT NOTE-ON AND CANNOT BE MODULATED CONTINUOUSLY. The manual marks
//    `FiltRes` note-on (as it does `SStart`, the envelope triggers and `KeySust`), `docs/05`
//    states it twice, and `ZPlaneVoiceFilter` has no `setQ()` at all so the DSP cannot get it
//    wrong. This file makes it impossible one level up as well: latched destinations live in a
//    DIFFERENT ARRAY from live ones (`latched_` vs `live_`), `updateBlock()` can only write
//    `live_`, and `noteOn()` is the only thing that writes `latched_`. A latched destination
//    therefore cannot drift under a sounding voice by construction, not by remembering to check.
//    If our Q were continuously modulatable we would be more modulatable than the machine, and
//    wrong in a way nobody could diagnose from the sound.
//
// 3. POLARITY IS PART OF THE SOURCE, NOT THE CORD. The manual gives three forms of most
//    controllers — `Vel +`, `Vel ±`, `Vel <` — and spells out what each does: "+" adds from the
//    current value, "±" centres on zero, "<" subtracts from the current value. They are separate
//    entries in the source list and separate enumerators here, and `applyPolarity()` is the only
//    place the three differ. "In general, < modulation is the proper choice when modulating
//    Volume", which is why the corpus's commonest routing is a "<" one.
//
// =============================================================================================
// SHAPE: WHY THIS IS BATCHED, AND WHAT "BATCHED" HONESTLY MEANS HERE
// =============================================================================================
// `docs/05` measured batched voices at ~4.6% of a Pi 4 core against ~25% one voice at a time, and
// `Voice.h` is built around that. A matrix that forced the engine back to one voice at a time
// would undo it, so this one is `Lanes` wide and interleaved exactly like `SvfSection<Lanes>`,
// `EnvelopeBank<Lanes>` and `ZPlaneVoiceFilter<Lanes>`.
//
// Being honest about the inner loop, the way `Voice.h` is about its pass 1: *evaluating* the
// cords is a sparse scatter (lane L's cord 7 reads source A and writes destination B; lane L+1's
// cord 7 reads source C and writes destination D) and it does not vectorise, nor will it. What
// the layout buys is everything either side of it:
//
//   * sources are produced lane-interleaved by `EnvelopeBank<Lanes>` and `LfoBank<Lanes>`, which
//     do vectorise, and are read from here without a gather;
//   * destinations are written lane-interleaved, so the voice reads `freq01[lane]` out of a
//     contiguous float4 and hands the block straight to the filter;
//   * and the scatter runs ONCE PER CONTROL BLOCK (32 samples), not per sample, so its cost is
//     divided by 32 before it is compared with anything.
//
// That last point is the real budget decision. `ZPlaneVoiceFilter::kControlBlock` is 32 and
// `VoiceGroup::kChunk` is 32, so the filter recomputes its coefficients once per 32 samples and
// ramps between boundaries. A per-sample destination value would be computed 32 times and thrown
// away 31 of them. There is therefore deliberately no per-sample update: `ModRate` has `NoteOn`
// and `Block` and nothing else, and the comment that would say "per sample where appropriate"
// instead says that the appropriate rate for every live destination in this engine is per block.
//
// =============================================================================================
// THE CODE-TO-NAME GAP, AND WHY THIS FILE IS SPLIT IN TWO
// =============================================================================================
// A stored cord is `{source byte, destination byte, amount}`. The manual lists ~64 sources and
// ~64 destinations BY NAME WITH NO NUMBERS, and `docs/12-preset-parameters.md` §13 ranks the
// numbering as the single biggest remaining gap. This file therefore has two halves:
//
//   * `ModSource` / `ModDest` / `ModMatrix` — the engine. Named from the manual, complete, and
//     independent of the numbering. None of it is provisional.
//   * `CordMap` (`CordMap.h`) — the translation from stored byte to enumerator, per entry, with
//     the evidence that justifies it. Entries we have not measured answer `Off`, which routes
//     nothing and is counted, rather than guessing. `docs/13-modulation-matrix.md` has the
//     measurements and the experiment that closes the rest.
//
// Keeping them apart is the whole point: when a unit settles the numbering, one data table
// changes and nothing in the engine does.
//
// Real-time contract (docs/11): no allocation, no locks, no file IO, no exceptions. Everything
// is fixed-size and lives in the object. `noteOn` copies a `LayerCords` (a POD) and does
// arithmetic; `updateBlock` is a bounded loop over at most `kMaxCords` entries per lane.
#pragma once

#include <cstddef>
#include <cstdint>

namespace proteus {

// =============================================================================================
// Sources — the manual's list, in the manual's order
// =============================================================================================
//
// From the Proteus 2000 operation manual's "Modulation Sources" table (p.117) and the XL-7's
// equivalent, which agree. Where the manual writes one line for several polarities ("Velocity
// (+, ±, <)") or a range ("MIDI A-L", and the XL-7's sixteen knobs "shown in the PatchCord menu
// as MIDI A through MIDI P"), that line is expanded here, because a cord selects exactly one.
//
// THE ORDER IS THE MANUAL'S AND IS NOT A CLAIM ABOUT THE STORED NUMBERING. `CordMap` is where a
// byte becomes one of these; nothing here is an index into the file format.
enum class ModSource : std::uint8_t {
    Off = 0,

    // Note-on controllers: one value, sampled when the voice starts.
    KeyPlus, KeyBipolar,
    VelocityPlus, VelocityBipolar, VelocityLess,
    ReleaseVelocity,
    Gate,

    // Performance controllers: continuous.
    Pressure,
    PitchWheel,
    ModWheel,
    Pedal,

    /// The sixteen real-time controller knobs. The Proteus 2000 manual calls them "MIDI A-L";
    /// the XL-7 manual says sixteen knobs "shown in the PatchCord menu as MIDI A through MIDI P",
    /// and a preset carries sixteen controller labels and sixteen initial amounts (E5CL/E5IC), so
    /// sixteen is the count that matches the data. Knob *n* is `MidiA + n`.
    MidiA, MidiB, MidiC, MidiD, MidiE, MidiF, MidiG, MidiH,
    MidiI, MidiJ, MidiK, MidiL, MidiM, MidiN, MidiO, MidiP,

    PresetLagOut,
    PresetRampOut,

    FootSwitch1, FootSwitch2, FootSwitch3,
    FootSwitchFlipFlop1, FootSwitchFlipFlop2, FootSwitchFlipFlop3,

    MidiVolume,   ///< controller 7
    MidiPan,      ///< controller 10
    KeyGlide,

    // The three six-stage envelopes, in the slot order PresetParams proves: Volume, Filter, Aux.
    VolEnvPlus, VolEnvBipolar, VolEnvLess,
    FilEnvPlus, FilEnvBipolar, FilEnvLess,
    AuxEnvPlus, AuxEnvBipolar, AuxEnvLess,

    // The two LFOs. The manual gives these "+" and "±" only — no "<".
    Lfo1Plus, Lfo1Bipolar,
    Lfo2Plus, Lfo2Bipolar,

    White,            ///< white noise
    Pink,             ///< pink noise
    CrossfadeRandom,  ///< "XfdRand", one value per note, for real-time crossfade
    KeyRandom1, KeyRandom2,

    Lag0Sum, Lag1Sum,   ///< summing-amp outputs feeding the lag processors
    Lag0, Lag1,         ///< lag processor outputs

    // "The master tempo clock can be divided and used as a modulation source." Eight divisors,
    // in the manual's order.
    ClockOctalWhole, ClockQuadWhole, ClockDoubleWhole, ClockWhole,
    ClockHalf, ClockQuarter, ClockEighth, ClockSixteenth,

    DC,               ///< a constant. The manual lists it as a source; +1 always.
    SummingAmp,

    // The modulation processors, used as sources (their outputs).
    ProcSwitch, ProcAbsoluteValue, ProcDiode, ProcFlipFlop, ProcQuantizer, ProcGain4x,

    Count
};

inline constexpr std::size_t kNumModSources = static_cast<std::size_t>(ModSource::Count);

/// Knob *n* (0-based), as a source. The sixteen real-time controllers are contiguous on purpose:
/// a preset's controller label *n* and initial amount *n* belong to this source.
[[nodiscard]] inline constexpr ModSource realtimeControllerSource(int knob) noexcept {
    return (knob < 0 || knob > 15)
               ? ModSource::Off
               : static_cast<ModSource>(static_cast<int>(ModSource::MidiA) + knob);
}

inline constexpr int kNumRealtimeControllers = 16;

/// Short name, exactly as the manual's PatchCord screen abbreviates it where it does. Never null.
[[nodiscard]] const char* modSourceName(ModSource s) noexcept;

/// True when the source produces one value at note-on and then holds it: "Note-on modulation
/// sources, such as key, velocity and gate output a single value at note-on time." A cord from
/// one of these into a *live* destination is still legal and still useful — it offsets the
/// destination for that voice's whole life.
[[nodiscard]] bool isNoteOnSource(ModSource s) noexcept;

// =============================================================================================
// Destinations — the manual's list, in the manual's order
// =============================================================================================
enum class ModDest : std::uint8_t {
    Off = 0,

    KeySustain,          ///< note-on
    FinePitch,
    Pitch,
    Glide,
    ChorusAmount,
    SampleStart,         ///< note-on; the manual marks it "SStart ... -note-on"
    SampleLoop,
    SampleRetrigger,

    FilterFreq,          ///< THE MORPH AXIS. One control, not two; see docs/05 and docs/07.
    FilterRes,           ///< note-on; the manual marks it "'FiltRes ... -note-on"

    AmpVolume,
    AmpPan,
    RealtimeCrossfade,

    VolEnvRates,         ///< all six stages at once
    VolEnvAttack, VolEnvDecay, VolEnvRelease,
    FilEnvRates,
    FilEnvAttack, FilEnvDecay, FilEnvRelease, FilEnvTrigger,
    AuxEnvRates,
    AuxEnvAttack, AuxEnvDecay, AuxEnvRelease, AuxEnvTrigger,

    Lfo1Rate, Lfo2Rate,
    Lfo1Trigger, Lfo2Trigger,

    LagIn0, LagIn1,

    // The modulation processors, used as destinations (their inputs).
    ProcSum, ProcSwitch, ProcAbsoluteValue, ProcDiode, ProcQuantize, ProcFlipFlop, ProcGain4x,

    /// "Cord 1-24 Amount" — the destination list's last entry, and the one piece of the stored
    /// numbering that IS settled: see `CordMap.h`. Written out rather than generated so that
    /// `Count` cannot drift from the twenty-four the hardware has.
    Cord1Amount,  Cord2Amount,  Cord3Amount,  Cord4Amount,  Cord5Amount,  Cord6Amount,
    Cord7Amount,  Cord8Amount,  Cord9Amount,  Cord10Amount, Cord11Amount, Cord12Amount,
    Cord13Amount, Cord14Amount, Cord15Amount, Cord16Amount, Cord17Amount, Cord18Amount,
    Cord19Amount, Cord20Amount, Cord21Amount, Cord22Amount, Cord23Amount, Cord24Amount,

    Count
};

inline constexpr std::size_t kNumModDests = static_cast<std::size_t>(ModDest::Count);

/// The hardware's 24 general-purpose cords per layer. Cord *k* is 1-based, as the PatchCord
/// screen numbers it ("#01" .. "#24").
inline constexpr int kUserCordCount = 24;

[[nodiscard]] inline constexpr ModDest cordAmountDest(int cord1Based) noexcept {
    return (cord1Based < 1 || cord1Based > kUserCordCount)
               ? ModDest::Off
               : static_cast<ModDest>(static_cast<int>(ModDest::Cord1Amount) + cord1Based - 1);
}

/// 1..24 when `d` is a cord-amount destination, else 0.
[[nodiscard]] inline constexpr int cordAmountIndex(ModDest d) noexcept {
    const int v = static_cast<int>(d);
    return (v >= static_cast<int>(ModDest::Cord1Amount)
            && v <= static_cast<int>(ModDest::Cord24Amount))
               ? v - static_cast<int>(ModDest::Cord1Amount) + 1
               : 0;
}

[[nodiscard]] const char* modDestName(ModDest d) noexcept;

/// False for the entries of the two lists that this engine does not act on yet, so the patch-cord
/// page can grey them out instead of offering a choice that would do nothing.
[[nodiscard]] bool isModSourceLive(ModSource s) noexcept;
[[nodiscard]] bool isModDestLive(ModDest d) noexcept;

/// How often a destination may move.
///
/// There is no `Sample`. See the header: the filter's control block is 32 samples and the voice's
/// chunk is 32 samples, so per-block IS the finest rate anything downstream can observe.
enum class ModRate : std::uint8_t {
    /// Sampled once when the voice starts and held for its life. The manual marks these; the
    /// engine cannot change them mid-note even if a cord's source moves.
    NoteOn,
    /// Recomputed every control block.
    Block,
};

/// The hardware's own answer, not ours. `FilterRes`, `SampleStart`, `KeySustain` and the four
/// envelope triggers are the note-on destinations the manual marks; everything else is live.
[[nodiscard]] ModRate modDestRate(ModDest d) noexcept;

[[nodiscard]] inline bool isLatchedDest(ModDest d) noexcept {
    return modDestRate(d) == ModRate::NoteOn;
}

// =============================================================================================
// A layer's cords, compiled
// =============================================================================================

/// Cord amounts are ±100 (ADR 0003 part 3: the measured maximum absolute amount over 3,864,764
/// corpus cords is exactly 100.0000, and the manual's PatchCord screen shows ±100). The matrix
/// works in normalised amounts, so `amount01` is the stored amount divided by this.
inline constexpr float kCordAmountFullScale = 100.0f;

/// One resolved cord. Trivially copyable; `noteOn` copies an array of these and allocates
/// nothing.
struct ModCord {
    ModSource source{ModSource::Off};
    ModDest   dest{ModDest::Off};
    /// Stored amount / 100. Negative inverts the source, as the manual says.
    float     amount01{0.0f};

    [[nodiscard]] bool isActive() const noexcept {
        return source != ModSource::Off && dest != ModDest::Off && amount01 != 0.0f;
    }
};

/// EVERY STORED CORD IS APPLIED, NOT JUST THE FIRST 24.
///
/// A layer record holds 36 cord slots. The manual says the hardware has "24 general purpose
/// PatchCords for each layer" and its destination list ends with "Cord 1-24 Amount", so the first
/// 24 are the ones the front panel edits and `kUserCordCount` is 24 for the UI. What the other
/// twelve are was an open question, and it is now measured: over all 104,329 layers in the
/// corpus, slots 30..35 are `{0, 0, 0}` in **104,329 of 104,329** layers and slots 24..29 are off
/// in 99.0% to 100.0% of them, with a few hundred layers using slots 24..28. They are not twelve
/// hidden hardwired routings — they are spare record space that a handful of presets reach into.
///
/// So the loader applies all 36 and the UI edits 24, which costs nothing and is right either way:
/// if the twelve ever turn out to carry something, they are already being played.
inline constexpr std::size_t kMaxCords = 36;

/// One layer's compiled cord list, built off the audio thread by `CordMap` and copied into a lane
/// at note-on. POD on purpose.
struct LayerCords {
    ModCord     cord[kMaxCords]{};
    std::size_t count{0};
    /// Stored cords whose source or destination byte has no established meaning. They are
    /// DROPPED, not guessed (ADR 0003's rule, applied to the cords), and counted here so the UI
    /// and the inspector can say how much of a preset is not yet routed instead of implying that
    /// silence is the preset.
    std::uint16_t unresolved{0};
};

// =============================================================================================
// The matrix
// =============================================================================================

/// `Lanes` voices' worth of modulation, evaluated together.
///
/// USAGE, per voice group:
///   prepare(sampleRate)                       once
///   noteOn(lane, cords, noteOnSources)        when a voice starts: latches the note-on
///                                             destinations and keeps the cord list
///   setSource(lane, src, value)               whenever a live source moves (per block)
///   updateBlock()                             once per control block: rebuilds `live_`
///   value(lane, dest)                         read a destination, latched or live
///
/// `value()` reads the right array for the destination without the caller choosing, so there is
/// exactly one way to ask and it cannot be the wrong one.
template <int Lanes>
class ModMatrix {
public:
    static_assert(Lanes >= 1 && Lanes <= 16, "lane count out of range");
    static constexpr int kLanes = Lanes;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    /// Clears a lane: no cords, every destination zero.
    void clear(int lane) noexcept;

    /// Starts `lane`. `cords` is copied. The note-on source values must already be set with
    /// `setSource` — key, velocity, gate and the random sources are sampled here and held.
    void noteOn(int lane, const LayerCords& cords) noexcept;

    /// Sets a source's current value for one lane. Note-on sources are set before `noteOn`;
    /// continuous ones are set per block, before `updateBlock`.
    ///
    /// Values are in the source's natural normalised space: performance controllers in [0,1],
    /// LFOs and the signed envelopes in [-1,1]. `applyPolarity` turns that into the manual's +, ± and < forms, so a caller
    /// sets ONE value per physical source and the three polarity enumerators derive from it —
    /// `setPhysicalSource` is the function that does that and is what callers should use.
    void setSource(int lane, ModSource source, float value) noexcept;

    /// Sets all three polarity forms of one physical source from a single [0,1] reading, exactly
    /// as the manual's polarity diagram defines them:
    ///   "+"  uses only the positive half, adding:              v
    ///   "±"  centres on zero, adding and subtracting:           2v - 1
    ///   "<"  uses only the negative half, subtracting:          v - 1
    /// `plus` names the first of the contiguous enumerators. Velocity and the three envelopes
    /// have all three forms; Key and the LFOs have only "+" and "±", which is what the manual
    /// gives them, so the group size comes from `polarityGroupSize` rather than being assumed.
    void setPolarityGroup(int lane, ModSource plus, float unipolar01) noexcept;

    /// The same, for a source whose natural reading is already bipolar — an LFO. `+1` maps to a
    /// "+" value of 1 and a "±" value of +1, `-1` to 0 and -1, which is the manual's diagram.
    void setBipolarGroup(int lane, ModSource plus, float bipolar) noexcept;

    /// Recomputes every live destination for every lane. Bounded: `Lanes * count` multiply-adds,
    /// once per control block.
    void updateBlock() noexcept;

    /// The summed modulation at a destination, for one lane. Latched destinations answer the
    /// value sampled at note-on; live ones answer the last `updateBlock`.
    [[nodiscard]] float value(int lane, ModDest dest) const noexcept;

    /// The live value only — for a caller that already knows it wants a live destination and
    /// wants the compiler to say so if it does not. Returns 0 for a latched destination.
    [[nodiscard]] float liveValue(int lane, ModDest dest) const noexcept;

    /// The note-on value only. Returns 0 for a live destination.
    [[nodiscard]] float latchedValue(int lane, ModDest dest) const noexcept;

    /// A cord's amount after any `Cord N Amount` modulation of it, normalised. ADDED, not
    /// scaled: see `resolveCordAmounts`. This is the
    /// hardware's "the PatchCord amounts themselves can be controlled by any modulation source",
    /// and it is why the destination list ends with 24 entries.
    [[nodiscard]] float effectiveAmount(int lane, std::size_t cordIndex) const noexcept;

    /// Moves one running cord's own amount, for the patch-cord page's Amount slider under a held
    /// note. Its source and destination stay as they were latched.
    void setCordAmount(int lane, std::size_t cordIndex, float amount01) noexcept {
        if (lane >= 0 && lane < Lanes && cordIndex < count_[lane])
            cord_[lane][cordIndex].amount01 = amount01;
    }

    [[nodiscard]] std::size_t cordCount(int lane) const noexcept { return count_[lane]; }
    [[nodiscard]] const ModCord& cord(int lane, std::size_t i) const noexcept {
        return cord_[lane][i];
    }
    [[nodiscard]] float sourceValue(int lane, ModSource s) const noexcept {
        return src_[static_cast<std::size_t>(s)][lane];
    }

    /// Blocks evaluated since the last reset, for the gate report. Not on the audio path.
    [[nodiscard]] unsigned long long blockCount() const noexcept { return blocks_; }

    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }

private:
    /// Two passes, because a cord's amount can itself be modulated. Pass 1 collects what the
    /// cords pointing at `Cord 1-24 Amount` contribute; pass 2 applies every cord with its
    /// resolved amount.
    ///
    /// THE CONTRIBUTION IS ADDED TO THE AMOUNT, NOT MULTIPLIED BY IT, and the corpus settles
    /// that rather than taste. Factory layers routinely store a cord with a real source, a real
    /// destination and an amount of **exactly 0.00**, together with a second cord driving that
    /// first cord's `Cord N Amount` — in one measured template, cord 10 is `velocity -> amp
    /// volume` at 0.00 and cord 11 is a knob into `Cord 10 Amount` at +80. Multiplying would
    /// make every one of those patches silent, because zero times anything is zero, and the knob
    /// the preset names would do nothing at all. Adding makes the knob the cord's amount control,
    /// which is what the preset is plainly built to do.
    /// One level of indirection, not a fixed point: the manual describes modulating a cord's
    /// amount, not a cycle, and resolving to a fixed point would be unbounded work on the audio
    /// thread. Two passes is the hardware's behaviour for every patch that is not pathological,
    /// and it is bounded.
    void resolveCordAmounts() noexcept;

    double sampleRate_ = 48000.0;

    // Structure of arrays, lane-interleaved: [what][lane], so a group's four lanes of one value
    // sit in one cache line and one float4.
    float src_[kNumModSources][Lanes]{};
    float live_[kNumModDests][Lanes]{};
    float latched_[kNumModDests][Lanes]{};

    ModCord     cord_[Lanes][kMaxCords]{};
    std::size_t count_[Lanes]{};
    /// Pass 1's output: the normalised amount ADDED to cord *k* by cords pointing at
    /// `Cord k Amount`. Zero when nothing modulates it.
    float       cordAmountMod_[Lanes][kUserCordCount]{};

    unsigned long long blocks_ = 0;
};

extern template class ModMatrix<1>;
extern template class ModMatrix<4>;

using ModMatrixMono = ModMatrix<1>;
using ModMatrixQuad = ModMatrix<4>;

// =============================================================================================
// Destination scaling — what "+100" means at each destination
// =============================================================================================
//
// A cord's amount is a number in ±100 and a destination is a hardware parameter with its own
// range, so something has to say what a full-scale cord does. The manual is explicit for exactly
// one destination and silent for the rest, and the difference is marked below.
//
// The manual also warns that "the hardware's amount chart is non-linear per destination"
// (PatchCord Amount Chart). What it prints is the chart for PITCH and nothing else, so the
// non-linearity is honoured where it is documented and the rest are linear — which is the
// conservative reading, not a claim.
namespace modscale {

/// MEASURED FROM THE MANUAL. The XL-7 manual's PatchCord Amount Chart prints the amount needed
/// for each semitone interval when a source is connected to pitch: 1 semitone at 3, 2 at 6,
/// 5 at 16, 21 at 66, 22 at 69, 25 at 79. That is 3.16 amount units per semitone across the whole
/// printed range (3.00, 3.00, 3.20, 3.14, 3.14, 3.16), so a full-scale ±100 cord into Pitch is
/// ±31.6 semitones. Linear in amount, to the precision the chart prints.
inline constexpr float kPitchSemitonesAtFullScale = 31.6f;

/// Fine Pitch is the manual's 1/64-semitone control; ±100 covers ±100 cents, the same span the
/// oscillator's own Fine Tune has (PresetParams: every stored fine tune is a multiple of
/// 1.5625 cents and the range is ±100 cents).
inline constexpr float kFinePitchCentsAtFullScale = 100.0f;

/// Filter Freq is 0..255 on the front panel and normalised [0,1] in the record, so a full-scale
/// cord covers the whole axis. ASSUMED to be linear in the normalised axis: the manual prints no
/// chart for it, and the normalised axis is the one the Z-plane morph is defined on.
inline constexpr float kFilterFreqSpanAtFullScale = 1.0f;

/// Filter Q is 0..127 on the panel, normalised [0,1]. Same assumption, and it only ever applies
/// at note-on.
inline constexpr float kFilterResSpanAtFullScale = 1.0f;

/// Amp Volume modulation is a LINEAR GAIN OFFSET, not a decibel offset: the modulated gain is
/// `1 + sum`, clamped. The manual does not state which, and the two readings are far apart, so
/// here is the argument for this one.
///
/// The manual's worked example is "if the Amplifier Volume were set to +3 dB and you patched
/// Vel < to AmpVol, the volume would be at +3 dB only when maximum key velocity were applied.
/// Lower key velocities would scale back the volume" — "scale back" being the language of a
/// multiply. Taking it linearly, `Vel <` into `AmpVol` at +100 — which is the corpus's single
/// commonest routing, at exactly that amount — works out as a gain of `1 + (v/127 - 1)`, i.e.
/// exactly `v/127`: the ordinary velocity-to-amplitude law every sampler uses, arrived at from the
/// manual's own polarity table rather than assumed.
///
/// Read as decibels instead, with the layer volume range's own 96 dB as full scale, the same
/// standard routing puts a velocity-100 note 20 dB below a velocity-127 one. That is far outside
/// what any instrument does with its default velocity response, which is the evidence that the
/// decibel reading is the wrong one.
///
/// Both readings agree on the ends, which is why only the middle of the curve distinguishes them:
/// a sum of -1 is silence either way (-96 dB is the layer volume range's floor, and a gain of 0 is
/// silence), and a sum of 0 leaves the layer's own volume alone.
inline constexpr float kAmpVolumeGainOffsetAtFullScale = 1.0f;

/// The gain ceiling for a destination that sums above zero. +10 dB is the layer volume
/// parameter's own maximum, measured as exactly the top of [-96, +10] across all 104,329 layers.
inline constexpr float kAmpVolumeGainCeiling = 3.16227766f;   // +10 dB

/// Pan is -64..+63 on the panel ("64L to 0 and 0 to 63R"), so a full-scale cord is the full
/// sweep.
inline constexpr float kAmpPanUnitsAtFullScale = 64.0f;

/// An envelope-rate destination moves the stage rate over its whole 0..1 normalised span, which
/// is the panel's 0..127 (ADR 0003 part 2). ASSUMED linear in the normalised rate, which is the
/// space the record stores; the rate-to-seconds curve itself is still open (docs/02).
inline constexpr float kEnvRateSpanAtFullScale = 1.0f;

/// An LFO-rate destination moves the hardware's rate INDEX, not the frequency, because the index
/// is the space the hardware's own rate control lives in and the index-to-Hz curve is strongly
/// non-linear — `rateHz(i) = 1.589135 * 2^(i/35) - 1.507666`, measured to 0.00063 Hz over all 72
/// matched index/Hz pairs (docs/12 §5). Modulating Hz linearly instead would make the same cord
/// amount mean a different musical interval at each end of the range.
inline constexpr float kLfoRateIndexAtFullScale = 127.0f;

/// Sample Start is 0..127 in the manual's Sound Start Offset, applied at note-on only.
inline constexpr float kSampleStartUnitsAtFullScale = 127.0f;

}  // namespace modscale

}  // namespace proteus
