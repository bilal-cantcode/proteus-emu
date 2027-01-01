// test_stored_settings.cpp — layer settings that were read, or never found, and did nothing:
// Transpose, Non-transpose, Start Offset, Start Delay, tempo-timed LFOs, the wheel's range downwards.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "proteus/Bank.h"
#include "proteus/LayerProgram.h"
#include "proteus/PresetParams.h"
#include "proteus/Voice.h"

using namespace proteus;
using Catch::Approx;

namespace {

/// 480 Hz at its root, for one second, then 960 Hz for one second. Not looped.
struct TwoTone {
    std::vector<std::int16_t> pcm;
    SampleRef ref{};
    TwoTone() : pcm(96000) {
        for (std::size_t n = 0; n < pcm.size(); ++n) {
            const double period = n < 48000 ? 100.0 : 50.0;
            pcm[n] = static_cast<std::int16_t>(
                std::lround(std::sin(6.283185307179586 * static_cast<double>(n) / period) * 20000.0));
        }
        ref.data[0] = ref.data[1] = pcm.data();
        ref.frames = static_cast<std::uint32_t>(pcm.size());
        ref.sampleRate = 48000;
        ref.channels = 1;
        ref.id = 1;
    }
};

LayerParams sustaining() {
    LayerParams p{};
    for (int s = 0; s < 4; ++s) p.envelope[0].stage[s].levelPct = 100.0f;
    return p;
}

std::vector<float> render(const LayerParams& params, std::uint8_t note, int samples,
                          const PartControllers* controls = nullptr, double beat = 0.5) {
    static const TwoTone tone;
    LayerProgram program{};
    compileLayerProgram(params, program);
    auto group = std::make_unique<VoiceGroup<1>>();
    group->prepare(48000.0);
    group->setBeatSeconds(beat);
    group->setLaneContext(0, nullptr, nullptr, controls);
    group->startModulated(0, &tone.ref, 60, note, 100, 1.0f, &program, EnvShape{});
    std::vector<float> l(static_cast<std::size_t>(samples), 0.0f), r = l;
    group->addToBus(l.data(), r.data(), samples);
    return l;
}

double hz(const std::vector<float>& v) {
    int n = 0;
    for (std::size_t i = 1; i < v.size(); ++i) n += v[i - 1] < 0.0f && v[i] >= 0.0f;
    return n * 48000.0 / static_cast<double>(v.size());
}

std::size_t firstSound(const std::vector<float>& v) {
    for (std::size_t i = 0; i < v.size(); ++i) if (v[i] != 0.0f) return i;
    return v.size();
}

}  // namespace

TEST_CASE("transpose moves the pitch and non-transpose takes the keyboard away", "[stored]") {
    LayerParams p = sustaining();
    p.oscillator.transposeSemis = 12;
    CHECK(hz(render(p, 60, 9600)) == Approx(960.0).margin(6.0));
    // The pairing E-MU's string layers use: another key's sample, at the same pitch.
    p.oscillator.coarseTuneSemis = -12;
    CHECK(hz(render(p, 60, 9600)) == Approx(480.0).margin(6.0));

    p = sustaining();
    p.oscillator.nonTranspose = true;
    CHECK(hz(render(p, 72, 9600)) == Approx(480.0).margin(6.0));
    CHECK(hz(render(p, 48, 9600)) == Approx(480.0).margin(6.0));
}

TEST_CASE("start offset and start delay", "[stored]") {
    LayerParams p = sustaining();
    p.oscillator.startOffset01 = 0.5f;
    CHECK(hz(render(p, 60, 9600)) == Approx(960.0).margin(6.0));

    p = sustaining();
    p.oscillator.startDelay = 100;
    CHECK(firstSound(render(p, 60, 9600)) == Approx(4800.0).margin(40.0));
    p.oscillator.startDelay = 7;                     // an eighth
    p.oscillator.startDelayIsTempoBased = true;
    CHECK(firstSound(render(p, 60, 19200)) == Approx(12000.0).margin(40.0));
    CHECK(firstSound(render(p, 60, 19200, nullptr, 0.25)) == Approx(6000.0).margin(40.0));
}

