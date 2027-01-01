// Envelope.h — the voice amplitude envelope, N voices wide.
//
// THE HARDWARE'S SHAPE, NOT A TEXTBOOK ADSR.
// The Proteus 2000 / XL-7 manuals are explicit (p.59, p.99, p.133): all three
// envelope generators are **six-stage rate/level** generators — Attack 1, Attack 2,
// Decay 1, Decay 2, Release 1, Release 2. Each stage has its own rate and its own
// target level. On key-down the envelope walks stages 1..4 and then *waits at the
// Decay 2 level* for as long as the key is held; that wait is what "sustain" means
// here, and it is a level the data chooses, not a fifth parameter. On key-up it
// "jumps to the Release stages (no matter where the envelope is when you release
// the key)".
//
// So the storage below is six (level, seconds) pairs, which is the hardware's own
// structure, and `EnvShape::ahdsr()` is a *façade* that fills those six segments
// from an A/H/D/S/R set. When the per-layer E5Am block is parsed (another
// engineer's work) its six rate/level pairs drop straight into this struct with no
// change to the DSP. Writing an ADSR here and retrofitting six stages later would
// mean rewriting every voice that uses it.
//
// ---------------------------------------------------------------------------
// SEGMENT CURVE — WHAT IS DOCUMENTED AND WHAT IS ASSUMED
// ---------------------------------------------------------------------------
// DOCUMENTED, from the manuals:
//   * six stages, rate + level each, advancing "as soon as it reaches this level";
//   * time-based rates run 0..127 for "approximately 1 ms to 160 seconds";
//   * key-up jumps to the release stages from wherever the envelope happens to be;
//   * "if two adjacent segments have the same level ... the segment will be
//     skipped" — see the note on that rule at EnvShape::ahdsr().
//
// NOT DOCUMENTED ANYWHERE IN EITHER MANUAL: the curve *within* a segment. Both
// operation manuals describe the segments only as rate/level pairs and never state
// whether a segment is linear, exponential or table-driven. docs/02-dsp-spec.md
// says "hardware uses non-linear segment curves — match the curve shape, not just
// the times" but gives no shape, and the rate tables it refers to are not in the
// manual text we hold (only the 1 ms .. 160 s endpoints are).
//
// THEREFORE, ASSUMED — and this is the one real guess in this file:
//   Every segment is an exponential approach to its target, normalised so that it
//   arrives *exactly* on the target at exactly the programmed time:
//
//       y(t) = L + (y0 - L) * (e^(-c t/T) - e^-c) / (1 - e^-c),    0 <= t <= T
//
//   with c = kEnvCurve = 4. That is the classic analogue RC curve — fast at first
//   and flattening into the target on an attack, a steep initial fall flattening
//   out on a decay or release — rather than a straight line, which is what "not
//   linear" has to mean at minimum. c = 4 means the un-normalised curve would have
//   covered 98.2% of its span at T; the normalisation closes the last 1.8% so the
//   stage boundary is exact and testable.
//
//   Two properties make this the safe assumption to ship ahead of a measurement:
//   the TIMES are exact (a segment reaches its level at its programmed time, to the
//   sample), and the shape is a single constant. If a reference render later shows
//   the hardware is steeper or shallower, kEnvCurve moves and nothing else does.
//   If it turns out to be per-segment, `curve[]` joins `level[]` and `seconds[]` in
//   EnvShape and the recurrence below is unchanged.
//
// ---------------------------------------------------------------------------
// Real-time contract (docs/11): no allocation, no locks, no file IO, no exceptions,
// nothing per sample but one multiply and one multiply-add per lane. Everything is
// fixed-size and lives in the object.
//
// Lanes is the SIMD interleave width, structure-of-arrays over voices, the same
// shape as SvfSection/ZPlaneVoiceFilter. docs/05 measured ~4.6% of a Pi 4 core for
// batched voices against ~25% one at a time, because the serial dependency chain
// dominates; an envelope that can only be evaluated one voice at a time forecloses
// that, so this one never could be.
#pragma once

#include <cstdint>

namespace proteus {

/// Attack 1, Attack 2, Decay 1, Decay 2, Release 1, Release 2 — the hardware's six.
inline constexpr int kEnvSegments = 6;

enum class EnvStage : std::uint8_t {
    Idle = 0,
    Atk1,
    Atk2,
    Dcy1,
    Dcy2,
    Sustain,   ///< waiting at the Decay 2 level while the key is held
    Rls1,
    Rls2,
    Finished   ///< at zero and reusable
};

/// Exponential curve constant. See the header comment: ASSUMED, not documented.
inline constexpr float kEnvCurve = 4.0f;

/// The manual's time-based rate scale: "0 to 127 (approximately 1 ms to 160
/// seconds)". Only those two endpoints are given, so the interpolation between them
/// is geometric — ASSUMED, like the curve. Clamped, never throws.
float envTimeFromRate(int rate0to127) noexcept;

/// One voice's envelope programme. POD, built off the audio thread, copied into a
/// lane at note-on. Trivially copyable on purpose: starting a voice copies it and
/// allocates nothing.
struct EnvShape {
    /// Target level at the end of each segment. [0..3] are the key-down stages;
    /// level[3] is where the envelope waits while the key is held. [4..5] release.
    float level[kEnvSegments]{1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f};
    /// Time to traverse each segment, seconds. Zero means the segment is skipped
    /// and the level is reached instantly.
    float seconds[kEnvSegments]{0.003f, 0.0f, 0.0f, 0.0f, 0.120f, 0.0f};

