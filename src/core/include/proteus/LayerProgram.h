// LayerProgram.h — one layer's parameters, compiled once at load into the form a voice copies.
//
// WHY A SEPARATE STRUCT RATHER THAN READING LayerParams ON THE AUDIO THREAD.
// `LayerParams` is the file's shape: normalised rates, percentages, raw cord bytes, 36 slots,
// three six-stage envelope records. Turning that into what a voice needs costs a `pow()` per
// envelope stage (eighteen per layer), a cord-map lookup per cord and a clamp per field. None of
// that may happen on the audio thread (docs/11), and none of it has to: a layer's parameters do
// not change while it is sounding. So `compileLayerProgram` runs on the loader thread and the
// audio thread copies a POD, exactly as it already copies a `SampleRef`.
//
// LIFETIME is the Bank's, like `SampleRef`. A voice holds `const LayerProgram*` into the bank it
// started from, and `VoiceEngine`'s existing retire-don't-free handshake already covers that: the
// caller keeps the outgoing Bank alive until no voice can still reference it.
//
// Real-time contract: trivially copyable, no pointers out except into the bank, nothing to free.
#pragma once

#include <cstdint>

#include "proteus/Envelope.h"
#include "proteus/Lfo.h"
#include "proteus/ModMatrix.h"

namespace proteus {

// What the player has changed since the preset was loaded, as DIFFERENCES from the preset. With
// nothing touched every field is neutral and the preset plays exactly as stored (ADR 0007).

/// One row of the patch-cord page. -1 leaves that end of the stored cord alone.
struct CordEdit {
    std::int8_t source{-1};      ///< a ModSource
    std::int8_t dest{-1};        ///< a ModDest
    float       amount01{0.0f};  ///< added to the stored amount
    bool operator==(const CordEdit&) const = default;
};

/// The Synth page's L1..L4 tabs: each edits that one layer of the preset and no other.
struct LayerEdits {
    int   filterType{-1};        ///< 1..50 replaces the layer's filter; -1 leaves it alone
    float filterFreq01{0.0f};
    float filterQ01{0.0f};
    /// Indexed by ProgramEnv, then attack, hold, decay, sustain, release, each in 0..1 units.
    float env[3][5]{};
    float filterEnvAmount{0.0f}; ///< extra filter-envelope-to-cutoff depth, -1..1
    /// -1..1. Scales what the auxiliary envelope sends down the layer's cords: -1 is none of it,
    /// +1 is twice as much. The aux envelope has no fixed destination to add depth to.
    float auxEnvAmount{0.0f};

    float coarseSemis{0.0f};
    float fineCents{0.0f};
    float startDelaySeconds{0.0f};

    float gain{1.0f};            ///< the Level knob, multiplied into the layer's own volume
    float pan{0.0f};             ///< added, in the hardware's -64..+63 units
    std::int8_t enable{0};       ///< -1 the player switched the layer off, +1 on, 0 untouched

    struct Lfo {
        float rateIndex{0.0f};   ///< in the hardware's 0..127 rate steps
        int   shape{-1};         ///< an LfoSettings::shapeIndex; -1 leaves it alone
        float delaySeconds{0.0f};
        float variation{0.0f};   ///< 0..1
        bool operator==(const Lfo&) const = default;
    } lfo[2];

