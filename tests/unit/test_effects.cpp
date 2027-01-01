// The effects rack. Nothing here compares with the instrument: there is no recording of it.
// These pin the promises the audio thread needs: bounded, click-free, silent when it should be.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

#include "proteus/Effects.h"
#include "proteus/ParameterIds.h"

using namespace proteus;

namespace {

struct Noise {
    std::uint32_t state{0x9E3779B9u};
    float next() noexcept
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state) * (2.0f / 4294967295.0f) - 1.0f;
    }
};

struct Stereo {
    std::vector<float> l, r;
    explicit Stereo(std::size_t n) : l(n, 0.0f), r(n, 0.0f) {}
};

/// Runs a mono signal into the chosen sends and returns what the rack added to silence.
Stereo render(EffectsRack& rack, const std::vector<float>& in, bool toA, bool toB, int block = 256)
{
    Stereo out(in.size());
    for (std::size_t at = 0; at < in.size(); at += static_cast<std::size_t>(block)) {
        const int n = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(block), in.size() - at));
        const float* x = in.data() + at;
        rack.process(nullptr, nullptr, toA ? x : nullptr, toA ? x : nullptr, toB ? x : nullptr,
                     toB ? x : nullptr, out.l.data() + at, out.r.data() + at, n);
    }
    return out;
}

/// Reverberation time from the backward-integrated impulse response, fitted from -5 to -35 dB.
double measuredRt60(const Stereo& h, double sampleRate)
{
    std::vector<double> energy(h.l.size());
    double sum = 0.0;
    for (std::size_t i = h.l.size(); i-- > 0;) {
        sum += static_cast<double>(h.l[i]) * h.l[i] + static_cast<double>(h.r[i]) * h.r[i];
        energy[i] = sum;
    }
    std::size_t from = 0, to = 0;
    for (std::size_t i = 0; i < energy.size(); ++i) {
        const double db = 10.0 * std::log10(energy[i] / sum + 1.0e-30);
        if (from == 0 && db < -5.0) from = i;
        if (db < -35.0) { to = i; break; }
    }
    return 2.0 * static_cast<double>(to - from) / sampleRate;
}

/// Seconds to the last sample within 60 dB of the loudest.
double lastAudible(const Stereo& h, double sampleRate)
{
    float top = 0.0f;
    for (std::size_t i = 0; i < h.l.size(); ++i) top = std::max({ top, std::fabs(h.l[i]), std::fabs(h.r[i]) });
    for (std::size_t i = h.l.size(); i-- > 0;)
        if (std::max(std::fabs(h.l[i]), std::fabs(h.r[i])) > top * 0.001f) return static_cast<double>(i) / sampleRate;
    return 0.0;
}

bool isPlainReverb(int a) { return (a >= 1 && a <= 6) || (a >= 13 && a <= 27) || (a >= 31 && a <= 35); }
bool isEcho(int a) { return a == 7 || a == 8 || a >= 36; }
bool isGate(int a) { return a == 29 || a == 30; }

}  // namespace

TEST_CASE("effects: each A algorithm's impulse response lasts about as long as asked", "[effects]")
{
    constexpr double sr = 48000.0;
    EffectsRack rack;
    rack.prepare(sr, 256);
    for (int algorithm = 1; algorithm <= kFxAlgorithmCountA; ++algorithm) {
        for (int decay : { 20, 60 }) {
            EffectsSettings s;
            s.algorithmA = algorithm;
            s.decay = decay;
            s.hfDamp = 0;
            rack.setSettings(s);
            rack.reset();
            const double asked = EffectsRack::decaySeconds(algorithm, decay);
            std::vector<float> impulse(static_cast<std::size_t>(sr * (asked * 2.0 + 1.5)), 0.0f);
            if (isGate(algorithm))  // a gate needs a sound to follow: a 20 ms burst
                std::fill(impulse.begin(), impulse.begin() + 960, 0.5f);
            else
                impulse[0] = 1.0f;
            const Stereo h = render(rack, impulse, true, false);
            INFO("algorithm " << algorithm << " decay " << decay << " asked " << asked);
            if (isPlainReverb(algorithm)) {
                const double got = measuredRt60(h, sr);
                INFO("measured RT60 " << got);
                CHECK(got > asked * 0.6);
                CHECK(got < asked * 1.5);
            } else if (isEcho(algorithm)) {
                // The last echo inside -60 dB falls within a step of the asked time.
                const double got = lastAudible(h, sr);
                INFO("last audible " << got);
                CHECK(got > asked * 0.5);
                CHECK(got < asked * 1.6 + 0.7);
            } else if (isGate(algorithm)) {
                const double got = lastAudible(h, sr);
                INFO("last audible " << got);
                CHECK(got > asked * 0.7);
                CHECK(got < asked + 0.2);
            } else {  // taps and reverse
                const double got = lastAudible(h, sr);
                INFO("last audible " << got);
                CHECK(got > asked * 0.7);
                CHECK(got < asked * 1.2 + 0.02);
            }
        }
    }
}

