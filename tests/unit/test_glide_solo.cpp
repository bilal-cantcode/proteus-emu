// test_glide_solo.cpp — glide, the eight solo modes, the clock sources and the triggers.
//
// The fields are set directly on the program, so this holds whatever fills them from a file.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "proteus/Bank.h"
#include "proteus/LayerProgram.h"
#include "proteus/PresetParams.h"
#include "proteus/Voice.h"
#include "proteus/VoiceEngine.h"

using namespace proteus;
using Catch::Approx;

namespace {

struct Tone {
    std::vector<std::int16_t> pcm;
    SampleRef ref{};
    Tone() : pcm(40000) {
        for (std::size_t n = 0; n < pcm.size(); ++n)
            pcm[n] = static_cast<std::int16_t>(
                std::lround(std::sin(6.283185307179586 * static_cast<double>(n) / 100.0) * 20000.0));
        ref.data[0] = ref.data[1] = pcm.data();
        ref.frames = static_cast<std::uint32_t>(pcm.size());
        ref.loopEnd = 100;
        ref.loopEnabled = true;
        ref.sampleRate = 48000;
        ref.channels = 1;
        ref.id = 1;
    }
};

LayerProgram sustaining() {
    LayerParams p{};
    for (int s = 0; s < 4; ++s) p.envelope[0].stage[s].levelPct = 100.0f;
    LayerProgram out{};
    compileLayerProgram(p, out);
    return out;
}

/// The key one voice is sounding at after `ms` of a glide from an octave below.
float glidingKey(LayerProgram p, int ms, float from = -12.0f) {
    static const Tone tone;
    auto g = std::make_unique<VoiceGroup<1>>();
    g->prepare(48000.0);
    g->setLaneGlideFrom(0, from);
    g->startModulated(0, &tone.ref, 60, 60, 100, 1.0f, &p, EnvShape{});
    std::vector<float> l(static_cast<std::size_t>(ms) * 48 + 1), r = l;
    g->addToBus(l.data(), r.data(), ms * 48);
    return g->soundingKey(0);
}

const Bank* bankOrNull() {
#ifdef PROTEUS_TEST_BANKS
    static const std::unique_ptr<Bank> bank = [] {
        auto b = std::make_unique<Bank>();
        std::string error;
        return b->load(std::string(PROTEUS_TEST_BANKS) + "/exb/Xtreme Lead-1/Xtreme Lead-1.exb", error)
                   ? std::move(b) : nullptr;
    }();
    return bank.get();
#else
    return nullptr;
#endif
}

/// A preset that has one layer in this mode, and only that layer on keys 50 to 70.
struct SoloPlace { int preset{ -1 }; const LayerProgram* lp{ nullptr }; };
SoloPlace soloPreset(const Bank& bank, std::initializer_list<SoloMode> modes) {
    for (std::size_t i = 0; i < bank.presets().size(); ++i) {
        const auto& p = bank.presets()[i];
        for (std::uint32_t l = 0; l < p.layerCount; ++l) {
            const LayerProgram* lp = bank.layerProgram(p.firstLayer + l);
            if (lp == nullptr || !lp->valid || lp->keyLow > 48 || lp->keyHigh < 72 || lp->velLow > 1
                || lp->velHigh < 127 || lp->volumeDb <= -96.0f) continue;
            for (const SoloMode m : modes)
                if (lp->soloMode == m) return { static_cast<int>(i), lp };
        }
    }
    return {};
}

}  // namespace

TEST_CASE("the glide table is the published one", "[glide]") {
    CHECK(glideSecondsFromRate(0) == 0.0f);
    CHECK(glideSecondsFromRate(1) == Approx(0.002f));
    CHECK(glideSecondsFromRate(47) == Approx(0.196f));
    CHECK(glideSecondsFromRate(127) == Approx(32.738f));
    for (float i : { 1.0f, 30.0f, 64.0f, 126.0f })
        CHECK(glideRateFromSeconds(glideSecondsFromRate(i)) == Approx(i).margin(0.01));
}

TEST_CASE("a note glides from where the last one was, in the layer's own time", "[glide]") {
    LayerProgram p = sustaining();
    CHECK(glidingKey(p, 1) == 60.0f);                  // neutral by default
    p.glideSecondsPerOctave = 0.2f;
    CHECK(glidingKey(p, 1) < 49.0f);
    CHECK(glidingKey(p, 100) == Approx(54.0f).margin(0.2));
    CHECK(glidingKey(p, 210) == 60.0f);
    CHECK(glidingKey(p, 50, -6.0f) == Approx(57.0f).margin(0.2));   // half the interval, half the time
    CHECK(glidingKey(p, 110, -6.0f) == 60.0f);

    // The curves get there at the same moment and bend further each step.
    float last = glidingKey(p, 60);
    for (int c = 1; c <= 8; ++c) {
        p.glideCurve = static_cast<std::uint8_t>(c);
        const float at = glidingKey(p, 60);
        CHECK(at > last);
        last = at;
        CHECK(glidingKey(p, 210) == 60.0f);
    }
}

TEST_CASE("a cord into Glide sets the glide", "[glide]") {
    LayerProgram p = sustaining();
    p.cords.cord[0] = { ModSource::DC, ModDest::Glide, 0.5f };
    p.cords.count   = 1;
    CHECK(glidingKey(p, 1) < 49.0f);
    CHECK(glidingKey(p, 2000) == 60.0f);
    CHECK(isModDestLive(ModDest::Glide));
}

