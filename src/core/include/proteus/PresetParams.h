// PresetParams.h — the DSP parameters inside an E-MU preset: oscillator, amp, filter,
// envelopes, LFOs, function generators and patchcords.
//
// `Bank` walks the preset tree and resolves zones to samples. It deliberately stops
// there. This header reads the parameter payloads *inside* that tree — the part that
// makes a preset sound like itself rather than like a bare sample player.
//
// ---------------------------------------------------------------------------------
// WHERE THE NUMBERS CAME FROM
// ---------------------------------------------------------------------------------
// Two independent sources, which check each other:
//
//   1. The `.exb` container (banks/exb, 17 banks, 7,331 presets, 104,329 layers). This
//      is what Bank loads. Parameters here are big-endian IEEE-754 float32 and plain
//      bytes, in fixed-size chunks whose sizes do not vary across the whole corpus.
//
//   2. The `.syx` hardware dumps (banks/syx, 11,904 presets). The same presets exist in
//      both formats under the same names. Decoding a field in one and finding it at a
//      fixed offset in the other, with the hardware's own integer range, is what turns
//      "a float in [0,1]" into "Filter Frequency, 0..255 on the front panel".
//
// Every field below is marked PROVEN or INFERRED. PROVEN means a measured byte-level
// agreement across the corpus, named in docs/12-preset-parameters.md. INFERRED means the
// position and range are measured but the *meaning* rests on the manual's parameter list.
// Fields whose meaning is genuinely unknown are called `unknown*` and handed back raw,
// rather than given an invented name.
//
// ---------------------------------------------------------------------------------
// LIVE-PERFORMANCE CONTRACT (docs/11)
// ---------------------------------------------------------------------------------
//   * Parsing happens at load. Nothing here allocates, locks, throws or does file IO.
//   * Every read is bounds-checked through ByteView. A short or corrupt chunk yields a
//     default-constructed value and a diagnostic, never a read past the mapping.
//   * A missing or unreadable parameter chunk is NOT a load failure. The hardware has
//     sane defaults for all of these and so do we: a preset with an unreadable filter
//     block plays with the filter wide open, it does not refuse to play.
//   * Every value is clamped into the range the hardware can produce before it is
//     stored, so a downstream voice can never be handed a NaN cutoff or a 10^30 rate.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "proteus/Chunk.h"

namespace proteus {

// =================================================================================
// Scalar conventions
// =================================================================================
//
// The `.exb` stores most continuous parameters as big-endian float32 already in a
// human unit (dB, Hz, cents, percent) or normalised to [0,1]. We keep the stored unit
// rather than re-normalising: it is the unit the hardware's own display uses, which is
// what makes a decode checkable against the manual.
//
// `hardwareValue` on each struct gives the integer the front panel would show, for the
// fields where that integer is known. That is how the .syx cross-check is expressed in
// code, and the tests assert it.

/// One key / velocity / real-time window, as stored in an `ETW ` chunk.
/// Identical in layout to `Bank::Range`; repeated here so this header does not
/// drag in Bank.h, and so the layer's three windows have a name of their own.
///
/// PROVEN: exactly three per layer, in this order, in all 104,329 layers.
struct ParamWindow {
    std::uint8_t low{0};
    std::uint8_t lowFade{0};
    std::uint8_t highFade{0};
    std::uint8_t high{127};
};

// =================================================================================
// Envelope — `E5Ev`, three per layer
// =================================================================================
//
// Six stages: Attack 1, Attack 2, Decay 1, Decay 2, Release 1, Release 2. On note-on the
// envelope runs the first four; held, it sits at the Decay 2 level; on note-off it runs
// the two Release stages and ends at the Release 2 level.
//
// PROVEN — the three slots are, in order, Volume, Filter and Auxiliary. Slot 0 carries
// no negative level in any of the 104,329 layers, slots 1 and 2 do (3,192 and 6,100
// layers). The manual states that only the Volume Envelope is restricted to positive
// levels; nothing else in the record distinguishes them.
enum class EnvelopeSlot : std::uint8_t { Volume = 0, Filter = 1, Auxiliary = 2 };

/// Envelope timebase. PROVEN that the stored byte is 1 or 2 and nothing else
/// (312,987 of 312,987). INFERRED, from the manual's three modes, that 1 is time-based
/// and 2 is tempo-based: the hardware's third mode, "factory", means *use the
/// instrument's own envelope*, which a converted Proteus X bank has already resolved
/// into explicit stage values, so it cannot appear here.
enum class EnvelopeMode : std::uint8_t { TimeBased = 1, TempoBased = 2 };

struct EnvelopeStage {
    /// PROVEN. Normalised rate, [0,1]. The hardware integer is `rate01 * 254`
    /// (matched against the .syx on 18,299 of 19,776 stage readings where the exb
    /// value is exactly k/254). The front panel shows 0..127, i.e. half of this —
    /// the stored resolution is finer than the display, and odd values do occur.
    ///
    /// Larger is slower: 0 is an instantaneous segment. The manual's time span for
    /// the displayed 0..127 is roughly 1 ms to 160 s, non-linear; the curve itself
    /// is not in the manual and is NOT decoded here — see docs/12 and docs/02.
    float rate01{0.0f};

