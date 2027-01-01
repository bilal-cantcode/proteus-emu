// Effects.h -- the two effects processors, as an approximation we can play.
//
// The hardware has processor A (44 reverb and delay algorithms) and processor B (32 chorus,
// flange, delay, vibrato and distortion algorithms), with B optionally feeding A. Algorithm
// names and parameter ranges are from E-MU's SysEx specification and operation manual. NONE of
// the sound design here is E-MU's: delay times, room sizes, decay curves, LFO rates and drive
// amounts are ours, chosen to suit the names. There is no recording of the instrument to
// compare with.
//
// Structures are textbook: a feedback delay network (Jot) with a Householder matrix, Schroeder
// allpass diffusers, and linearly interpolated modulated delay lines. No third-party code.
//
// Real-time contract: prepare() allocates; everything else is allocation-free, lock-free and
// noexcept. Call every method on the audio thread, or while it is stopped.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace proteus {

inline constexpr int kFxAlgorithmCountA = 44;  ///< 1..44; 0 means "use the Master effect"
inline constexpr int kFxAlgorithmCountB = 32;  ///< 1..32; 0 means "use the Master effect"

/// One resolved setting of both processors, in the hardware's own integer units. Defaults are
/// the Master effect defaults printed in E-MU's EOS SysEx specification (Warm Room, Chorus 1).
struct EffectsSettings {
    int algorithmA{14};  ///< 1..44
    int decay{54};       ///< 0..90
    int hfDamp{64};      ///< 0..127
    int bToA{0};         ///< 0..127, how much of B's output also goes through A
    int algorithmB{1};   ///< 1..32
    int feedback{0};     ///< 0..127
    int lfoRate{3};      ///< 0..127
    int delay{0};        ///< 0..127 in 5 ms steps; negative is a note value (-1 = 1/32 .. -13 = 1/2)
    bool operator==(const EffectsSettings&) const = default;
};

/// The player's FX controls. Every default equals the parameter's default in ParameterIds.h and
/// means "leave the preset alone".
struct EffectsAdjust {
    float reverbMix{18.0f};       ///< 0..100. Below 18 turns A down; above 18 also adds dry signal into A.
    float reverbTime{2.2f};       ///< seconds; scales the preset's decay by time / 2.2
    float reverbDamping{40.0f};   ///< 0..100; added to the preset's HF damping as (value - 40)
    float reverbPredelay{18.0f};  ///< ms; added to the algorithm's pre-delay as (value - 18)
    float delayMix{0.0f};         ///< 0..100; a separate player delay fed from the dry signal
    float delayTime{375.0f};      ///< ms
    float delayFeedback{28.0f};   ///< 0..95 percent
    float delayHfDamp{30.0f};     ///< 0..100
    float chorusMix{0.0f};        ///< 0..100; a separate player chorus fed from the dry signal
    float chorusRate{0.45f};      ///< Hz
    float chorusDepth{35.0f};     ///< 0..100
    float chorusFeedback{0.0f};   ///< -95..95
    bool operator==(const EffectsAdjust&) const = default;
};

namespace fx {

/// Power-of-two delay line. reset() costs nothing: samples written before it read as zero.
class Line {
public:
    void allocate(std::size_t minimumLength);
    void reset() noexcept { filled_ = 0; }
    void push(float x) noexcept
    {
        pos_ = (pos_ + 1) & mask_;
        data_[pos_] = (x > 1.0e-18f || x < -1.0e-18f) ? x : 0.0f;  // no denormals in feedback
        if (filled_ <= mask_) ++filled_;
    }
    /// The sample pushed `delay` pushes ago; 1 is the most recent.
    float read(std::size_t delay) const noexcept
    {
        return delay > filled_ ? 0.0f : data_[(pos_ + 1 - delay) & mask_];
    }
    float readFraction(float delay) const noexcept
    {
        const float limit = static_cast<float>(mask_ - 1);
        delay = delay < 1.0f ? 1.0f : (delay > limit ? limit : delay);
        const auto whole = static_cast<std::size_t>(delay);
        const float a = read(whole);
        return a + (delay - static_cast<float>(whole)) * (read(whole + 1) - a);
    }

private:
    std::vector<float> data_;
    std::size_t mask_{0}, pos_{0}, filled_{0};
};

/// Processor A: pre-delay, taps, an echo, a late reverb and a gate, in the mix an algorithm asks.
struct ReverbParams {
    float predelayMs{0}, size{1}, rt60{1}, damp{0}, lateLevel{0}, diffusion{0.6f};
    float echoMsL{0}, echoMsR{0}, echoFeedback{0}, echoLevel{0}, echoToLate{0};
    bool  pingPong{false};
    int   tapCount{0};
    float tapMs[12]{}, tapL[12]{}, tapR[12]{};
    float gateHoldMs{0};   ///< 0 is no gate
    bool  gatePan{false};
};

class ReverbUnit {
public:
    using Params = ReverbParams;
    void prepare(double sampleRate);
    void reset() noexcept;
    void set(const Params& p, bool snap) noexcept;
    void process(const float* inL, const float* inR, float* outL, float* outR, int n) noexcept;
    std::size_t tailWindow() const noexcept { return window_; }

private:
    static constexpr int kLines = 8, kDiffusers = 2;
    float sr_{48000.0f};
    Params p_{};
    Line pre_[2], echo_[2], late_[kLines], diffuser_[2][kDiffusers];
    std::size_t length_[kLines]{}, diffuserLength_[2][kDiffusers]{};
    float gain_[kLines]{}, gainTarget_[kLines]{}, state_[kLines]{};
    float scale_{0}, damp_{0}, predelay_{1}, predelayTarget_{1}, echoL_{1}, echoR_{1};
    float echoState_[2]{}, tapState_[2]{}, outputScale_{0}, gate_{0}, gatePeak_{0};
    std::size_t gateAge_{0}, window_{0};
};

/// Processor B, and the player's own chorus and delay: drive, then echo, then modulated voices.
struct ModParams {
    float drive{0};                     ///< 0 is no distortion
    float echoMsL{0}, echoMsR{0};       ///< 0 is no echo
    float echoFeedback{0}, tapRatio{0}; ///< tapRatio: a second tap at this fraction of the time
    bool  pingPong{false};
    int   voices{0};                    ///< modulated voices, 0..4
    float baseMs{0}, depthMs{0}, rateHz{0}, feedback{0};
    float damp{0}, level{1};
};

class ModUnit {
public:
    using Params = ModParams;
    void prepare(double sampleRate);
    void reset() noexcept;
    void set(const Params& p, bool snap) noexcept;
    void process(const float* inL, const float* inR, float* outL, float* outR, int n) noexcept;
    std::size_t tailWindow() const noexcept { return window_; }

private:
    float sr_{48000.0f};
    Params p_{};
    Line echo_[2], mod_[2];
    float echoL_{1}, echoR_{1}, base_{1}, depth_{0}, drive_{0}, feedback_{0}, glide_{0};
    float phase_{0}, last_[2]{}, echoState_[2]{}, toneState_[2]{};
    std::size_t window_{0};
};

}  // namespace fx

