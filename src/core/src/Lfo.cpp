#include "proteus/Lfo.h"

#include "proteus/ParameterIds.h"
#include "proteus/PresetParams.h"

#include <cmath>

namespace proteus {

static_assert(kLfoShapeCountEngine == kLfoShapeCount,
              "the engine's shape count must match the parser's; both are the manual's 17");

namespace {

constexpr float kTwoPi = 6.28318530717958647692f;

constexpr float clampRate(float hz) noexcept {
    if (!(hz >= kLfoMinHz)) return kLfoMinHz;   // also catches NaN
    return hz > kLfoMaxHz ? kLfoMaxHz : hz;
}

constexpr float wrap01(float p) noexcept {
    // Rates are bounded and blocks are short, so one subtract is always enough; the loop is here
    // only so a pathological sample rate cannot leave the phase outside [0,1).
    while (p >= 1.0f) p -= 1.0f;
    while (p < 0.0f) p += 1.0f;
    return p;
}

/// Bipolar pulse of a given duty cycle. The manual's pulse shapes are named by duty: 33%, 25%,
/// 16% and 12%.
constexpr float pulse(float p, float duty) noexcept { return p < duty ? 1.0f : -1.0f; }

// ---------------------------------------------------------------------------------------------
// The patterned shapes.
//
// INFERRED, every one of them. The manual draws these as pictures with no numbers and no step
// counts, so what is encoded below is what each NAME describes, expressed as a stepped sequence
// over one cycle and normalised to [-1, 1]. They sit in tables so that correcting one against a
// real unit is a table edit and touches nothing else.
//
// The step VALUES are chosen so that a cord into Pitch at the amount the manual's own chart gives
// for the interval produces that interval: `modscale::kPitchSemitonesAtFullScale` is 31.6
// semitones at +100, so a step value of 12/31.6 = 0.3797 is one octave at full cord amount. That
// makes "Octaves" actually play octaves when it is patched the way the manual describes, which is
// the only check available without hardware.
// ---------------------------------------------------------------------------------------------

constexpr float kSemitoneStep = 1.0f / 31.6f;   // one semitone at a full-scale pitch cord

/// "Pat: Octaves" — root, octave up, root, octave up.
constexpr float kPatOctaves[] = { 0.0f, 12.0f * kSemitoneStep, 0.0f, 12.0f * kSemitoneStep };
/// "Pat: Fifth+Octave" — root, fifth, octave, fifth.
constexpr float kPatFifthOctave[] = { 0.0f, 7.0f * kSemitoneStep, 12.0f * kSemitoneStep,
                                      7.0f * kSemitoneStep };
/// "Pat: Sus4 Trip" — a suspended-fourth triplet: root, fourth, fifth.
constexpr float kPatSus4Trip[] = { 0.0f, 5.0f * kSemitoneStep, 7.0f * kSemitoneStep };
/// "Pat: Neener" — the two-note taunt, a minor third down and back, as the name says.
constexpr float kPatNeener[] = { 0.0f, -3.0f * kSemitoneStep };
/// "Hemi-Quaver" — a dotted, uneven eighth-note figure. Eight steps, alternating long and short
/// emphasis, which is what the name means and what the drawing shows.
constexpr float kHemiQuaver[] = { 1.0f, 0.5f, 1.0f, 0.5f, -0.5f, -1.0f, -0.5f, -1.0f };

template <std::size_t N>
constexpr float stepped(const float (&table)[N], float p) noexcept {
    const std::size_t i = static_cast<std::size_t>(p * static_cast<float>(N));
    return table[i < N ? i : N - 1];
}

}  // namespace

float lfoRateFromIndex(float index0to127) noexcept {
    const float i = index0to127 < 0.0f ? 0.0f : (index0to127 > 127.0f ? 127.0f : index0to127);
    return clampRate(1.589135f * std::pow(2.0f, i / 35.0f) - 1.507666f);
}

float lfoIndexFromRate(float hz) noexcept {
    const float r = clampRate(hz);
    const float v = (r + 1.507666f) / 1.589135f;
    if (!(v > 0.0f)) return 0.0f;
    const float i = 35.0f * std::log2(v);
    return i < 0.0f ? 0.0f : (i > 127.0f ? 127.0f : i);
}

float lfoDelayFromIndex(float index0to127) noexcept {
    const float i = index0to127 < 0.0f ? 0.0f : (index0to127 > 127.0f ? 127.0f : index0to127);
    return 0.14875f * (std::pow(2.0f, i / 17.6f) - 1.0f);
}

float lfoIndexFromDelay(float seconds) noexcept {
    if (!(seconds > 0.0f)) return 0.0f;
    const float i = 17.6f * std::log2(1.0f + seconds / 0.14875f);
    return i > 127.0f ? 127.0f : i;
}

namespace {
/// In `params::kLfoShapes` order.
constexpr std::uint8_t kShapeForChoice[] = {
    static_cast<std::uint8_t>(LfoShape::Triangle),    static_cast<std::uint8_t>(LfoShape::Sine),
    static_cast<std::uint8_t>(LfoShape::Sawtooth),    static_cast<std::uint8_t>(LfoShape::Square),
    static_cast<std::uint8_t>(LfoShape::Pulse33),     static_cast<std::uint8_t>(LfoShape::Pulse25),
    static_cast<std::uint8_t>(LfoShape::Random),      kLfoShapeRandomSmooth,
    static_cast<std::uint8_t>(LfoShape::Pulse16),     static_cast<std::uint8_t>(LfoShape::Pulse12),
    static_cast<std::uint8_t>(LfoShape::PatOctaves),  static_cast<std::uint8_t>(LfoShape::PatFifthOctave),
    static_cast<std::uint8_t>(LfoShape::PatSus4Trip), static_cast<std::uint8_t>(LfoShape::PatNeener),
    static_cast<std::uint8_t>(LfoShape::Sine12),      static_cast<std::uint8_t>(LfoShape::Sine135),
    static_cast<std::uint8_t>(LfoShape::SinePlusNoise), static_cast<std::uint8_t>(LfoShape::HemiQuaver),
};
constexpr int kNumShapeChoices = static_cast<int>(sizeof(kShapeForChoice));
static_assert(kNumShapeChoices == static_cast<int>(params::kNumLfoShapes));
}  // namespace

std::uint8_t lfoShapeForChoice(int choice) noexcept {
    return kShapeForChoice[choice >= 0 && choice < kNumShapeChoices ? choice : 0];
}

int lfoChoiceForShape(std::uint8_t shapeIndex) noexcept {
    for (int c = 0; c < kNumShapeChoices; ++c)
        if (kShapeForChoice[c] == shapeIndex) return c;
    return 0;   // an unknown byte plays as a triangle, and so that is what the page shows
}

template <int Lanes>
float LfoBank<Lanes>::shapeValue(std::uint8_t shapeIndex, float phase01,
                                 std::uint32_t& rng) noexcept {
    const float p = wrap01(phase01);
    switch (static_cast<LfoShape>(shapeIndex)) {
        case LfoShape::Random: {
            // Sample and hold. The caller re-seeds the held value at each cycle boundary; here it
            // simply draws, so `shapeValue` stays a pure function of (shape, phase, rng).
            rng = rng * 1664525u + 1013904223u;
            return static_cast<float>(static_cast<std::int32_t>(rng)) * (1.0f / 2147483648.0f);
        }
        case LfoShape::Triangle:
            // Rises from -1 at phase 0 to +1 at the half point and back.
            return p < 0.5f ? (4.0f * p - 1.0f) : (3.0f - 4.0f * p);
        case LfoShape::Sawtooth:
            return 2.0f * p - 1.0f;
        case LfoShape::Sine:
            return std::sin(kTwoPi * p);
        case LfoShape::Square:
            return pulse(p, 0.5f);
        case LfoShape::Pulse33:  return pulse(p, 0.33f);
        case LfoShape::Pulse25:  return pulse(p, 0.25f);
        case LfoShape::Pulse16:  return pulse(p, 0.16f);
        case LfoShape::Pulse12:  return pulse(p, 0.12f);
        case LfoShape::PatOctaves:     return stepped(kPatOctaves, p);
        case LfoShape::PatFifthOctave: return stepped(kPatFifthOctave, p);
        case LfoShape::PatSus4Trip:    return stepped(kPatSus4Trip, p);
        case LfoShape::PatNeener:      return stepped(kPatNeener, p);
        case LfoShape::Sine12:
            // "Sine 1,2": the fundamental plus its octave. Normalised so the peak is 1.
            return (std::sin(kTwoPi * p) + 0.5f * std::sin(2.0f * kTwoPi * p)) / 1.5f;
        case LfoShape::Sine135:
            // "Sine 1,3,5": the fundamental and its third and fifth harmonics — a sine on its way
            // to a square, which is how the figure draws it.
            return (std::sin(kTwoPi * p) + 0.333333f * std::sin(3.0f * kTwoPi * p)
                    + 0.2f * std::sin(5.0f * kTwoPi * p)) / 1.533333f;
        case LfoShape::SinePlusNoise: {
            rng = rng * 1664525u + 1013904223u;
            const float n = static_cast<float>(static_cast<std::int32_t>(rng))
                          * (1.0f / 2147483648.0f);
            return 0.8f * std::sin(kTwoPi * p) + 0.2f * n;
        }
        case LfoShape::HemiQuaver: return stepped(kHemiQuaver, p);
    }
    // The 17th shape never occurs in the corpus and an out-of-range byte is the converter writing
    // -1 (247 records do, per docs/12 §5). Triangle is the record's own default shape.
    return p < 0.5f ? (4.0f * p - 1.0f) : (3.0f - 4.0f * p);
}

template <int Lanes>
void LfoBank<Lanes>::prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    reset();
}