    /// PROVEN. Stage target level as a percentage, [-100, +100]. The .syx carries the
    /// same number as a signed integer (15,026-15,940 of ~18,000 agree per slot).
    /// Volume-envelope levels are never negative; see EnvelopeSlot.
    float levelPct{0.0f};

    /// Not decoded. One byte per stage, zero in all 1,877,922 stage records.
    /// Handed back so a future reader can see it is still zero.
    std::uint8_t reserved{0};
};

struct EnvelopeParams {
    EnvelopeMode  mode{EnvelopeMode::TimeBased};
    /// PROVEN position and polarity against the .syx. When set, the Attack and Decay
    /// stages repeat for as long as the key is held; release then runs normally.
    /// Never set on the Volume envelope in this corpus.
    bool          repeat{false};
    EnvelopeStage stage[6]{};

    /// Convenience, so callers do not index magic numbers.
    const EnvelopeStage& attack1()  const noexcept { return stage[0]; }
    const EnvelopeStage& attack2()  const noexcept { return stage[1]; }
    const EnvelopeStage& decay1()   const noexcept { return stage[2]; }
    const EnvelopeStage& decay2()   const noexcept { return stage[3]; }
    const EnvelopeStage& release1() const noexcept { return stage[4]; }
    const EnvelopeStage& release2() const noexcept { return stage[5]; }
};

// =================================================================================
// LFO — `E5LF`, two per layer
// =================================================================================

/// The 17 shapes, numbered as E-MU publishes them (Proteus Family SysEx specification,
/// LAYER_LFO1_SHAPE: -1 random, 0 triangle, 1 sine, 2 sawtooth, 3 square, ...).
///
/// The printed list names "sine" twice, at 1 and again at 4, which pushes everything after it up by one
/// and ends at 16 although the same entry gives the maximum as 15. The second sine is a misprint, and
/// the presets say so: of 8 to 12, it is 8, 9, 10 and 11 that are patched to pitch at the +38 the manual
/// gives for the four pattern waves, and 12 never is.
///
/// Random is stored as -1, which reaches us as 255. It is given 16 here so that it can index a table.
enum class LfoShape : std::uint8_t {
    Triangle = 0, Sine, Sawtooth, Square,
    Pulse33, Pulse25, Pulse16, Pulse12,
    PatOctaves, PatFifthOctave, PatSus4Trip, PatNeener,
    Sine12, Sine135, SinePlusNoise, HemiQuaver,
    Random = 16
};
inline constexpr std::uint8_t kLfoShapeCount = 17;
inline constexpr std::uint8_t kLfoShapeStoredRandom = 255;

/// 25 tempo divisions, from octal whole note down to a 32nd, in the manual's table
/// order. Stored 1..25; 0 means the field is unused.
inline constexpr std::uint8_t kLfoTempoDivisionCount = 25;

/// A tempo division's length in quarter notes. The specification prints them as -1 = 1/32, -2 = 1/16t,
/// -3 = 1/32d, -4 = 1/16 and so on to -25 = 8/1: a note, the next one's triplet, this one dotted, and
/// then the same again twice as long. 0 or out of range is 0.
[[nodiscard]] float noteValueBeats(int division) noexcept;

struct LfoParams {
    /// PROVEN. Rate in Hz. Never zero in any of the 208,658 LFO records; observed
    /// range [0.08, 18.15], which is exactly the manual's stated LFO span. The .syx
    /// stores an index instead, and the index-to-Hz table measured from matched
    /// presets is in docs/12.
    float rateHz{4.0815f};

