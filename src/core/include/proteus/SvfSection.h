// SvfSection.h — one 2-pole ZDF/TPT state-variable section, N voices wide.
//
// Why TPT and not a direct-form biquad (docs/05-zplane-research.md):
// cost is a wash (TPT ~4 mul + 6 add vs TDF2 5 mul + 4 add), so cost is not the
// argument. TPT states are integrator outputs with physical meaning, so
// reinterpreting them after a coefficient change is benign; direct-form states are
// not, and that difference is the audible zipper. The pole *path* across a morph
// still follows the hardware exactly — see FilterModel.h, where the patent's
// coefficient interpolation is reproduced and then mapped onto (g, k).
//
// Layout is structure-of-arrays over `Lanes` voices so the per-sample inner loop
// vectorises. Lanes == 1 is the scalar path used this pass; Lanes == 4 compiles and
// is tested bit-identical against four scalar instances, which is the proof that the
// interface does not foreclose SIMD-interleaved voices (the serial dependency chain
// is what dominates one-voice-at-a-time, per docs/05).
//
// No allocation, no locks, no exceptions, no transcendentals and no divides in
// anything here that runs per sample.
#pragma once

#include <cstdint>
#include <cmath>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64) || defined(__x86_64__)
  #include <xmmintrin.h>
  #include <pmmintrin.h>
  #define PROTEUS_HAVE_MXCSR 1
#endif

namespace proteus {

// ---------------------------------------------------------------------------
// Denormal flushing. docs/11: "One denormal storm mid-set is indistinguishable
// from a crash." Set per block, restored on scope exit so we never leak the mode
// back into the host.
// ---------------------------------------------------------------------------
class ScopedFlushDenormals {
public:
    ScopedFlushDenormals() noexcept {
#if defined(PROTEUS_HAVE_MXCSR)
        saved_ = _mm_getcsr();
        _mm_setcsr(saved_ | 0x8040u); // FTZ (bit 15) | DAZ (bit 6)
#elif defined(__aarch64__)
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(saved_));
        const std::uint64_t fz = saved_ | (1ull << 24); // FZ
        __asm__ __volatile__("msr fpcr, %0" : : "r"(fz));
#endif
    }

    ~ScopedFlushDenormals() noexcept {
#if defined(PROTEUS_HAVE_MXCSR)
        _mm_setcsr(saved_);
#elif defined(__aarch64__)
        __asm__ __volatile__("msr fpcr, %0" : : "r"(saved_));
#endif
    }

    ScopedFlushDenormals(const ScopedFlushDenormals&) = delete;
    ScopedFlushDenormals& operator=(const ScopedFlushDenormals&) = delete;

private:
#if defined(PROTEUS_HAVE_MXCSR)
    unsigned int saved_ = 0;
#elif defined(__aarch64__)
    std::uint64_t saved_ = 0;
#else
    // Nothing to do on this target; keep the type non-empty so the member is used.
    unsigned int saved_ = 0;
#endif
};

// Belt and braces for targets where the control register trick is unavailable, and
// for states that are already subnormal when a voice is re-used.
inline constexpr float kStateFloor = 1.0e-25f;

inline float scrubDenormal(float v) noexcept {
    return (v > -kStateFloor && v < kStateFloor) ? 0.0f : v;
}

// ---------------------------------------------------------------------------
// Saturator: clamped cubic, f(x) = x - (4/27)x^3 for |x| <= 1.5, +/-1 beyond.
// Unity small-signal gain, continuous first derivative at the clamp, hard limited.
//
// Chosen over tanh() and x/(1+|x|): both of those cost a divide, and FDIV on the
// Pi's Cortex-A72 is long-latency and poorly pipelined (docs/05).
//
// HONEST NOTE ON WHAT THIS BUYS. Placed at the stage input, outside the ZDF solve,
// this buys tone and level limiting and NOTHING ELSE. It does not make the cascade
// stable. Feedback-loop saturation only stabilises globally-fed-back designs —
// ladders, Sallen-Key — and this is not one of those: it is a bank of independent
// 2-pole sections whose stability comes from the coefficient domain (see
// FilterModel.h: the patent's B2' = 1 - B2 encoding keeps the pole radius strictly
// inside the unit circle by construction). Do not reason about stability from the
// presence of a saturator.
// ---------------------------------------------------------------------------
inline float softClip(float x) noexcept {
    if (x >= 1.5f)  return 1.0f;
    if (x <= -1.5f) return -1.0f;
    return x - (4.0f / 27.0f) * x * x * x;
}

// ---------------------------------------------------------------------------
// SvfSection
// ---------------------------------------------------------------------------
template <int Lanes>
struct SvfSection {
    static_assert(Lanes >= 1 && Lanes <= 16, "lane count out of range");

    // Trapezoidal integrator states (Cytomic/Zavalishin "ic?eq" convention).
    float ic1[Lanes]{};
    float ic2[Lanes]{};

    // Live coefficients, ramped per sample across a control block.
    float g[Lanes]{};        // tan(pi * fc / fs), prewarped
    float k[Lanes]{};        // damping, = 1/Q
    float a1[Lanes]{};       // 1 / (1 + g*(g+k)), tracked by Newton, never divided per sample
    float gInc[Lanes]{};
    float kInc[Lanes]{};

