// Voice.h — `Lanes` sample-playback voices, processed as one batch.
//
// WHY THIS IS A BATCH AND NOT A VOICE.
// docs/05-zplane-research.md measured the 12-pole filter at ~4.6% of a 1.5 GHz
// Cortex-A72 core for 32 voices when voices are processed SIMD-interleaved, against
// ~25% of a core for the same work one voice at a time: "the serial dependency chain
// dominates". That is a 5x difference and it is not recoverable by optimising a
// scalar voice later — it is a consequence of the data layout. So there is no
// `Voice` class with its own `process()`. There is a VoiceGroup of `Lanes` voices in
// structure-of-arrays, exactly the shape SvfSection<Lanes> and ZPlaneVoiceFilter<Lanes>
// already use, and the engine owns a fixed array of groups. Lanes == 4 is the shipping
// width; Lanes == 1 exists so the tests can prove the two agree sample for sample.
//
// THE INNER LOOP IS DELIBERATELY TWO PASSES PER CHUNK:
//   pass 1  per lane, fill srcL/srcR with interpolated sample data. This is a gather
//           (every lane reads a different sample at a different rate) and cannot
//           vectorise; nothing will make it.
//   pass 2  lanes-inner: apply the envelope and accumulate into the stereo bus.
//           Branch-free and vectorises across lanes.
// The voice filter drops in between the two passes with no change to either, which
// is the point: ZPlaneVoiceFilter<Lanes>::process() already takes exactly the
// lane-pointer block that pass 1 produces. The filter is bypassed in this pass
// (see docs/02 and the brief) but the seam is where it belongs.
//
// INTERPOLATION: cubic Hermite, 4-point, as docs/02-dsp-spec.md requires ("linear is
// audibly wrong on transposed one-shots"). Catmull-Rom tangents, Horner form:
//     c0 = y1
//     c1 = 0.5 (y2 - y0)
//     c2 = y0 - 2.5 y1 + 2 y2 - 0.5 y3
//     c3 = 0.5 (y3 - y0) + 1.5 (y1 - y2)
//     y  = ((c3 t + c2) t + c1) t + c0
//
// LOOPING is sample-accurate, on the loop points SamplePool already validated, and
// the Hermite taps wrap *through* the loop join: at a position one frame before
// loopEnd the +1 and +2 taps come from loopStart and loopStart+1, and the -1 tap at
// loopStart comes from loopEnd-1 once the loop has wrapped at least once. Without
// that the interpolator reads the sample's post-loop tail across the join and the
// loop clicks once per cycle, which is the classic version of this bug.
//
// PHASE is 32.32 fixed point. The integer half addresses frames: the longest sample
// in the corpus is 315,493 frames, so 32 bits is four orders of magnitude of
// headroom. The fractional half gives a pitch resolution of 2^-32 of a frame, which
// at the corpus's worst case (a 2,001 Hz sample played at 192 kHz) is far below the
// 16-bit noise floor. Floating-point phase would lose precision as the position
// grows; fixed point does not, and the wrap is an integer subtract.
//
// NULL / MALFORMED SAMPLES: a lane started with a null SampleRef is a live voice
// that renders silence. 201 of the ids this corpus declares resolve to nothing
// (docs in Bank.h), and docs/11 is explicit that those are "silence for that zone,
// never a crash or a load failure". It must still occupy a slot and still run its
// envelope, or note-off tracking goes wrong and the note sticks — and a stuck note
// is graded as severely as a crash.
//
// Real-time contract (docs/11): no allocation, no locks, no file IO, no exceptions.
// Everything is fixed-size and lives in the object; starting a voice copies a
// SampleRef (48 trivially-copyable bytes) and an EnvShape and does nothing else.
#pragma once

#include <cstdint>

#include "proteus/Envelope.h"
#include "proteus/SamplePool.h"