    /// PROVEN. An `LfoShape`; see there for how random is stored.
    std::uint8_t shapeIndex{0};

    /// PROVEN. When true the rate is not `rateHz` but the master tempo divided by
    /// `rateTempoDivision`. The .syx expresses this as a negative rate index and the
    /// two agree on 6,423 of 6,604 readings.
    bool         rateIsTempoBased{false};
    /// PROVEN against the .syx's negative rate index (1,807 of 2,153 tempo-based
    /// readings). 1..25, indexing the division table; 0 when unused.
    std::uint8_t rateTempoDivision{16};

    /// PROVEN, E5LF+4. Seconds before the wave starts. Each of the .syx's delay steps always comes with
    /// the same number of seconds here (7 is 0.047, 40 is 0.57), over the 34 steps that occur.
    float        delaySeconds{0.0f};
    /// PROVEN, E5LF+20. 1..25 when the delay is a note value instead; the .syx stores it negated.
    std::uint8_t delayTempoDivision{0};

    /// PROVEN, E5LF+14, which holds the .syx's Variation percentage divided by 16. 0..1 here.
    float        variation01{0.0f};

    /// PROVEN. The stored flag is 0 for key sync and 1 for free run, as the specification prints it.
    bool         keySync{true};
};

// =================================================================================
// Filter — `E5Fl`, one per layer
// =================================================================================

struct FilterParams {
    /// PROVEN byte-for-byte against the .syx (the strongest single result in this
    /// decode). 54 distinct codes occur across the corpus. The code is NOT a 1..50
    /// index into docs/07's table: it is structured, with the top two bits splitting
    /// the set into groups of 11, 10 and 33, and docs/12 records the full census.
    /// The mapping from code to filter *name* is therefore NOT resolved — see
    /// `isFilterBypassed` for the one code whose meaning is clear.
    std::uint8_t typeCode{kFilterBypassCode};

    /// PROVEN. Filter Frequency, normalised to [0,1]. The hardware integer is
    /// `frequency01 * 255`, matching the manual's 0..255 Freq range exactly, and
    /// agreeing with the .syx on 5,167 of 5,454 layer readings.
    ///
    /// Per docs/07 and the engine's FilterModel, Freq is the morph axis as well as a
    /// cutoff; it is one control, not two.
    float frequency01{1.0f};

    /// PROVEN. Filter Q / Resonance, normalised to [0,1]. Hardware integer is
    /// `q01 * 127`, agreeing with the .syx on 5,198 of 5,454 readings.
    /// Q latches at note-on on the hardware (docs/05); that is the engine's business,
    /// not the parser's.
    float q01{0.0f};

    /// PROVEN that this code means "no filter": it is the most common code in the
    /// corpus (51,648 of 104,329 layers) and it is the only code in its group's
    /// position. INFERRED that the hardware calls it bypass rather than a 51st filter.
    static constexpr std::uint8_t kFilterBypassCode = 127;
    bool isBypassed() const noexcept { return typeCode == kFilterBypassCode; }

    /// The front-panel integers, for the cross-check and for the UI.
    int frequencyHw() const noexcept;
    int qHw() const noexcept;
};

// =================================================================================
// Amplifier — `E5Am`, one per layer
// =================================================================================

struct AmpParams {
    /// PROVEN. Initial layer volume in dB. Observed range is exactly [-96, +10] across
    /// all 104,329 layers, which is the manual's stated range to the decibel.
    float        volumeDb{0.0f};
    /// PROVEN against the .syx (5,202 of 5,454 readings). Signed, [-64, +63];
    /// negative is left, as the hardware's "64L .. 0 .. 63R" display.
    std::int8_t  pan{0};
    /// Not decoded. Always 0..3, and it is a real hardware parameter — it matches a
    /// field in the .syx layer block on 5,441 of 5,454 readings. Four options, in the
    /// amplifier's own record. Mix Output / FX send routing is the obvious candidate
    /// and is exactly four-valued, but that is a guess, so it is not named.
    std::uint8_t unknownMode{0};
};

// =================================================================================
// Oscillator — `E5Oc`, one per layer
// =================================================================================

struct OscillatorParams {
    /// Chunk version: 2 (40 bytes, 22,496 layers) or 3 (50 bytes, 81,833 layers).
    /// The fields below sit at the same offsets in both; version 3 adds trailing
    /// bytes that are zero in every layer that has them.
    std::uint32_t version{3};

