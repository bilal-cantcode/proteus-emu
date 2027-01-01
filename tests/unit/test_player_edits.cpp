// test_player_edits.cpp — what the Synth page does to a voice (ADR 0007).
//
// Two promises. With nothing touched a voice renders exactly as its preset stores it, and each
// control changes the layer it belongs to. The plugin half (knobs, tabs, saved sessions) is checked
// through the real processor by `proteus_hostrig presetedits`.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "proteus/Bank.h"
#include "proteus/LayerProgram.h"
#include "proteus/Lfo.h"
#include "proteus/ParameterIds.h"
#include "proteus/PresetParams.h"
#include "proteus/Voice.h"
#include "proteus/VoiceEngine.h"

using namespace proteus;
using Catch::Approx;

namespace {

/// A looping sine at 480 Hz when played at its root.
struct Tone {
    std::vector<std::int16_t> pcm;
    SampleRef ref{};
    Tone() : pcm(40000) {
        for (std::size_t n = 0; n < pcm.size(); ++n)
            pcm[n] = static_cast<std::int16_t>(
                std::lround(std::sin(6.283185307179586 * static_cast<double>(n) / 100.0) * 30000.0));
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
    p.envelope[0].stage[4].rate01 = 0.02f;
    LayerProgram out{};
    compileLayerProgram(p, out);
    return out;
}

/// Renders one voice. `gate` is where the key comes up; a negative gate holds it.
std::vector<float> render(const LayerProgram& program, const LayerEdits* layer,
                          const PerformanceEdits* all, int samples, int gate = -1,
                          std::vector<float>* rightOut = nullptr) {
    static const Tone tone;
    auto group = std::make_unique<VoiceGroup<1>>();
    group->prepare(48000.0);
    group->setLaneContext(0, layer, all, nullptr);
    group->startModulated(0, &tone.ref, 60, 60, 100, 1.0f, &program, EnvShape{});
    std::vector<float> left(static_cast<std::size_t>(samples), 0.0f), right = left;
    for (int done = 0; done < samples; done += 64) {
        if (gate >= 0 && done >= gate && done < gate + 64) group->release(0);
        group->addToBus(left.data() + done, right.data() + done, std::min(64, samples - done));
    }
    if (rightOut != nullptr) *rightOut = right;
    return left;
}

double rms(const std::vector<float>& v, std::size_t from = 0, std::size_t to = ~std::size_t{ 0 }) {
    double sum = 0.0;
    to = std::min(to, v.size());
    for (std::size_t i = from; i < to; ++i) sum += static_cast<double>(v[i]) * static_cast<double>(v[i]);
    return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1, to - from)));
}

double zeroCrossingHz(const std::vector<float>& v, std::size_t from) {
    int n = 0;
    for (std::size_t i = from + 1; i < v.size(); ++i) n += v[i - 1] < 0.0f && v[i] >= 0.0f;
    return n * 48000.0 / static_cast<double>(v.size() - from);
}

const Bank* lead() {
#ifdef PROTEUS_TEST_BANKS
    static const std::unique_ptr<Bank> bank = [] {
        auto b = std::make_unique<Bank>();
        std::string error;
        const std::string path = std::string(PROTEUS_TEST_BANKS) + "/exb/Xtreme Lead-1/Xtreme Lead-1.exb";
        return b->load(path, error) ? std::move(b) : nullptr;
    }();
    return bank.get();
#else
    return nullptr;
#endif
}

}  // namespace

TEST_CASE("untouched edits leave a voice bit for bit as stored", "[edits]") {
    LayerProgram p = sustaining();
    p.cords.cord[0] = { ModSource::Lfo1Bipolar, ModDest::Pitch, 0.1f };
    p.cords.count   = 1;
    const LayerEdits none{};
    const PerformanceEdits noneAll{};
    CHECK(render(p, nullptr, nullptr, 9600) == render(p, &none, &noneAll, 9600));
}

TEST_CASE("tuning, level, pan and the On switch", "[edits]") {
    const LayerProgram p = sustaining();
    const auto plain = render(p, nullptr, nullptr, 9600);

    LayerEdits e{};
    e.coarseSemis = 12.0f;
    CHECK(zeroCrossingHz(render(p, &e, nullptr, 9600), 0) == Approx(960.0).margin(6.0));

    e = {};
    e.fineCents = 50.0f;
    CHECK(zeroCrossingHz(render(p, &e, nullptr, 48000), 0) == Approx(480.0 * std::exp2(0.5 / 12.0)).margin(2.0));

    e = {};
    e.gain = 0.25f;
    CHECK(rms(render(p, &e, nullptr, 9600)) == Approx(0.25 * rms(plain)).epsilon(0.001));

    e = {};
    e.pan = -64.0f;
    std::vector<float> right;
    const auto left = render(p, &e, nullptr, 9600, -1, &right);
    CHECK(rms(left) > rms(plain));
    CHECK(rms(right) < 1.0e-4);

    e = {};
    e.enable = -1;
    CHECK(rms(render(p, &e, nullptr, 9600)) == 0.0);
}

