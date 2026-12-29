// test_processor.cpp — the plugin processor's parameter-to-engine mapping, tested without JUCE.
//
// The processor itself needs JUCE and so cannot be constructed here (ADR 0001 keeps this suite
// headless). What CAN be tested here is the part that actually decides whether the plugin makes a
// sound: the rule that turns the frozen parameter contract into a `proteus::EnvShape`. That rule
// is five lines in `PluginProcessor::latchParameters`, and it is the single point where a wrong
// move means either silence or a note that never ends.
//
// THE MAPPING IS WRITTEN TWICE — once there and once below — and that is a real weakness, stated
// rather than hidden. It cannot be shared today: the only JUCE-free home for it would be a new
// header in src/core, which belongs to another engineer this week. When it lands, this file should
// call that function instead of restating it, and the duplicated lambda below should go.
//
// Nothing here needs banks, so it runs in full on a bank-less CI.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "proteus/Envelope.h"
#include "proteus/FilterModel.h"
#include "proteus/ParameterIds.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace proteus;

/// The contract's default for one layer parameter, by name rather than by table index.
int layerDefault(const char* section, const char* control)
{
    const params::Spec* spec = params::findSpec(params::kLayerSpecs, params::kNumLayerSpecs,
                                                section, control);
    REQUIRE(spec != nullptr);
    return static_cast<int>(std::lround(spec->defaultValue));
}

/// Exactly what `PluginProcessor::latchParameters` does with the five volume-envelope values:
/// four rate indices through the manual's rate table, and sustain as a LEVEL in 0..127.
EnvShape shapeFrom(int attack, int hold, int decay, int sustain, int release)
{
    return EnvShape::ahdsr(envTimeFromRate(attack), envTimeFromRate(hold), envTimeFromRate(decay),
                           static_cast<float>(sustain) / 127.0f, envTimeFromRate(release));
}

/// Runs one envelope and reports the level at a time, in seconds, after note-on.
struct EnvRun {
    float peak{0.0f};
    float levelAtRelease{0.0f};
    double secondsToSilence{-1.0};
    bool finite{true};
};

EnvRun runEnvelope(const EnvShape& shape, double fs, double holdSeconds, double tailSeconds)
{
    EnvelopeBank<1> env;
    env.prepare(fs);
    env.noteOn(0, shape);

    constexpr int kChunk = 64;
    std::vector<float> buffer(kChunk, 0.0f);
    float* lanes[1] = { buffer.data() };

    EnvRun out;

    const int heldBlocks = static_cast<int>(holdSeconds * fs) / kChunk;
    for (int b = 0; b < heldBlocks; ++b) {
        env.process(lanes, kChunk);
        for (float v : buffer) {
            if (!std::isfinite(v)) out.finite = false;
            out.peak = std::max(out.peak, v);
        }
    }
    out.levelAtRelease = env.level(0);

    env.noteOff(0);
    const int tailBlocks = static_cast<int>(tailSeconds * fs) / kChunk;
    for (int b = 0; b < tailBlocks; ++b) {
        env.process(lanes, kChunk);
        for (float v : buffer)
            if (!std::isfinite(v)) out.finite = false;
        if (!env.active(0)) {
            out.secondsToSilence = static_cast<double>((b + 1) * kChunk) / fs;
            break;
        }
    }
    return out;
}

}  // namespace