    /// PROVEN against the .syx (565 of 628 non-zero readings). Semitones, [-36, +36].
    /// Shifts the keyboard assignment: no resampling, the instrument stays put.
    std::int8_t transposeSemis{0};
    /// PROVEN against the .syx (568 of 641). Semitones, [-36, +36]. Resamples.
    std::int8_t coarseTuneSemis{0};
    /// PROVEN against the .syx (458 of 607), and self-evident in the bytes: the
    /// stored float is always a multiple of 1.5625 cents, which is 1/64 semitone —
    /// the manual's own unit for Fine. Range +-100 cents.
    float       fineTuneCents{0.0f};

    /// PROVEN, E5Oc+20. Glide rate in seconds per octave, [0, 32.738]: 99% of the 478 non-zero .syx
    /// readings, each landing on the value E-MU's published LAYER_GLIDE_RATE table gives for it.
    float glideSecondsPerOctave{0.0f};

    /// PROVEN, E5Oc+6. Start Delay: milliseconds before the layer sounds, or, when
    /// `startDelayIsTempoBased` (E5Oc+38), a note value 1..25 as in `noteValueBeats`.
    std::uint16_t startDelay{0};
    bool          startDelayIsTempoBased{false};
    /// PROVEN, E5Oc+10. Sound Start Offset, 0..1; the .syx's 0..127 over 127.
    float         startOffset01{0.0f};
    /// PROVEN, E5Oc+24. The keyboard does not control this layer's pitch.
    bool          nonTranspose{false};

    /// Two percentages, [0, 100]. `gatedPercent` is zero unless `basePercent` is
    /// non-zero (5,605 layers to 1 counter-example), which is how Chorus Amount and
    /// Chorus Width relate — Width is only meaningful once Amount is up. But they
    /// quantise on different denominators (k/128 and k/127), which a single Chorus
    /// page would not, so they are NOT named chorus here. docs/12 lays out the
    /// evidence for whoever settles it against hardware.
    float basePercent{0.0f};   ///< E5Oc+27, quantised k/128
    float gatedPercent{0.0f};  ///< E5Oc+31, quantised k/127, matched to the .syx

    /// Two small enumerations, both 0..8, both PROVEN to be real hardware parameters
    /// by their .syx match (702 of 723 and 224 of 245 non-zero readings). The manual
    /// gives the layer exactly one eight-way enumeration — Solo Mode, with eight modes
    /// plus off — and one 24-way one, Assign Group. Two eight-way fields therefore
    /// cannot both be Solo Mode, and neither can be Assign Group, so neither is named.
    ///
    /// BOTH ARE NAMED NOW. The specification lists the layer's parameters in the order the .syx stores
    /// them, which makes +46 LAYER_GLIDE_CURVE and +54 LAYER_SOLO.
    std::uint8_t unknownEnum8a{0};  ///< E5Oc+37, .syx layer+46: Glide Curve, 0 linear, 1..8 exponential
    std::uint8_t unknownEnum8b{0};  ///< E5Oc+25, .syx layer+54: Solo Mode, 0 off; see `SoloMode`

    /// Raw bytes of the chunk's remaining fields, for the inspector and for whoever
    /// finishes this. Sound Start Offset, Delay, Non-transpose and Solo/Assign are
    /// known to be in here and are not yet individually pinned; docs/12 says which
    /// offsets are still live and how often.
    std::uint8_t raw[50]{};
    std::size_t  rawSize{0};
};

// =================================================================================
// Patchcord — `E5Cd`, 36 per layer and 12 or 16 per preset
// =================================================================================
//
// A cord is {source, destination, amount}. The manual: "Proteus 2000 has 24 general
// purpose PatchCords for each layer", and the destination list ends with
// "Cord 1-24 Amount" — so 24 of the 36 stored per layer are the user cords and the
// remaining 12 are the hardwired ones the front panel never shows. Which 12 is not
// established, so all 36 are returned in stored order.
//
// PROVEN: 36 per layer in all 104,329 layers; 12 per preset on the older record
// (2,094 presets) and 16 on the newer (5,237). Source and destination are single
// bytes; the amount is a float.
//
// The source and destination *numbering* is NOT decoded. The manual lists ~64 sources
// and ~64 destinations by name but gives no numbers, and no code-to-name mapping can be
// read out of the bytes. docs/12 has the full census of which codes occur and how
// often, which is the raw material for finishing this against a real unit.
struct CordParams {
    std::uint8_t source{0};       ///< 0 means the cord is off; PROVEN by the all-zero default record.
    std::uint8_t destination{0};
    /// PROVEN range. Cord amount, [-100, +100] on the layer cords. Negative inverts
    /// the source. Note the hardware's amount chart is non-linear per destination
    /// (manual, "PatchCord Amount Chart"); this is the stored amount, not a gain.
    float        amount{0.0f};