    bool     anyCord{false};     ///< false means `cord` is all neutral and need not be looked at
    CordEdit cord[kUserCordCount]{};
    bool operator==(const LayerEdits&) const = default;
};

/// The performance strip's envelope pages, which move EVERY layer of the preset alike, including
/// the ones past the fourth that have no tab.
struct PerformanceEdits {
    float env[2][5]{};           ///< volume and filter envelope, as LayerEdits::env
    float filterEnvAmount{0.0f};
    bool operator==(const PerformanceEdits&) const = default;
};

inline constexpr int kEditLayers = 4;

struct PlayerEdits {
    LayerEdits       layer[kEditLayers]{};
    PerformanceEdits all{};
    bool operator==(const PlayerEdits&) const = default;
};

/// What a cord is once the player's edit of its row is applied.
[[nodiscard]] ModCord editedCord(const ModCord& stored, const CordEdit& edit) noexcept;

/// The performance controls one part is receiving right now.
struct PartControllers {
    float pitchWheel{0.0f};      ///< -1..1
    float modWheel{0.0f};        ///< 0..1
    float pressure{0.0f};        ///< 0..1
    float pedal{0.0f};           ///< the continuous pedal, controller 4, 0..1
    float volume{1.0f};          ///< controller 7
    float pan{0.5f};             ///< controller 10
    /// Foot switches 1 to 3, which the instrument takes from controllers 64, 65 and 66: 0 or 1. The
    /// first is the sustain pedal.
    float foot[3]{};
    /// The same three as flip-flops: each press turns it over.
    float footFlip[3]{};
};


/// The layer's Solo Mode, numbered as the SysEx specification prints LAYER_SOLO. Anything but Off allows
/// the layer one note at a time.
enum class SoloMode : std::uint8_t {
    Off = 0,
    MultipleTrigger,                       ///< the last key, started afresh every time
    MelodyLast, MelodyLow, MelodyHigh,     ///< legato; letting go of the sounding key ends the note
    SynthLast, SynthLow, SynthHigh,        ///< legato, and letting go goes back to a key still held
    FingeredGlide                          ///< as SynthLast, gliding only when playing legato
};

struct LayerParams;  // PresetParams.h

/// Envelope slots, in the order `PresetParams` proves they are stored.
enum class ProgramEnv : int { Volume = 0, Filter = 1, Auxiliary = 2, Count = 3 };

struct LayerProgram {
    // --- the three six-stage envelopes ------------------------------------------------------
    // Indexed by ProgramEnv. The volume envelope drives the DCA; the other two exist only as
    // modulation sources and their levels may be negative, which is how a filter envelope sweeps
    // downwards.
    EnvShape env[static_cast<int>(ProgramEnv::Count)]{};

    /// THE RECORD'S OWN STAGE RATES, kept beside the compiled seconds above. `EnvShape::seconds`
    /// is the playback value, run through the rate ladder and with the manual's skip rule
    /// applied, so it cannot be turned back into what the preset stores. The editor needs what
    /// the preset stores: a knob showing a patch has to show the patch's number, and inverting a
    /// ladder that is itself an approximation would show a number nobody wrote.
    /// Indexed [envelope slot][stage], stages in record order A1, A2, D1, D2, R1, R2.
    float envRate01[static_cast<int>(ProgramEnv::Count)][kEnvSegments]{};

    /// True when the envelope's Attack and Decay stages repeat while the key is held (the
    /// record's Envelope Repeat flag). Never set on the volume envelope in the corpus.
    bool envRepeat[static_cast<int>(ProgramEnv::Count)]{};

    // --- the two LFOs -------------------------------------------------------------------------
    LfoSettings lfo[2]{};

    // --- the filter ---------------------------------------------------------------------------
    /// THE RAW STORED CODE, carried unchanged (ADR 0003 part 1). `filterTypeForCode` resolves a
    /// name and is allowed to answer "unknown"; `modelIndex` is 0 for every code but bypass, so a
    /// layer currently plays unfiltered unless the player selects a filter themselves. Carrying
    /// the code rather than an index is what makes a preset round-trip losslessly today and what
    /// makes closing the mapping a one-table change tomorrow.
    // --- the layer's own windows ---------------------------------------------------------------
    /// THE KEY AND VELOCITY RANGES THE LAYER SOUNDS IN. `PresetParams` has read these since the
    /// parser was written -- all three are marked PROVEN -- and the engine applied NONE of them:
    /// it gated on the ZONE's key and velocity only, which is a different, narrower thing. A
    /// preset's layers are therefore all sounding at once, whatever they were programmed to do.
    ///
    /// That is audible and was reported as such: `TSCY` preset 293 "Dokter SH101", filed under
    /// Bass, has two layers of SH-101 bass and a THIRD layer of 41 one-key zones -- a drum map.
    /// With no layer window applied, playing the bass triggers the drums too, which is what
    /// "it's hitting drum sounds but I've not selected drums" is.
    ///
    /// NOT APPLIED, AND NOT YET TRUSTWORTHY. Carried so the decode can be checked, and gating on
    /// it was written and REVERTED: for TSCY preset 293 these come out as keys 0..0 on the two
    /// bass layers -- which would silence them -- and keys 141..194 on the drum layer, which is
    /// not a key range at all since keys stop at 127. So `decodeWindow`'s field offsets, or the
    /// assignment of the three `ETW` slots to key/velocity/real-time, is wrong somewhere. The
    /// finding stands: layer windows ARE parsed and the engine applies none of them. The decode
    /// has to be settled against the `.syx` before anything gates on it, because the failure mode
    /// of getting it wrong is a silent library.
    std::uint8_t keyLow{0}, keyHigh{127};
    std::uint8_t velLow{0}, velHigh{127};