template <int Lanes>
void LfoBank<Lanes>::reset() noexcept {
    for (int lane = 0; lane < Lanes; ++lane) {
        phase_[lane]    = 0.0f;
        rateHz_[lane]   = 4.0815f;
        rateScale_[lane] = 1.0f;
        value_[lane]    = 0.0f;
        delay_[lane]    = 0;
        shape_[lane]    = static_cast<std::uint8_t>(LfoShape::Triangle);
        keySync_[lane]  = true;
        held_[lane]     = 0.0f;
        heldBefore_[lane] = 0.0f;
        lastStep_[lane] = 0xFF;
        // A per-lane seed, so four lanes on the same random shape are not the same noise and a
        // reset reproduces exactly.
        rng_[lane] = 0x9E3779B9u ^ (static_cast<std::uint32_t>(lane) * 0x85EBCA6Bu);
    }
}

template <int Lanes>
void LfoBank<Lanes>::restart(int lane) noexcept {
    phase_[lane]    = 0.0f;
    lastStep_[lane] = 0xFF;
    value_[lane]    = 0.0f;
}

template <int Lanes>
void LfoBank<Lanes>::noteOn(int lane, const LfoSettings& settings) noexcept {
    if (lane < 0 || lane >= Lanes) return;

    shape_[lane]   = settings.shapeIndex;
    keySync_[lane] = settings.keySync;

    // Variation: "the higher the value entered, the greater the note to note variation in the
    // LFO". A per-note multiplier on the rate, drawn once here, centred on 1 so variation 0 is
    // exactly the programmed rate. +-50% at variation 1.0, which is the widest reading of
    // "slightly different modulation rate" that still leaves the rate recognisable.
    rateScale_[lane] = 1.0f;
    if (settings.variation > 0.0f) {
        const std::uint32_t r = nextRandom(lane);
        const float u = static_cast<float>(static_cast<std::int32_t>(r)) * (1.0f / 2147483648.0f);
        rateScale_[lane] = 1.0f + 0.5f * settings.variation * u;
    }
    rateHz_[lane] = clampRate(settings.rateHz * rateScale_[lane]);

    const double delay = settings.delaySeconds > 0.0f ? settings.delaySeconds : 0.0f;
    delay_[lane] = static_cast<std::int32_t>(delay * sampleRate_);

    if (settings.keySync) restart(lane);
}