namespace proteus {

/// Loops shorter than this are played as one-shots. A 4-point interpolator needs
/// four frames to read; below that the loop cannot be interpolated and wrapping it
/// would read outside the loop anyway. Measured over the whole corpus: of 12,307
/// resolvable samples 7,888 loop, and exactly ONE has a loop shorter than four
/// frames (length 3). So this guard costs one sample's loop in 12,307 and removes a
/// whole class of out-of-range arithmetic.
inline constexpr std::uint32_t kMinLoopFrames = 4;

/// Playback ratio ceiling. The corpus runs 2,001 Hz to 192,000 Hz; at a 44.1 kHz
/// host transposed four octaves up that is 69.7, so 256 is a hard safety rail and
/// never a musical limit. It exists so a corrupt root key cannot produce an
/// increment that walks the phase accumulator into nonsense.
inline constexpr double kMaxPlaybackRatio = 256.0;

/// How long a one-shot takes to fade once it has run past its last frame. Short
/// enough to be inaudible as a release, long enough that the step from the final
/// frame's value to silence is a ramp rather than an edge.
inline constexpr float kOneShotTailSeconds = 0.002f;

template <int Lanes>
class VoiceGroup {
public:
    static_assert(Lanes >= 1 && Lanes <= 16, "lane count out of range");
    static constexpr int kLanes = Lanes;
    /// Render granularity. 32 matches ZPlaneVoiceFilter::kControlBlock, so when the
    /// filter is wired in the two agree without a second scratch buffer.
    static constexpr int kChunk = 32;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    /// Starts a note on `lane`. `sample` may be null — the lane is then a live voice
    /// that renders silence (see the header). `velocityGain` is linear amplitude.
    void start(int lane, const SampleRef* sample, std::uint8_t rootKey,
               std::uint8_t note, float velocityGain, const EnvShape& env) noexcept;

    void release(int lane) noexcept;                   ///< key-up
    void fadeOut(int lane, float seconds) noexcept;    ///< voice stealing
    void kill(int lane) noexcept;                      ///< panic: silence now

    bool  active(int lane)   const noexcept { return active_[lane]; }
    bool  released(int lane) const noexcept { return env_.released(lane); }
    float level(int lane)    const noexcept { return env_.level(lane); }
    EnvStage stage(int lane) const noexcept { return env_.stage(lane); }
    bool  anyActive() const noexcept;

    /// Adds every active lane into the stereo bus. Does not clear it.
    void addToBus(float* left, float* right, int numSamples) noexcept;

    // --- diagnostics, not on the audio path ---
    std::uint64_t phase(int lane) const noexcept { return phase_[lane]; }
    std::uint32_t loopWraps(int lane) const noexcept { return wraps_[lane]; }

private:
    void renderChunk(int len) noexcept;
    void fillLane(int lane, int len) noexcept;
    /// Maps a tap index onto a real frame, wrapping through the loop. Returns the
    /// frame to read; always inside [0, frames).
    std::int64_t tapIndex(int lane, std::int64_t i) const noexcept;
    void retire(int lane) noexcept;

    double sampleRate_ = 48000.0;

    EnvelopeBank<Lanes> env_{};

    // --- per-lane playback state, structure of arrays ---
    const std::int16_t* data0_[Lanes]{};
    const std::int16_t* data1_[Lanes]{};
    std::uint32_t frames_[Lanes]{};
    std::uint32_t loopStart_[Lanes]{};
    std::uint32_t loopEnd_[Lanes]{};
    std::uint64_t phase_[Lanes]{};
    std::uint64_t inc_[Lanes]{};
    std::uint32_t wraps_[Lanes]{};
    float gainL_[Lanes]{};
    float gainR_[Lanes]{};
    bool  looping_[Lanes]{};
    bool  stereo_[Lanes]{};
    bool  wrapped_[Lanes]{};
    bool  active_[Lanes]{};
    bool  silent_[Lanes]{};      ///< live voice, no sample: envelope only
    bool  ended_[Lanes]{};       ///< one-shot has passed its last frame

    // --- chunk scratch. Fixed size, lives in the object, never allocated. ---
    float envBuf_[Lanes][kChunk]{};
    float srcL_[Lanes][kChunk]{};
    float srcR_[Lanes][kChunk]{};
    float* envPtr_[Lanes]{};
};

extern template class VoiceGroup<1>;
extern template class VoiceGroup<4>;

using VoiceGroupMono = VoiceGroup<1>;
using VoiceGroupQuad = VoiceGroup<4>;

}  // namespace proteus
