// OutputLimiter.h — the last thing before the host: stops a full mix going over full scale.
//
// WHY THE PLUGIN NEEDS ONE. `calibrateBankLevels` puts a single note at about 0.9 of full scale.
// Notes add up: across three ROMs a six-note chord peaks at 2.3 in the median preset and 4.9 in the
// worst, and sixteen parts playing one note each at about 3. Nothing upstream can know how many
// keys are going to be held, so the only place to catch it is here.
//
// WHAT IT DOES. Under `kThreshold` with no reduction running, every sample comes out bit for bit as
// it went in. Over it, the gain comes down at once, by just enough to land on a curve that bends
// from the threshold towards `kCeiling` and never reaches it; it then holds for a few tens of
// milliseconds and lets go slowly. Holding is what keeps a bass note clean: a gain that recovered
// between one half-cycle and the next would be a distortion and not a level.
//
// NO LATENCY, deliberately. A look-ahead limiter is a little cleaner on the first millisecond of a
// transient and costs that millisecond on every note anyone ever plays. Because the gain is taken
// from a continuous curve of the sample itself, the output has no step in it at the moment the
// limiter takes hold.
//
// Real-time contract (docs/11): no allocation, no locks, one divide per sample and only while the
// signal is over the threshold. Left and right share one gain, so the stereo image does not move.
// One object per stereo output.
//
// A SAFETY NET, NOT A LEVEL CONTROL. With no look-ahead it grabs peaks the moment they arrive, and on
// dense chords pushed well past the threshold it audibly pumps (an independent review measured 4 to
// 8 dB of movement). The instrument's default output level has to keep ordinary playing under it.
#pragma once

#include <cmath>

namespace proteus {

class OutputLimiter {
public:
    static constexpr float kThreshold      = 0.92f;    // above the 0.9 a single note is set to
    static constexpr float kCeiling        = 0.995f;
    static constexpr float kHoldSeconds    = 0.040f;   // one cycle of 25 Hz
    static constexpr float kReleaseSeconds = 0.200f;

    void prepare(double sampleRate) noexcept {
        const double fs = sampleRate > 0.0 ? sampleRate : 48000.0;
        holdSamples_ = static_cast<int>(static_cast<double>(kHoldSeconds) * fs);
        release_     = static_cast<float>(1.0 - std::exp(-1.0 / (static_cast<double>(kReleaseSeconds) * fs)));
        reset();
    }

    void reset() noexcept {
        gain_ = 1.0f;
        hold_ = 0;
    }

    /// In place. `right` may be null for a mono output.
    void process(float* left, float* right, int numSamples) noexcept {
        if (left == nullptr) return;
        float gain = gain_;
        int   hold = hold_;
        for (int i = 0; i < numSamples; ++i) {
            float l = left[i];
            float r = right != nullptr ? right[i] : l;
            // A sample that is not a number would otherwise reach the speakers, and the host.
            if (!std::isfinite(l)) { l = 0.0f; left[i] = 0.0f; }
            if (!std::isfinite(r)) { r = 0.0f; if (right != nullptr) right[i] = 0.0f; }

            const float al = std::fabs(l), ar = std::fabs(r);
            const float top = al > ar ? al : ar;
            if (top * gain > kThreshold || gain < 1.0f) {
                const float want = top > kThreshold ? shape(top) / top : 1.0f;
                if (want <= gain) {
                    gain = want;
                    hold = holdSamples_;
                } else if (hold > 0) {
                    --hold;
                } else {
                    // The floor is twice what a float can resolve near 1. Without it the last
                    // thousandth is never recovered and the output is never bit-exact again.
                    const float back = (1.0f - gain) * release_;
                    gain += back > kSmallestStep ? back : kSmallestStep;
                    if (gain > want) gain = want;
                }
                left[i] = l * gain;
                if (right != nullptr) right[i] = r * gain;
            }
        }
        gain_ = gain;
        hold_ = hold;
    }

    /// 1 when nothing is being held back. For a meter.
    float currentGain() const noexcept { return gain_; }

private:
    /// The level `x` is brought to: itself at the threshold, with the same slope there, and closer
    /// and closer to the ceiling above it.
    static float shape(float x) noexcept {
        constexpr float room = kCeiling - kThreshold;
        const float over = x - kThreshold;
        return kThreshold + room * over / (room + over);
    }

    static constexpr float kSmallestStep = 1.2e-7f;

    float gain_        = 1.0f;
    float release_     = 1.0e-4f;
    int   hold_        = 0;
    int   holdSamples_ = 1920;
};

}  // namespace proteus