template <int Lanes>
void LfoBank<Lanes>::noteOff(int) noexcept {
    // Nothing: the manual gives the LFO no key-up behaviour, and a release that is still
    // modulating is the point of a free-running LFO.
}

template <int Lanes>
void LfoBank<Lanes>::setRateHz(int lane, float hz) noexcept {
    if (lane < 0 || lane >= Lanes) return;
    rateHz_[lane] = clampRate(hz * rateScale_[lane]);
}

template <int Lanes>
void LfoBank<Lanes>::retrigger(int lane) noexcept {
    if (lane < 0 || lane >= Lanes) return;
    restart(lane);
}

template <int Lanes>
std::uint32_t LfoBank<Lanes>::nextRandom(int lane) noexcept {
    rng_[lane] = rng_[lane] * 1664525u + 1013904223u;
    return rng_[lane];
}

template <int Lanes>
void LfoBank<Lanes>::advance(int samples) noexcept {
    if (samples <= 0) return;
    const float dt = static_cast<float>(samples / sampleRate_);

    for (int lane = 0; lane < Lanes; ++lane) {
        if (delay_[lane] > 0) {
            delay_[lane] -= samples;
            // Held at zero through the delay: "Delay" is a wait before the wave starts, and zero
            // is the value that adds nothing at a summing node.
            value_[lane] = 0.0f;
            continue;
        }

        const float before = phase_[lane];
        phase_[lane] = wrap01(before + rateHz_[lane] * dt);
        const bool wrapped = phase_[lane] < before;

        const std::uint8_t shape = shape_[lane];
        if (shape == static_cast<std::uint8_t>(LfoShape::Random) || shape == kLfoShapeRandomSmooth) {
            // Sample and hold, once per cycle: the shape is a staircase, not noise.
            if (wrapped || lastStep_[lane] == 0xFF) {
                std::uint32_t r = rng_[lane];
                heldBefore_[lane] = held_[lane];
                held_[lane] = shapeValue(static_cast<std::uint8_t>(LfoShape::Random), phase_[lane], r);
                rng_[lane] = r;
                lastStep_[lane] = 0;
            }
            value_[lane] = shape == kLfoShapeRandomSmooth
                               ? heldBefore_[lane] + (held_[lane] - heldBefore_[lane]) * phase_[lane]
                               : held_[lane];
            continue;
        }

        std::uint32_t r = rng_[lane];
        value_[lane] = shapeValue(shape, phase_[lane], r);
        rng_[lane] = r;
        lastStep_[lane] = 0;
    }
}

template class LfoBank<1>;
template class LfoBank<4>;

}  // namespace proteus