TEST_CASE("the twenty-five note values are the printed ones", "[stored]") {
    CHECK(noteValueBeats(1) == Approx(0.125f));           // 1/32
    CHECK(noteValueBeats(2) == Approx(0.25f * 2 / 3));    // 1/16t
    CHECK(noteValueBeats(3) == Approx(0.1875f));          // 1/32d
    CHECK(noteValueBeats(10) == Approx(1.0f));            // 1/4
    CHECK(noteValueBeats(14) == Approx(4.0f * 2 / 3));    // 1/1t
    CHECK(noteValueBeats(24) == Approx(24.0f));           // 4/1d
    CHECK(noteValueBeats(25) == Approx(32.0f));           // 8/1
    CHECK(noteValueBeats(0) == 0.0f);
    CHECK(noteValueBeats(26) == 0.0f);
}

TEST_CASE("a tempo-timed LFO follows the tempo", "[stored][lfo]") {
    LayerParams p = sustaining();
    p.lfo[0].shapeIndex = static_cast<std::uint8_t>(LfoShape::Square);
    p.lfo[0].rateIsTempoBased  = true;
    p.lfo[0].rateTempoDivision = 10;                 // one cycle a beat
    LayerProgram program{};
    compileLayerProgram(p, program);
    CHECK(program.lfo[0].rateDivision == 10);

    static const TwoTone tone;
    for (const double beat : { 0.5, 0.25 }) {
        auto group = std::make_unique<VoiceGroup<1>>();
        group->prepare(48000.0);
        group->setBeatSeconds(beat);
        group->startModulated(0, &tone.ref, 60, 60, 100, 1.0f, &program, EnvShape{});
        int flips = 0;
        float last = 0.0f;
        std::vector<float> l(32), r(32);
        for (int b = 0; b < 1500; ++b) {             // one second
            group->addToBus(l.data(), r.data(), 32);
            const float v = group->lfoValue(0, 0);
            flips += last != 0.0f && v != last;
            last = v;
        }
        INFO("beat " << beat);
        CHECK(flips == Approx(2.0 / beat).margin(1.0));
    }
}

TEST_CASE("the pitch wheel has its own range downwards", "[stored]") {
    LayerParams p = sustaining();
    p.pitchBendUpSemis   = 2.0f;
    p.pitchBendDownSemis = 12.0f;
    PartControllers c{};
    c.pitchWheel = -1.0f;
    CHECK(hz(render(p, 60, 24000, &c)) == Approx(240.0).margin(4.0));
    c.pitchWheel = 1.0f;
    CHECK(hz(render(p, 60, 24000, &c)) == Approx(480.0 * std::exp2(2.0 / 12.0)).margin(4.0));
}

TEST_CASE("transpose is added to the key, and the kits agree", "[stored][banks]") {
#ifndef PROTEUS_TEST_BANKS
    SKIP("no banks");
#else
    // A drum layer answers one key and carries one sample. If Transpose is the distance from that key to
    // the key the sample was recorded on, adding it lands on the root, and subtracting it does not.
    Bank bank;
    std::string error;
    if (!bank.load(std::string(PROTEUS_TEST_BANKS) + "/exb/PX-7/PX-7.exb", error)) SKIP("no PX-7");
    long added = 0, subtracted = 0, n = 0;
    for (std::size_t i = 0; i < bank.layers().size(); ++i) {
        const LayerProgram* lp = bank.layerProgram(i);
        if (lp == nullptr || !lp->valid || lp->transposeSemis == 0 || lp->keyLow != lp->keyHigh) continue;
        const auto& layer = bank.layers()[i];
        for (std::uint32_t z = 0; z < layer.zoneCount; ++z) {
            const int away = static_cast<int>(bank.zones()[layer.firstZone + z].rootKey) - lp->keyLow;
            added      += std::abs(away - lp->transposeSemis);
            subtracted += std::abs(away + lp->transposeSemis);
            ++n;
        }
    }
    INFO(n << " zones; mean distance to the root " << static_cast<double>(added) / static_cast<double>(n)
           << " added, " << static_cast<double>(subtracted) / static_cast<double>(n) << " subtracted");
    REQUIRE(n > 1000);
    CHECK(added * 4 < subtracted);
#endif
}