    // Output mix. This is what produces zeros; a lowpass tap cannot express the
    // EQ+/EQ- parametric types. The patent's optional second-order FIR stage is the
    // same conclusion reached from the other direction (docs/10).
    float mLP[Lanes]{};
    float mBP[Lanes]{};
    float mHP[Lanes]{};
    float gain[Lanes]{};     // signed — alternating signs on adjacent formants

    // Topology weights. feed = 1 takes the bank input (parallel), feed = 0 takes the
    // previous section's output (series); `keep` is 1 - feed. outSel selects whether
    // this section contributes to the bank output. Per lane, so a voice bank can
    // hold different models, and hybrid topologies cost nothing extra.
    float feed[Lanes]{};
    float keep[Lanes]{};
    float outSel[Lanes]{};

    // Saturation. satIn and loopSat are 0 or 1 blends so the lane selection is
    // branchless; a bypassed lane keeps drive = driveInv = 1 and both blends at 0.
    float drive[Lanes]{};
    float driveInv[Lanes]{};
    float satIn[Lanes]{};
    float loopSat[Lanes]{};

    void reset() noexcept {
        for (int l = 0; l < Lanes; ++l) {
            ic1[l] = 0.0f;
            ic2[l] = 0.0f;
        }
    }

    void resetLane(int lane) noexcept {
        ic1[lane] = 0.0f;
        ic2[lane] = 0.0f;
    }

    // Snap coefficients, computing the reciprocal exactly. Called at a control-block
    // boundary (so one divide per section per 32 samples), never per sample. Newton
    // then tracks it through the block from an exact seed, which makes a knob slam
    // safe: a bad seed can never be carried into the inner loop.
    void snapCoeffs(int lane, float gv, float kv) noexcept {
        g[lane]  = gv;
        k[lane]  = kv;
        a1[lane] = 1.0f / (1.0f + gv * (gv + kv));
    }

    void setRamp(int lane, float gTarget, float kTarget, float invLen) noexcept {
        gInc[lane] = (gTarget - g[lane]) * invLen;
        kInc[lane] = (kTarget - k[lane]) * invLen;
    }

    void holdCoeffs(int lane) noexcept {
        gInc[lane] = 0.0f;
        kInc[lane] = 0.0f;
    }

    void scrub() noexcept {
        for (int l = 0; l < Lanes; ++l) {
            ic1[l] = scrubDenormal(ic1[l]);
            ic2[l] = scrubDenormal(ic2[l]);
        }
    }

    // One sample, all lanes. `in` is the already-selected section input.
    //
    // AnySat is a compile-time switch so that the 45 filter types which want no
    // saturation at all pay literally nothing for the two that do. It is decided per
    // voice bank, not per lane, so a bank holding a saturating model pays for all of
    // its lanes — a voice allocator that groups voices by model avoids that.
    template <bool AnySat>
    void tick(const float* in, float* out) noexcept {
        for (int l = 0; l < Lanes; ++l) {
            const float gl = g[l] + gInc[l];
            const float kl = k[l] + kInc[l];
            g[l] = gl;
            k[l] = kl;

            // Newton-Raphson reciprocal: r' = r(2 - d r), seeded exactly at the block
            // boundary. TWO steps, not one. One step leaves an error of delta^2 where
            // delta is the per-sample relative change in d, and a host sending a
            // parameter change per 256-sample buffer makes delta reach 6% near
            // Nyquist: measured 3.9e-3 with one step, against a 1e-4 contract. Two
            // steps give delta^4, measured below 2e-5, for 2 mul + 1 sub. The g and k
            // ramps are also capped at a factor of two per control block (see
            // ZPlaneFilter.cpp), which is what bounds delta in the first place.
            // No FDIV in the inner loop either way.
            const float d  = 1.0f + gl * (gl + kl);
            float r = a1[l];
            r *= (2.0f - d * r);
            r *= (2.0f - d * r);
            a1[l] = r;
            const float a2 = gl * r;
            const float a3 = gl * a2;

            float v0 = in[l];
            float s1 = ic1[l];
            const float s2 = ic2[l];

            if constexpr (AnySat) {
                const float dr = drive[l];
                const float di = driveInv[l];
                // Input saturator, outside the ZDF solve.
                const float driven = softClip(v0 * dr) * di;
                v0 += satIn[l] * (driven - v0);
                // In-loop variant, gated per lane. Substituting the saturated state
                // everywhere it appears — solve *and* trapezoidal update — keeps the
                // structure self-consistent, so this is a genuine nonlinearity inside
                // the resonance loop rather than a tap on the side. It is still an
                // instantaneous-state approximation: the implicit nonlinear equation
                // is not iterated to convergence. For the DST and hot-Q REZ types
                // that is the point; it is not a stability mechanism.
                const float sat = softClip(s1 * dr) * di;
                s1 += loopSat[l] * (sat - s1);
            }

            const float v3 = v0 - s2;
            const float v1 = r * s1 + a2 * v3;               // bandpass
            const float v2 = s2 + a2 * s1 + a3 * v3;         // lowpass
            ic1[l] = 2.0f * v1 - s1;
            ic2[l] = 2.0f * v2 - s2;

            const float hp = v0 - kl * v1 - v2;
            out[l] = gain[l] * (mLP[l] * v2 + mBP[l] * v1 + mHP[l] * hp);
        }
    }
};

} // namespace proteus
