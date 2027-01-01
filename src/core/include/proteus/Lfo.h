// Lfo.h — `Lanes` low-frequency oscillators, advanced together.
//
// The modulation matrix lists "LFO 1 & 2 (+, ±)" among its sources and the engine had no LFO at
// all, so this is the other half of making a cord from an LFO mean something.
//
// WHAT THE RECORD GIVES US, AND WHAT IT DOES NOT (PresetParams.h, docs/12 §5):
//   * rate in Hz directly, never zero, measured range [0.08, 18.147] — which is the manual's own
//     stated LFO span, "absolute frequency values from 0.08 Hz to 18.14 Hz", to the hundredth.
//     PROVEN. So this class takes Hz and needs no rate table.
//   * a shape byte, 0..15 in the corpus (the manual draws 17 shapes, so one is never used by a
//     factory preset). PROVEN that the byte is the shape; INFERRED that index order is the
//     manual's drawing order, because the figure is a picture and not a numbered table. That
//     assignment is the one thing here a real unit could still correct, which is why
//     `LfoShape` stays the raw byte all the way down and `shapeValue()` switches on it in one
//     place.
//   * delay in seconds, key sync on/off. INFERRED position for delay, PROVEN position for sync.
//   * tempo-based rates: master tempo divided by one of 25 divisions. The division table is the
//     manual's and the caller resolves it to Hz; this class only ever sees Hz.
//
// THE SHAPES THAT ARE DRAWINGS. Six of the seventeen are ordinary geometry (triangle, sawtooth,
// sine, square and the pulse widths) and one is sample-and-hold random. The rest — the manual's
// "Pat: Octaves", "Pat: Fifth+Octave", "Pat: Sus4 Trip", "Pat: Neener", the two multi-sine shapes
// and "Hemi-Quaver" — are *stepped patterns* drawn as a picture with no numbers. They are
// implemented here as the step sequences their names describe, every one marked INFERRED at its
// table, and they are isolated in tables precisely so that correcting one against a unit is a
// table edit. None of them is used by a factory preset in a way that changes a note's pitch
// without a cord, so a wrong step table is audible only where a preset patches that shape.
//
// VARIATION is in the manual (0..100: "sets the amount of random variation of the LFO each time
// you press a key ... since each note played has a slightly different modulation rate") and the
// field that would hold it is NOT decoded — docs/12 is explicit that `E5LF+4` is rate-like, not
// percentage-like, and "is not named Variation". So `setVariation` exists, defaults to zero, and
// nothing in the preset path sets it. A player's own cord can.
//
// Real-time contract (docs/11): no allocation, no locks, no file IO, no exceptions. Phase is a
// float in [0,1) per lane; one add and one wrap per lane per control block. The random shapes use
// a per-lane LCG held in the object, so two voices on the same shape are independent and a
// rendering is reproducible from a reset.
//
// RATE, NOT AUDIO. An LFO is evaluated once per control block like everything else in the
// modulation path, not per sample: `ModMatrix.h` explains why 32 samples is the finest rate
// anything downstream can observe. At 48 kHz that is a 1.5 kHz update, which is four orders of
// magnitude above the 18.1 Hz the fastest LFO runs at.
#pragma once

#include <cstdint>

namespace proteus {

/// The 17 shapes in the manual's figure, in the order it draws them. Mirrors
/// `PresetParams.h`'s `LfoShape` exactly, including the INFERRED index order — the two must not
/// drift, and a static_assert in Lfo.cpp holds them together.
inline constexpr std::uint8_t kLfoShapeCountEngine = 17;

/// The manual's stated LFO span. Measured over all 208,658 LFO records in the corpus as
/// [0.08, 18.147] Hz, which matches the manual to the hundredth. Rates are clamped into it, so a
/// corrupt record cannot produce a DC offset dressed up as an LFO or an audio-rate oscillator in
/// the modulation path.
inline constexpr float kLfoMinHz = 0.08f;
inline constexpr float kLfoMaxHz = 18.15f;

/// One LFO's settings. POD; copied into a lane at note-on.
struct LfoSettings {
    float        rateHz{4.0815f};      ///< the record's own default
    std::uint8_t shapeIndex{1};        ///< raw byte; 0..16, anything else is treated as triangle
    float        delaySeconds{0.0f};
    bool         keySync{true};        ///< restart the wave at note-on; false is free-running
    /// 0..1. The manual's Variation as a fraction. Not set from any preset: see the header.
    float        variation{0.0f};
};

/// `Lanes` LFOs in structure-of-arrays, the same shape as EnvelopeBank and SvfSection.
template <int Lanes>
class LfoBank {
public:
    static_assert(Lanes >= 1 && Lanes <= 16, "lane count out of range");
    static constexpr int kLanes = Lanes;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    /// Starts `lane`. A key-synced LFO restarts at phase 0; a free-running one keeps the phase it
    /// had, which is what "free run" means and is audible as the note-to-note variety the
    /// hardware has.
    void noteOn(int lane, const LfoSettings& settings) noexcept;
    void noteOff(int lane) noexcept;

