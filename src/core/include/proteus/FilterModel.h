// FilterModel.h — the 50 Z-plane filter types as DATA, plus the coefficient-domain
// maths that turns a model's two frames into section coefficients.
//
// THE MODEL IS DATA, NOT CODE. Frame A and Frame B are loadable values. Everything
// is normalised — frequency *ratios*, not absolute Hz, and Q multipliers, not
// absolute Q — so that a fitter working from measured hardware can emit exactly
// these fields and replace the hand-designed frames without the DSP changing by one
// line. Each model carries `provenance` and `fitErrorDb` so QA has a per-filter
// number rather than an adjective.
//
// Sources: docs/07-filter-types.md (the 50 names, orders and classes),
// docs/10-rossum-patent.md (US5170369A — E-MU's own disclosure of the mechanism,
// expired, free to implement), docs/05-zplane-research.md (topology decision).
#pragma once

#include <cstdint>
#include <cmath>

namespace proteus {

inline constexpr int kMaxSections    = 6;   // 12 poles
inline constexpr int kNumFilterTypes = 50;  // docs/07 — all of them

enum class FilterClass : std::uint8_t {
    LPF, HPF, BPF, EQPlus, EQMinus, VOW, REZ, PHA, FLG, DST, SFX, WAH
};

enum class Topology : std::uint8_t {
    // A 6-deep cascade cannot hold a narrow hot resonant peak: cascading identical
    // resonant sections raises the peak height, and compensating with a lower R
    // widens it. Measured in test_zplane.cpp ("cascade vs parallel").
    Series,
    // Normalised bandpasses summed with explicit per-formant gain and alternating
    // signs on adjacent formants. Also removes the 6-deep dependency chain, which
    // makes these the *cheapest* 12-pole models rather than the most expensive.
    Parallel
};

enum class Provenance : std::uint8_t {
    Unimplemented,  // name/order/class known from the manual, frames not designed yet
    HandDesigned,   // frames designed from documentation
    Fitted          // frames fitted to measured hardware
};

enum class MorphInterp : std::uint8_t {
    // What the hardware does (docs/10): linear interpolation of approximately
    // log-encoded raw coefficients at 16-bit precision. Default, because for an
    // emulator fidelity beats practice and the artefacts are part of the sound.
    HardwareCoeffCode,
    // Better DSP practice (docs/05): interpolate (log f, log Q) and map to (g, R).
    // Kept behind a runtime flag as the "improved" mode.
    ImprovedLogFreqQ
};

// --------------------------------------------------------------------------
// One 2-pole section of one frame. All normalised.
// --------------------------------------------------------------------------
struct SectionFrame {
    float freqRatio = 1.0f;          // multiple of the model's base frequency
    float q         = 0.70710678f;   // section Q before the Q knob's multiplier
    float mLP       = 1.0f;          // output mix -> this is what makes the zeros
    float mBP       = 0.0f;
    float mHP       = 0.0f;
    float gain      = 1.0f;          // signed; alternating on adjacent formants

    /// The section's gain AT its own frequency, as a plain ratio, independent of `q`. Negative
    /// means "not used: take mBP as it stands". With it, a bell, a notch and a shelf keep their
    /// stated height while Freq and Q move their width. A `qIsGain` model ignores it and sets
    /// its own from the Q parameter.
    float peak      = -1.0f;
    /// How far the section follows Freq: 1 moves with it, 0 stays at freqRatio x 1 kHz whatever
    /// Freq does (a bass shelf), -1 moves the opposite way. Fractions are fractions of an octave
    /// per octave, pivoting at 1 kHz.
    float track     = 1.0f;
};

struct ModelFrame {
    SectionFrame s[kMaxSections]{};
};

/// The model's two frames at one setting of the Q parameter.
///
/// WHY. On most of the fifty, Q is not a resonance: it turns notches from shallow to deep, moves
/// a ring to another pitch, picks another vowel or flips a boost into a cut. So a model may give
/// its frames at up to four positions of Q and the note takes the blend at its own Q. Q latches at
/// note-on, so the blend is worked out once per note and the audio loop never sees it.
struct QStop {
    float      q01   = 1.0f;
    float      drive = 0.0f;    // input saturation at this Q, same meaning as inputDrive
    ModelFrame a{};
    ModelFrame b{};
};
inline constexpr int kMaxQStops = 4;

struct FilterModel {
    const char*  name     = "";
    std::uint8_t id       = 0;                 // 1..50, matches docs/07's table
    FilterClass  cls      = FilterClass::LPF;
    std::uint8_t poles    = 2;
    std::uint8_t sections = 1;
    Topology     topology = Topology::Series;