    bool isActive() const noexcept { return source != 0 || destination != 0 || amount != 0.0f; }
};

inline constexpr std::size_t kLayerCordCount     = 36;
inline constexpr std::size_t kPresetCordCountMax = 16;

// =================================================================================
// Function generator — `EFGn`, three per layer
// =================================================================================
//
// THE HEADLINE IS THAT THESE ARE UNUSED. All 245,499 function-generator records in the
// corpus are byte-identical except for a single byte in a single record. No factory
// preset in any of the 17 banks programs a function generator, so a voice engine that
// ignores them entirely reproduces every preset here exactly.
//
// The record is 417 bytes and only seven byte positions are ever non-zero, six of them
// the constant default. It is reported, not decoded, and `isDefault` is the only thing
// a caller should need.
struct FuncGenParams {
    bool         isDefault{true};
    /// The one non-constant field: a float that is 4.0815 in every record. The same
    /// number is the default LFO rate, so this is very probably a rate.
    float        defaultRate{4.0815f};
    std::uint8_t unknownByte{16};  ///< EFGn+19, always 16.
};

// =================================================================================
// Layer
// =================================================================================

struct LayerParams {
    /// PROVEN. Matches the zone count Bank finds by walking LIST[E5ZL], in all
    /// 104,329 layers. Carried so a caller can sanity-check the two readers agree.
    std::uint8_t zoneCount{0};

    /// PROVEN position and range against the .syx (3,124 readings, 2,845 agreeing).
    /// Pitch-wheel range in semitones, [0, 24]; -1 is the hardware's "Master", meaning
    /// defer to the global setting. Two values are stored and they are equal in
    /// almost every layer; the .syx has only one field, so the hardware has one
    /// control and the converted bank writes it twice.
    float pitchBendUpSemis{2.0f};
    float pitchBendDownSemis{2.0f};

    ParamWindow keyWindow{};       ///< PROVEN: ETW slot 0.
    ParamWindow velocityWindow{};  ///< PROVEN: ETW slot 1.
    ParamWindow realtimeWindow{};  ///< PROVEN: ETW slot 2 (the Real-time Crossfade range).

    OscillatorParams oscillator{};
    AmpParams        amp{};
    FilterParams     filter{};
    EnvelopeParams   envelope[3]{};   ///< Indexed by EnvelopeSlot.
    LfoParams        lfo[2]{};
    FuncGenParams    funcGen[3]{};
    CordParams       cord[kLayerCordCount]{};

    const EnvelopeParams& env(EnvelopeSlot s) const noexcept {
        return envelope[static_cast<std::size_t>(s)];
    }

    /// Cords with something actually patched. Cheap; no allocation.
    std::size_t activeCordCount() const noexcept;
};

// =================================================================================
// Preset
// =================================================================================

inline constexpr std::size_t kControllerCount = 16;

struct PresetParams {
    std::string name;      ///< From Phdr, UTF-8 from UTF-16LE. Same string Bank reports.
    std::string groupName; ///< PROVEN to be a second name field in Phdr; it holds the
                           ///< preset's category word ("Raw", "Bass", ...). Empty when unset.

    /// PROVEN. The 16 real-time controller slots: `controllerLabel` is the per-preset
    /// name the front panel shows ("Filter", "Filter Q", "Attack", "Wild 1", ...) and
    /// `initialController` is its initial amount. E5CL carries the labels as sixteen
    /// 32-byte UTF-16LE fields, E5IC the sixteen amounts; the two line up index for
    /// index, which is how the pairing was established.
    std::string  controllerLabel[kControllerCount];
    std::uint8_t initialController[kControllerCount]{};

    /// Preset-level cords. 12 on the older record, 16 on the newer.
    CordParams  cord[kPresetCordCountMax]{};
    std::size_t cordCount{0};

    std::vector<LayerParams> layers;