TEST_CASE("effects: every algorithm pair is finite and bounded at every rate", "[effects]")
{
    float loudest = 0.0f;
    bool finite = true;
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        EffectsRack rack;
        rack.prepare(sr, 512);
        EffectsAdjust wild;
        wild.reverbMix = 100.0f;
        wild.reverbTime = 20.0f;
        wild.reverbDamping = 0.0f;
        wild.delayMix = 100.0f;
        wild.delayFeedback = 95.0f;
        wild.delayHfDamp = 0.0f;
        wild.chorusMix = 100.0f;
        wild.chorusDepth = 100.0f;
        wild.chorusRate = 10.0f;
        wild.chorusFeedback = -95.0f;

        Noise noise;
        std::vector<float> in(512), l(512), r(512);
        auto run = [&](int blocks) {
            for (int b = 0; b < blocks; ++b) {
                for (auto& v : in) v = noise.next() >= 0.0f ? 1.0f : -1.0f;  // full-scale
                l = in;
                r = in;
                rack.process(l.data(), r.data(), in.data(), in.data(), in.data(), in.data(), l.data(), r.data(), 512);
                for (int i = 0; i < 512; ++i) {
                    const float wetL = l[static_cast<std::size_t>(i)] - in[static_cast<std::size_t>(i)];
                    const float wetR = r[static_cast<std::size_t>(i)] - in[static_cast<std::size_t>(i)];
                    finite = finite && std::isfinite(wetL) && std::isfinite(wetR);
                    loudest = std::max({ loudest, std::fabs(wetL), std::fabs(wetR) });
                }
            }
        };

        rack.setAdjust(wild);
        for (int a = 0; a <= kFxAlgorithmCountA; ++a) {
            for (int b = 0; b <= kFxAlgorithmCountB; ++b) {
                const int delay = (a + b) % 2 == 0 ? 127 : -13;
                rack.setSettings({ a, 90, 0, 127, b, 127, 127, delay });
                run(4);
            }
        }
        // Feedback builds slowly, so give each algorithm a few seconds of its own.
        for (int i = 1; i <= kFxAlgorithmCountA; ++i) {
            rack.setSettings({ i, 90, 0, 127, 1 + (i - 1) % kFxAlgorithmCountB, 127, 127, 1 });
            run(static_cast<int>(sr * 3.0 / 512.0));
        }
    }
    std::printf("[effects] loudest wet sample with everything at worst case: %.2f\n", static_cast<double>(loudest));
    CHECK(finite);
    CHECK(loudest < 24.0f);
}

TEST_CASE("effects: a distortion algorithm does not blow the level up", "[effects]")
{
    EffectsRack rack;
    rack.prepare(48000.0, 256);
    Noise noise;
    std::vector<float> in(48000);
    for (auto& v : in) v = noise.next();
    for (int b = 28; b <= 32; ++b) {
        rack.setSettings({ 1, 0, 0, 0, b, 127, 3, 0 });
        rack.reset();
        const Stereo out = render(rack, in, false, true);
        float top = 0.0f;
        for (float v : out.l) top = std::max(top, std::fabs(v));
        INFO("algorithm B " << b);
        CHECK(top < 1.0f);
        CHECK(top > 0.01f);
    }
}

