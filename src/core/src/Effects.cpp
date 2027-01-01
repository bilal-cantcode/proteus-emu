#include "proteus/Effects.h"

#include <algorithm>
#include <cmath>

namespace proteus {
namespace fx {
namespace {

constexpr float kTwoPi = 6.28318530718f;

float clampf(float v, float lo, float hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }
float safe(float v) noexcept { return std::isfinite(v) ? clampf(v, -8.0f, 8.0f) : 0.0f; }
float tiny(float v) noexcept { return std::fabs(v) > 1.0e-18f ? v : 0.0f; }

/// One-pole lowpass coefficient for "state = x + a * (state - x)". damp 0..1 is 20 kHz..900 Hz.
float dampCoefficient(float damp, float sampleRate) noexcept
{
    if (damp <= 0.0f) return 0.0f;
    const float hz = std::min(20000.0f * std::pow(0.045f, std::min(damp, 1.0f)), 0.45f * sampleRate);
    return std::exp(-kTwoPi * hz / sampleRate);
}

std::size_t samples(float ms, float sampleRate) noexcept
{
    return static_cast<std::size_t>(std::max(1.0f, ms * 0.001f * sampleRate));
}

constexpr float kLineMs[8] = { 29.7f, 37.1f, 41.1f, 43.7f, 53.0f, 59.9f, 67.7f, 73.1f };
constexpr float kDiffuserMs[2][2] = { { 5.1f, 12.7f }, { 6.3f, 11.3f } };
// What opens a gate: 5% of the recent peak, so it behaves the same at a send of 2% and of 100% and
// closes on a slow release. The floor keeps noise from opening it once that peak is forgotten.
constexpr float kGateRatio       = 0.05f;
constexpr float kGateFloor       = 1.0e-5f;
constexpr float kGatePeakSeconds = 0.7f;
// Gain on processor A's return. At the specification's default 10% send the tail sat 24 dB under the
// dry sound, which is inaudible in a mix; a full send now comes out about level with it. By ear, not
// from a document.
constexpr float kReturnA = 1.585f;   // +4 dB
// Every level moves at one fixed rate however the host cuts its blocks. Ramping over "this block"
// turned a one-sample block into a step, and a step is a click.
inline float towards(float value, float target, float step) noexcept
{
    return value < target ? std::min(target, value + step) : std::max(target, value - step);
}
constexpr float kMaxSize = 2.5f, kMaxPredelayMs = 400.0f, kMaxEchoMs = 2000.0f;

}  // namespace

void Line::allocate(std::size_t minimumLength)
{
    std::size_t size = 4;
    while (size < minimumLength + 4) size *= 2;
    data_.assign(size, 0.0f);
    mask_ = size - 1;
    pos_ = 0;
    filled_ = 0;
}

// ---------------------------------------------------------------------------------
// ReverbUnit
// ---------------------------------------------------------------------------------

void ReverbUnit::prepare(double sampleRate)
{
    sr_ = static_cast<float>(sampleRate);
    for (auto& l : pre_) l.allocate(samples(kMaxPredelayMs + kMaxEchoMs, sr_));
    for (auto& l : echo_) l.allocate(samples(kMaxEchoMs, sr_));
    for (int i = 0; i < kLines; ++i) late_[i].allocate(samples(kLineMs[i] * kMaxSize, sr_));
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < kDiffusers; ++i) {
            diffuserLength_[c][i] = samples(kDiffuserMs[c][i], sr_);
            diffuser_[c][i].allocate(diffuserLength_[c][i]);
        }
    reset();
}

void ReverbUnit::reset() noexcept
{
    for (auto& l : pre_) l.reset();
    for (auto& l : echo_) l.reset();
    for (auto& l : late_) l.reset();
    for (auto& c : diffuser_) for (auto& l : c) l.reset();
    for (auto& s : state_) s = 0.0f;
    echoState_[0] = echoState_[1] = 0.0f;
    tapState_[0] = tapState_[1] = 0.0f;
    gate_ = 0.0f;
    gatePeak_ = 0.0f;
    gateAge_ = 1u << 30;  // closed until something is played
}

void ReverbUnit::set(const Params& p, bool snap) noexcept
{
    p_ = p;
    p_.size = clampf(p_.size, 0.1f, kMaxSize);
    p_.rt60 = clampf(p_.rt60, 0.05f, 30.0f);
    p_.echoFeedback = clampf(p_.echoFeedback, 0.0f, 0.93f);
    p_.tapCount = std::clamp(p_.tapCount, 0, 12);

    float sumSquares = 0.0f;
    float longest = 0.0f;
    for (int i = 0; i < kLines; ++i) {
        length_[i] = samples(kLineMs[i] * p_.size, sr_);
        gainTarget_[i] = std::pow(10.0f, -3.0f * static_cast<float>(length_[i]) / (p_.rt60 * sr_));
        sumSquares += gainTarget_[i] * gainTarget_[i];
    }
    // Longer decays store more energy. Scale the output so a long hall is not far louder than a
    // room, without making its tail inaudible.
    outputScale_ = p_.lateLevel * 0.9f * std::pow(std::max(0.002f, 1.0f - sumSquares / kLines), 0.3f);
    damp_ = dampCoefficient(p_.damp, sr_);
    predelayTarget_ = 1.0f + clampf(p_.predelayMs, 0.0f, kMaxPredelayMs) * 0.001f * sr_;
    p_.echoMsL = clampf(p_.echoMsL, 0.0f, kMaxEchoMs);
    p_.echoMsR = clampf(p_.echoMsR, 0.0f, kMaxEchoMs);
    longest = std::max(p_.echoMsL, p_.echoMsR);
    for (int t = 0; t < p_.tapCount; ++t) {
        p_.tapMs[t] = clampf(p_.tapMs[t], 0.0f, kMaxEchoMs);
        longest = std::max(longest, p_.tapMs[t]);
    }
    window_ = samples(longest + clampf(p_.predelayMs, 0.0f, kMaxPredelayMs) + kLineMs[7] * p_.size + 60.0f, sr_);
    if (snap) {
        for (int i = 0; i < kLines; ++i) gain_[i] = gainTarget_[i];
        predelay_ = predelayTarget_;
        scale_ = outputScale_;
        echoL_ = std::max(1.0f, p_.echoMsL * 0.001f * sr_);
        echoR_ = std::max(1.0f, p_.echoMsR * 0.001f * sr_);
    }
}

void ReverbUnit::process(const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
{
    const bool hasEcho = p_.echoMsL > 0.0f;
    const bool hasLate = p_.lateLevel > 0.0f;
    const float targetL = std::max(1.0f, p_.echoMsL * 0.001f * sr_);
    const float targetR = std::max(1.0f, p_.echoMsR * 0.001f * sr_);
    const float glide = 20.0f / sr_;
    const float allpass = clampf(p_.diffusion, 0.0f, 0.75f);
    const float hold = p_.gateHoldMs * 0.001f * sr_;
    const float open = 1.0f - std::exp(-1.0f / (0.002f * sr_));
    const float close = 1.0f - std::exp(-1.0f / (0.012f * sr_));

    const float step = 1.0f / (0.01f * sr_);
    const float forget = std::exp(-1.0f / (kGatePeakSeconds * sr_));

    for (int s = 0; s < n; ++s) {
        scale_ = towards(scale_, outputScale_, step);
        predelay_ += glide * (predelayTarget_ - predelay_);
        pre_[0].push(inL[s]);
        pre_[1].push(inR[s]);
        const float xL = pre_[0].readFraction(predelay_);
        const float xR = pre_[1].readFraction(predelay_);
        float wetL = 0.0f, wetR = 0.0f;

        const auto offset = static_cast<std::size_t>(predelay_);
        float tapL = 0.0f, tapR = 0.0f;
        for (int t = 0; t < p_.tapCount; ++t) {
            const std::size_t at = offset + static_cast<std::size_t>(p_.tapMs[t] * 0.001f * sr_);
            const float mono = 0.5f * (pre_[0].read(at) + pre_[1].read(at));
            tapL += mono * p_.tapL[t];
            tapR += mono * p_.tapR[t];
        }
        // Reflections lose top end off the walls too, not only the late tail.
        tapState_[0] = tiny(tapL + damp_ * (tapState_[0] - tapL));
        tapState_[1] = tiny(tapR + damp_ * (tapState_[1] - tapR));
        wetL += tapState_[0];
        wetR += tapState_[1];

        float feedL = xL, feedR = xR;
        if (hasEcho) {
            echoL_ += glide * (targetL - echoL_);
            echoR_ += glide * (targetR - echoR_);
            const float eL = echo_[0].readFraction(echoL_);
            const float eR = echo_[1].readFraction(echoR_);
            echoState_[0] = tiny(eL + damp_ * (echoState_[0] - eL));
            echoState_[1] = tiny(eR + damp_ * (echoState_[1] - eR));
            if (p_.pingPong) {
                // Mono in on the left, then the echoes cross from side to side.
                echo_[0].push(0.5f * (xL + xR) + p_.echoFeedback * echoState_[1]);
                echo_[1].push(p_.echoFeedback * echoState_[0]);
            } else {
                echo_[0].push(xL + p_.echoFeedback * echoState_[0]);
                echo_[1].push(xR + p_.echoFeedback * echoState_[1]);
            }
            wetL += p_.echoLevel * echoState_[0];
            wetR += p_.echoLevel * echoState_[1];
            feedL += p_.echoToLate * eL;
            feedR += p_.echoToLate * eR;
        }

        if (hasLate) {
            float in[2] = { feedL, feedR };
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < kDiffusers; ++i) {
                    const float delayed = diffuser_[c][i].read(diffuserLength_[c][i]);
                    const float v = in[c] + allpass * delayed;
                    diffuser_[c][i].push(v);
                    in[c] = delayed - allpass * v;
                }
            float y[kLines];
            float sum = 0.0f;
            for (int i = 0; i < kLines; ++i) {
                const float raw = late_[i].read(length_[i]);
                state_[i] = tiny(raw + damp_ * (state_[i] - raw));
                gain_[i] = towards(gain_[i], gainTarget_[i], step);
                y[i] = state_[i] * gain_[i];
                sum += y[i];
            }
            sum *= 2.0f / kLines;  // Householder: lossless, and dense after one pass
            for (int i = 0; i < kLines; ++i) late_[i].push(y[i] - sum + ((i & 2) ? -0.5f : 0.5f) * in[i & 1]);
            wetL += scale_ * (y[0] - y[2] + y[4] - y[6]);
            wetR += scale_ * (y[1] - y[3] + y[5] - y[7]);
        }

        if (hold > 0.0f) {
            // Open while the sound is there, then for the hold time after it drops away.
            const float in = std::max(std::fabs(inL[s]), std::fabs(inR[s]));
            gatePeak_ = std::max(in, tiny(gatePeak_ * forget));
            if (in > std::max(kGateFloor, kGateRatio * gatePeak_)) gateAge_ = 0;
            const bool isOpen = static_cast<float>(gateAge_) < hold;
            if (gateAge_ < (1u << 30)) ++gateAge_;
            gate_ = tiny(gate_ + (isOpen ? open : close) * ((isOpen ? 1.0f : 0.0f) - gate_));
            float l = gate_, r = gate_;
            if (p_.gatePan) {
                const float x = clampf(static_cast<float>(gateAge_) / hold, 0.0f, 1.0f);
                l *= 1.4f * (1.0f - x);
                r *= 1.4f * x;
            }
            wetL *= l;
            wetR *= r;
        }

        outL[s] = safe(wetL);
        outR[s] = safe(wetR);
    }
}

// ---------------------------------------------------------------------------------
// ModUnit
// ---------------------------------------------------------------------------------

void ModUnit::prepare(double sampleRate)
{
    sr_ = static_cast<float>(sampleRate);
    for (auto& l : echo_) l.allocate(samples(kMaxEchoMs, sr_));
    for (auto& l : mod_) l.allocate(samples(1000.0f, sr_));
    glide_ = 20.0f / sr_;
    reset();
}

void ModUnit::reset() noexcept
{
    for (auto& l : echo_) l.reset();
    for (auto& l : mod_) l.reset();
    phase_ = 0.0f;
    for (int c = 0; c < 2; ++c) last_[c] = echoState_[c] = toneState_[c] = 0.0f;
}

void ModUnit::set(const Params& p, bool snap) noexcept
{
    p_ = p;
    p_.voices = std::clamp(p_.voices, 0, 4);
    p_.echoMsL = clampf(p_.echoMsL, 0.0f, kMaxEchoMs);
    p_.echoMsR = clampf(p_.echoMsR, 0.0f, kMaxEchoMs);
    p_.baseMs = clampf(p_.baseMs, 0.0f, 700.0f);
    p_.depthMs = clampf(p_.depthMs, 0.0f, 50.0f);
    p_.echoFeedback = clampf(p_.echoFeedback, 0.0f, 0.95f);
    p_.feedback = clampf(p_.feedback, -0.92f, 0.92f);
    window_ = samples(std::max(p_.echoMsL, p_.echoMsR) + p_.baseMs + p_.depthMs + 60.0f, sr_);
    if (snap) {
        echoL_ = std::max(1.0f, p_.echoMsL * 0.001f * sr_);
        echoR_ = std::max(1.0f, p_.echoMsR * 0.001f * sr_);
        base_ = std::max(1.0f, p_.baseMs * 0.001f * sr_);
        depth_ = p_.depthMs * 0.001f * sr_;
        drive_ = p_.drive;
        feedback_ = p_.feedback;
    }
}

void ModUnit::process(const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
{
    const bool hasEcho = p_.echoMsL > 0.0f;
    const float targetL = std::max(1.0f, p_.echoMsL * 0.001f * sr_);
    const float targetR = std::max(1.0f, p_.echoMsR * 0.001f * sr_);
    const float targetBase = std::max(1.0f, p_.baseMs * 0.001f * sr_);
    const float targetDepth = p_.depthMs * 0.001f * sr_;
    const float increment = p_.rateHz / sr_;
    const float damp = dampCoefficient(p_.damp, sr_);
    const float tone = dampCoefficient(0.25f, sr_);
    // Feedback builds level up; take half of it back at the input.
    const float into = 1.0f - 0.5f * std::fabs(p_.feedback);
    const float perVoice = p_.voices > 0 ? 1.0f / std::sqrt(static_cast<float>(p_.voices)) : 0.0f;

    for (int s = 0; s < n; ++s) {
        float x[2] = { inL[s], inR[s] };
        if (p_.drive > 0.0f) {
            drive_ += glide_ * (p_.drive - drive_);
            // tanh keeps the output under 0.35 whatever the drive.
            for (int c = 0; c < 2; ++c) {
                const float y = 0.35f * std::tanh(drive_ * x[c]);
                toneState_[c] = tiny(y + tone * (toneState_[c] - y));
                x[c] = toneState_[c];
            }
        }

        if (hasEcho) {
            echoL_ += glide_ * (targetL - echoL_);
            echoR_ += glide_ * (targetR - echoR_);
            const float eL = echo_[0].readFraction(echoL_);
            const float eR = echo_[1].readFraction(echoR_);
            echoState_[0] = tiny(eL + damp * (echoState_[0] - eL));
            echoState_[1] = tiny(eR + damp * (echoState_[1] - eR));
            const float keep = 1.0f - 0.4f * p_.echoFeedback;
            if (p_.pingPong) {
                echo_[0].push(0.5f * keep * (x[0] + x[1]) + p_.echoFeedback * echoState_[1]);
                echo_[1].push(p_.echoFeedback * echoState_[0]);
            } else {
                echo_[0].push(keep * x[0] + p_.echoFeedback * echoState_[0]);
                echo_[1].push(keep * x[1] + p_.echoFeedback * echoState_[1]);
            }
            x[0] = eL;
            x[1] = eR;
            if (p_.tapRatio > 0.0f) {
                x[0] = 0.7f * (eL + echo_[0].readFraction(echoL_ * p_.tapRatio));
                x[1] = 0.7f * (eR + echo_[1].readFraction(echoR_ * p_.tapRatio));
            }
        }

        if (p_.voices > 0) {
            base_ += glide_ * (targetBase - base_);
            depth_ += glide_ * (targetDepth - depth_);
            phase_ += increment;
            if (phase_ >= 1.0f) phase_ -= 1.0f;
            feedback_ += glide_ * (p_.feedback - feedback_);
            for (int c = 0; c < 2; ++c) {
                mod_[c].push(into * x[c] + feedback_ * last_[c]);
                float sum = 0.0f, first = 0.0f;
                for (int v = 0; v < p_.voices; ++v) {
                    // Voices are spread round the cycle; right runs a quarter cycle apart.
                    float ph = phase_ + static_cast<float>(v) / static_cast<float>(p_.voices)
                             + 0.25f * static_cast<float>(c);
                    ph -= std::floor(ph);
                    const float lfo = std::sin(kTwoPi * ph);
                    const float at = base_ * (1.0f + 0.13f * static_cast<float>(v)) + depth_ * (1.0f + lfo);
                    const float y = mod_[c].readFraction(at);
                    if (v == 0) first = y;
                    sum += y;
                }
                last_[c] = tiny(first);
                x[c] = sum * perVoice;
            }
        }

        outL[s] = safe(x[0] * p_.level);
        outR[s] = safe(x[1] * p_.level);
    }
}

}  // namespace fx

// ---------------------------------------------------------------------------------
// Algorithm tables
// ---------------------------------------------------------------------------------
namespace {

using fx::ModParams;
using fx::ReverbParams;

enum class KindA : std::uint8_t { Reverb, Echo, Taps, Gate, Reverse, DelayVerb };

struct AlgorithmA {
    KindA kind;
    float size, rtShort, rtLong;   // rt60 in seconds at decay 0 and 90
    float predelayMs, dampBias, early;
    float echoL, echoR;            // ms
    bool  pan;                     // ping-pong echoes, panned taps, panned gate or wide output
};

constexpr AlgorithmA rev(float size, float lo, float hi, float pre, float damp, float early, bool pan = false)
{ return { KindA::Reverb, size, lo, hi, pre, damp, early, 0, 0, pan }; }
constexpr AlgorithmA echo(float l, float r, bool pan)
{ return { KindA::Echo, 1, 0.3f, 7.0f, 0, 0.0f, 0, l, r, pan }; }
constexpr AlgorithmA taps(float spanMs, float count, bool pan)
{ return { KindA::Taps, 1, count, count, 0, 0.0f, 0, spanMs, 0, pan }; }
constexpr AlgorithmA gate(float size, float holdMs, bool pan)
{ return { KindA::Gate, size, 6.0f, 6.0f, 5, 0.0f, 0.3f, holdMs, 0, pan }; }
constexpr AlgorithmA dverb(float size, float lo, float hi, float l, float r, bool pan)
{ return { KindA::DelayVerb, size, lo, hi, 10, 0.0f, 0.2f, l, r, pan }; }

// Order is the specification's list, 1..44.
constexpr AlgorithmA kA[kFxAlgorithmCountA] = {
    rev(0.35f, 0.2f, 1.2f, 2, 0.10f, 0.7f),   // Room 1
    rev(0.45f, 0.25f, 1.6f, 5, 0.05f, 0.6f),  // Room 2
    rev(0.55f, 0.3f, 2.0f, 8, 0.10f, 0.5f),   // Room 3
    rev(1.20f, 0.8f, 5.0f, 22, 0.05f, 0.3f),  // Hall 1
    rev(1.45f, 1.0f, 6.5f, 30, 0.10f, 0.25f), // Hall 2
    rev(0.80f, 0.6f, 5.0f, 0, -0.20f, 0.1f),  // Plate
    echo(300, 300, false),                    // Delay
    echo(280, 280, true),                     // Panning Delay
    taps(400, 6, false),                      // Multitap 1
    taps(400, 6, true),                       // Multitap Pan
    taps(360, 3, false),                      // 3 Tap
    taps(360, 3, true),                       // 3 Tap Pan
    rev(0.40f, 0.2f, 1.4f, 4, 0.30f, 0.5f),   // Soft Room
    rev(0.50f, 0.3f, 1.8f, 6, 0.20f, 0.5f),   // Warm Room
    rev(0.60f, 0.35f, 2.0f, 8, 0.0f, 0.6f),   // Perfect Room
    rev(0.45f, 0.3f, 2.2f, 3, -0.15f, 0.8f),  // Tiled Room
    rev(0.70f, 0.5f, 4.0f, 0, -0.30f, 0.15f), // Hard Plate
    rev(1.15f, 0.8f, 5.0f, 20, 0.22f, 0.25f), // Warm Hall
    rev(1.70f, 1.2f, 7.0f, 35, 0.05f, 0.2f),  // Spacious Hall
    rev(1.30f, 1.0f, 6.0f, 20, -0.25f, 0.3f), // Bright Hall
    rev(1.30f, 1.0f, 6.0f, 20, -0.25f, 0.3f, true),  // Brt Hall Pan
    rev(0.90f, 0.7f, 5.0f, 0, -0.35f, 0.1f),  // Bright Plate
    rev(1.10f, 0.7f, 3.5f, 15, -0.15f, 0.8f), // BBall Court
    rev(1.40f, 0.9f, 4.5f, 22, -0.05f, 0.6f), // Gymnasium
    rev(2.00f, 1.5f, 10.0f, 45, 0.12f, 0.3f), // Cavern
    rev(1.50f, 1.0f, 7.0f, 25, 0.0f, 0.4f),   // Concert 9
    rev(1.55f, 1.0f, 7.5f, 28, 0.0f, 0.4f, true),    // Concert 10 Pan
    { KindA::Reverse, 0.5f, 1.0f, 1.0f, 0, 0.0f, 0, 0, 0, false },  // Reverse Gate
    gate(0.90f, 160, false),                  // Gate 2
    gate(0.90f, 180, true),                   // Gate Pan
    rev(1.65f, 1.1f, 8.0f, 30, 0.05f, 0.35f), // Concert 11
    rev(1.25f, 0.9f, 5.5f, 22, 0.08f, 0.35f), // MediumConcert
    rev(1.85f, 1.3f, 9.0f, 38, 0.08f, 0.3f),  // Large Concert
    rev(1.85f, 1.3f, 9.0f, 38, 0.08f, 0.3f, true),   // Lg Concert Pan
    rev(2.30f, 2.0f, 11.0f, 90, 0.05f, 0.6f), // Canyon
    dverb(0.8f, 0.6f, 3.5f, 180, 180, false), // DelayVerb 1
    dverb(1.0f, 0.8f, 4.5f, 260, 260, false), // DelayVerb 2
    dverb(1.3f, 1.0f, 6.0f, 375, 375, false), // DelayVerb 3
    dverb(1.0f, 0.8f, 4.5f, 250, 250, true),  // DelayVerb4Pan
    dverb(1.3f, 1.0f, 6.0f, 360, 360, true),  // DelayVerb5Pan
    dverb(0.6f, 0.4f, 2.5f, 120, 125, false), // DelayVerb 6
    dverb(0.9f, 0.6f, 4.0f, 200, 300, false), // DelayVerb 7
    dverb(1.2f, 0.9f, 5.0f, 330, 440, false), // DelayVerb 8
    dverb(1.6f, 1.2f, 7.0f, 500, 500, false), // DelayVerb 9
};

// How much of a plain reverb's table "early" level is used. At full level the six taps, not the
// tail, were most of a room.
constexpr float kRoomEarly = 0.35f;
constexpr float kRoomLate = 1.3f;  // +2.3 dB on the tail, giving back part of what the taps lost

ReverbParams reverbParams(const EffectsSettings& s, const EffectsAdjust& adj) noexcept
{
    const AlgorithmA& a = kA[std::clamp(s.algorithmA, 1, kFxAlgorithmCountA) - 1];
    const float d = std::clamp(s.decay, 0, 90) / 90.0f;
    const float timeScale = std::clamp(adj.reverbTime, 0.2f, 20.0f) / 2.2f;
    ReverbParams p;
    p.size = a.size;
    p.rt60 = a.rtShort * std::pow(a.rtLong / a.rtShort, d) * timeScale;
    p.damp = std::clamp(0.7f * std::clamp(s.hfDamp, 0, 127) / 127.0f + a.dampBias
                            + (adj.reverbDamping - 40.0f) / 100.0f,
                        0.0f, 1.0f);
    p.predelayMs = std::max(0.0f, a.predelayMs + adj.reverbPredelay - 18.0f);

    auto addTap = [&p](float ms, float gain, float pan) {
        if (p.tapCount >= 12) return;
        p.tapMs[p.tapCount] = ms;
        p.tapL[p.tapCount] = gain * (1.0f - pan);
        p.tapR[p.tapCount] = gain * (1.0f + pan);
        ++p.tapCount;
    };
    auto addEarly = [&](float level) {
        static constexpr float kEarlyMs[6] = { 7.3f, 11.9f, 17.4f, 23.8f, 31.1f, 41.3f };
        for (int i = 0; i < 6; ++i)
            addTap(kEarlyMs[i] * a.size, level * (0.5f - 0.055f * static_cast<float>(i)),
                   (i & 1) ? 0.6f : -0.6f);
    };

    switch (a.kind) {
        case KindA::Reverb:
            p.lateLevel = kRoomLate;
            p.diffusion = 0.62f;
            addEarly(kRoomEarly * a.early);
            if (a.pan) {  // the Pan versions throw a second, later reflection to each side
                addTap(70.0f * a.size, 0.25f, -1.0f);
                addTap(140.0f * a.size, 0.2f, 1.0f);
            }
            break;
        case KindA::Echo:
        case KindA::DelayVerb: {
            const float rt = (0.3f + 5.5f * d * d + d) * timeScale;  // how long the echoes last
            p.echoMsL = a.echoL;
            p.echoMsR = a.echoR;
            p.pingPong = a.pan;
            p.echoFeedback = std::pow(10.0f, -3.0f * a.echoL * 0.001f / rt);
            p.echoLevel = 0.7f;
            if (a.kind == KindA::DelayVerb) {
                p.lateLevel = 0.7f;
                p.echoToLate = 0.6f;
                p.diffusion = 0.62f;
                addEarly(a.early);
            }
            break;
        }
        case KindA::Taps: {
            const int count = static_cast<int>(a.rtShort);
            const float span = a.echoL * (0.35f + 1.3f * d) * timeScale;  // decay stretches the taps
            for (int i = 0; i < count; ++i) {
                const float x = static_cast<float>(i + 1) / static_cast<float>(count);
                const float pan = a.pan ? ((i & 1) ? 0.9f : -0.9f) : 0.0f;
                addTap(span * x, 0.55f * (1.0f - 0.6f * x), pan);
            }
            break;
        }
        case KindA::Gate:
            p.lateLevel = 1.0f;
            p.diffusion = 0.7f;
            p.gateHoldMs = (a.echoL * 0.4f + 320.0f * d) * timeScale;
            p.gatePan = a.pan;
            addEarly(a.early);
            break;
        case KindA::Reverse: {
            const float span = (120.0f + 380.0f * d) * timeScale;
            for (int i = 0; i < 12; ++i) {
                const float x = static_cast<float>(i + 1) / 12.0f;
                addTap(span * (x + 0.013f * static_cast<float>(i % 3)), 0.4f * x * x, (i & 1) ? 0.5f : -0.5f);
            }
            break;
        }
    }
    return p;
}

float noteMs(int value, float bpm) noexcept  // value -1 .. -13: 1/32 up to 1/2
{
    static constexpr float kQuarters[13] = { 0.125f, 1.0f / 6, 0.1875f, 0.25f, 1.0f / 3, 0.375f, 0.5f,
                                             2.0f / 3, 0.75f, 1.0f, 4.0f / 3, 1.5f, 2.0f };
    return kQuarters[std::clamp(-value, 1, 13) - 1] * 60000.0f / std::clamp(bpm, 20.0f, 400.0f);
}

// Order is the specification's list, 1..32.
ModParams modParams(const EffectsSettings& s, float bpm) noexcept
{
    const int id = std::clamp(s.algorithmB, 1, kFxAlgorithmCountB);
    const float fb = std::clamp(s.feedback, 0, 127) / 127.0f;
    const float rate = 0.1f + 0.08f * static_cast<float>(std::clamp(s.lfoRate, 0, 127));  // Hz, ours
    const float delayMs = s.delay < 0 ? noteMs(s.delay, bpm) : 5.0f * static_cast<float>(std::min(s.delay, 127));
    const float echo = std::max(1.0f, delayMs);

    ModParams p;
    p.rateHz = rate;

    auto chorus = [&](int voices, float base, float depth, float feedback) {
        p.voices = voices;
        p.baseMs = base;
        p.depthMs = depth;
        p.feedback = feedback;
    };
    auto delay = [&](float l, float r, bool pong) {
        p.echoMsL = l;
        p.echoMsR = r;
        p.pingPong = pong;
        p.echoFeedback = 0.93f * fb;
        p.damp = 0.15f;
    };
    // Faster sweeps need less depth to keep the same pitch wobble (manual, "Chorus").
    const float wobble = std::min(1.0f, 1.2f / (0.4f + rate));

    switch (id) {
        case 1:  chorus(2, 7.0f + delayMs, 3.0f * wobble, 0.6f * fb); break;
        case 2:  chorus(2, 11.0f + delayMs, 4.0f * wobble, 0.6f * fb); break;
        case 3:  chorus(3, 9.0f + delayMs, 3.5f * wobble, 0.6f * fb); break;
        case 4:  chorus(2, 16.0f + delayMs, 6.0f * wobble, 0.6f * fb); break;
        case 5:  chorus(3, 20.0f + delayMs, 7.0f * wobble, 0.6f * fb); break;
        case 6:  chorus(1, 26.0f + delayMs, 0.8f * wobble, 0.4f * fb); break;   // Doubling
        case 7:  chorus(1, 55.0f + delayMs, 0.3f * wobble, 0.5f * fb); break;   // Slapback
        case 8:  chorus(1, 0.6f, 1.5f, 0.9f * fb); break;                       // Flange 1..7
        case 9:  chorus(1, 0.9f, 2.5f, 0.9f * fb); break;
        case 10: chorus(1, 1.5f, 3.5f, 0.9f * fb); break;
        case 11: chorus(1, 0.6f, 1.5f, -0.9f * fb); break;
        case 12: chorus(1, 1.2f, 3.0f, -0.9f * fb); break;
        case 13: chorus(2, 0.8f, 2.0f, 0.85f * fb); break;
        case 14: chorus(1, 2.5f, 5.0f, 0.9f * fb); break;
        case 15: chorus(4, 14.0f + delayMs, 6.0f * wobble, 0.5f * fb); break;   // Big Chorus
        case 16: chorus(3, 12.0f + delayMs, 5.0f * wobble, 0.5f * fb); p.rateHz = rate * 0.7f; break;
        case 17: chorus(4, 8.0f + delayMs, 2.5f * wobble, 0.4f * fb); p.rateHz = rate * 1.6f; break;
        case 18: delay(echo, echo, false); break;                               // Delay
        case 19: delay(echo, echo + 7.0f, false); break;                        // Delay Stereo
        case 20: delay(echo, echo + 19.0f, false); break;                       // Delay Stereo 2
        case 21: delay(echo, echo, true); break;                                // Panning Delay
        case 22: delay(echo, echo + 5.0f, false); chorus(2, 8.0f, 3.0f * wobble, 0.0f); break;
        case 23: delay(echo, echo, true); chorus(2, 8.0f, 3.0f * wobble, 0.0f); break;
        case 24: delay(echo, echo, true); chorus(3, 14.0f, 5.0f * wobble, 0.0f); break;
        case 25: delay(echo, echo + 5.0f, false); p.tapRatio = 1.0f / 3.0f; break;
        case 26: delay(echo, echo + 5.0f, false); p.tapRatio = 1.0f / 4.0f; break;
        case 27: chorus(1, 2.0f + delayMs, 2.0f * wobble, 0.0f); break;         // Vibrato
        case 28: p.drive = 5.0f + 10.0f * fb; break;                            // Distortion 1
        case 29: p.drive = 14.0f + 30.0f * fb; break;                           // Distortion 2
        case 30: p.drive = 8.0f; chorus(1, 0.9f, 2.5f, 0.9f * fb); break;
        case 31: p.drive = 8.0f; chorus(2, 10.0f + delayMs, 3.5f * wobble, 0.6f * fb); break;
        case 32: p.drive = 8.0f; chorus(1, 26.0f + delayMs, 0.8f * wobble, 0.4f * fb); break;
        default: break;
    }
    return p;
}

ModParams playerChorus(const EffectsAdjust& a) noexcept
{
    ModParams p;
    p.voices = 2;
    p.baseMs = 9.0f;
    p.depthMs = 6.0f * std::clamp(a.chorusDepth, 0.0f, 100.0f) / 100.0f;
    p.rateHz = std::clamp(a.chorusRate, 0.02f, 10.0f);
    p.feedback = std::clamp(a.chorusFeedback, -95.0f, 95.0f) / 100.0f;
    return p;
}

ModParams playerDelay(const EffectsAdjust& a) noexcept
{
    ModParams p;
    p.echoMsL = p.echoMsR = std::clamp(a.delayTime, 1.0f, 2000.0f);
    p.echoFeedback = std::clamp(a.delayFeedback, 0.0f, 95.0f) / 100.0f;
    p.damp = 0.7f * std::clamp(a.delayHfDamp, 0.0f, 100.0f) / 100.0f;
    return p;
}

float peak(const float* l, const float* r, int n) noexcept
{
    float m = 0.0f;
    for (int i = 0; i < n; ++i) m = std::max(m, std::max(std::fabs(l[i]), std::fabs(r[i])));
    return m;
}

constexpr float kSilent = 1.0e-5f;  // -100 dB: below this a tail is over

}  // namespace

// ---------------------------------------------------------------------------------
// Rack
// ---------------------------------------------------------------------------------

void EffectsRack::prepare(double sampleRate, int /*maxBlock: work is done in fixed chunks*/)
{
    sr_ = static_cast<float>(std::clamp(sampleRate, 8000.0, 384000.0));
    fadeStep_ = 1.0f / (kFadeSeconds * sr_);
    a_.unit.prepare(sr_);
    b_.unit.prepare(sr_);
    chorus_.unit.prepare(sr_);
    delay_.unit.prepare(sr_);
    prepared_ = true;
    reset();
}

void EffectsRack::silence() noexcept
{
    a_.silencing = a_.awake;
    b_.silencing = b_.awake;
    chorus_.silencing = chorus_.awake;
    delay_.silencing = delay_.awake;
}

void EffectsRack::reset() noexcept
{
    auto clear = [](auto& slot) {
        slot.unit.reset();
        slot.id = slot.pendingId = -1;
        slot.awake = slot.silencing = false;
        slot.fade = 0.0f;
        slot.quiet = 0;
    };
    clear(a_);
    clear(b_);
    clear(chorus_);
    clear(delay_);
    update();
    aGain_ = aGainTarget_;
    extra_ = extraTarget_;
    bToA_ = bToATarget_;
    chorusIn_ = chorusInTarget_;
    delayIn_ = delayInTarget_;
}

void EffectsRack::setSettings(const EffectsSettings& s) noexcept
{
    if (s == settings_) return;
    settings_ = s;
    update();
}

void EffectsRack::setAdjust(const EffectsAdjust& a) noexcept
{
    if (a == adjust_) return;
    adjust_ = a;
    update();
}

void EffectsRack::setTempo(double bpm) noexcept
{
    const auto v = static_cast<float>(bpm);
    if (!std::isfinite(v) || v == bpm_) return;
    bpm_ = v;
    update();
}

void EffectsRack::update() noexcept
{
    const float mix = std::clamp(adjust_.reverbMix, 0.0f, 100.0f);
    aGainTarget_ = fx::kReturnA * std::min(1.0f, mix / 18.0f);
    extraTarget_ = std::max(0.0f, mix - 18.0f) / 82.0f;
    bToATarget_ = std::clamp(settings_.bToA, 0, 127) / 127.0f;
    chorusInTarget_ = std::clamp(adjust_.chorusMix, 0.0f, 100.0f) / 100.0f;
    delayInTarget_ = std::clamp(adjust_.delayMix, 0.0f, 100.0f) / 100.0f;
    if (!prepared_) return;
    const fx::ReverbParams reverb = reverbParams(settings_, adjust_);
    // Tap times cannot be slid without a click, so a change in them fades like a new algorithm.
    const int span = reverb.tapCount > 0 ? static_cast<int>(reverb.tapMs[reverb.tapCount - 1]) : 0;
    change(a_, std::clamp(settings_.algorithmA, 1, kFxAlgorithmCountA) + 64 * span, reverb);
    change(b_, std::clamp(settings_.algorithmB, 1, kFxAlgorithmCountB), modParams(settings_, bpm_));
    change(chorus_, 0, playerChorus(adjust_));
    change(delay_, 0, playerDelay(adjust_));
}

template <class Unit>
void EffectsRack::change(Slot<Unit>& slot, int id, const typename Unit::Params& p) noexcept
{
    slot.pending = p;
    slot.pendingId = id;
    if (!slot.awake) {  // silent: nothing to fade
        slot.id = id;
        slot.unit.reset();
        slot.unit.set(p, true);
        slot.fade = 1.0f;
    } else if (id == slot.id) {
        slot.unit.set(p, false);
    }
}

template <class Unit>
bool EffectsRack::run(Slot<Unit>& slot, const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
{
    const bool fed = peak(inL, inR, n) > 1.0e-6f;
    if (!slot.awake) {
        if (!fed) return false;
        slot.awake = true;
        slot.quiet = 0;
    }
    // While changing, the input is faded with the output: a line filled from a hard edge would
    // play that edge back one delay later.
    const bool changing = slot.pendingId != slot.id || slot.silencing;
    const bool fading = changing || slot.fade < 1.0f;
    float gain[kChunk], rampL[kChunk], rampR[kChunk];
    if (fading) {
        for (int i = 0; i < n; ++i) {
            slot.fade = changing ? std::max(0.0f, slot.fade - fadeStep_) : std::min(1.0f, slot.fade + fadeStep_);
            gain[i] = slot.fade;
            rampL[i] = inL[i] * slot.fade;
            rampR[i] = inR[i] * slot.fade;
        }
        inL = rampL;
        inR = rampR;
    }
    slot.unit.process(inL, inR, outL, outR, n);
    const float heard = peak(outL, outR, n);
    if (fading) {
        for (int i = 0; i < n; ++i) {
            outL[i] *= gain[i];
            outR[i] *= gain[i];
        }
        if (changing && slot.fade <= 0.0f) {
            slot.id = slot.pendingId;
            slot.silencing = false;
            slot.unit.reset();
            slot.unit.set(slot.pending, true);
        }
    }

    // Asleep once input and output have been quiet for longer than anything still in the lines.
    slot.quiet = (fed || heard > kSilent) ? 0 : slot.quiet + static_cast<std::size_t>(n);
    if (slot.quiet > slot.unit.tailWindow()) {
        slot.awake = slot.silencing = false;
        slot.id = slot.pendingId;
        slot.unit.reset();
        slot.unit.set(slot.pending, true);
        slot.fade = 1.0f;
    }
    return true;
}

bool EffectsRack::idle() const noexcept { return !a_.awake && !b_.awake && !chorus_.awake && !delay_.awake; }

float EffectsRack::decaySeconds(int algorithmA, int decay) noexcept
{
    EffectsSettings s;
    s.algorithmA = algorithmA;
    s.decay = decay;
    const ReverbParams p = reverbParams(s, EffectsAdjust{});
    if (p.gateHoldMs > 0.0f) return p.gateHoldMs * 0.001f;
    if (p.echoLevel > 0.0f) {
        const float echoes = -3.0f * p.echoMsL * 0.001f / std::log10(p.echoFeedback);
        return p.lateLevel > 0.0f ? std::max(echoes, p.rt60) : echoes;
    }
    return p.lateLevel > 0.0f ? p.rt60 : p.tapMs[p.tapCount - 1] * 0.001f;
}

float EffectsRack::playerSend(float presetSend, float value, float neutral) noexcept
{
    const float p = std::clamp(presetSend, 0.0f, 1.0f);
    const float v = std::clamp(value, 0.0f, 100.0f);
    const float n = std::clamp(neutral, 0.0f, 99.0f);
    if (v < n) return p * v / n;
    return p + (1.0f - p) * (v - n) / (100.0f - n);
}

void EffectsRack::process(const float* dryL, const float* dryR, const float* sendAL, const float* sendAR,
                          const float* sendBL, const float* sendBR, float* outL, float* outR, int n) noexcept
{
    if (!prepared_ || outL == nullptr || outR == nullptr) return;

    float dry[2][kChunk], inA[2][kChunk], inB[2][kChunk], in[2][kChunk];
    float wetA[2][kChunk], wetB[2][kChunk], wet[2][kChunk];
    auto load = [](float* to, const float* from, int at, int count) {
        for (int i = 0; i < count; ++i) {
            const float v = from != nullptr ? from[at + i] : 0.0f;
            to[i] = std::isfinite(v) ? std::clamp(v, -8.0f, 8.0f) : 0.0f;
        }
    };
    // Adds src * gain to dst while the gain moves from `from` towards `to`; answers where it got to.
    auto add = [this](float* dst, const float* src, float from, float to, int count) {
        for (int i = 0; i < count; ++i) {
            from = fx::towards(from, to, fadeStep_);
            dst[i] += src[i] * from;
        }
        return from;
    };
    auto advance = [this](float from, float to, int count) {
        return fx::towards(from, to, fadeStep_ * static_cast<float>(count));
    };

    for (int at = 0; at < n; at += kChunk) {
        const int c = std::min(kChunk, n - at);
        float* out[2] = { outL + at, outR + at };
        const float* drySource[2] = { dryL, dryR };
        const float* aSource[2] = { sendAL, sendAR };
        const float* bSource[2] = { sendBL, sendBR };
        for (int ch = 0; ch < 2; ++ch) {
            load(dry[ch], drySource[ch], at, c);  // read before anything is added to out
            load(inA[ch], aSource[ch], at, c);
            load(inB[ch], bSource[ch], at, c);
        }

        const bool bRan = run(b_, inB[0], inB[1], wetB[0], wetB[1], c);
        for (int ch = 0; ch < 2; ++ch) {
            if (extra_ > 0.0f || extraTarget_ > 0.0f) add(inA[ch], dry[ch], extra_, extraTarget_, c);
            if (bRan && (bToA_ > 0.0f || bToATarget_ > 0.0f)) add(inA[ch], wetB[ch], bToA_, bToATarget_, c);
        }
        const bool aRan = run(a_, inA[0], inA[1], wetA[0], wetA[1], c);
        for (int ch = 0; ch < 2; ++ch) {
            if (bRan) add(out[ch], wetB[ch], 1.0f, 1.0f, c);
            if (aRan && (aGain_ > 0.0f || aGainTarget_ > 0.0f)) add(out[ch], wetA[ch], aGain_, aGainTarget_, c);
        }

        auto player = [&](Slot<fx::ModUnit>& slot, float& gain, float target) {
            for (int ch = 0; ch < 2; ++ch) {
                std::fill(in[ch], in[ch] + c, 0.0f);
                if (gain > 0.0f || target > 0.0f) add(in[ch], dry[ch], gain, target, c);
            }
            gain = advance(gain, target, c);
            if (run(slot, in[0], in[1], wet[0], wet[1], c))
                for (int ch = 0; ch < 2; ++ch) add(out[ch], wet[ch], 1.0f, 1.0f, c);
        };
        player(chorus_, chorusIn_, chorusInTarget_);
        player(delay_, delayIn_, delayInTarget_);

        aGain_ = advance(aGain_, aGainTarget_, c);
        extra_ = advance(extra_, extraTarget_, c);
        bToA_ = advance(bToA_, bToATarget_, c);
    }
}

}  // namespace proteus
