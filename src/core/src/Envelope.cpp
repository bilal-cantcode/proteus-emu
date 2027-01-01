#include "proteus/Envelope.h"

#include "proteus/LayerProgram.h"   // envTimeFromRate01 -- the single definition of the ladder

#include <cmath>

namespace proteus {

// ---------------------------------------------------------------------------
// Rate scale. ONE LADDER, defined by `envTimeFromRate01` in LayerProgram.cpp and
// taken from E-MU's own printed knob-to-seconds table (Proteus/1 operation manual
// p.116). This function is the panel's quantised 0..127 view of it; the two must
// never disagree, and `test_mod_matrix.cpp` asserts they do not -- it is what
// caught the two drifting apart when the ladder replaced the earlier guess.
//
// The one deliberate difference is at zero: on this integer API, rate 0 is the
// panel's slowest-possible-but-still-moving step and returns 1 ms, whereas
// `envTimeFromRate01(0)` returns 0 because a stored rate of exactly 0 means a
// SKIPPED segment. See the note in the header and in `envTimeFromRate01`.
// ---------------------------------------------------------------------------
float envTimeFromRate(int rate0to127) noexcept {
    if (rate0to127 <= 0) return 0.001f;
    if (rate0to127 >= 127) return 160.0f;
    return envTimeFromRate01(static_cast<float>(rate0to127) * (1.0f / 127.0f));
}

EnvShape EnvShape::ahdsr(float attack, float hold, float decay,
                         float sustain, float release) noexcept {
    if (sustain < 0.0f) sustain = 0.0f;
    if (sustain > 1.0f) sustain = 1.0f;
    if (attack  < 0.0f) attack  = 0.0f;
    if (hold    < 0.0f) hold    = 0.0f;
    if (decay   < 0.0f) decay   = 0.0f;
    if (release < 0.0f) release = 0.0f;

    EnvShape s;
    s.level[0] = 1.0f;     s.seconds[0] = attack;
    s.level[1] = 1.0f;     s.seconds[1] = hold;
    s.level[2] = sustain;  s.seconds[2] = decay;
    s.level[3] = sustain;  s.seconds[3] = 0.0f;   // skipped: the wait point
    s.level[4] = 0.0f;     s.seconds[4] = release;
    s.level[5] = 0.0f;     s.seconds[5] = 0.0f;   // skipped
    return s;
}

// ---------------------------------------------------------------------------

namespace {
/// 1 - e^-c, the envelope curve's normalisation denominator.
///
/// This MUST NOT be a function-local static. `curveSpan()` is called from the render path, and
/// a lazily-initialised static carries a guard variable: AppleClang emits an atomic acquire and
/// takes a lock the first time through, so the FIRST NOTE OF EVERY SESSION locked on the audio
/// thread -- a direct violation of docs/11-live-performance.md, on the primary platform, at
/// exactly the moment someone starts a set. GCC folds the guard away, which is why CI never saw
/// it and why this comment exists.
///
/// std::exp is not constexpr, so the value is written out. `envelopeCurveSpanIsExact()` below
/// is the guard against it drifting from kEnvCurve, and a test asserts it.
inline constexpr float kCurveSpan = 0.981684361f;
inline constexpr float curveSpan() noexcept { return kCurveSpan; }
}  // namespace

bool envelopeCurveSpanIsExact() noexcept {
    return std::abs(kCurveSpan - (1.0f - std::exp(-kEnvCurve))) < 1.0e-7f;
}

template <int Lanes>
void EnvelopeBank<Lanes>::prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    reset();
}

template <int Lanes>
void EnvelopeBank<Lanes>::reset() noexcept {
    for (int l = 0; l < Lanes; ++l) kill(l);
}

template <int Lanes>
void EnvelopeBank<Lanes>::hold(int lane, EnvStage s, float value) noexcept {
    stage_[lane]     = s;
    y_[lane]         = value;
    u_[lane]         = 1.0f;
    r_[lane]         = 1.0f;
    p_[lane]         = value;
    q_[lane]         = 0.0f;
    target_[lane]    = value;
    remaining_[lane] = kNeverEnds;
}

template <int Lanes>
void EnvelopeBank<Lanes>::kill(int lane) noexcept {
    hold(lane, EnvStage::Idle, 0.0f);
}

template <int Lanes>
bool EnvelopeBank<Lanes>::beginSegment(int lane, float target, float seconds) noexcept {
    target_[lane] = target;

    const double n = static_cast<double>(seconds) * sampleRate_;
    if (!(n >= 1.0)) {            // also catches NaN
        y_[lane] = target;
        p_[lane] = target;
        q_[lane] = 0.0f;
        u_[lane] = 1.0f;
        r_[lane] = 1.0f;
        remaining_[lane] = 0;
        return false;
    }

    const int samples = (n > static_cast<double>(kNeverEnds - 1))
                            ? kNeverEnds - 1
                            : static_cast<int>(n + 0.5);

    const float y0 = y_[lane];
    const float q  = (y0 - target) / curveSpan();

    u_[lane]         = 1.0f;
    r_[lane]         = std::exp(-kEnvCurve / static_cast<float>(samples));
    q_[lane]         = q;
    p_[lane]         = y0 - q;
    remaining_[lane] = samples;
    return true;
}