TEST_CASE("effects: changing algorithm under a held note does not click", "[effects]")
{
    constexpr double sr = 48000.0;
    constexpr int block = 128;
    EffectsRack rack;
    rack.prepare(sr, block);
    std::vector<float> in(block), l(block), r(block);
    double phase = 0.0;
    float previous = 0.0f, steady = 0.0f, switching = 0.0f;

    auto run = [&](int blocks, float& worst) {
        for (int b = 0; b < blocks; ++b) {
            for (auto& v : in) {
                v = 0.25f * static_cast<float>(std::sin(phase));
                phase += 2.0 * 3.14159265358979 * 220.0 / sr;
            }
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            rack.process(nullptr, nullptr, in.data(), in.data(), in.data(), in.data(), l.data(), r.data(), block);
            for (float v : l) {
                worst = std::max(worst, std::fabs(v - previous));
                previous = v;
            }
        }
    };

    // Step once through every algorithm, off the distortions, whose own waveform is steep. Each
    // is given time for its first echoes, so a click played back late is counted too.
    for (int i = 0; i < 88; ++i) {
        const int a = 1 + i % kFxAlgorithmCountA;
        const int b = 1 + i % 27;
        rack.setSettings({ a, 50, 64, 40, b, 40, 10, 0 });
        run(8, switching);   // the fade and the fade in
        run(240, steady);    // 640 ms: past the longest echo a preset can ask of B
    }
    std::printf("[effects] largest sample-to-sample step: settled %.4f, switching %.4f\n",
                static_cast<double>(steady), static_cast<double>(switching));
    // A 220 Hz sine at 0.25 itself moves 0.0072 per sample.
    CHECK(switching < 0.04f * 1.585f);   // scaled with processor A's +4 dB return
}

TEST_CASE("effects: tails end in exact silence and the rack goes idle", "[effects]")
{
    constexpr double sr = 48000.0;
    EffectsRack rack;
    rack.prepare(sr, 512);
    for (int a : { 6, 7, 25, 35, 44 }) {
        rack.setSettings({ a, 90, 0, 127, 21, 100, 3, 127 });
        rack.reset();
        std::vector<float> burst(4800, 0.5f);
        render(rack, burst, true, true);
        CHECK_FALSE(rack.idle());
        std::vector<float> silence(512, 0.0f);
        int blocks = 0;
        while (!rack.idle() && blocks < static_cast<int>(sr * 90.0 / 512.0)) {
            render(rack, silence, true, true, 512);
            ++blocks;
        }
        INFO("algorithm " << a << " idle after " << blocks * 512.0 / sr << " s");
        REQUIRE(rack.idle());
        const Stereo after = render(rack, silence, true, true, 512);
        for (float v : after.l) REQUIRE(v == 0.0f);
        for (float v : after.r) REQUIRE(v == 0.0f);
    }
}

TEST_CASE("effects: with nothing sent, the dry signal is untouched to the bit", "[effects]")
{
    EffectsRack rack;
    rack.prepare(48000.0, 512);
    Noise noise;
    std::vector<float> dry(4096), send(4096);
    for (auto& v : dry) v = noise.next();
    for (auto& v : send) v = noise.next();
    dry[7] = -0.0f;

    auto untouched = [&](const float* sendA) {
        std::vector<float> l = dry, r = dry;
        rack.process(l.data(), r.data(), sendA, sendA, nullptr, nullptr, l.data(), r.data(), 4096);
        return std::memcmp(l.data(), dry.data(), 4096 * sizeof(float)) == 0
            && std::memcmp(r.data(), dry.data(), 4096 * sizeof(float)) == 0;
    };
    CHECK(untouched(nullptr));
    CHECK(rack.idle());

    EffectsAdjust off;
    off.reverbMix = 0.0f;
    rack.setAdjust(off);
    rack.reset();
    CHECK(untouched(send.data()));
}

TEST_CASE("effects: the player's controls are neutral at the parameters' defaults", "[effects]")
{
    const EffectsAdjust a;
    auto def = [](const char* group, const char* name) {
        for (const auto& s : params::kFxSpecs)
            if (std::string_view(s.section) == group && std::string_view(s.control) == name) return s.defaultValue;
        return -1.0e9f;
    };
    CHECK(a.reverbMix == def("reverb", "mix"));
    CHECK(a.reverbTime == def("reverb", "time"));
    CHECK(a.reverbDamping == def("reverb", "damping"));
    CHECK(a.reverbPredelay == def("reverb", "predelay"));
    CHECK(a.delayMix == def("delay", "mix"));
    CHECK(a.delayTime == def("delay", "time"));
    CHECK(a.delayFeedback == def("delay", "feedback"));
    CHECK(a.delayHfDamp == def("delay", "hf_damp"));
    CHECK(a.chorusMix == def("chorus", "mix"));
    CHECK(a.chorusRate == def("chorus", "rate"));
    CHECK(a.chorusDepth == def("chorus", "depth"));
    CHECK(a.chorusFeedback == def("chorus", "feedback"));

    CHECK(EffectsRack::playerSend(0.3f, 25.0f, 25.0f) == 0.3f);
    CHECK(EffectsRack::playerSend(0.3f, 0.0f, 25.0f) == 0.0f);
    CHECK(EffectsRack::playerSend(0.3f, 100.0f, 25.0f) == 1.0f);
    CHECK(EffectsRack::playerSend(0.3f, 0.0f, 0.0f) == 0.3f);
}

