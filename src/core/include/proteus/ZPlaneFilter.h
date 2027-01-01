// ZPlaneFilter.h — the voice-level Z-plane morphing filter.
//
// Up to 6 ZDF/TPT sections (12 poles), topology per model (series or parallel), a
// three-way LP/BP/HP mix on every section, and the morph driven by the Freq axis.
//
// TWO HARDWARE FACTS THAT SHAPE THIS API, both from the manual:
//
//   1. There is no separate morph parameter. The hardware filter page has exactly
//      two controls, Freq (0-255) and Q. Freq IS the morph axis, driving both the
//      morph position and a frequency shift, differently per model. So there is a
//      setFreq01()/setFreqRaw() and there is no setMorph().
//
//   2. Q is latched at note-on. "The Q parameter can be modulated only at note-on
//      time." So there is deliberately NO setQ(): Q is an argument to noteOn() and
//      nothing else can move it. Only one coefficient axis moves per sample, every
//      Q-dependent term is computed once per voice and held, and the filter is not
//      more modulatable than the hardware. Being more modulatable than the hardware
//      is a bug, and one nobody would be able to diagnose by ear.
//
// Real-time contract (docs/11): no allocation, no locks, no file IO, no exceptions,
// no tan/sin/cos and no divides per sample, denormals flushed per block. Everything
// is fixed-size and lives in the object.
//
// Lanes is the SIMD interleave width. This pass runs Lanes == 1; Lanes == 4 is
// instantiated and tested identical to four scalar filters, which is the proof the
// interface does not foreclose the ">= 4 voices interleaved" requirement in docs/05.
#pragma once

#include <cstdint>

#include "proteus/FilterModel.h"
#include "proteus/SvfSection.h"

namespace proteus {

template <int Lanes>
class ZPlaneVoiceFilter {
public:
    static constexpr int kLanes        = Lanes;
    // Control-block rate for coefficient recomputation. 32 samples at 48 kHz is a
    // 1.5 kHz coefficient update; (g, k) are then ramped linearly per sample, and the
    // reciprocal is tracked by Newton from an exact seed taken at each boundary.
    //
    // The patent's hardware increments the interpolating variable EVERY sample, so
    // the block is the one deliberate divergence from it. setControlBlockSamples(1)
    // reproduces the hardware's rate exactly; the cost is one divide per section per
    // sample for the reciprocal reseed, which breaks the no-divide-per-sample rule,
    // so 1 is a measurement and offline-fidelity setting, not a live one. The audible
    // difference between 1 and 32 is measured in test_zplane.cpp.
    static constexpr int kControlBlock    = 32;
    static constexpr int kControlBlockMax = 32;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;
    void resetLane(int lane) noexcept;

    void  setInterpMode(MorphInterp m) noexcept { interp_ = m; }
    MorphInterp interpMode() const noexcept { return interp_; }

    void setControlBlockSamples(int n) noexcept {
        controlBlock_ = n < 1 ? 1 : (n > kControlBlockMax ? kControlBlockMax : n);
    }
    int controlBlockSamples() const noexcept { return controlBlock_; }

    // Latches Q for this voice and selects the model. q01 and freq01 are normalised
    // 0..1 parameter values.
    void noteOn(int lane, int modelIndex, float q01, float freq01) noexcept;

    // The live axis. Both forms are the same control; the raw form is the hardware's
    // 0..255 encoding.
    void setFreq01(int lane, float freq01) noexcept;
    void setFreqRaw(int lane, int freq0to255) noexcept;

    // No setQ(). See the header comment — this is intentional, not an omission.

    // Lane-pointer block interface. in[l] and out[l] may alias.
    void process(const float* const* in, float* const* out, int numSamples) noexcept;
    // Convenience for a single lane.
    void process(const float* in, float* out, int numSamples) noexcept;

    // --- diagnostics, for tests. Not on the audio path. ---
    int   modelIndex(int lane) const noexcept { return model_[lane]; }
    float poleRadius(int lane, int section) const noexcept;
    float sectionG(int lane, int section) const noexcept { return sec_[section].g[lane]; }
    float sectionK(int lane, int section) const noexcept { return sec_[section].k[lane]; }
    unsigned long long clampEvents() const noexcept { return clampEvents_; }
    void  clearClampEvents() noexcept { clampEvents_ = 0; }
    // Worst relative error of the Newton reciprocal against an exact divide, over
    // every control block since the last clear. Verifies the "no FDIV per sample"
    // shortcut is not costing accuracy.
    float worstReciprocalError() const noexcept { return worstRecipErr_; }
    void  clearReciprocalError() noexcept { worstRecipErr_ = 0.0f; }

private:
    void updateControlBlock(int len) noexcept;
    void configureLane(int lane) noexcept;

    template <bool AnySat>
    void runBlock(const float* const* in, float* const* out, int offset, int len) noexcept;

    SvfSection<Lanes> sec_[kMaxSections]{};

    double sampleRate_   = 48000.0;
    float  nyquistLimit_ = 21600.0f;     // 0.45 * fs
    float  wScale_       = 0.0f;         // pi / fs

    MorphInterp interp_ = MorphInterp::HardwareCoeffCode;
    int         controlBlock_ = kControlBlock;

    // Per lane.
    int   model_[Lanes]{};
    float freq01_[Lanes]{};
    float freq01Prev_[Lanes]{};          // for the end-of-block predictor
    float qMul_[Lanes]{};                // latched at note-on, never moves after
    bool  ownFrames_[Lanes]{};           // true: the frames below; false: the model's own
    ModelFrame frameA_[Lanes]{};         // this note's frames, for models whose Q is not a plain
    ModelFrame frameB_[Lanes]{};         // resonance; worked out at note-on and then held
    float drive_[Lanes]{};
    float makeup_[Lanes]{};
    float refOct_[Lanes]{};              // the model's reference frequency, octaves above 1 kHz
    int   numSec_[Lanes]{};
    bool  parallel_[Lanes]{};

    // Last decoded pole pair per section per lane, for diagnostics.
    float b2_[kMaxSections][Lanes]{};

    int  activeSections_ = 1;
    bool anySat_         = false;
    bool primed_[Lanes]{};

    unsigned long long clampEvents_ = 0;
    float worstRecipErr_ = 0.0f;
};

using ZPlaneFilter     = ZPlaneVoiceFilter<1>;
using ZPlaneFilterQuad = ZPlaneVoiceFilter<4>;

extern template class ZPlaneVoiceFilter<1>;
extern template class ZPlaneVoiceFilter<4>;

// Q knob mapping. The manual gives no numeric Q range, so this is ours: the knob
// multiplies the frame's designed Q by 1x at q01 = 0 up to 8x at q01 = 1. q01 = 0 is
// therefore exactly the designed alignment, which is what lets the conventional types
// land on textbook Butterworth figures, and the knob only ever sharpens from there —
// which is also how a resonance control behaves on the instrument.
inline constexpr float kQRangeOct = 3.0f;

// Section Q floor of 0.5 is NOT arbitrary and must not be lowered. The patent
// describes sections with complex-conjugate poles, and Q >= 0.5 (k <= 2) is exactly
// the condition for that: b2 = (1 - kg + g^2)/(1 + kg + g^2) is non-negative for all
// g if and only if k <= 2. Below it the poles go real, b2 goes negative, and
// B2' = 1 - b2 leaves the (0, 1] interval the hardware's coefficient code can hold.
// Measured in test_zplane.cpp: at Q = 0.35 and 8 kHz the round trip breaks by 7%.
inline constexpr float kSectionQMin = 0.50f;
inline constexpr float kSectionQMax = 48.0f;

} // namespace proteus