TEST_CASE("a layer stored at the floor sounds when it is switched on", "[edits]") {
    LayerProgram p = sustaining();
    p.volumeDb = -96.0f;
    CHECK(rms(render(p, nullptr, nullptr, 4800)) == 0.0);
    LayerEdits e{};
    e.enable = 1;
    CHECK(rms(render(p, &e, nullptr, 4800)) > 0.1);
}

TEST_CASE("the start delay holds the note back, and a short note still plays", "[edits]") {
    const LayerProgram p = sustaining();
    LayerEdits e{};
    e.startDelaySeconds = 0.05f;                            // 2400 samples
    const auto late = render(p, &e, nullptr, 9600);
    CHECK(rms(late, 0, 2368) == 0.0);
    CHECK(rms(late, 2500, 9600) > 0.1);

    // Key up at 1280, before the note has started. It starts on time and releases at once: heard, and over.
    const auto stab = render(p, &e, nullptr, 48000, 1280);
    CHECK(rms(stab, 0, 2368) == 0.0);
    CHECK(rms(stab, 2432, 3400) > 0.005);
    CHECK(rms(stab, 40000, 48000) == 0.0);
    static const Tone tone;
    auto group = std::make_unique<VoiceGroup<1>>();
    group->prepare(48000.0);
    group->setLaneContext(0, &e, nullptr, nullptr);
    group->startModulated(0, &tone.ref, 60, 60, 100, 1.0f, &p, EnvShape{});
    std::vector<float> l(64), r(64);
    group->addToBus(l.data(), r.data(), 64);
    CHECK(group->active(0));
    group->fadeOut(0, 0.1f);                                // stolen while it waits
    for (int i = 0; i < 200; ++i) group->addToBus(l.data(), r.data(), 64);
    CHECK_FALSE(group->active(0));
}

TEST_CASE("the envelope pages add up, and lowering Sustain decays rather than jumps", "[edits]") {
    LayerProgram p = sustaining();
    p.envRate01[0][2] = 0.1f;                               // a stored decay with nowhere to go
    LayerEdits e{};
    e.env[0][0] = 0.1f;
    PerformanceEdits all{};
    all.env[0][0] = 0.1f;
    const double plain = rms(render(p, nullptr, nullptr, 2400));
    const double one   = rms(render(p, &e, nullptr, 2400));
    const double both  = rms(render(p, &e, &all, 2400));
    CHECK(one < 0.9 * plain);
    CHECK(both < 0.9 * one);

    e = {};
    e.env[0][3] = -0.5f;
    const auto sagging = render(p, &e, nullptr, 48000);
    CHECK(rms(sagging, 0, 480) > 0.9 * plain);              // still up at the start
    CHECK(rms(sagging, 40000, 48000) == Approx(0.5 * plain).epsilon(0.02));
}

TEST_CASE("the aux Amount scales what its cords receive", "[edits]") {
    LayerParams lp{};
    for (int s = 0; s < 4; ++s) {
        lp.envelope[0].stage[s].levelPct = 100.0f;
        lp.envelope[2].stage[s].levelPct = 100.0f;
    }
    LayerProgram p{};
    compileLayerProgram(lp, p);
    p.cords.cord[0] = { ModSource::AuxEnvPlus, ModDest::Pitch, 12.0f / 31.6f };
    p.cords.count   = 1;
    LayerEdits e{};
    CHECK(zeroCrossingHz(render(p, &e, nullptr, 24000), 480) == Approx(960.0).margin(8.0));
    e.auxEnvAmount = -1.0f;
    CHECK(zeroCrossingHz(render(p, &e, nullptr, 24000), 480) == Approx(480.0).margin(8.0));
}

TEST_CASE("a cord row can be added, re-aimed and turned", "[edits]") {
    const LayerProgram p = sustaining();
    LayerEdits e{};
    e.anyCord = true;
    e.cord[23] = { static_cast<std::int8_t>(ModSource::DC), static_cast<std::int8_t>(ModDest::Pitch),
                   12.0f / 31.6f };
    CHECK(zeroCrossingHz(render(p, &e, nullptr, 24000), 480) == Approx(960.0).margin(8.0));

    // And its amount follows the slider under a held note.
    static const Tone tone;
    auto group = std::make_unique<VoiceGroup<1>>();
    group->prepare(48000.0);
    group->setLaneContext(0, &e, nullptr, nullptr);
    group->startModulated(0, &tone.ref, 60, 60, 100, 1.0f, &p, EnvShape{});
    std::vector<float> l(24000), r(24000);
    group->addToBus(l.data(), r.data(), 480);
    e.cord[23].amount01 = 0.0f;
    std::fill(l.begin(), l.end(), 0.0f);
    group->addToBus(l.data(), r.data(), 24000);
    CHECK(zeroCrossingHz(l, 480) == Approx(480.0).margin(8.0));
}