TEST_CASE("effects: CPU cost of both processors at 48 kHz", "[effects][cpu]")
{
    constexpr double sr = 48000.0;
    constexpr int block = 256, blocks = static_cast<int>(sr * 5.0) / block;
    EffectsRack rack;
    rack.prepare(sr, block);
    Noise noise;
    std::vector<float> in(block), l(block), r(block);
    for (auto& v : in) v = 0.3f * noise.next();

    auto cost = [&](const EffectsSettings& s, bool fed) {
        rack.setSettings(s);
        rack.reset();
        const float* x = fed ? in.data() : nullptr;
        const auto start = std::chrono::steady_clock::now();
        for (int b = 0; b < blocks; ++b)
            rack.process(nullptr, nullptr, x, x, x, x, l.data(), r.data(), block);
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
        return 100.0 * took.count() / (blocks * block / sr);
    };
    const double typical = cost({ 14, 48, 64, 0, 1, 0, 3, 0 }, true);
    const double heavy = cost({ 44, 90, 0, 127, 32, 127, 127, 127 }, true);
    const double idle = cost({}, false);
    std::printf("[effects] %% of one core at 48 kHz: Warm Room + Chorus %.3f, heaviest %.3f, idle %.4f\n",
                typical, heavy, idle);
    CHECK(heavy < 50.0);  // loose: debug and sanitiser builds run this too
}

TEST_CASE("effects: a gated reverb opens at a low send, and still closes", "[effects]")
{
    constexpr double sr = 48000.0;
    for (int algorithm : { 29, 30 }) {
        for (float send : { 0.04f, 0.004f }) {
            EffectsRack rack;
            rack.prepare(sr, 256);
            rack.setSettings({ algorithm, 54, 64, 0, 1, 0, 3, 0 });
            std::vector<float> in(static_cast<std::size_t>(sr * 3.0), 0.0f);
            for (std::size_t i = 0; i < 14400; ++i)  // 0.3 s of a note peaking at 0.2
                in[i] = send * 0.2f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(i) / sr));
            const Stereo out = render(rack, in, true, false);
            float top = 0.0f;
            for (float v : out.l) top = std::max(top, std::fabs(v));
            INFO("algorithm " << algorithm << " send " << send);
            CHECK(top > send * 0.2f * 0.1f);
            // Shut within the hold time of the note ending, not left ringing like a hall.
            const double shut = 0.3 + EffectsRack::decaySeconds(algorithm, 54) + 0.2;
            for (std::size_t i = static_cast<std::size_t>(sr * shut); i < out.l.size(); ++i)
                REQUIRE(std::fabs(out.l[i]) < top * 0.001f);
        }
    }
}

TEST_CASE("effects: HF damping clearly darkens every A algorithm", "[effects]")
{
    constexpr double sr = 48000.0;
    Noise noise;
    std::vector<float> in(static_cast<std::size_t>(sr * 2.0), 0.0f);
    for (std::size_t i = 0; i < 960; ++i) in[i] = 0.5f * noise.next();  // 20 ms, so gates open too

    // Energy above about 4 kHz over energy below it, in dB.
    auto brightness = [&](int algorithm, int hfDamp) {
        EffectsRack rack;
        rack.prepare(sr, 256);
        rack.setSettings({ algorithm, 54, hfDamp, 0, 1, 0, 3, 0 });
        const Stereo h = render(rack, in, true, false);
        const double a = std::exp(-2.0 * 3.14159265358979 * 4000.0 / sr);
        double state = 0.0, low = 0.0, high = 0.0;
        for (float v : h.l) {
            state = v + a * (state - v);
            low += state * state;
            high += (v - state) * (v - state);
        }
        return 10.0 * std::log10(high / low);
    };

    for (int algorithm = 1; algorithm <= kFxAlgorithmCountA; ++algorithm) {
        const double open = brightness(algorithm, 0), damped = brightness(algorithm, 127);
        INFO("algorithm " << algorithm << " brightness " << open << " -> " << damped << " dB");
        CHECK(open - damped > 4.0);
    }
}