    // Saturation, per model so it costs nothing on the rest.
    bool  inLoopSaturation = false;
    float inputDrive       = 0.0f;   // 0 == saturator bypassed entirely

    // Freq axis. There is NO separate morph parameter: the hardware filter page has
    // exactly two controls, Freq (0-255) and Q, and Freq IS the morph axis, driving
    // both the morph position and a frequency shift, differently per model.
    //   baseHz = refHz * 2^(freqSpanOct * (freq01 - freqCenter01))
    //   x      = clamp(morphOffset + morphDepth * freq01, 0, 1)
    // morphDepth == 0 means the model does not morph at all and Freq is a plain
    // cutoff — which is the correct behaviour for the conventional types.
    float refHz        = 1000.0f;
    float freqSpanOct  = 10.0f;
    float freqCenter01 = 0.5f;
    float morphOffset  = 0.0f;
    float morphDepth   = 0.0f;

    // Populated by the level test in tests/unit/test_zplane.cpp and pasted back
    // here, so every model sits inside +/-3 dB of the others on pink noise.
    float makeupGainDb = 0.0f;

    /// The swept EQs only: the Q parameter is the band's gain, -24 to +23.6 dB, and not a Q.
    bool qIsGain = false;

    Provenance provenance = Provenance::Unimplemented;
    float      fitErrorDb = -1.0f;   // negative == not measured against hardware

    ModelFrame a{};
    ModelFrame b{};