    std::uint8_t filterTypeCode{127};
    float        filterFreq01{1.0f};
    /// Latched into the voice filter at note-on and never moved. See ModMatrix.h.
    float        filterQ01{0.0f};

    // --- the amplifier ------------------------------------------------------------------------
    float       volumeDb{0.0f};   ///< [-96, +10], the manual's range to the decibel
    std::int8_t pan{0};           ///< [-64, +63], negative is left

    // --- pitch ----------------------------------------------------------------------------------
    /// Slides the keyboard under the instrument: the layer plays what it would play on a key this far
    /// away, so it picks that key's sample as well as its pitch. Its key window stays where it is.
    std::int8_t transposeSemis{0};
    bool        nonTranspose{false};  ///< the keyboard does not control the pitch
    std::int8_t coarseTuneSemis{0};   ///< resamples
    float       fineTuneCents{0.0f};
    float       pitchBendSemis{2.0f}; ///< wheel up; -1 means "Master", the global setting
    float       pitchBendDownSemis{2.0f};

    // --- glide and solo --------------------------------------------------------------------------
    float        glideSecondsPerOctave{0.0f};   ///< 0 is no glide
    std::uint8_t glideCurve{0};                 ///< 0 linear, 1..8 more and more exponential
    SoloMode     soloMode{SoloMode::Off};

    // --- when and where the sample starts --------------------------------------------------------
    float        startOffset01{0.0f};
    float        startDelaySeconds{0.0f};
    std::uint8_t startDelayDivision{0};   ///< 1..25 replaces the seconds with a note value

    // --- modulation ------------------------------------------------------------------------------
    LayerCords cords{};

    /// True when at least one of this layer's cords reaches Amp Volume.
    ///
    /// WHY THE ENGINE NEEDS TO KNOW. Velocity reaching the amplifier is a CORD on this hardware,
    /// not a permanent routing — the manual names only three permanent ones (volume envelope to
    /// amplifier, pitch wheel to pitch, key to pitch) and velocity is not among them. The engine
    /// has always scaled a new voice's gain by `velocity / 127` as a stand-in for that cord. Now
    /// that the cord itself plays, applying both would square the velocity term and a mezzo-forte
    /// note would come out at 62% of where it belongs.
    ///
    /// So: a layer that routes its own Amp Volume gets velocity through the matrix and the engine
    /// contributes headroom only; a layer that does not keeps the stand-in, which is what makes a
    /// bank whose cords did not resolve still respond to how hard the player hits the keys.
    bool modulatesAmpVolume{false};

    /// A layer stored at the -96 dB floor that a cord can RAISE. Not a layer that is turned off:
    /// `pad:Ghost Vox` keeps all four of its layers there and brings them up with the preset's own
    /// stored knob D. The amounts are in decibels (+78 is about 75 dB), which is the one reading
    /// under which those presets make a sound at all.
    bool risesFromSilence{false};

    /// False when the layer carries no usable amplitude envelope, in which case the voice uses
    /// the engine's fallback envelope instead of this one.
    ///
    /// WHY THIS IS NOT PARANOIA. `EnvelopeParams` default-constructs with every stage level at
    /// zero, which is the correct neutral for a parser but is a SILENT voice for a player: the
    /// amplitude envelope never leaves zero, so the note takes a voice, runs, retires and makes
    /// no sound. A layer whose `E5Ev` chunk is missing or unreadable would therefore play
    /// silence, and silence is indistinguishable from a broken load.
    ///
    /// Measured: **0 of the 104,329 layers in the corpus** have an all-zero-level volume
    /// envelope, and 0 are missing the record. So an all-zero volume envelope never means "this
    /// preset is silent"; it only ever means "this layer's envelope did not read", and falling
    /// back is the right answer rather than a guess.
    bool hasVolumeEnvelope{false};