class EffectsRack {
public:
    static constexpr float kFadeSeconds = 0.01f;

    void prepare(double sampleRate, int maxBlock);
    /// A HARD CUT: drops every tail in one sample, which clicks if anything is sounding. For a
    /// host reset (transport, sample rate, offline render) only; never for a preset change.
    void reset() noexcept;
    /// For All Sound Off: every tail fades out over `kFadeSeconds` and is gone, without a click.
    void silence() noexcept;

    /// A changed algorithm fades out, clears and fades in; other changes are smoothed. Settings
    /// equal to the current ones return at once, so it may be called on every block.
    void setSettings(const EffectsSettings& s) noexcept;
    void setAdjust(const EffectsAdjust& a) noexcept;
    void setTempo(double bpm) noexcept;

    /// Adds the wet signal to outL/outR. The sends are already scaled by their send levels.
    /// dryL/dryR feed only the player's own reverb, delay and chorus; they may be outL/outR
    /// themselves. Any input pointer may be null, meaning silence. Any n.
    void process(const float* dryL, const float* dryR, const float* sendAL, const float* sendAR,
                 const float* sendBL, const float* sendBR, float* outL, float* outR, int n) noexcept;

    /// True when nothing is sounding, so process() costs a scan of the inputs and no more.
    [[nodiscard]] bool idle() const noexcept;

    /// How long processor A's effect is designed to last at a given decay, in seconds: the
    /// reverb's RT60, the echo train's, or for taps and gates the length of the burst.
    [[nodiscard]] static float decaySeconds(int algorithmA, int decay) noexcept;

    /// Combines a preset's send (0..1) with a part's 0..100 send parameter. At `neutral` the
    /// preset is unchanged; 0 is dry (unless neutral is 0); 100 is fully sent.
    [[nodiscard]] static float playerSend(float presetSend, float value, float neutral) noexcept;

private:
    static constexpr int kChunk = 64;

    template <class Unit>
    struct Slot {
        Unit unit;
        typename Unit::Params pending{};
        int id{-1}, pendingId{-1};
        float fade{0.0f};
        std::size_t quiet{0};
        bool awake{false};
        bool silencing{false};
    };

    template <class Unit> void change(Slot<Unit>& slot, int id, const typename Unit::Params& p) noexcept;
    template <class Unit>
    bool run(Slot<Unit>& slot, const float* inL, const float* inR, float* outL, float* outR, int n) noexcept;
    void update() noexcept;

    float sr_{48000.0f}, fadeStep_{0.002f}, bpm_{120.0f};
    bool prepared_{false};
    EffectsSettings settings_{};
    EffectsAdjust adjust_{};
    Slot<fx::ReverbUnit> a_;
    Slot<fx::ModUnit> b_, chorus_, delay_;
    // Gains, moved towards their targets at a fixed rate per sample.
    float aGain_{1}, extra_{0}, bToA_{0}, chorusIn_{0}, delayIn_{0};
    float aGainTarget_{1}, extraTarget_{0}, bToATarget_{0}, chorusInTarget_{0}, delayInTarget_{0};
};

}  // namespace proteus