    /// Live rate change, for a `LFO 1 Rate` cord. Clamped into the hardware's span.
    void setRateHz(int lane, float hz) noexcept;
    /// `LFO n Trigger` as a destination: restart the wave now.
    void retrigger(int lane) noexcept;

    /// Advances every lane by `samples` and leaves the new value readable. One call per control
    /// block.
    void advance(int samples) noexcept;

    /// The current output, bipolar [-1, 1]. `ModMatrix::setBipolarGroup` turns this into the
    /// manual's "+" and "±" forms.
    [[nodiscard]] float value(int lane) const noexcept { return value_[lane]; }
    [[nodiscard]] float phase(int lane) const noexcept { return phase_[lane]; }
    [[nodiscard]] float rateHz(int lane) const noexcept { return rateHz_[lane]; }
    /// True once the delay has elapsed. Before that the output is held at zero, which is what a
    /// delayed LFO does: "Delay" is a wait, not a fade.
    [[nodiscard]] bool  running(int lane) const noexcept { return delay_[lane] <= 0; }

    /// Evaluates one shape at one phase. Exposed so a test can check a shape without a bank, and
    /// so the UI can draw the wave the player selected from the same code that plays it.
    /// `rng` is advanced for the random shapes; pass a stable seed for a reproducible drawing.
    [[nodiscard]] static float shapeValue(std::uint8_t shapeIndex, float phase01,
                                          std::uint32_t& rng) noexcept;

private:
    void restart(int lane) noexcept;
    std::uint32_t nextRandom(int lane) noexcept;

    double sampleRate_ = 48000.0;

    float         phase_[Lanes]{};       ///< [0,1)
    float         rateHz_[Lanes]{};
    float         rateScale_[Lanes]{};   ///< this note's Variation, 1 when there is none
    float         value_[Lanes]{};
    std::int32_t  delay_[Lanes]{};       ///< samples left before the wave starts
    std::uint8_t  shape_[Lanes]{};
    bool          keySync_[Lanes]{};
    /// Sample-and-hold state for the random shapes, and the step index for the patterned ones.
    float         held_[Lanes]{};
    float         heldBefore_[Lanes]{};  ///< where a smooth random slides from
    std::uint8_t  lastStep_[Lanes]{};
    std::uint32_t rng_[Lanes]{};
};

extern template class LfoBank<1>;
extern template class LfoBank<4>;

using LfoMono = LfoBank<1>;
using LfoQuad = LfoBank<4>;

/// The hardware's index-to-Hz curve, for a caller holding a `.syx` rate index rather than the
/// `.exb`'s Hz. Fitted to all 72 measured index/Hz pairs with a maximum absolute error of
/// 0.00063 Hz including both endpoints (docs/12 §5): index 0 is 0.081 Hz and index 127 is
/// 18.147 Hz. A formula, not a table.
[[nodiscard]] float lfoRateFromIndex(float index0to127) noexcept;

/// The LFO Delay control's 0..127 in seconds, and back. Fitted to the 34 delays that presets present
/// in both file formats store, to within 2%: 7 is 47 ms, 40 is 0.57 s, 79 is 3.2 s.
[[nodiscard]] float lfoDelayFromIndex(float index0to127) noexcept;
[[nodiscard]] float lfoIndexFromDelay(float seconds) noexcept;

/// Our own extra shape: random, but sliding from one value to the next. No preset stores it.
inline constexpr std::uint8_t kLfoShapeRandomSmooth = 17;

/// Between the shape list a player chooses from (`params::kLfoShapes`, append-only) and the shape
/// index the record and the engine use.
[[nodiscard]] std::uint8_t lfoShapeForChoice(int choice) noexcept;
[[nodiscard]] int          lfoChoiceForShape(std::uint8_t shapeIndex) noexcept;

/// The inverse, for modulating the rate. A `LFO n Rate` cord moves the INDEX, not the frequency,
/// because the curve is strongly non-linear and a fixed cord amount has to mean a fixed musical
/// interval at both ends of the range (see `modscale::kLfoRateIndexAtFullScale`).
[[nodiscard]] float lfoIndexFromRate(float hz) noexcept;

}  // namespace proteus