    /// Non-fatal problems: a chunk that was too short, an unexpected child count, a
    /// value clamped into range. A loaded preset with diagnostics still plays.
    std::vector<std::string> diagnostics;
};

// =================================================================================
// Reading
// =================================================================================

/// Reads the parameter payloads of one preset.
///
/// `e5p1` must be the preset's body chunk, exactly as `Bank` gets it from the TOC.
/// Children are walked from `chunk.body()` (offset + 10), the same base Bank uses —
/// the preset body chunk carries the be16 index word, its layer containers do not.
///
/// Returns false only when the chunk stream itself is malformed: a child whose declared
/// size leaves the preset, or a walk that does not land on the end. Everything softer
/// than that — a short E5Fl, a missing LIST[EvL ], an out-of-range stage level — lands
/// in `out.diagnostics` and parsing continues, because a preset that is odd in one
/// corner must still play on stage.
///
/// On false, `error` names the preset and the reason, and `out` is left empty.
bool readPresetParams(const ByteView& view, const Chunk& e5p1, PresetParams& out,
                      std::string& error);

/// The same, for one layer. `e5v1` is a LIST[E5VL] child; its own children start at
/// `offset + 8` because E5V1 is a container with no index word. Exposed for tests and
/// for callers that already hold a layer chunk.
bool readLayerParams(const ByteView& view, const Chunk& e5v1, LayerParams& out,
                     std::vector<std::string>& diagnostics);

/// Chunk tags this reader understands, in addition to the ones in `tags`.
namespace tags {
inline constexpr FourCC Phdr = makeFourCC('P', 'h', 'd', 'r');  // preset header
inline constexpr FourCC E5IC = makeFourCC('E', '5', 'I', 'C');  // initial controller amounts
inline constexpr FourCC E5CL = makeFourCC('E', '5', 'C', 'L');  // controller labels
inline constexpr FourCC E5MP = makeFourCC('E', '5', 'M', 'P');  // two floats, undecoded
inline constexpr FourCC EXPs = makeFourCC('E', 'X', 'P', 's');  // undecoded, effectively constant
inline constexpr FourCC EXEd = makeFourCC('E', 'X', 'E', 'd');  // Proteus X editor extras

inline constexpr FourCC Vhdr = makeFourCC('V', 'h', 'd', 'r');  // layer header
inline constexpr FourCC E5Vs = makeFourCC('E', '5', 'V', 's');  // undecoded, effectively constant
inline constexpr FourCC E5Oc = makeFourCC('E', '5', 'O', 'c');  // oscillator
inline constexpr FourCC E5Am = makeFourCC('E', '5', 'A', 'm');  // amplifier
inline constexpr FourCC E5Fl = makeFourCC('E', '5', 'F', 'l');  // filter
inline constexpr FourCC E5Ev = makeFourCC('E', '5', 'E', 'v');  // envelope
inline constexpr FourCC E5LF = makeFourCC('E', '5', 'L', 'F');  // LFO
inline constexpr FourCC EFGn = makeFourCC('E', 'F', 'G', 'n');  // function generator
inline constexpr FourCC E5Cd = makeFourCC('E', '5', 'C', 'd');  // patchcord
inline constexpr FourCC E5E1 = makeFourCC('E', '5', 'E', '1');  // undecoded (LIST[AEL ])
inline constexpr FourCC ERmp = makeFourCC('E', 'R', 'm', 'p');  // undecoded ramp
inline constexpr FourCC ECCw = makeFourCC('E', 'C', 'C', 'w');  // conditional window, unused

inline constexpr FourCC AEL  = makeFourCC('A', 'E', 'L', ' ');  // LIST type
inline constexpr FourCC RmpL = makeFourCC('R', 'm', 'p', 'L');  // LIST type
inline constexpr FourCC CrdL = makeFourCC('C', 'r', 'd', 'L');  // LIST type: patchcords
inline constexpr FourCC CCWL = makeFourCC('C', 'C', 'W', 'L');  // LIST type
inline constexpr FourCC EvL  = makeFourCC('E', 'v', 'L', ' ');  // LIST type: envelopes
inline constexpr FourCC LFOL = makeFourCC('L', 'F', 'O', 'L');  // LIST type: LFOs
inline constexpr FourCC FuGL = makeFourCC('F', 'u', 'G', 'L');  // LIST type: function generators
}  // namespace tags

}  // namespace proteus