TEST_CASE("legato moves a voice without restarting it", "[solo]") {
    static const Tone tone;
    LayerProgram p = sustaining();
    p.glideSecondsPerOctave = 0.1f;
    auto g = std::make_unique<VoiceGroup<1>>();
    g->prepare(48000.0);
    g->startModulated(0, &tone.ref, 60, 60, 100, 1.0f, &p, EnvShape{});
    std::vector<float> l(4800), r(4800);
    g->addToBus(l.data(), r.data(), 4800);
    const float level = g->level(0);
    g->legato(0, &tone.ref, 60, 72, true);
    CHECK(g->level(0) == level);
    CHECK(g->soundingKey(0) == Approx(60.0f));
    g->addToBus(l.data(), r.data(), 4800);
    g->addToBus(l.data(), r.data(), 480);
    CHECK(g->soundingKey(0) == 72.0f);
    g->legato(0, &tone.ref, 60, 65, false);
    CHECK(g->soundingKey(0) == 65.0f);
}

TEST_CASE("solo modes: one note, the right one, and back again", "[solo][banks]") {
    const Bank* bank = bankOrNull();
    if (bank == nullptr) SKIP("no banks");

    // Hold 60, press 64, then 55, then let go of 55. What should be sounding after each.
    const auto expectation = [](SoloMode m) -> std::array<int, 3> {
        switch (m) {
            case SoloMode::MultipleTrigger:
            case SoloMode::MelodyLast:  return { 64, 55, -1 };
            case SoloMode::MelodyLow:   return { 60, 55, -1 };
            case SoloMode::MelodyHigh:  return { 64, 64, 64 };
            case SoloMode::SynthLow:    return { 60, 55, 60 };
            case SoloMode::SynthHigh:   return { 64, 64, 64 };
            default:                    return { 64, 55, 64 };    // SynthLast, FingeredGlide
        }
    };
    int modesSeen = 0;
    for (const SoloMode m : { SoloMode::MultipleTrigger, SoloMode::MelodyLast, SoloMode::MelodyLow,
                              SoloMode::MelodyHigh, SoloMode::SynthLast, SoloMode::SynthLow,
                              SoloMode::SynthHigh, SoloMode::FingeredGlide }) {
        const SoloPlace at = soloPreset(*bank, { m });
        if (at.preset < 0) continue;
        ++modesSeen;
        auto e = std::make_unique<VoiceEngine>();
        e->prepare(48000.0);
        e->publishPreset(bank, static_cast<std::uint16_t>(at.preset));
        std::vector<float> l(64), r(64);
        const auto settle = [&] { for (int i = 0; i < 10; ++i) e->render(l.data(), r.data(), 64); };
        // The keys this layer's held voices were started or moved to.
        const auto sounding = [&] {
            int key = -1;
            for (int v = 0; v < VoiceEngine::kMaxVoices; ++v) {
                const int k = e->heldKeyForTest(v, at.lp);
                if (k < 0) continue;
                CHECK((key == -1 || key == k));
                key = k;
            }
            return key;
        };
        INFO("mode " << static_cast<int>(m) << ", preset " << at.preset);
        const auto want = expectation(m);
        e->noteOn(60, 100); settle();
        if (sounding() != 60) continue;             // the layer does not hold: nothing to follow
        e->noteOn(64, 100); settle();
        CHECK(sounding() == want[0]);
        e->noteOn(55, 100); settle();
        CHECK(sounding() == want[1]);
        e->noteOff(55); settle();
        CHECK(sounding() == want[2]);
        e->noteOff(64); e->noteOff(60); settle();
        CHECK(sounding() == -1);
        CHECK(e->heldVoiceCount() == 0);
    }
    CHECK(modesSeen >= 3);
}

TEST_CASE("the clock is a square wave off the song, and edges trigger", "[clock]") {
    static const Tone tone;
    LayerProgram p = sustaining();
    p.cords.cord[0] = { ModSource::ClockQuarter, ModDest::AmpVolume, -1.0f };
    p.cords.count   = 1;
    const auto level = [&](double beat) {
        auto g = std::make_unique<VoiceGroup<1>>();
        g->prepare(48000.0);
        g->setBeat(beat);
        g->startModulated(0, &tone.ref, 60, 60, 100, 1.0f, &p, EnvShape{});
        std::vector<float> l(320), r(320);
        g->addToBus(l.data(), r.data(), 320);
        float peak = 0.0f;
        for (const float v : l) peak = std::max(peak, std::fabs(v));
        return peak;
    };
    CHECK(level(0.25) == 0.0f);          // high: the cord takes all the level away
    CHECK(level(0.75) > 0.3f);           // low

    // The filter envelope starts again when the clock rises.
    p = sustaining();
    for (int s = 0; s < 6; ++s) p.env[1].level[s] = s == 0 ? 1.0f : 0.0f;
    p.env[1].seconds[0] = 0.001f;
    p.env[1].seconds[1] = 0.02f;
    p.cords.cord[0] = { ModSource::ClockQuarter, ModDest::FilEnvTrigger, 1.0f };
    p.cords.count   = 1;
    auto g = std::make_unique<VoiceGroup<1>>();
    g->prepare(48000.0);
    g->setBeat(0.6);
    g->startModulated(0, &tone.ref, 60, 60, 100, 1.0f, &p, EnvShape{});
    std::vector<float> l(4800), r(4800);
    g->addToBus(l.data(), r.data(), 4800);
    CHECK(g->filterEnvLevel(0) == 0.0f);
    g->setBeat(1.0);
    g->addToBus(l.data(), r.data(), 128);
    CHECK(g->filterEnvLevel(0) > 0.3f);
}