TEST_CASE("effects: early reflections do not swamp the reverb tail", "[effects]")
{
    constexpr double sr = 48000.0;
    // The share of a default-setting impulse response's energy in its first 60 ms.
    auto early = [&](int algorithm) {
        EffectsRack rack;
        rack.prepare(sr, 256);
        rack.setSettings({ algorithm, 54, 64, 0, 1, 0, 3, 0 });
        std::vector<float> impulse(static_cast<std::size_t>(sr * 8.0), 0.0f);
        impulse[0] = 1.0f;
        const Stereo h = render(rack, impulse, true, false);
        double first = 0.0, all = 0.0;
        for (std::size_t i = 0; i < h.l.size(); ++i) {
            const double e = static_cast<double>(h.l[i]) * h.l[i] + static_cast<double>(h.r[i]) * h.r[i];
            all += e;
            if (i < static_cast<std::size_t>(sr * 0.06)) first += e;
        }
        return first / all;
    };

    // A room's tail is under a second, so much of it is early whatever the taps do.
    for (int room : { 1, 2, 3, 13, 14, 15 }) {
        INFO("room " << room << " early share " << early(room));
        CHECK(early(room) < 0.75);
        CHECK(early(room) > 0.2);
    }
    for (int hall : { 4, 5, 18, 19, 20, 33 }) {
        INFO("hall " << hall << " early share " << early(hall));
        CHECK(early(hall) < 0.15);
    }
}

TEST_CASE("effects: levels move at one rate however the host cuts its blocks", "[effects]")
{
    // A MIDI event can leave a one-sample block. A level change landing on it used to be a step.
    const auto biggestStep = [](int firstBlock) {
        EffectsRack rack;
        rack.prepare(48000.0, 512);
        std::vector<float> in(48000, 0.5f), l(48000, 0.0f), r(48000, 0.0f);
        const auto run = [&](int at, int n) {
            rack.process(nullptr, nullptr, &in[at], &in[at], nullptr, nullptr, &l[at], &r[at], n);
        };
        run(0, 24000);
        EffectsAdjust a;
        a.reverbMix = 0.0f;
        rack.setAdjust(a);
        run(24000, firstBlock);
        run(24000 + firstBlock, 24000 - firstBlock);
        float worst = 0.0f;
        for (int i = 23990; i < 26000; ++i) worst = std::max(worst, std::fabs(l[i] - l[i - 1]));
        return worst;
    };
    const float whole = biggestStep(512), tiny = biggestStep(1);
    INFO("largest step: 512-sample block " << whole << ", 1-sample block " << tiny);
    CHECK(tiny == Catch::Approx(whole).margin(1.0e-6));
    CHECK(tiny < 0.02f);
}

TEST_CASE("effects: a gate closes at the same time whatever the send, even on a slow release", "[effects]")
{
    const auto closesAfter = [](float send, float releaseSeconds) {
        EffectsSettings s;
        s.algorithmA = 28;                      // Gate 2
        EffectsRack rack;
        rack.prepare(48000.0, 512);
        rack.setSettings(s);
        const int n = 48000 * 4;
        std::vector<float> in(n), l(n, 0.0f), r(n, 0.0f);
        for (int i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / 48000.0f;
            in[i] = send * (t < 0.5f ? 1.0f : std::exp(-(t - 0.5f) / releaseSeconds)) * std::sin(1300.0f * t);
        }
        rack.process(nullptr, nullptr, in.data(), in.data(), nullptr, nullptr, l.data(), r.data(), n);
        int last = 0;
        for (int i = 0; i < n; ++i) if (std::fabs(l[i]) > 1.0e-4f * send) last = i;
        return static_cast<float>(last) / 48000.0f - 0.5f;
    };
    const float cut = closesAfter(1.0f, 0.001f);
    const float loud = closesAfter(1.0f, 0.15f), quiet = closesAfter(0.02f, 0.15f);
    INFO("closes " << loud << " s after the key at full send, " << quiet << " s at 2%, " << cut << " s when cut dead");
    CHECK(loud > cut);
    CHECK(loud < cut + 0.8f);       // the release itself takes about 0.6 s to fall to a twentieth
    CHECK(quiet == Catch::Approx(loud).margin(0.05));
}