template <int Lanes>
void EnvelopeBank<Lanes>::advance(int lane) noexcept {
    // Walks forward, snapping through any zero-length segment, until a segment with
    // real length begins or the envelope lands on a stage that waits. The guard is
    // belt and braces: the chain below is finite by construction.
    for (int guard = 0; guard <= kEnvSegments + 2; ++guard) {
        switch (stage_[lane]) {
            case EnvStage::Atk1: stage_[lane] = EnvStage::Atk2; break;
            case EnvStage::Atk2: stage_[lane] = EnvStage::Dcy1; break;
            case EnvStage::Dcy1: stage_[lane] = EnvStage::Dcy2; break;
            case EnvStage::Dcy2: hold(lane, EnvStage::Sustain, y_[lane]); return;
            case EnvStage::Rls1: stage_[lane] = EnvStage::Rls2; break;
            case EnvStage::Rls2: hold(lane, EnvStage::Finished, 0.0f); return;
            // Idle, Sustain and Finished do not advance on their own. They are
            // reached here only by the kNeverEnds counter running out, which takes
            // 2^29 samples — 3.1 hours at 48 kHz, inside the 4-hour soak docs/11
            // requires. Re-holding the same stage at the same level renews the
            // counter and changes nothing audible, which is why the sentinel is
            // allowed to run out rather than being specially cased per sample.
            default: hold(lane, stage_[lane], y_[lane]); return;
        }

        const int seg = static_cast<int>(stage_[lane]) - static_cast<int>(EnvStage::Atk1);
        // Sustain sits between Dcy2 and Rls1 in the enum, so the release stages are
        // one further along than their segment index.
        const int idx = (stage_[lane] >= EnvStage::Rls1) ? seg - 1 : seg;
        if (beginSegment(lane, shape_[lane].level[idx], shape_[lane].seconds[idx])) return;
    }
    hold(lane, EnvStage::Finished, 0.0f);
}

template <int Lanes>
void EnvelopeBank<Lanes>::noteOn(int lane, const EnvShape& shape) noexcept {
    shape_[lane] = shape;
    y_[lane]     = 0.0f;
    stage_[lane] = EnvStage::Atk1;
    if (!beginSegment(lane, shape_[lane].level[0], shape_[lane].seconds[0])) advance(lane);
}

template <int Lanes>
void EnvelopeBank<Lanes>::arm(int lane) noexcept {
    for (int s = 0; s < kEnvSegments; ++s) {
        shape_[lane].level[s]   = 0.0f;
        shape_[lane].seconds[s] = 0.0f;
    }
    hold(lane, EnvStage::Sustain, 0.0f);
}

template <int Lanes>
void EnvelopeBank<Lanes>::noteOff(int lane) noexcept {
    if (stage_[lane] == EnvStage::Idle || stage_[lane] == EnvStage::Finished) return;
    if (stage_[lane] == EnvStage::Rls1 || stage_[lane] == EnvStage::Rls2) return;
    // "the envelope jumps to the Release stages (no matter where the envelope is
    // when you release the key)" — manual p.133.
    stage_[lane] = EnvStage::Rls1;
    if (!beginSegment(lane, shape_[lane].level[4], shape_[lane].seconds[4])) advance(lane);
}

template <int Lanes>
void EnvelopeBank<Lanes>::fadeOut(int lane, float seconds) noexcept {
    if (stage_[lane] == EnvStage::Idle || stage_[lane] == EnvStage::Finished) {
        hold(lane, EnvStage::Finished, 0.0f);
        return;
    }
    // Enter the last release stage directly with a one-off time, so advance() takes
    // it to Finished and no later segment can bring the level back up.
    stage_[lane] = EnvStage::Rls2;
    if (!beginSegment(lane, 0.0f, seconds)) hold(lane, EnvStage::Finished, 0.0f);
}

template <int Lanes>
bool EnvelopeBank<Lanes>::active(int lane) const noexcept {
    return stage_[lane] != EnvStage::Idle && stage_[lane] != EnvStage::Finished;
}

template <int Lanes>
bool EnvelopeBank<Lanes>::released(int lane) const noexcept {
    return stage_[lane] == EnvStage::Rls1 || stage_[lane] == EnvStage::Rls2;
}

template <int Lanes>
void EnvelopeBank<Lanes>::process(float* const* out, int numSamples) noexcept {
    int done = 0;
    while (done < numSamples) {
        // Run as far as the nearest stage boundary on any lane. Inside the run the
        // inner loop is branch-free and vectorises across lanes.
        int run = numSamples - done;
        for (int l = 0; l < Lanes; ++l)
            if (remaining_[l] < run) run = remaining_[l];
        if (run < 1) run = 1;

        for (int n = 0; n < run; ++n) {
            for (int l = 0; l < Lanes; ++l) {
                u_[l] *= r_[l];
                y_[l] = p_[l] + q_[l] * u_[l];
                out[l][done + n] = y_[l];
            }
        }

        done += run;
        for (int l = 0; l < Lanes; ++l) {
            remaining_[l] -= run;
            if (remaining_[l] <= 0) {
                // Land exactly on the segment's target: the recurrence is accurate
                // to a few ULP, but the stage boundary is what tests assert on.
                y_[l] = target_[l];
                advance(l);
            }
        }
    }
}

template class EnvelopeBank<1>;
template class EnvelopeBank<4>;

}  // namespace proteus