    /// 0: the Q knob multiplies every section's Q (a and b above are the whole model).
    /// 2..4: `stop[]`, in rising q01, is the model, and a and b repeat stop[0] for readers that
    /// want one representative pair of frames.
    std::uint8_t qStops = 0;
    QStop stop[kMaxQStops]{};
};

/// The frames and drive a note gets at `q01` from a model with Q stops. Exact at a stop.
/// Frequencies, widths and levels blend geometrically, which is how the ear hears them.
void blendQStops(const FilterModel& model, float q01, ModelFrame& a, ModelFrame& b,
                 float& drive) noexcept;

// Index is 1..50 as in docs/07. Out of range returns the first model.
const FilterModel& filterModel(int index) noexcept;
int  numFilterModels() noexcept;
bool filterModelImplemented(int index) noexcept;

// Not real-time safe by contract — call from the loader thread. Lets a fitter
// replace frames, and lets the level test write back measured makeup gains.
bool loadFilterModel(int index, const FilterModel& model) noexcept;
bool setFilterModelMakeupGainDb(int index, float db) noexcept;
bool setFilterModelFitError(int index, float fitErrorDb, Provenance p) noexcept;

// --------------------------------------------------------------------------
// Coefficient domain.
//
// Pole-pair convention here is denominator = 1 + b1*z^-1 + b2*z^-2, so for poles at
// r*exp(+/-j*theta): b1 = -2r*cos(theta), b2 = r^2.
//
// The patent transforms these so they are always positive and usable with unsigned
// multiplies: B1' = B1 + 2 and B2' = 1 - B2, encoded approximately logarithmically
// with the pole-radius term scaled by its distance from unity (B2' = 1 - r^2 is
// literally that distance), decoded by a shift driven by the top four bits.
//
// NOTE ON INFERENCE. The patent states the transforms, the approximate-log encoding,
// the four-bit-driven shift and the 16-bit width, but not the exact field split. The
// 4-bit exponent / 12-bit mantissa split below is our reading of it. The sign
// convention on B1 is also not pinned down by the text, and does not matter: a sign
// flip is affine, so linear interpolation commutes with it and the morph path is
// identical either way.
// --------------------------------------------------------------------------

inline constexpr float kPi = 3.14159265358979323846f;

// tan(w) by its continued-fraction expansion, exact enough and with no transcendental
// call: tan w = w(945 - 105w^2 + w^4) / (945 - 420w^2 + 15w^4).
// Valid to ~0.02% over w in (0, 0.45*pi]; measured in test_zplane.cpp. Used at
// control-block rate only, never per sample.
inline float fastTanW(float w) noexcept {
    const float wmax = 0.45f * kPi;
    if (w > wmax) w = wmax;
    if (w < 1.0e-6f) w = 1.0e-6f;
    const float w2 = w * w;
    const float w4 = w2 * w2;
    return w * (945.0f - 105.0f * w2 + w4) / (945.0f - 420.0f * w2 + 15.0f * w4);
}

// The pole coefficients are held in DOUBLE, deliberately. At a low cutoff b1 -> -2
// and b2 -> 1, so 1 + b1 + b2 (== B1' - B2') is a cancelling difference of order
// (1 - r)^2 between two numbers of order 1. In float32 that loses the cutoff
// entirely: measured 21% cutoff error at 20 Hz / 48 kHz with no quantisation at all.
// Double here costs nothing — this runs once per section per control block — and it
// means the error the tests report is the HARDWARE's 16-bit quantisation and
// nothing of ours.
struct PoleCoeffs { double b1; double b2; };
struct SvfCoeffs  { float  g;  float  k;  };

// (g, k) -> z-plane pole coefficients. This is the bilinear transform of
// s^2 + k*s + 1 with prewarping already folded into g, so the poles below are
// exactly the poles the TPT section realises.
inline PoleCoeffs svfToPoleCoeffs(float gf, float kf) noexcept {
    const double g  = static_cast<double>(gf);
    const double k  = static_cast<double>(kf);
    const double g2 = g * g;
    const double d  = 1.0 / (1.0 + k * g + g2);
    return PoleCoeffs{ 2.0 * (g2 - 1.0) * d, (1.0 - k * g + g2) * d };
}

// The exact inverse. Given the pole pair the hardware's interpolation landed on,
// this is the (g, k) that makes the TPT section sit on those same poles — which is
// how we get the hardware's pole path and TPT's benign state reinterpretation at the
// same time.
//   g^2 = (1 + b1 + b2) / (1 - b1 + b2)
//   k   = (1 + g^2)(1 - b2) / (g (1 + b2))
// The k form deliberately avoids dividing by b1: b1 = 0 at fc = fs/4, which is in
// the middle of the audio band.
inline SvfCoeffs poleCoeffsToSvf(double b1, double b2) noexcept {
    // Clamp to the strictly-stable, strictly-complex region. b2 < 1 is already
    // guaranteed by the B2' = 1 - B2 encoding; |b1| < 1 + b2 is not, so it is
    // enforced here. Both clamps also keep g^2 positive.
    if (b2 < 0.0)      b2 = 0.0;
    if (b2 > 0.9999999) b2 = 0.9999999;
    const double lim = (1.0 + b2) * 0.9999999;
    if (b1 >  lim) b1 =  lim;
    if (b1 < -lim) b1 = -lim;

    const double num = 1.0 + b1 + b2;
    const double den = 1.0 - b1 + b2;
    const double g2  = num / den;
    const double g   = std::sqrt(g2);
    const double k   = (1.0 + g2) * (1.0 - b2) / (g * (1.0 + b2));
    return SvfCoeffs{ static_cast<float>(g), static_cast<float>(k) };
}

// True if poleCoeffsToSvf would have had to clamp — used by the tests to count how
// often the morph path leaves the complex-pole region.
inline bool poleCoeffsNeedClamp(double b1, double b2) noexcept {
    return !(b2 >= 0.0 && b2 <= 0.9999999
             && b1 <= (1.0 + b2) * 0.9999999
             && b1 >= -(1.0 + b2) * 0.9999999);
}

// --- the patent's approximately-logarithmic 16-bit coefficient code -------------
// 4-bit exponent in the top nibble, 12-bit mantissa below it, representing
// v = (0.5 + m/8190) * 2^(nibble - 15) for v in (2^-16, 1]. Decoding is a shift
// driven by the top four bits, as disclosed.
//
// The exponent field is stored inverted (nibble = 15 - e) so that the packed 16-bit
// integer is MONOTONE INCREASING in v. That matters: with the exponent stored
// straight, interpolating two codes whose exponents differ walks the mantissa to full
// scale and then drops a whole octave at the field boundary, which would put a large
// discontinuity in the middle of a morph. Monotone coding makes linear interpolation
// of two codes stay inside the interval between the two decoded values, which is the
// structural reason the hardware method cannot go unstable here. Inverted or not it
// is still a shift driven by the top four bits, so the disclosure is satisfied, and
// it is what makes the code an approximate logarithm at all.
inline constexpr float kCodeScale[16] = {
    1.0f,          0.5f,          0.25f,         0.125f,
    0.0625f,       0.03125f,      0.015625f,     0.0078125f,
    0.00390625f,   0.001953125f,  0.0009765625f, 0.00048828125f,
    0.000244140625f, 0.0001220703125f, 6.103515625e-05f, 3.0517578125e-05f
};

inline std::uint16_t encodeLogCoeff(double v) noexcept {
    if (!(v > 0.0)) return 0x0000u;           // smallest representable
    if (v >= 1.0)   return 0xFFFFu;           // e = 0, mantissa full scale
    int e = 0;
    while (v < 0.5 && e < 15) { v *= 2.0; ++e; }
    int m = static_cast<int>((v - 0.5) * (2.0 * 4095.0) + 0.5);
    if (m < 0)    m = 0;
    if (m > 4095) m = 4095;
    return static_cast<std::uint16_t>(((15 - e) << 12) | m);
}

inline double decodeLogCoeff(std::uint16_t code) noexcept {
    const int e = 15 - ((code >> 12) & 0x0F);
    const int m = code & 0x0FFF;
    return (0.5 + static_cast<double>(m) * (0.5 / 4095.0))
           * static_cast<double>(kCodeScale[e]);
}

// C(x) = Ca + x(Cb - Ca), on the encoded values, x a 16-bit interpolating variable.
inline std::uint16_t lerpCoeffCode(std::uint16_t ca, std::uint16_t cb, std::uint32_t x16) noexcept {
    const std::int32_t a = static_cast<std::int32_t>(ca);
    const std::int32_t b = static_cast<std::int32_t>(cb);
    const std::int32_t v = a + static_cast<std::int32_t>(
        (static_cast<std::int64_t>(b - a) * static_cast<std::int64_t>(x16)) >> 16);
    return static_cast<std::uint16_t>(v < 0 ? 0 : (v > 0xFFFF ? 0xFFFF : v));
}

// B1' = B1 + 2 in [0,4], normalised to (0,1] for the encoder.
inline std::uint16_t encodeB1(double b1) noexcept { return encodeLogCoeff((b1 + 2.0) * 0.25); }
inline double        decodeB1(std::uint16_t c) noexcept { return decodeLogCoeff(c) * 4.0 - 2.0; }
// B2' = 1 - B2, already in (0,1].
inline std::uint16_t encodeB2(double b2) noexcept { return encodeLogCoeff(1.0 - b2); }
inline double        decodeB2(std::uint16_t c) noexcept { return 1.0 - decodeLogCoeff(c); }

} // namespace proteus
