#include "proteus/ZPlaneFilter.h"

#include <algorithm>
#include <cmath>

namespace proteus {
namespace {

inline float clamp01(float v) noexcept {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

inline float clampRange(float v, float lo, float hi) noexcept {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline float dbToGain(float db) noexcept {
    return std::pow(10.0f, db * 0.05f);
}

// Splits one EQ gain between `n` bells in series so that together they reach `db` at the model's
// own frequency. Bells that share a frequency simply take db/n each; bells standing side by side
// reach into one another, so the split is refined against what they really add up to there.
void shareBandGain(ModelFrame& f, int n, float db) noexcept {
    float each = db / static_cast<float>(n);
    for (int pass = 0; pass < 6; ++pass) {
        // The pole Q carries the root of the gain. That is what makes a cut exactly as wide as the
        // boost of the same size.
        const float g = dbToGain(each), root = std::sqrt(g);
        float total = 0.0f;
        for (int s = 0; s < n; ++s) {
            const float r = 1.0f / f.s[s].freqRatio;
            const float off = (1.0f - r * r) * (1.0f - r * r);
            const float w = r / (f.s[s].q * root);
            total += 10.0f * std::log10((off + g * g * w * w) / (off + w * w));
        }
        if (std::fabs(total) < 0.01f || std::fabs(total - db) < 0.05f) break;
        each *= db / total;
    }
    for (int s = 0; s < n; ++s) {
        f.s[s].peak = dbToGain(each);
        f.s[s].q   *= std::sqrt(f.s[s].peak);
    }
}

} // namespace

// ---------------------------------------------------------------------------

template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::prepare(double sampleRate) noexcept {
    sampleRate_   = (sampleRate > 8000.0) ? sampleRate : 48000.0;
    nyquistLimit_ = static_cast<float>(sampleRate_ * 0.45);
    wScale_       = static_cast<float>(kPi / sampleRate_);
    for (int l = 0; l < Lanes; ++l) {
        model_[l]   = 1;
        freq01_[l]  = 0.5f;
        freq01Prev_[l] = 0.5f;
        qMul_[l]    = 1.0f;
        ownFrames_[l] = false;
        drive_[l]   = 0.0f;
        makeup_[l]  = 1.0f;
        numSec_[l]  = 1;
        parallel_[l] = false;
        primed_[l]  = false;
    }
    reset();
    for (int l = 0; l < Lanes; ++l) configureLane(l);
}

template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::reset() noexcept {
    for (int s = 0; s < kMaxSections; ++s) sec_[s].reset();
    for (int l = 0; l < Lanes; ++l) primed_[l] = false;
}

template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::resetLane(int lane) noexcept {
    if (lane < 0 || lane >= Lanes) return;
    for (int s = 0; s < kMaxSections; ++s) sec_[s].resetLane(lane);
    primed_[lane] = false;
}

template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::setFreq01(int lane, float freq01) noexcept {
    if (lane < 0 || lane >= Lanes) return;
    freq01_[lane] = clamp01(freq01);
}

template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::setFreqRaw(int lane, int freq0to255) noexcept {
    const int v = freq0to255 < 0 ? 0 : (freq0to255 > 255 ? 255 : freq0to255);
    setFreq01(lane, static_cast<float>(v) * (1.0f / 255.0f));
}

template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::noteOn(int lane, int modelIndex, float q01, float freq01) noexcept {
    if (lane < 0 || lane >= Lanes) return;
    model_[lane]  = (modelIndex < 1 || modelIndex > kNumFilterTypes) ? 1 : modelIndex;
    freq01_[lane] = clamp01(freq01);
    freq01Prev_[lane] = freq01_[lane];

    // Q LATCHES HERE AND NOWHERE ELSE. Every Q-dependent term downstream is computed
    // from this value for the life of the voice, which is what leaves exactly one
    // coefficient axis moving per sample.
    float mul = std::exp2(kQRangeOct * clamp01(q01));
    // In a SERIES cascade the section peaks multiply, so multiplying every section's
    // Q by the knob value raises the total peak by mul^n: at n = 6 and mul = 8 that
    // is +105 dB, which no instrument does. Distribute it as mul^(1/n) instead, so
    // the *total* peak tracks the knob rather than its sixth power. A parallel bank
    // does not multiply, so formant Q there takes the knob in full. This is also why
    // the manual can say Q "controls various elements depending on the type of filter
    // used" — the same knob has to mean different things at different orders.
    {
        const FilterModel& m = filterModel(model_[lane]);
        const int n = std::max<int>(1, std::min<int>(m.sections, kMaxSections));
        if (m.topology == Topology::Series && n > 1)
            mul = std::pow(mul, 1.0f / static_cast<float>(n));
        ownFrames_[lane] = false;
        drive_[lane]     = m.inputDrive;
        if (m.qStops > 0) {
            mul = 1.0f;
            blendQStops(m, clamp01(q01), frameA_[lane], frameB_[lane], drive_[lane]);
            ownFrames_[lane] = true;
        } else if (m.qIsGain) {
            // E-MU's Filter Table 4: gain = -24 dB + 12 dB per 32 steps of 0..127.
            mul = 1.0f;
            const float db = -24.0f + clamp01(q01) * 127.0f * (12.0f / 32.0f);
            frameA_[lane] = m.a;
            frameB_[lane] = m.b;
            shareBandGain(frameA_[lane], n, db);
            shareBandGain(frameB_[lane], n, db);
            ownFrames_[lane] = true;
        }
    }
    qMul_[lane] = mul;

    for (int s = 0; s < kMaxSections; ++s) sec_[s].resetLane(lane);
    primed_[lane] = false;
    configureLane(lane);
}

template <int Lanes>
float ZPlaneVoiceFilter<Lanes>::poleRadius(int lane, int section) const noexcept {
    if (lane < 0 || lane >= Lanes || section < 0 || section >= kMaxSections) return 0.0f;
    const float b2 = b2_[section][lane];
    return b2 > 0.0f ? std::sqrt(b2) : 0.0f;
}

// ---------------------------------------------------------------------------
// Static per-lane setup: section count, topology weights, saturation, makeup.
// Called from noteOn only — never from the per-block path.
// ---------------------------------------------------------------------------
template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::configureLane(int lane) noexcept {
    const FilterModel& m = filterModel(model_[lane]);
    const bool implemented = filterModelImplemented(model_[lane]);

    numSec_[lane]   = std::max(1, std::min<int>(m.sections, kMaxSections));
    // An unimplemented type is a clean pass-through, never silence and never a
    // crash: docs/07 lists all 50, only 16 have frames in this pass, and a preset
    // naming one of the other 34 must still play.
    parallel_[lane] = implemented && (m.topology == Topology::Parallel);
    makeup_[lane]   = implemented ? dbToGain(m.makeupGainDb) : 1.0f;
    refOct_[lane]   = std::log2(std::max(1.0f, m.refHz) * 0.001f);

    activeSections_ = 1;
    for (int l = 0; l < Lanes; ++l) activeSections_ = std::max(activeSections_, numSec_[l]);

    anySat_ = false;
    for (int l = 0; l < Lanes; ++l) {
        const FilterModel& ml = filterModel(model_[l]);
        if (filterModelImplemented(model_[l]) && (drive_[l] > 0.0f || ml.inLoopSaturation))
            anySat_ = true;
    }

    // Refresh topology weights for every lane: outSel for a series lane depends on
    // activeSections_, which is a property of the whole bank.
    for (int l = 0; l < Lanes; ++l) {
        const FilterModel& ml = filterModel(model_[l]);
        const bool impl = filterModelImplemented(model_[l]);
        const float drive = (impl && drive_[l] > 0.0f) ? drive_[l] : 1.0f;
        for (int s = 0; s < kMaxSections; ++s) {
            const bool live = impl && s < numSec_[l];
            if (parallel_[l]) {
                sec_[s].feed[l]   = 1.0f;
                sec_[s].keep[l]   = 0.0f;
                sec_[s].outSel[l] = live ? 1.0f : 0.0f;
            } else {
                sec_[s].feed[l]   = 0.0f;
                sec_[s].keep[l]   = 1.0f;
                sec_[s].outSel[l] = (s == activeSections_ - 1) ? 1.0f : 0.0f;
            }
            sec_[s].drive[l]    = drive;
            sec_[s].driveInv[l] = 1.0f / drive;
            sec_[s].satIn[l]    = (impl && drive_[l] > 0.0f) ? 1.0f : 0.0f;
            sec_[s].loopSat[l]  = (impl && ml.inLoopSaturation) ? 1.0f : 0.0f;
        }
    }
}

// ---------------------------------------------------------------------------
// The coefficient pipeline, once per control block.
// ---------------------------------------------------------------------------
template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::updateControlBlock(int len) noexcept {
    const float invLen = 1.0f / static_cast<float>(len);

    for (int l = 0; l < Lanes; ++l) {
        const int idx = model_[l];
        const FilterModel& m = filterModel(idx);
        const bool implemented = filterModelImplemented(idx);

        // END-OF-BLOCK PREDICTOR. The caller sets Freq once per control block, so a
        // target computed from the value at the block START is reached at the block
        // END — one whole block of group delay on the coefficients. That is not a
        // detail: a filter envelope sweeping 10 octaves in 50 ms moves at 200
        // octaves/second, so 0.67 ms of lag is 0.13 octaves, and on a 12-pole skirt
        // of 72 dB/octave that is 9 dB of error. Measured at up to 0 dB rms before
        // this was added (see test_zplane.cpp, "control-block coefficient update").
        //
        // Extrapolating one block ahead makes the ramp run from the block's true
        // start value to its true end value, which cancels the lag exactly for a
        // linear sweep. The step is capped so that a knob slam cannot fling the
        // prediction past the target by more than one small block's worth; beyond the
        // cap the behaviour simply reverts to the old, lagging, safe case.
        const float f01Now = freq01_[l];
        float delta = f01Now - freq01Prev_[l];
        const float kMaxPredict = 0.05f;        // ~4x the fastest musical sweep
        if (delta >  kMaxPredict) delta =  kMaxPredict;
        if (delta < -kMaxPredict) delta = -kMaxPredict;
        freq01Prev_[l] = f01Now;
        const float f01 = clamp01(f01Now + delta);

        // Freq drives a frequency shift...
        const float oct = m.freqSpanOct * (f01 - m.freqCenter01);
        float base = m.refHz * std::exp2(oct);
        base = clampRange(base, 16.0f, nyquistLimit_);

        // ...and the morph position, off the same axis.
        const float xRaw = clamp01(m.morphOffset + m.morphDepth * f01);
        // The interpolating variable is 16-bit in the hardware. Quantise it, and use
        // the quantised value for the mix interpolation too so the two agree.
        const std::uint32_t x16 =
            static_cast<std::uint32_t>(xRaw * 65535.0f + 0.5f);
        const float xf = static_cast<float>(x16) * (1.0f / 65535.0f);

        for (int s = 0; s < activeSections_; ++s) {
            SvfSection<Lanes>& sect = sec_[s];

            // Track how well the Newton reciprocal held through the last block, then
            // reseed it exactly. One divide per section per block, never per sample.
            {
                const float d = 1.0f + sect.g[l] * (sect.g[l] + sect.k[l]);
                if (d > 0.0f) {
                    const float exact = 1.0f / d;
                    if (primed_[l] && exact > 0.0f) {
                        const float rel = std::fabs(sect.a1[l] - exact) / exact;
                        if (rel > worstRecipErr_) worstRecipErr_ = rel;
                    }
                    sect.a1[l] = exact;
                }
            }

            if (!implemented || s >= numSec_[l]) {
                // Exact pass-through: hp + k*bp + lp == v0 identically, so the mix
                // (1, k, 1) reproduces the input. Coefficients are held, not ramped,
                // so it stays exact within the block too.
                sect.mLP[l]  = 1.0f;
                sect.mBP[l]  = sect.k[l];
                sect.mHP[l]  = 1.0f;
                sect.gain[l] = 1.0f;
                sect.holdCoeffs(l);
                if (!primed_[l]) sect.snapCoeffs(l, 1.0f, 1.41421356f);
                sect.mBP[l] = sect.k[l];
                continue;
            }

            const SectionFrame& fa = ownFrames_[l] ? frameA_[l].s[s] : m.a.s[s];
            const SectionFrame& fb = ownFrames_[l] ? frameB_[l].s[s] : m.b.s[s];

            // A section that follows Freq fully uses the base as it is; one that does not pivots
            // about 1 kHz. Both frames of a section move the same way, so this is one exp2.
            float from = base;
            if (fa.track == 0.0f)
                from = 1000.0f;
            else if (fa.track != 1.0f)
                from = 1000.0f * std::exp2(fa.track * (oct + refOct_[l]));
            const float fHzA = clampRange(from * fa.freqRatio, 16.0f, nyquistLimit_);
            const float fHzB = clampRange(from * fb.freqRatio, 16.0f, nyquistLimit_);
            const float qA   = clampRange(fa.q * qMul_[l], kSectionQMin, kSectionQMax);
            const float qB   = clampRange(fb.q * qMul_[l], kSectionQMin, kSectionQMax);

            SvfCoeffs gk{};

            // The swept EQs are specified by their width at each frequency, not by two frames, and
            // the coefficient code would pull their sections apart at the bottom of the sweep.
            if (interp_ == MorphInterp::HardwareCoeffCode && !m.qIsGain) {
                // Build both frames' pole coefficients, encode them the way the
                // patent does, linearly interpolate the ENCODED values, decode, and
                // map the resulting pole pair back onto (g, k). The pole path is
                // therefore the hardware's; only the state update is TPT's.
                const PoleCoeffs pa = svfToPoleCoeffs(fastTanW(fHzA * wScale_), 1.0f / qA);
                const PoleCoeffs pb = svfToPoleCoeffs(fastTanW(fHzB * wScale_), 1.0f / qB);

                const std::uint16_t c1 = lerpCoeffCode(encodeB1(pa.b1), encodeB1(pb.b1), x16);
                const std::uint16_t c2 = lerpCoeffCode(encodeB2(pa.b2), encodeB2(pb.b2), x16);

                const double b1 = decodeB1(c1);
                const double b2 = decodeB2(c2);
                if (poleCoeffsNeedClamp(b1, b2)) ++clampEvents_;
                gk = poleCoeffsToSvf(b1, b2);
                b2_[s][l] = clampRange(static_cast<float>(b2), 0.0f, 1.0f);
            } else {
                // Improved mode: interpolate (log f, log Q) and map to (g, R). The
                // region is convex, so every intermediate point is stable, and the
                // path does not dip in pole radius halfway through the morph.
                const float lf = std::log2(fHzA) + xf * (std::log2(fHzB) - std::log2(fHzA));
                const float lq = std::log2(qA)   + xf * (std::log2(qB)   - std::log2(qA));
                const float f  = clampRange(std::exp2(lf), 16.0f, nyquistLimit_);
                const float q  = clampRange(std::exp2(lq), kSectionQMin, kSectionQMax);
                gk.g = fastTanW(f * wScale_);
                gk.k = 1.0f / q;
                b2_[s][l] = clampRange(
                    static_cast<float>(svfToPoleCoeffs(gk.g, gk.k).b2), 0.0f, 1.0f);
            }

            // Output mix and per-formant gain interpolate linearly in x. These are
            // not recursive, so a block-rate step in them is a step in level, not a
            // pole movement; the stability test measures whether that is audible.
            sect.mLP[l]  = fa.mLP  + xf * (fb.mLP  - fa.mLP);
            sect.mBP[l]  = fa.mBP  + xf * (fb.mBP  - fa.mBP);
            sect.mHP[l]  = fa.mHP  + xf * (fb.mHP  - fa.mHP);
            sect.gain[l] = fa.gain + xf * (fb.gain - fa.gain);
            if (fa.peak >= 0.0f) sect.mBP[l] = (fa.peak + xf * (fb.peak - fa.peak)) * gk.k;

            if (!primed_[l]) {
                sect.snapCoeffs(l, gk.g, gk.k);
                sect.holdCoeffs(l);
            } else {
                // Cap the per-block coefficient movement at a factor of two. That is
                // one octave of cutoff per 0.67 ms, or 1500 octaves per second, so it
                // is transparent to any musical sweep — but it bounds the per-sample
                // relative change in the ZDF denominator, which is what keeps the
                // Newton reciprocal inside its error contract, and it turns a knob
                // slam across the whole range from a single-block discontinuity into
                // a ~8 ms glide. Both of those matter more than being able to jump
                // eleven octaves in 0.67 ms, which nothing asks for.
                const float gLo = sect.g[l] * 0.5f, gHi = sect.g[l] * 2.0f;
                const float kLo = sect.k[l] * 0.5f, kHi = sect.k[l] * 2.0f;
                const float gT = gk.g < gLo ? gLo : (gk.g > gHi ? gHi : gk.g);
                const float kT = gk.k < kLo ? kLo : (gk.k > kHi ? kHi : gk.k);
                sect.setRamp(l, gT, kT, invLen);
            }
        }

        primed_[l] = true;
    }
}

// ---------------------------------------------------------------------------
// The inner loop. feed/keep select series or parallel per lane with no branch, so a
// bank can hold different models — and hybrid topologies, which the characterful
// tier-C types may well turn out to need, cost nothing extra.
// ---------------------------------------------------------------------------
template <int Lanes>
template <bool AnySat>
void ZPlaneVoiceFilter<Lanes>::runBlock(const float* const* in, float* const* out,
                                        int offset, int len) noexcept {
    const int ns = activeSections_;
    for (int i = 0; i < len; ++i) {
        float src[Lanes];
        float chain[Lanes];
        float acc[Lanes];
        for (int l = 0; l < Lanes; ++l) {
            src[l]   = in[l][offset + i];
            chain[l] = src[l];
            acc[l]   = 0.0f;
        }

        for (int s = 0; s < ns; ++s) {
            float v[Lanes];
            float y[Lanes];
            for (int l = 0; l < Lanes; ++l)
                v[l] = sec_[s].feed[l] * src[l] + sec_[s].keep[l] * chain[l];

            sec_[s].template tick<AnySat>(v, y);

            for (int l = 0; l < Lanes; ++l) {
                chain[l] = y[l];
                acc[l]  += sec_[s].outSel[l] * y[l];
            }
        }

        for (int l = 0; l < Lanes; ++l)
            out[l][offset + i] = acc[l] * makeup_[l];
    }
}

template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::process(const float* const* in, float* const* out,
                                       int numSamples) noexcept {
    ScopedFlushDenormals flush;
    int done = 0;
    while (done < numSamples) {
        const int len = std::min(controlBlock_, numSamples - done);
        updateControlBlock(len);
        if (anySat_) runBlock<true>(in, out, done, len);
        else         runBlock<false>(in, out, done, len);
        done += len;
    }
    for (int s = 0; s < activeSections_; ++s) sec_[s].scrub();
}

template <int Lanes>
void ZPlaneVoiceFilter<Lanes>::process(const float* in, float* out, int numSamples) noexcept {
    // Single-lane convenience. With Lanes > 1 use the lane-pointer form; every lane
    // would otherwise read and write the same buffer.
    const float* ip[Lanes];
    float*       op[Lanes];
    for (int l = 0; l < Lanes; ++l) { ip[l] = in; op[l] = out; }
    process(ip, op, numSamples);
}

template class ZPlaneVoiceFilter<1>;
template class ZPlaneVoiceFilter<4>;

} // namespace proteus