    /// Fills the six hardware stages from an A/H/D/S/R set:
    ///   Atk1  0 -> 1        over `attack`
    ///   Atk2  1 -> 1        over `hold`
    ///   Dcy1  1 -> sustain  over `decay`
    ///   Dcy2  skipped (same level, zero time) — the envelope waits here
    ///   Rls1  -> 0          over `release`
    ///   Rls2  skipped
    ///
    /// NOTE on the manual's skip rule. It says adjacent segments at the same level
    /// are skipped, and the hold segment above is *exactly* that case: on real
    /// hardware an AHDSR hold is not expressible and would collapse to A-D-S-R.
    /// The rule is therefore deliberately NOT applied in the engine — it belongs in
    /// whatever maps real E5Am rate/level data onto EnvShape, where the data
    /// actually has two adjacent equal levels. Applying it here would silently
    /// delete a segment the caller asked for.
    static EnvShape ahdsr(float attack, float hold, float decay,
                          float sustain, float release) noexcept;
};

/// `Lanes` envelopes in structure-of-arrays, advanced together.
template <int Lanes>
class EnvelopeBank {
public:
    static_assert(Lanes >= 1 && Lanes <= 16, "lane count out of range");
    static constexpr int kLanes = Lanes;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    /// Starts `lane` from zero. Copies the shape; allocates nothing.
    void noteOn(int lane, const EnvShape& shape) noexcept;
    /// Occupies `lane` at zero until `noteOn` is called on it: a note waiting out its start delay.
    /// A key-up meanwhile finishes the lane, so a note whose key is already up never starts.
    void arm(int lane) noexcept;
    /// Key-up: jump to Release 1 from wherever the envelope is, as the manual says.
    void noteOff(int lane) noexcept;
    /// Voice stealing: a short ramp to zero from the current level, then Finished.
    /// Never a jump — docs/02 asks for "a short fade to avoid clicks".
    void fadeOut(int lane, float seconds) noexcept;
    /// All-notes-off / panic: silence now. A stuck note is as severe as a crash.
    void kill(int lane) noexcept;

    bool  active(int lane)   const noexcept;
    bool  released(int lane) const noexcept;   ///< in a release or steal fade
    float level(int lane)    const noexcept { return y_[lane]; }
    EnvStage stage(int lane) const noexcept { return stage_[lane]; }

    /// Writes `numSamples` of gain per lane into out[lane][0..numSamples).
    /// out[lane] must be non-null for every lane.
    void process(float* const* out, int numSamples) noexcept;

private:
    /// Begins an exponential run from the current level to `target` over `seconds`.
    /// Returns false when the segment has no length, in which case the level has
    /// been snapped to the target and the caller should move on.
    bool beginSegment(int lane, float target, float seconds) noexcept;
    /// Walks to the next stage, skipping any zero-length segments.
    void advance(int lane) noexcept;
    void hold(int lane, EnvStage s, float value) noexcept;

    /// Sentinel "this stage does not end on its own". Large enough that the
    /// per-block subtraction can never reach zero, small enough never to overflow.
    static constexpr int kNeverEnds = 1 << 29;

    double sampleRate_ = 48000.0;

    EnvShape shape_[Lanes]{};
    EnvStage stage_[Lanes]{};

    // y = p + q*u, u *= r each sample. One multiply and one multiply-add per lane.
    float u_[Lanes]{};
    float r_[Lanes]{};
    float p_[Lanes]{};
    float q_[Lanes]{};
    float y_[Lanes]{};
    /// The level this segment ends on. Kept per lane rather than re-derived from
    /// the stage, so a steal fade can override the target and the boundary still
    /// lands exactly.
    float target_[Lanes]{};

    int remaining_[Lanes]{};
};

extern template class EnvelopeBank<1>;
extern template class EnvelopeBank<4>;

using Envelope     = EnvelopeBank<1>;
using EnvelopeQuad = EnvelopeBank<4>;

/// True when the written-out curve-span constant still matches 1 - e^-kEnvCurve.
/// Exists because that constant cannot be constexpr-computed and must not be a lazy static:
/// a function-local static takes a lock on first use, on the audio thread, on the first note.
bool envelopeCurveSpanIsExact() noexcept;

}  // namespace proteus
