#include "proteus/Voice.h"

#include <cmath>

#include "proteus/SvfSection.h"   // ScopedFlushDenormals, scrubDenormal

namespace proteus {

namespace {

constexpr double kPhaseOne = 4294967296.0;   // 2^32
constexpr std::uint64_t kFracMask = 0xFFFFFFFFull;
constexpr float kInt16Scale = 1.0f / 32768.0f;

/// Catmull-Rom cubic Hermite, Horner form. docs/02: "cubic Hermite (4-point) for
/// pitched playback".
inline float hermite(float y0, float y1, float y2, float y3, float t) noexcept {
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

}  // namespace

template <int Lanes>
void VoiceGroup<Lanes>::prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    env_.prepare(sampleRate_);
    for (int l = 0; l < Lanes; ++l) envPtr_[l] = envBuf_[l];
    reset();
}

template <int Lanes>
void VoiceGroup<Lanes>::reset() noexcept {
    for (int l = 0; l < Lanes; ++l) {
        envPtr_[l] = envBuf_[l];
        kill(l);
    }
}

template <int Lanes>
void VoiceGroup<Lanes>::retire(int lane) noexcept {
    active_[lane]  = false;
    silent_[lane]  = false;
    ended_[lane]   = false;
    looping_[lane] = false;
    stereo_[lane]  = false;
    wrapped_[lane] = false;
    data0_[lane]   = nullptr;
    data1_[lane]   = nullptr;
    frames_[lane]  = 0;
    loopStart_[lane] = 0;
    loopEnd_[lane]   = 0;
    phase_[lane]   = 0;
    inc_[lane]     = 0;
    gainL_[lane]   = 0.0f;
    gainR_[lane]   = 0.0f;
}

template <int Lanes>
void VoiceGroup<Lanes>::kill(int lane) noexcept {
    retire(lane);
    wraps_[lane] = 0;
    env_.kill(lane);
}

template <int Lanes>
void VoiceGroup<Lanes>::start(int lane, const SampleRef* sample, std::uint8_t rootKey,
                              std::uint8_t note, float velocityGain,
                              const EnvShape& envShape) noexcept {
    retire(lane);
    wraps_[lane] = 0;
    active_[lane] = true;

    if (velocityGain < 0.0f) velocityGain = 0.0f;
    gainL_[lane] = velocityGain;
    gainR_[lane] = velocityGain;

    // A missing or malformed sample is a live, silent voice — never a skipped
    // note-on, or the matching note-off has nothing to release (docs/11).
    if (sample == nullptr || !sample->valid() || sample->sampleRate == 0) {
        silent_[lane] = true;
        env_.noteOn(lane, envShape);
        return;
    }

    data0_[lane]  = sample->data[0];
    data1_[lane]  = sample->data[1] != nullptr ? sample->data[1] : sample->data[0];
    stereo_[lane] = sample->channels >= 2 && sample->data[1] != nullptr
                    && sample->data[1] != sample->data[0];
    frames_[lane] = sample->frames;

    // Loop points come from SamplePool, which has already validated them against the
    // sample extent and cross-checked them against the EXLZ MARK record. Re-checked
    // here anyway: this is the audio thread, and the cost of being wrong is a stage.
    const bool loopSane = sample->loopEnabled
                          && sample->loopEnd > sample->loopStart
                          && sample->loopEnd <= sample->frames
                          && (sample->loopEnd - sample->loopStart) >= kMinLoopFrames;
    looping_[lane]   = loopSane;
    loopStart_[lane] = loopSane ? sample->loopStart : 0;
    loopEnd_[lane]   = loopSane ? sample->loopEnd : sample->frames;

    // Pitch. The sample carries its own rate (the corpus runs 2,001 Hz to 192 kHz),
    // so the ratio is rate-conversion times transposition from the zone's root key.
    // exp2 here is once per note-on, never per sample.
    const double semis = static_cast<double>(note) - static_cast<double>(rootKey);
    double ratio = (static_cast<double>(sample->sampleRate) / sampleRate_)
                   * std::exp2(semis / 12.0);
    if (!(ratio > 0.0)) ratio = 1.0;                       // also catches NaN
    if (ratio > kMaxPlaybackRatio) ratio = kMaxPlaybackRatio;

    phase_[lane] = 0;
    inc_[lane]   = static_cast<std::uint64_t>(ratio * kPhaseOne + 0.5);
    if (inc_[lane] == 0) inc_[lane] = 1;                   // never stall a voice

    env_.noteOn(lane, envShape);
}

template <int Lanes>
void VoiceGroup<Lanes>::release(int lane) noexcept {
    if (active_[lane]) env_.noteOff(lane);
}

template <int Lanes>
void VoiceGroup<Lanes>::fadeOut(int lane, float seconds) noexcept {
    if (active_[lane]) env_.fadeOut(lane, seconds);
}

template <int Lanes>
bool VoiceGroup<Lanes>::anyActive() const noexcept {
    for (int l = 0; l < Lanes; ++l)
        if (active_[l]) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Tap index. Branches, but on values that stay the same for thousands of samples,
// so it predicts perfectly; correctness across the loop join comes first and there
// is nothing measured yet to trade it against.
// ---------------------------------------------------------------------------
template <int Lanes>
std::int64_t VoiceGroup<Lanes>::tapIndex(int lane, std::int64_t i) const noexcept {
    const std::int64_t n = static_cast<std::int64_t>(frames_[lane]);

    if (looping_[lane]) {
        const std::int64_t ls  = static_cast<std::int64_t>(loopStart_[lane]);
        const std::int64_t le  = static_cast<std::int64_t>(loopEnd_[lane]);
        const std::int64_t len = le - ls;

        if (i >= le) {
            // Forward taps crossing the join read the loop's continuation, which is
            // what makes the join seamless. The position itself is wrapped every
            // sample, so i overshoots by at most a few frames and this subtracts
            // once; the loop is a guard against a pathological increment, not the
            // normal path, and never divides.
            do { i -= len; } while (i >= le);
            return i;
        }
        if (i < ls) {
            // Before the first wrap this is genuine pre-loop data. After it, the
            // frame before loopStart is loopEnd-1, and reading the pre-loop tail
            // instead puts a small step in the signal once per loop cycle.
            if (!wrapped_[lane]) return i < 0 ? 0 : i;
            do { i += len; } while (i < ls);
            return i;
        }
        return i;
    }

    if (i < 0) return 0;
    if (i >= n) return n > 0 ? n - 1 : 0;
    return i;
}

// ---------------------------------------------------------------------------
// Pass 1: interpolate one lane into srcL_/srcR_. A gather by nature.
// ---------------------------------------------------------------------------
template <int Lanes>
void VoiceGroup<Lanes>::fillLane(int lane, int len) noexcept {
    const std::int16_t* const d0 = data0_[lane];
    const std::int16_t* const d1 = data1_[lane];
    const bool stereo = stereo_[lane];
    const std::uint64_t inc = inc_[lane];
    const std::int64_t end = static_cast<std::int64_t>(looping_[lane] ? loopEnd_[lane]
                                                                     : frames_[lane]);

    for (int n = 0; n < len; ++n) {
        const std::int64_t pos = static_cast<std::int64_t>(phase_[lane] >> 32);

        if (!looping_[lane] && pos >= end && !ended_[lane]) {
            // A one-shot has run off its last frame. Do NOT jump to zero: the final
            // frame can be anywhere in the waveform, and a jump from it to silence
            // is a click. tapIndex() clamps reads to the last frame, so holding the
            // position and handing the envelope a short fade takes the level down
            // from wherever the waveform ended. Most E-MU samples end on or near
            // zero (Sine A2's last frame is exactly 0) and for those the fade is
            // inaudible either way; the ones that do not are why it is here.
            ended_[lane] = true;
            env_.fadeOut(lane, kOneShotTailSeconds);
        }

        const float t = static_cast<float>(
                            static_cast<std::uint32_t>(phase_[lane] & kFracMask))
                        * (1.0f / 4294967296.0f);

        const std::int64_t im1 = tapIndex(lane, pos - 1);
        const std::int64_t i0  = tapIndex(lane, pos);
        const std::int64_t ip1 = tapIndex(lane, pos + 1);
        const std::int64_t ip2 = tapIndex(lane, pos + 2);

        srcL_[lane][n] = hermite(static_cast<float>(d0[im1]) * kInt16Scale,
                                 static_cast<float>(d0[i0])  * kInt16Scale,
                                 static_cast<float>(d0[ip1]) * kInt16Scale,
                                 static_cast<float>(d0[ip2]) * kInt16Scale, t);
        srcR_[lane][n] = stereo
                             ? hermite(static_cast<float>(d1[im1]) * kInt16Scale,
                                       static_cast<float>(d1[i0])  * kInt16Scale,
                                       static_cast<float>(d1[ip1]) * kInt16Scale,
                                       static_cast<float>(d1[ip2]) * kInt16Scale, t)
                             : srcL_[lane][n];

        phase_[lane] += inc;
        if (looping_[lane]
            && static_cast<std::int64_t>(phase_[lane] >> 32) >= end) {
            const std::uint64_t lenQ =
                static_cast<std::uint64_t>(loopEnd_[lane] - loopStart_[lane]) << 32;
            do { phase_[lane] -= lenQ; } while (static_cast<std::int64_t>(phase_[lane] >> 32)
                                                >= end);
            wrapped_[lane] = true;
            ++wraps_[lane];
        }
    }
}

// ---------------------------------------------------------------------------
template <int Lanes>
void VoiceGroup<Lanes>::renderChunk(int len) noexcept {
    for (int l = 0; l < Lanes; ++l) {
        if (!active_[l] || silent_[l]) {
            for (int n = 0; n < len; ++n) { srcL_[l][n] = 0.0f; srcR_[l][n] = 0.0f; }
            continue;
        }
        fillLane(l, len);
    }

    // >>> The voice filter goes here: ZPlaneVoiceFilter<Lanes>::process() takes
    //     exactly this lane-pointer block, in place. Bypassed this pass. <<<

    env_.process(envPtr_, len);
}

template <int Lanes>
void VoiceGroup<Lanes>::addToBus(float* left, float* right, int numSamples) noexcept {
    if (!anyActive()) return;

    int done = 0;
    while (done < numSamples) {
        const int len = (numSamples - done) < kChunk ? (numSamples - done) : kChunk;
        renderChunk(len);

        // Pass 2: lanes inner, branch-free, vectorises across lanes.
        for (int n = 0; n < len; ++n) {
            float sumL = 0.0f;
            float sumR = 0.0f;
            for (int l = 0; l < Lanes; ++l) {
                const float e = envBuf_[l][n];
                sumL += srcL_[l][n] * e * gainL_[l];
                sumR += srcR_[l][n] * e * gainR_[l];
            }
            left[done + n]  += scrubDenormal(sumL);
            right[done + n] += scrubDenormal(sumR);
        }

        done += len;

        for (int l = 0; l < Lanes; ++l)
            if (active_[l] && !env_.active(l)) retire(l);
    }
}

template class VoiceGroup<1>;
template class VoiceGroup<4>;

}  // namespace proteus