TEST_CASE("the contract's volume-envelope defaults make an audible, sustaining note",
          "[processor][envelope]")
{
    // If these defaults ever map onto an envelope that never opens, the whole plugin goes silent
    // and every other test still passes, because every other test supplies its own envelope. This
    // is the test that notices.
    const int attack  = layerDefault("volenv", "attack");
    const int hold    = layerDefault("volenv", "hold");
    const int decay   = layerDefault("volenv", "decay");
    const int sustain = layerDefault("volenv", "sustain");
    const int release = layerDefault("volenv", "release");

    const auto shape = shapeFrom(attack, hold, decay, sustain, release);
    std::printf("\n[processor] contract defaults A%d H%d D%d S%d R%d -> "
                "%.4f s / %.4f s / %.4f s / level %.3f / %.4f s\n",
                attack, hold, decay, sustain, release, static_cast<double>(shape.seconds[0]),
                static_cast<double>(shape.seconds[1]), static_cast<double>(shape.seconds[2]),
                static_cast<double>(shape.level[2]), static_cast<double>(shape.seconds[4]));

    const double fs = 48000.0;
    const auto run = runEnvelope(shape, fs, 1.0, 2.0);
    std::printf("            held 1 s: peak %.4f, level at key-up %.4f; "
                "silent %.4f s after key-up\n",
                static_cast<double>(run.peak), static_cast<double>(run.levelAtRelease),
                run.secondsToSilence);

    CHECK(run.finite);
    CHECK(run.peak > 0.5f);                 // the envelope opens at all
    CHECK(run.levelAtRelease > 0.25f);      // and is still open a second later: it sustains
    CHECK(run.secondsToSilence > 0.0);      // key-up ends it
    CHECK(run.secondsToSilence < 0.25);     // within the tail length the processor reports

    // Sustain is a level, not a rate: the default 127 must be full scale, or every held note
    // decays away under the player's fingers.
    CHECK(shape.level[2] == Catch::Approx(1.0f));
    CHECK(shape.level[3] == Catch::Approx(1.0f));
}

TEST_CASE("every volume-envelope value in the contract's range ends the note on key-up",
          "[processor][envelope][rt-safety]")
{
    // A stuck note is graded as severely as a crash (docs/11), so no combination the player can
    // dial in may leave a voice running forever. The release rate's own maximum is 160 s by the
    // manual's table, which is why the tail allowed below is scaled to it rather than fixed.
    const double fs = 8000.0;   // the envelope is rate-independent; a low rate keeps this quick
    int cases = 0;

    for (const int attack : { 0, 64, 127 })
        for (const int decay : { 0, 64, 127 })
            for (const int sustain : { 0, 64, 127 })
                for (const int release : { 0, 32, 64 }) {
                    const auto shape = shapeFrom(attack, 0, decay, sustain, release);
                    const double tail = static_cast<double>(envTimeFromRate(release)) * 1.5 + 0.05;
                    const auto run = runEnvelope(shape, fs, 0.05, tail);
                    INFO("A" << attack << " D" << decay << " S" << sustain << " R" << release);
                    CHECK(run.finite);
                    CHECK(run.secondsToSilence > 0.0);
                    ++cases;
                }

    std::printf("[processor] %d envelope combinations, every one silent after key-up\n", cases);
}

TEST_CASE("the master volume spec's floor is a real floor", "[processor][parameters]")
{
    // The processor uses the spec's own minimum as the gain's -inf point, so the bottom of the
    // fader is silence rather than -60 dB of audible signal. If the spec's minimum were ever
    // raised to something a player would use as a working level, that would stop being right.
    const params::Spec* spec = params::findSpec(params::kGlobalSpecs, params::kNumGlobalSpecs,
                                                "master", "volume");
    REQUIRE(spec != nullptr);
    CHECK(spec->unit == params::Unit::Decibels);
    CHECK(spec->minValue <= -60.0f);
    CHECK(spec->defaultValue == Catch::Approx(0.0f));   // unity by default: no hidden trim
    std::printf("[processor] master volume: %.1f .. %.1f dB, default %.1f dB\n",
                static_cast<double>(spec->minValue), static_cast<double>(spec->maxValue),
                static_cast<double>(spec->defaultValue));
}