    /// The preset's sixteen stored knob positions (MIDI A..P), 0..1. They are part of the sound:
    /// a layer that stores cutoff 0 with knob A patched to the cutoff at +100 and knob A stored at
    /// 127 is a layer with an OPEN filter. 255 in the record means "use the current controller
    /// value" and reads as 0; no preset in the library that stores it uses knob A for its cutoff.
    float controller01[16]{};

    /// What the stored knob positions alone add to the cutoff. The filter page shows
    /// `filterFreq01` plus this, because that is the cutoff the player hears.
    float controllerFreq01{0.0f};

    /// False for a default-constructed program. A voice given one of these behaves exactly as a
    /// voice with no program at all, which is what keeps an unparsed bank playable.
    bool valid{false};

    // --- what the compile had to correct, for the inspector and the gate report ----------------
    /// The volume envelope's final release level was not zero and has been forced to zero.
    ///
    /// THIS IS A STUCK-NOTE GUARD, NOT TIDINESS. An amplitude envelope that never reaches zero
    /// never finishes, so its voice never retires and the pool leaks one voice per note until the
    /// instrument goes silent. `docs/11-live-performance.md` grades a stuck note with a crash.
    /// Measured: **20 of the 104,329 layers in the corpus** store a non-zero Release 2 level on
    /// the volume envelope, fourteen of them at a full 100%. Rare, real, and fatal if trusted.
    bool clampedVolumeRelease{false};
    /// Stage levels outside [-100, +100] that were clamped. The parser clamps too; this counts
    /// what still arrived out of range.
    std::uint8_t clampedLevels{0};
};

/// Compiles one layer. Never fails: every field has a playable default and anything unreadable
/// leaves that default in place, because "a preset that is odd in one corner must still play on
/// stage" is the same rule the parser follows.
void compileLayerProgram(const LayerParams& in, LayerProgram& out) noexcept;

/// Gives a compiled layer its preset's sixteen stored knob positions. Call after
/// `compileLayerProgram`: the knobs belong to the preset and the cords that read them to the layer.
void applyInitialControllers(const std::uint8_t (&stored)[16], LayerProgram& out) noexcept;

/// The Glide Rate's 0..127 in seconds per octave, and back, from the table and function E-MU publishes
/// for LAYER_GLIDE_RATE. In between for anything between.
[[nodiscard]] float glideSecondsFromRate(float rate0to127) noexcept;
[[nodiscard]] float glideRateFromSeconds(float secondsPerOctave) noexcept;

/// How much of a glide is left after `x` of its time, 1 down to 0.
///
/// ASSUMED: the manual says the curves run from linear to most exponential and shows no numbers. Each
/// step here bends the approach by the same amount, fast at first and settling at the end.
[[nodiscard]] float glideRemaining(float x01, int curve) noexcept;

/// Which of E-MU's printed rate ladders a stage uses. The Proteus/1 operation manual p.116
/// prints FOUR, not one, and they differ in both shape and ceiling: at the top of the panel
/// Hold reaches 6.5 s where Decay reaches 40 s and Release 60 s. Using one ladder for every
/// stage makes holds far too long and decays too short. See `docs/12-preset-parameters.md` §4.
///
/// Attack and Release share a ladder because the manual's own page says so -- "the alternate and
/// auxiliary envelope parameters are identical except for the attack times" -- and the two
/// printed columns are identical to the digit.
enum class EnvRateLadder : std::uint8_t {
    AttackRelease,  ///< Alternate Attack and Release. The default, and the volume envelope's.
    Hold,           ///< Shortest ceiling of the four.
    Decay,          ///< Between Hold and Release.
    AuxAttack       ///< The auxiliary envelope's attack only; the longest of the four.
};

/// The envelope-stage rate curve, continuous. `envTimeFromRate` takes the panel's 0..127 integer;
/// this takes the normalised rate the record actually stores, which ADR 0003 part 2 showed no
/// integer range can hold. Same curve, not quantised.
///
/// The ladder defaults to `AttackRelease` so that a caller which does not know its stage still
/// gets the commonest curve rather than a wrong one.
[[nodiscard]] float envTimeFromRate01(float rate01,
                                      EnvRateLadder ladder = EnvRateLadder::AttackRelease) noexcept;

/// The printed rate table a stage of an envelope uses. `slot` is a `ProgramEnv`, stage 0..5.
[[nodiscard]] EnvRateLadder ladderForStage(int slot, int stage) noexcept;

}  // namespace proteus