TEST_CASE("the LFO page: rate, shape, delay and variation", "[edits][lfo]") {
    LayerProgram p = sustaining();
    p.lfo[0].keySync = true;
    p.cords.cord[0] = { ModSource::Lfo1Bipolar, ModDest::AmpVolume, 1.0f };
    p.cords.count   = 1;
    const auto plain = render(p, nullptr, nullptr, 24000);
    for (int which = 0; which < 4; ++which) {
        LayerEdits e{};
        if (which == 0) e.lfo[0].rateIndex = 30.0f;
        if (which == 1) e.lfo[0].shape = static_cast<int>(LfoShape::Square);
        if (which == 2) e.lfo[0].delaySeconds = 0.1f;
        if (which == 3) e.lfo[0].variation = 1.0f;
        INFO("control " << which);
        CHECK(render(p, &e, nullptr, 24000) != plain);
    }
}

TEST_CASE("the shape menu and the engine's shapes are one to one", "[edits][lfo]") {
    bool seen[256] = {};
    for (int c = 0; c < static_cast<int>(params::kNumLfoShapes); ++c) {
        const auto s = lfoShapeForChoice(c);
        CHECK_FALSE(seen[s]);
        seen[s] = true;
        CHECK(lfoChoiceForShape(s) == c);
    }
    CHECK(std::string(params::kLfoShapes[lfoChoiceForShape(static_cast<std::uint8_t>(LfoShape::HemiQuaver))])
          == "Hemi-quaver");
    CHECK(lfoDelayFromIndex(0.0f) == 0.0f);
    for (float i : { 1.0f, 40.0f, 126.0f }) CHECK(lfoIndexFromDelay(lfoDelayFromIndex(i)) == Approx(i).margin(0.01));
}

TEST_CASE("the engine gives each voice its own layer's edits, and a new preset starts clean",
          "[edits][engine][banks]") {
    const Bank* bank = lead();
    if (bank == nullptr) SKIP("no banks");

    // A preset whose first two layers both answer key 60.
    std::uint16_t chosen = 0;
    bool found = false;
    for (std::size_t i = 0; i < bank->presets().size() && !found; ++i) {
        const auto& ps = bank->presets()[i];
        if (ps.layerCount != 2) continue;
        auto e = std::make_unique<VoiceEngine>();
        e->prepare(48000.0);
        e->publishPreset(bank, static_cast<std::uint16_t>(i));
        e->noteOn(60, 100);
        const int both = e->activeVoiceCount();
        PlayerEdits off{};
        off.layer[1].enable = -1;
        e->allNotesOff();
        e->setPlayerEdits(off);
        e->noteOn(60, 100);
        const int first = e->activeVoiceCount();
        if (both == 2 && first == 1) { chosen = static_cast<std::uint16_t>(i); found = true; }
    }
    REQUIRE(found);

    const auto play = [&](const PlayerEdits& edits) {
        auto e = std::make_unique<VoiceEngine>();
        e->prepare(48000.0);
        e->publishPreset(bank, chosen);
        e->setPlayerEdits(edits);
        e->noteOn(60, 100);
        std::vector<float> l(9600), r(9600);
        e->render(l.data(), r.data(), 9600);
        return l;
    };
    // With layer 2 silenced, nothing else done to layer 2 may be heard.
    PlayerEdits a{}, b{};
    a.layer[1].enable = b.layer[1].enable = -1;
    b.layer[1].coarseSemis  = 7.0f;
    b.layer[1].filterFreq01 = -0.5f;
    CHECK(play(a) == play(b));
    b.layer[0].coarseSemis = 7.0f;
    CHECK(play(a) != play(b));

    // A held note keeps its edits when the next preset arrives; the next note has none.
    auto e = std::make_unique<VoiceEngine>();
    e->prepare(48000.0);
    e->publishPreset(bank, chosen);
    PlayerEdits quiet{};
    for (auto& l : quiet.layer) l.gain = 0.0f;
    e->setPlayerEdits(quiet);
    e->noteOn(60, 100);
    std::vector<float> l(4800), r(4800);
    e->render(l.data(), r.data(), 4800);
    CHECK(rms(l) == 0.0);
    e->beginPlayerEdits();
    CHECK(e->playerEdits() == PlayerEdits{});
    e->render(l.data(), r.data(), 4800);
    CHECK(rms(l) == 0.0);
    e->noteOn(60, 100);
    e->render(l.data(), r.data(), 4800);
    CHECK(rms(l) > 1.0e-4);
}