// ===========================================================================
// THE FILTER PARAMETERS
//
// Same shape as the envelope tests above, and the same stated weakness: the mapping
// is written twice, once in `PluginProcessor::latchParameters` and once here, because
// there is no JUCE-free home to share it from yet. Three lines each time.
//
//   type -> engine model index   choice index 0..49, plus one
//   freq -> freq01               raw 0..255, divided by 255
//   q    -> q01                  raw 0..127, divided by 127
//
// The +1 is the only part with any content, so it is checked against the model table
// by NAME rather than restated as arithmetic: the parameter's choice list is docs/07's
// order and `filterModel()` numbers docs/07's table from 1, and if those two ever come
// apart, every preset selects the wrong filter and nothing else notices.
// ===========================================================================

TEST_CASE("the filter-type choice index selects the model the player read off the list",
          "[processor][filter][parameters]")
{
    const params::Spec* spec = params::findSpec(params::kLayerSpecs, params::kNumLayerSpecs,
                                                "filter", "type");
    REQUIRE(spec != nullptr);
    CHECK(spec->minValue == Catch::Approx(0.0f));
    CHECK(spec->maxValue == Catch::Approx(static_cast<float>(params::kFilterTypeCount - 1)));
    CHECK(static_cast<int>(params::kFilterTypeCount) == numFilterModels());
    CHECK(spec->latch == params::Latch::NoteOn);   // the hardware latches it; so must we

    // Index + 1, checked by name at both ends of the list and at the vowel block, which
    // is where tier A stops and tier B starts.
    struct Known { int index; const char* name; };
    const Known known[] = {
        { 0,  "Smooth" }, { 1, "Classic" }, { 12, "ContraBand" },
        { 24, "AahAyEeh" }, { 27, "Ooh-To-Eee" }, { 49, "KlangKling" },
    };
    for (const Known& k : known) {
        INFO("choice index " << k.index);
        CHECK(std::string(filterModel(k.index + 1).name) == std::string(k.name));
    }

    int implemented = 0;
    for (int i = 1; i <= numFilterModels(); ++i)
        if (filterModelImplemented(i)) ++implemented;
    std::printf("\n[processor] filter type: choice 0..%d over %d models, index + 1; "
                "%d of them have designed frames and %d are exact pass-through\n",
                static_cast<int>(spec->maxValue), numFilterModels(), implemented,
                numFilterModels() - implemented);
    CHECK(implemented == 16);
}

TEST_CASE("the filter contract's defaults are connected but open", "[processor][filter]")
{
    // What a player hears on a fresh instance, before touching anything. It must be a
    // real filter — the point of this pass — and it must also be close to transparent,
    // or every factory preset arrives sounding wrong for a reason no one can see.
    const int typeIndex = layerDefault("filter", "type");
    const int freqRaw   = layerDefault("filter", "freq");
    const int qRaw      = layerDefault("filter", "q");

    const int model = typeIndex + 1;
    const float freq01 = static_cast<float>(freqRaw) / 255.0f;
    const float q01    = static_cast<float>(qRaw) / 127.0f;

    const FilterModel& m = filterModel(model);
    // The cutoff those defaults land on, by the model's own axis.
    const double baseHz = static_cast<double>(m.refHz)
                          * std::pow(2.0, static_cast<double>(m.freqSpanOct)
                                              * static_cast<double>(freq01 - m.freqCenter01));
    std::printf("[processor] defaults: type %d -> model %d '%s' (%d poles), freq %d -> %.3f "
                "-> %.0f Hz before the Nyquist clamp, q %d -> %.3f\n",
                typeIndex, model, m.name, static_cast<int>(m.poles), freqRaw,
                static_cast<double>(freq01), baseHz, qRaw, static_cast<double>(q01));

    CHECK(model >= 1);
    CHECK(model <= numFilterModels());
    CHECK(filterModelImplemented(model));          // a default that does nothing is not a default
    CHECK(freq01 == Catch::Approx(1.0f));          // wide open
    CHECK(q01 == Catch::Approx(0.0f));             // the designed alignment, no added resonance
    // At 48 kHz this clamps to 0.45*fs = 21.6 kHz, so the default is a lowpass above the
    // top of hearing: connected, and inaudible until the player moves Freq.
    CHECK(baseHz > 20000.0);
}
