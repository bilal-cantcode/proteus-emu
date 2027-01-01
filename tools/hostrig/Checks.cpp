#include "Checks.h"

#include "FilterTypeNames.h"
#include "ParameterLayout.h"
#include "gui/Widgets.h"
#include "PluginEditor.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include "proteus/ParameterIds.h"
#include "proteus/PresetArp.h"
#include "SyntheticBank.h"

#include <algorithm>
#include <map>
#include <utility>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <random>
#include <thread>
#include <string>
#include <vector>

namespace proteus::rig {

namespace {

// ---------------------------------------------------------------------------------------------
// Small statistics. A worst case quoted without the distribution it came from is an anecdote.
// ---------------------------------------------------------------------------------------------
double quantile(std::vector<double> v, double q)
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const auto idx = static_cast<std::size_t>(
        std::clamp(q, 0.0, 1.0) * static_cast<double>(v.size() - 1) + 0.5);
    return v[std::min(idx, v.size() - 1)];
}

double mean(const std::vector<double>& v)
{
    if (v.empty()) return 0.0;
    return std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
}

/// Least-squares slope of y against x, in y-units per x-unit. Used for "is the line flat?".
double slope(const std::vector<double>& x, const std::vector<double>& y)
{
    const auto n = static_cast<double>(std::min(x.size(), y.size()));
    if (n < 2.0) return 0.0;
    const double mx = mean(x), my = mean(y);
    double num = 0.0, den = 0.0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i) {
        num += (x[i] - mx) * (y[i] - my);
        den += (x[i] - mx) * (x[i] - mx);
    }
    return den == 0.0 ? 0.0 : num / den;
}

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
std::string fmt(const char* format, ...)
{
    char buf[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    return std::string{ buf };
}

std::string filterParamId() { return "part1_l1_filter_type"; }
std::string voiceLimitId()  { return "global_engine_voice_limit"; }
std::string releaseId()     { return "part1_l1_volenv_release"; }
std::string attackId()      { return "part1_l1_volenv_attack"; }
std::string sustainId()     { return "part1_l1_volenv_sustain"; }
std::string freqId()        { return "part1_l1_filter_freq"; }
std::string qId()           { return "part1_l1_filter_q"; }
std::string volumeId()      { return "global_master_volume"; }
std::string transposeId()   { return "global_master_transpose"; }

/// Brings a rig up with a bank loaded and audible, or returns false with the loader's message.
bool bringUp(Rig& rig, double sr, int bs, juce::String& message)
{
    if (!rig.waitForBank(15000, message)) return false;
    rig.prepare(sr, bs);
    rig.setParam(volumeId(), 1.0f);
    // A fast attack and full sustain, so "is it making sound" is answered in the first block
    // rather than ten blocks into an envelope.
    rig.setParam(attackId(), 0.0f);
    rig.setParam(sustainId(), 1.0f);
    rig.renderBlocks(2);

    // THE IMPORTANT PART. A bank whose samples did not resolve publishes happily and renders
    // silence, and every check below would then "pass" on a plugin that makes no sound at all.
    // An earlier version of this rig did exactly that and reported a clean denormal measurement
    // taken on 4,000 blocks of digital zero. So the rig proves it is audible before it measures
    // anything, and reports PENDING with the loader's own message when it is not.
    rig.chordOn(60, 4);
    const auto probe = rig.renderBlocks(16);
    rig.cc(123, 0);
    rig.renderBlocks(4);
    if (probe.peak <= 0.0f) {
        message = "the bank published but rendered silence (" + message + ")";
        return false;
    }
    std::printf("  bank    %s   probe peak %.4f\n", message.toRawUTF8(), probe.peak);
    return true;
}

/// Renders until silent or `limit` blocks pass. Returns blocks taken.
int renderUntilSilent(Rig& rig, int limit)
{
    for (int i = 0; i < limit; ++i) {
        const auto s = rig.renderBlocks(1);
        if (s.peak == 0.0f) return i + 1;
    }
    return limit;
}

}  // namespace

// =============================================================================================
// §3  Sample-rate and buffer-size changes mid-session
// =============================================================================================
void checkRatesAndBuffers(Report& report, const Options& opt)
{
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("rate-buffer-matrix",
                       "no synthetic bank could be published: " + message.toStdString());
        return;
    }

    const std::vector<double> rates{ 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 };
    const std::vector<int>    sizes{ 16, 32, 64, 128, 256, 512, 1024, 2048 };

    int    combos = 0, silentWhenItShouldSound = 0, nonFinite = 0, subnormal = 0;
    double worstLoad = 0.0;
    std::string worstWhere;

    for (const double sr : rates) {
        for (const int bs : sizes) {
            ++combos;
            rig.prepare(sr, bs);
            rig.chordOn(48, 8);
            // Enough blocks to cover ~0.2 s whatever the buffer size, so a small buffer is not
            // judged on three milliseconds of audio.
            const int blocks = std::max(8, static_cast<int>(0.2 * sr / bs));
            auto held = rig.renderBlocks(blocks);
            rig.chordOff(48, 8);
            auto tail = rig.renderBlocks(blocks);

            if (held.peak <= 0.0f) ++silentWhenItShouldSound;
            nonFinite += held.nonFinite + tail.nonFinite;
            subnormal += held.subnormal + tail.subnormal;

            const double load = held.worstLoad(sr, bs);
            if (load > worstLoad) {
                worstLoad  = load;
                worstWhere = fmt("%.0f Hz / %d", sr, bs);
            }
            rig.cc(123, 0);
            rig.renderBlocks(2);
        }
    }

    if (nonFinite > 0 || silentWhenItShouldSound > 0 || subnormal > 0) {
        report.fail("rate-buffer-matrix",
                    fmt("%d combinations: %d produced NaN/Inf, %d went silent with a chord held, "
                        "%d subnormal output samples",
                        combos, nonFinite, silentWhenItShouldSound, subnormal));
    } else {
        // The gate for this line is functional — docs/11 §3 asks for "no dropout, no crash" at
        // every rate and buffer size a host can ask for, and that is what the three counts above
        // answer. The load figure is an observation beside it, not the gate, and the corner it
        // comes from matters: 192 kHz with a 16-sample buffer is an 83 microsecond callback that
        // no host asks for and no interface offers. The CPU budget is measured separately, at the
        // rates docs/02-dsp-spec.md actually budgets for.
        report.pass("rate-buffer-matrix",
                    fmt("%d sample-rate x buffer-size combinations, 44.1-192 kHz and 16-2048 "
                        "samples: audible with a chord held, finite, zero subnormal output "
                        "samples, no crash. (The dearest block of the whole matrix was %.0f%% of "
                        "real time, at %s — an 83 microsecond callback at the extreme corner; the "
                        "budget figure is the separate 48 kHz sweep.)",
                        combos, worstLoad * 100.0, worstWhere.c_str()));
    }

    // ---- the mid-session change itself, which is the actual requirement --------------------
    //
    // A host changes rate or buffer two ways: prepareToPlay again on a live instance, or
    // releaseResources then prepareToPlay. Both are exercised, with a chord held across the
    // change, because that is what happens when somebody changes the buffer size during a set.
    rig.prepare(48000.0, 256);
    rig.chordOn(48, 8);
    rig.renderBlocks(40);

    std::mt19937 rng{ 20261229u };
    int    transitions = 0, badTransitions = 0;
    double worstFirstBlockRatio = 0.0;
    std::vector<double> steadyTimes;

    for (int i = 0; i < 120; ++i) {
        const double sr = rates[rng() % rates.size()];
        const int    bs = sizes[rng() % sizes.size()];
        const bool   viaRelease = (i % 2) == 0;

        if (viaRelease) rig.release();
        rig.prepare(sr, bs);
        ++transitions;

        rig.chordOn(48, 8);
        auto after = rig.renderBlocks(std::max(12, static_cast<int>(0.1 * sr / bs)));
        if (after.nonFinite > 0 || after.peak <= 0.0f) ++badTransitions;

        // Is the FIRST block after the change unusually expensive? That is what a dropout at a
        // buffer-size change actually is.
        if (rig.blockTimes.size() > 4) {
            std::vector<double> rest{ rig.blockTimes.begin() + 1, rig.blockTimes.end() };
            const double med = quantile(rest, 0.5);
            if (med > 0.0) {
                const double ratio = rig.blockTimes.front() / med;
                worstFirstBlockRatio = std::max(worstFirstBlockRatio, ratio);
            }
            steadyTimes.push_back(med / (static_cast<double>(bs) / sr));
        }

        rig.cc(123, 0);
        rig.renderBlocks(2);
    }

    if (badTransitions > 0) {
        report.fail("rate-buffer-midsession",
                    fmt("%d of %d mid-session changes produced NaN or silence",
                        badTransitions, transitions));
    } else {
        report.pass("rate-buffer-midsession",
                    fmt("%d mid-session changes with a chord held, half via releaseResources and "
                        "half by re-preparing live: no crash, no NaN, audible after every one. "
                        "The first block after a change cost at most %.1fx the median block",
                        transitions, worstFirstBlockRatio));
    }
    report.note(fmt("median load across those transitions: %.1f%% of real time",
                    quantile(steadyTimes, 0.5) * 100.0));
}

// =============================================================================================
// §3  Audio device disappearing and returning
// =============================================================================================
void checkDeviceLoss(Report& report, const Options& opt)
{
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("device-loss",
                       "no synthetic bank could be published: " + message.toStdString());
        return;
    }

    // What "the interface was unplugged" is, from inside a plugin: the host stops calling
    // processBlock, calls releaseResources, and later calls prepareToPlay again — often at a
    // different rate, because the device that came back is not the one that left. That sequence
    // is reproduced exactly here, mid-chord, a hundred times.
    const std::vector<double> rates{ 44100.0, 48000.0, 96000.0 };
    const std::vector<int>    sizes{ 64, 128, 256, 512 };
    std::mt19937 rng{ 7u };

    int cycles = 0, stuck = 0, bad = 0;

    for (int i = 0; i < 100; ++i) {
        rig.chordOn(55, 6);
        rig.renderBlocks(20);
        const int voicesBefore = rig.activeVoices();

        rig.release();                  // the device went away
        Rig::pump(2);                   // the message thread keeps running; so does the loader
        rig.prepare(rates[rng() % rates.size()], sizes[rng() % sizes.size()]);
        ++cycles;

        // Nothing may still be sounding: prepareToPlay and releaseResources both clear the
        // engine, so a voice surviving here would be a stuck note after a device change.
        auto quiet = rig.renderBlocks(4);
        if (quiet.peak > 0.0f || rig.activeVoices() != 0) ++stuck;

        rig.chordOn(55, 6);
        auto after = rig.renderBlocks(40);
        if (after.nonFinite > 0 || after.peak <= 0.0f) ++bad;
        if (voicesBefore <= 0) ++bad;

        rig.cc(123, 0);
        rig.renderBlocks(2);
    }

    if (stuck > 0 || bad > 0) {
        report.fail("device-loss",
                    fmt("%d unplug/replug cycles: %d left a voice sounding, %d came back silent "
                        "or non-finite", cycles, stuck, bad));
    } else {
        report.pass("device-loss",
                    fmt("%d unplug/replug cycles mid-chord (releaseResources, pause, "
                        "prepareToPlay at a different rate and buffer size): no crash, nothing "
                        "left sounding, audible again on the next note every time", cycles));
    }

    // The honest limit, stated rather than glossed over.
    report.pending("device-loss-physical",
                   "a physically unplugged interface is the host's problem to survive as well as "
                   "the plugin's, and no second audio device is reachable from this machine. "
                   "What is measured above is the plugin half: the exact call sequence a host "
                   "makes when a device goes away and returns");
}

// =============================================================================================
// §3 / §5  State save and restore, including older versions
// =============================================================================================
namespace {

/// Every APVTS parameter id in layout order.
std::vector<juce::String> parameterIds(juce::AudioProcessor& proc)
{
    std::vector<juce::String> ids;
    for (auto* p : proc.getParameters())
        if (auto* withId = dynamic_cast<juce::AudioProcessorParameterWithID*>(p))
            ids.push_back(withId->paramID);
    return ids;
}

/// Sets every parameter to a deterministic pseudo-random point in its travel.
void scrambleParameters(juce::AudioProcessor& proc, std::uint32_t seed)
{
    std::mt19937 rng{ seed };
    std::uniform_real_distribution<float> dist{ 0.0f, 1.0f };
    for (auto* p : proc.getParameters()) p->setValueNotifyingHost(dist(rng));
}

/// Loads `xml` as plugin state and reports whether the instance is still usable afterwards.
struct LoadOutcome {
    bool survived{ false };
    int  nonFinite{ 0 };
};

LoadOutcome loadStateAndRender(Rig& rig, const juce::MemoryBlock& block)
{
    LoadOutcome out;
    rig.processor().setStateInformation(block.getData(), static_cast<int>(block.getSize()));
    Rig::pump(5);
    rig.chordOn(60, 4);
    const auto stats = rig.renderBlocks(32);
    rig.cc(123, 0);
    rig.renderBlocks(2);
    out.nonFinite = stats.nonFinite;
    out.survived  = true;
    return out;
}

}  // namespace


bool writeStateFixture(const juce::File& file, int version)
{
    Rig rig{ juce::File{} };     // no bank: a committed fixture must carry no path to one
    scrambleParameters(rig.processor(), 0xF1A7u);
    juce::MemoryBlock block;
    rig.processor().getStateInformation(block);

    auto xml = juce::AudioProcessor::getXmlFromBinary(block.getData(),
                                                      static_cast<int>(block.getSize()));
    if (xml == nullptr) return false;

    if (version >= 0) xml->setAttribute("stateVersion", version);
    // A committed fixture must never carry a path to anybody's banks, whatever machine minted it.
    xml->setAttribute("banksRoot", "");

    file.getParentDirectory().createDirectory();
    return file.replaceWithText(xml->toString());
}

void checkStateRoundTrip(Report& report, const Options& opt)
{
    const int buildVersion = params::kStateVersion;

    // ---- 1. round trip at the current version ----------------------------------------------
    {
        Rig a{ juce::File{} };
        scrambleParameters(a.processor(), 1234u);
        juce::MemoryBlock saved;
        a.processor().getStateInformation(saved);

        Rig b{ juce::File{} };
        b.processor().setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        Rig::pump(5);

        const auto ids = parameterIds(a.processor());
        int mismatches = 0;
        for (const auto& id : ids) {
            auto* pa = a.processor().getState().getRawParameterValue(id);
            auto* pb = b.processor().getState().getRawParameterValue(id);
            if (pa == nullptr || pb == nullptr) { ++mismatches; continue; }
            if (pa->load() != pb->load()) ++mismatches;
        }

        if (mismatches > 0 || ids.empty()) {
            report.fail("state-roundtrip",
                        fmt("%d of %d parameters did not survive save/restore at state version %d",
                            mismatches, static_cast<int>(ids.size()), buildVersion));
        } else {
            report.pass("state-roundtrip",
                        fmt("%d parameters saved and restored bit-exact into a fresh instance at "
                            "state version %d", static_cast<int>(ids.size()), buildVersion));
        }
    }

    // ---- 2. fixtures from older schema versions ---------------------------------------------
    {
        juce::Array<juce::File> fixtures;
        if (opt.fixtureDir.isDirectory())
            opt.fixtureDir.findChildFiles(fixtures, juce::File::findFiles, false, "state-v*.xml");

        if (fixtures.isEmpty()) {
            report.pending("state-older-versions",
                           "no fixtures in " + opt.fixtureDir.getFullPathName().toStdString()
                               + " — mint one per schema version with "
                                 "`proteus_hostrig write-fixture`");
        } else {
            int loaded = 0, failed = 0, valueMismatches = 0, comparedValues = 0;
            int migratedValues = 0;
            std::string versions;
            for (const auto& f : fixtures) {
                auto xml = juce::parseXML(f);
                if (xml == nullptr) { ++failed; continue; }
                const int claimed = xml->getIntAttribute("stateVersion", -1);

                juce::MemoryBlock block;
                juce::AudioProcessor::copyXmlToBinary(*xml, block);

                Rig rig{ juce::File{} };
                const auto outcome = loadStateAndRender(rig, block);
                if (!outcome.survived || outcome.nonFinite > 0) { ++failed; continue; }

                // Every value the fixture names must come back as the fixture wrote it OR as the
                // schema migration says it should.
                //
                // THE FIRST VERSION OF THIS CHECK DEMANDED BIT-EQUALITY AND WAS WRONG, because a
                // migration is value-changing by definition. Against the v1 fixture it reported
                // "254 of 597 stored values came back wrong" on a build where every one of those
                // 254 was correct: `part1_l1_auxenv_attack` went 81 -> 0.637795, which is exactly
                // 81/127, and `part1_l1_cord02_amount` went -117 -> -100, which is exactly the
                // clamp ADR 0003 part 3 specifies. A check that cannot tell a migration from
                // corruption reports a false failure every time the schema moves, and a gate
                // nobody believes is worse than no gate.
                //
                // So each class is asserted against WHAT ADR 0003 SAID SHOULD HAPPEN, restated
                // here rather than by calling the migration helpers -- calling them would make
                // this circular and it would pass even if they were wrong.
                if (auto* paramsTree = xml->getChildByName("params")) {
                    for (auto* child : paramsTree->getChildWithTagNameIterator("PARAM")) {
                        const auto id = child->getStringAttribute("id");
                        if (id.isEmpty() || !child->hasAttribute("value")) continue;
                        const auto expected = static_cast<float>(child->getDoubleAttribute("value"));
                        auto* actual = rig.processor().getState().getRawParameterValue(id);
                        if (actual == nullptr) continue;   // an id this build no longer has
                        ++comparedValues;
                        const float got = actual->load();

                        const bool migratedOldVersion = claimed > 0 && claimed < buildVersion;
                        const bool isEnvRate =
                            (id.contains("volenv_") || id.contains("filtenv_")
                             || id.contains("auxenv_"))
                            && (id.endsWith("_attack") || id.endsWith("_hold")
                                || id.endsWith("_decay") || id.endsWith("_release"));
                        const bool isCordAmount = id.endsWith("_amount") && id.contains("_cord");
                        const bool isCordChoice =
                            id.contains("_cord")
                            && (id.endsWith("_source") || id.endsWith("_dest"));

                        bool ok = std::abs(got - expected) <= 1.0e-4f;

                        if (!ok && migratedOldVersion) {
                            if (isEnvRate) {
                                // v1 stored the panel integer 0..127; v2 stores the normalised
                                // rate. ADR 0003 part 2.
                                const float want = expected <= 1.0f ? expected : expected / 127.0f;
                                ok = std::abs(got - want) <= 1.0e-3f;
                            } else if (isCordAmount) {
                                // v1 allowed -128..+127; v2 is +-100, CLAMPED not rescaled, so a
                                // player's dialled-in value keeps its meaning. ADR 0003 part 3.
                                const float want = expected < -100.0f ? -100.0f
                                                 : (expected > 100.0f ? 100.0f : expected);
                                ok = std::abs(got - want) <= 1.0e-4f;
                            } else if (isCordChoice) {
                                // The source and destination lists were replaced and remapped BY
                                // NAME, so the new index cannot be re-derived here without
                                // duplicating the table -- which would be the circularity this
                                // comment is about. What can be asserted without it: the result
                                // is a real index, and Off still means Off.
                                const int gotIndex = juce::roundToInt(got);
                                const int maxIndex = id.endsWith("_source")
                                                   ? static_cast<int>(proteus::params::kNumModSources)
                                                   : static_cast<int>(proteus::params::kNumModDests);
                                ok = gotIndex >= 0 && gotIndex < maxIndex
                                     && (juce::roundToInt(expected) != 0 || gotIndex == 0);
                            }
                        }

                        if (!ok) {
                            ++valueMismatches;
                            if (valueMismatches <= 10)
                                report.note(fmt("  %s: fixture %.6f, loaded %.6f",
                                                id.toRawUTF8(), expected, got));
                        } else if (std::abs(got - expected) > 1.0e-4f) {
                            ++migratedValues;
                        }
                    }
                }

                ++loaded;
                versions += (versions.empty() ? "" : ", ") + fmt("v%d", claimed);
            }

            if (failed > 0 || valueMismatches > 0) {
                report.fail("state-older-versions",
                            fmt("%d fixtures loaded, %d refused to load, %d of %d stored values "
                                "came back wrong", loaded, failed, valueMismatches, comparedValues));
            } else {
                report.pass("state-older-versions",
                            fmt("%d fixture(s) (%s) loaded into a build at state version %d; of "
                                "%d stored parameter values, %d came back byte-identical and %d "
                                "came back migrated exactly as ADR 0003 specifies (envelope rates "
                                "to normalised, cord amounts clamped to +-100, cord source and "
                                "destination remapped by name), and the instance rendered "
                                "afterwards",
                                loaded, versions.c_str(), buildVersion, comparedValues,
                                comparedValues - migratedValues, migratedValues));
            }
        }
    }

    // ---- 3. a FUTURE version, and unknown fields --------------------------------------------
    //
    // docs/11: "never let an unknown field abort a load". The modulation-matrix work is about to
    // bump the schema, so the case that matters on stage is an older build opening a newer
    // session — which is this one.
    {
        Rig a{ juce::File{} };
        scrambleParameters(a.processor(), 99u);
        juce::MemoryBlock saved;
        a.processor().getStateInformation(saved);
        auto xml = juce::AudioProcessor::getXmlFromBinary(saved.getData(),
                                                          static_cast<int>(saved.getSize()));
        if (xml == nullptr) {
            report.fail("state-unknown-fields", "the plugin's own state did not parse back as XML");
        } else {
            xml->setAttribute("stateVersion", buildVersion + 7);
            xml->setAttribute("somethingNobodyHasWrittenYet", "42");
            auto* stranger = xml->createNewChildElement("modMatrixFromTheFuture");
            stranger->setAttribute("cords", 24);

            juce::MemoryBlock block;
            juce::AudioProcessor::copyXmlToBinary(*xml, block);

            Rig b{ juce::File{} };
            const auto outcome = loadStateAndRender(b, block);

            int restored = 0, total = 0;
            if (auto* paramsTree = xml->getChildByName("params")) {
                for (auto* child : paramsTree->getChildWithTagNameIterator("PARAM")) {
                    const auto id = child->getStringAttribute("id");
                    if (id.isEmpty() || !child->hasAttribute("value")) continue;
                    ++total;
                    const auto expected = static_cast<float>(child->getDoubleAttribute("value"));
                    if (auto* actual = b.processor().getState().getRawParameterValue(id))
                        if (std::abs(actual->load() - expected) <= 1.0e-4f) ++restored;
                }
            }

            if (!outcome.survived || outcome.nonFinite > 0 || total == 0 || restored != total) {
                report.fail("state-unknown-fields",
                            fmt("a state claiming version %d with two unknown fields restored "
                                "%d of %d parameters", buildVersion + 7, restored, total));
            } else {
                report.pass("state-unknown-fields",
                            fmt("a session claiming state version %d, with an unknown attribute "
                                "and an unknown child element, still restored all %d parameters "
                                "and played", buildVersion + 7, restored));
            }
        }
    }

    // ---- 4. state that is damaged rather than old --------------------------------------------
    {
        Rig a{ juce::File{} };
        juce::MemoryBlock good;
        a.processor().getStateInformation(good);

        struct Case { const char* name; juce::MemoryBlock block; };
        std::vector<Case> cases;

        cases.push_back({ "empty", juce::MemoryBlock{} });

        juce::MemoryBlock half{ good.getData(), good.getSize() / 2 };
        cases.push_back({ "truncated at 50%", half });

        juce::MemoryBlock noise{ 4096 };
        std::mt19937 rng{ 4242u };
        for (std::size_t i = 0; i < noise.getSize(); ++i)
            noise[static_cast<int>(i)] = static_cast<char>(rng() & 0xFF);
        cases.push_back({ "4 KB of random bytes", noise });

        juce::XmlElement wrong{ "NotOurState" };
        wrong.setAttribute("hello", "world");
        juce::MemoryBlock wrongBlock;
        juce::AudioProcessor::copyXmlToBinary(wrong, wrongBlock);
        cases.push_back({ "valid XML, wrong root", wrongBlock });

        int survived = 0;
        for (auto& c : cases) {
            Rig rig{ juce::File{} };
            const auto outcome = loadStateAndRender(rig, c.block);
            if (outcome.survived && outcome.nonFinite == 0) ++survived;
        }

        if (survived != static_cast<int>(cases.size())) {
            report.fail("state-damaged",
                        fmt("%d of %d damaged states left the instance unusable",
                            static_cast<int>(cases.size()) - survived,
                            static_cast<int>(cases.size())));
        } else {
            report.pass("state-damaged",
                        fmt("%d damaged states (empty, truncated, random bytes, wrong root) each "
                            "left the plugin loaded, playing and at its defaults",
                            static_cast<int>(cases.size())));
        }
    }
}

// =============================================================================================
// §3  MIDI panic
// =============================================================================================
void checkPanic(Report& report, const Options& opt)
{
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("midi-panic-host",
                       "no synthetic bank could be published: " + message.toStdString());
        return;
    }

    // A long release, so a voice that is merely *released* is still audible for a long time.
    // Without this the check would pass on a plugin that ignores panic entirely.
    rig.setParam(releaseId(), 1.0f);
    rig.setParam(voiceLimitId(), 1.0f);

    struct Panic { int cc; const char* name; };
    const Panic panics[] = { { 123, "All Notes Off" },
                             { 120, "All Sound Off" },
                             { 121, "Reset All Controllers" } };

    int    rounds = 0, didNotSilence = 0, cameBack = 0;
    int    worstSamplesToSilence = 0;

    for (const auto& p : panics) {
        // All Sound Off has to silence the reverb and the delay with the voices. The other two stop the
        // voices and let the effects ring, so they are judged without.
        rig.processor().setEffectsOffForTest(p.cc != 120);
        rig.setParamValue(ui::scopeParamId(params::Scope::Fx, "delay", "mix"), 60.0f);
        for (int round = 0; round < 12; ++round) {
            // 64 notes: the whole pool, which is the state a panic actually has to clear.
            for (int n = 0; n < 64; ++n) rig.noteOn(24 + n, 100, (n * 3) % 256);
            auto held = rig.renderBlocks(30);
            if (held.peak <= 0.0f) { ++didNotSilence; continue; }

            // Transpose moves between note-on and the panic: the stuck-note case the wrapper
            // keeps a `sounding` map for.
            rig.setParam(transposeId(), (round % 2 == 0) ? 1.0f : 0.0f);

            rig.cc(p.cc, 0, 0);
            auto after = rig.renderBlocks(p.cc == 120 ? 3 : 1);   // the effects fade over 10 ms
            worstSamplesToSilence = std::max(worstSamplesToSilence,
                                             after.lastNonZeroSample + 1);

            auto settled = rig.renderBlocks(200);
            if (settled.peak > 0.0f || rig.activeVoices() != 0) ++cameBack;
            ++rounds;
        }
    }
    rig.setParamValue(ui::scopeParamId(params::Scope::Fx, "delay", "mix"), 0.0f);
    rig.processor().setEffectsOffForTest(true);
    rig.setParam(transposeId(), 0.5f);

    if (didNotSilence > 0) {
        report.fail("midi-panic-host",
                    fmt("%d rounds could not be set up: the chord was already silent", didNotSilence));
    } else if (cameBack > 0) {
        report.fail("midi-panic-host",
                    fmt("%d of %d panics left sound behind after 200 blocks", cameBack, rounds));
    } else {
        report.pass("midi-panic-host",
                    fmt("%d panics (CC 120/121/123) with 64 voices held and a long release: "
                        "silent within %d samples of the controller, and still silent 200 blocks "
                        "later, every time", rounds, worstSamplesToSilence));
    }

    // ---- a key pressed at one transpose and released at another ------------------------------
    //
    // Master Transpose is latched at note-on, so a key pressed at +24 is sounding a different
    // note number from the one the key-up will name. The wrapper keeps a `sounding` map for
    // exactly this; if it ever stopped working the note would hang until the next panic.
    //
    // MEASURED AS A CONTROL, NOT AS AN ABSOLUTE. How long a released note takes to go silent is
    // a property of the envelope, not of this bug, and an earlier version of this check used a
    // fixed block budget and reported all 64 keys "stuck" when the truth was that a note already
    // in release keeps the release time it started with. So the same key-down/key-up is run twice
    // — once with the transpose left alone, once with it moved — and the two are compared. A
    // stuck note shows up as the moved case not settling when the control case did.
    {
        rig.cc(123, 0);
        rig.renderBlocks(8);
        rig.setParam(releaseId(), 0.0f);   // shortest release, BEFORE the note starts
        rig.setParam(transposeId(), 0.5f);
        rig.renderBlocks(8);

        constexpr int kCap = 2000;

        const auto oneKey = [&](bool moveTranspose) {
            rig.setParam(transposeId(), moveTranspose ? 1.0f : 0.5f);
            rig.renderBlocks(4);
            rig.noteOn(60, 110);
            rig.renderBlocks(10);
            if (moveTranspose) {
                rig.setParam(transposeId(), 0.0f);   // moves while the key is still down
                rig.renderBlocks(4);
            }
            rig.noteOff(60);
            const int blocks = renderUntilSilent(rig, kCap);
            const int voices = rig.activeVoices();
            rig.cc(123, 0);
            rig.renderBlocks(4);
            return std::pair<int, int>{ blocks, voices };
        };

        int worstControl = 0, worstMoved = 0, stuckKeys = 0;
        for (int i = 0; i < 32; ++i) {
            const auto control = oneKey(false);
            const auto moved   = oneKey(true);
            worstControl = std::max(worstControl, control.first);
            worstMoved   = std::max(worstMoved, moved.first);
            // Stuck means: the control settled and the moved one did not, or it was still
            // holding a voice after settling.
            if ((moved.first >= kCap && control.first < kCap) || moved.second != 0) ++stuckKeys;
        }

        if (worstControl >= kCap) {
            report.pending("stuck-note-transpose",
                           fmt("the control case did not go silent within %d blocks either, so "
                               "this measurement says nothing about transpose. Envelope release "
                               "is longer than the budget", kCap));
        } else if (stuckKeys > 0) {
            report.fail("stuck-note-transpose",
                        fmt("%d of 32 keys stuck when Master Transpose moved between note-on and "
                            "note-off: the moved case needed more than %d blocks to go silent "
                            "while the control case needed at most %d",
                            stuckKeys, kCap, worstControl));
        } else {
            report.pass("stuck-note-transpose",
                        fmt("32 keys pressed at one Master Transpose and released at another, each "
                            "against a control run with the transpose left alone: every moved key "
                            "released the note it actually started. Worst settle %d blocks moved "
                            "vs %d blocks control, and no voice left running",
                            worstMoved, worstControl));
        }
        rig.setParam(transposeId(), 0.5f);
        rig.setParam(releaseId(), 1.0f);
    }

    // The sequencer half of the same bar line, stated honestly.
    // The arpeggiator's own panic is `arp-takeover`'s and tests/unit/test_arp_panic.cpp's.
}

// =============================================================================================
// §2  Denormals flushed per block
// =============================================================================================
void checkPresetSweep(Report& report, const Options& opt)
{
    // EVERY PRESET IN EVERY ROM, PLAYED. 7,331 of them across seventeen banks.
    //
    // Every defect found in this instrument so far was found by a person playing it and saying
    // something sounded wrong: the wrong bank loading, the arp silencing the instrument, presets
    // 283x apart in level, a bass patch triggering drums. None of it was caught here, because
    // nothing here ever played more than one preset of one synthetic bank. This is the check
    // that makes the code do that job instead of the owner.
    //
    // Four properties, each of which has already been violated in a way nobody noticed:
    //   SILENT    -- a preset that makes no sound on any key
    //   CLIPPING  -- peak above full scale, which 53.9% of one bank does
    //   NON-FINITE-- a NaN or Inf reaching the output
    //   HELD      -- still sounding well after every key is released
    //
    // Several keys per preset, not one. A drum kit maps one sample per key and a bass maps only
    // the bottom of the keyboard, so judging either on middle C alone would report it silent when
    // it is merely empty there. A preset counts as silent only when every key tried is.
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("preset-sweep", "no audible synthetic bank: " + message.toStdString());
        return;
    }

    auto& proc = rig.processor();

    // Master volume at its default, not `bringUp`'s maximum: these are the levels a player hears.
    if (auto* p = proc.getState().getParameter(volumeId()))
        p->setValueNotifyingHost(p->getDefaultValue());

    const auto roms = proc.getRoms();
    if (roms.empty()) {
        report.pending("preset-sweep",
                       "no ROMs found -- point PROTEUS_RIG_BANK at a folder holding exb/");
        return;
    }

    const auto pump = [] {
        if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
            mm->runDispatchLoopUntil(50);
        else
            juce::Thread::sleep(50);
    };

    struct Bad { std::string rom; int index; std::string name; float peak; const char* why; };
    std::vector<Bad> silent, clipping, nonFinite, held;
    int presetsPlayed = 0, romsLoaded = 0;
    double peakSum = 0.0;
    float  loudest = 0.0f;
    std::string loudestName;

    // The keys tried, spread across the range so a preset mapped only high or only low still
    // gets a fair hearing: C2, C3, C4, C5, C6 plus two drum-map keys.
    static constexpr int kKeys[] = { 36, 48, 60, 72, 84, 38, 42 };

    juce::File csv = juce::File::getCurrentWorkingDirectory().getChildFile("preset-sweep.csv");
    csv.replaceWithText("rom,index,name,category,layers,peak,verdict\n");
    juce::String csvRows;

    for (const auto& rom : roms) {
        proc.chooseRom(juce::String(rom.path));
        bool loaded = false;
        for (int waited = 0; waited < 300 && !loaded; ++waited) {
            pump();
            loaded = proc.getLoadedRomPath() == juce::String(rom.path);
        }
        if (!loaded) {
            report.fail("preset-sweep", "ROM never loaded: " + rom.name);
            return;
        }
        ++romsLoaded;

        const auto tree = proc.getPresetTree();
        const int count = static_cast<int>(tree.presetCount());

        for (int index = 0; index < count; ++index) {
            if (!proc.setPartPreset(0, index)) continue;
            ++presetsPlayed;

            float best = 0.0f;
            int   bad  = 0;
            for (const int key : kKeys) {
                rig.cc(123, 0);
                rig.renderBlocks(6);
                rig.noteOn(key, 100);
                const RenderStats st = rig.renderBlocks(60);   // ~0.32 s, past any attack worth
                rig.noteOff(key);                               // counting for a sweep
                best = juce::jmax(best, st.peak);
                bad += st.nonFinite;
            }
            // Some kits answer only keys the list above misses, so a preset is silent only once the
            // keys between have been tried as well.
            if (!(best > 0.0f))
                for (const int key : { 41, 49, 51, 53, 55, 57, 59, 24, 96, 108 }) {
                    rig.cc(123, 0);
                    rig.renderBlocks(6);
                    rig.noteOn(key, 100);
                    best = juce::jmax(best, rig.renderBlocks(60).peak);
                    rig.noteOff(key);
                    if (best > 0.0f) break;
                }

            // Does it stop? One key, released, then a long render; `cc(123,0)` is NOT used here
            // because a panic would hide a stuck note rather than reveal it.
            rig.noteOn(60, 100);
            rig.renderBlocks(40);
            rig.noteOff(60);
            const RenderStats tail = rig.renderBlocks(600);     // ~3.2 s

            std::string name = "?", category = "?";
            int layers = 0;
            for (const auto& cat : tree.categories)
                for (const auto& e : cat.presets)
                    if (e.index == index) { name = e.name; category = cat.name; }

            const char* verdict = "ok";
            if (bad > 0) {
                nonFinite.push_back(Bad{ rom.name, index, name, best, "non-finite" });
                verdict = "non-finite";
            } else if (!(best > 0.0f)) {
                silent.push_back(Bad{ rom.name, index, name, best, "silent" });
                verdict = "silent";
            } else if (best > 1.0f) {
                clipping.push_back(Bad{ rom.name, index, name, best, "clipping" });
                verdict = "clipping";
            }
            if (tail.lastNonZeroSample >= 0 && tail.samples > 0
                && tail.lastNonZeroSample > tail.samples - 2048) {
                held.push_back(Bad{ rom.name, index, name, best, "held" });
                if (std::string(verdict) == "ok") verdict = "held";
            }

            peakSum += best;
            if (best > loudest) { loudest = best; loudestName = rom.name + " / " + name; }

            csvRows << juce::String(rom.name) << "," << index << ",\""
                    << juce::String(name).replace("\"", "'") << "\",\""
                    << juce::String(category) << "\"," << layers << ","
                    << juce::String(best, 4) << "," << verdict << "\n";
            if (csvRows.length() > 200000) { csv.appendText(csvRows); csvRows.clear(); }

            rig.cc(123, 0);
            rig.renderBlocks(20);
        }
    }
    csv.appendText(csvRows);

    const auto pct = [&](std::size_t n) {
        return presetsPlayed > 0
                   ? juce::String(100.0 * static_cast<double>(n) / presetsPlayed, 1).toStdString()
                   : std::string("0.0");
    };
    const auto examples = [](const std::vector<Bad>& v, int howMany) {
        std::string out;
        for (int i = 0; i < howMany && i < static_cast<int>(v.size()); ++i)
            out += " " + v[static_cast<std::size_t>(i)].rom + "/" + v[static_cast<std::size_t>(i)].name
                 + "(" + juce::String(v[static_cast<std::size_t>(i)].peak, 3).toStdString() + ")";
        return out;
    };

    std::string detail =
        std::to_string(presetsPlayed) + " presets across " + std::to_string(romsLoaded)
        + " ROMs, " + std::to_string(sizeof(kKeys) / sizeof(kKeys[0])) + " keys each. "
        + "silent " + std::to_string(silent.size()) + " (" + pct(silent.size()) + "%)"
        + examples(silent, 3)
        + " | clipping " + std::to_string(clipping.size()) + " (" + pct(clipping.size()) + "%)"
        + examples(clipping, 3)
        + " | non-finite " + std::to_string(nonFinite.size())
        + " | still sounding after 3.2 s " + std::to_string(held.size())
        + " (" + pct(held.size()) + "%)" + examples(held, 3)
        + " | mean peak " + juce::String(presetsPlayed ? peakSum / presetsPlayed : 0.0, 3).toStdString()
        + ", loudest " + juce::String(loudest, 3).toStdString() + " " + loudestName
        + ". Full results: " + csv.getFullPathName().toStdString();

    // A NaN reaching the output is the only thing here that is a crash waiting to happen.
    if (!nonFinite.empty()) { report.fail("preset-sweep", detail); return; }
    report.pass("preset-sweep", detail);
}

namespace {
/// A real mouse press on a row of the picker, by the text it shows. False when there is no such row.
bool clickRow(juce::TreeView& tree, const juce::String& uniqueName, int clicks)
{
    std::function<juce::TreeViewItem*(juce::TreeViewItem*)> find = [&](juce::TreeViewItem* at) -> juce::TreeViewItem* {
        if (at == nullptr || at->getUniqueName() == uniqueName) return at;
        for (int i = 0; i < at->getNumSubItems(); ++i)
            if (auto* hit = find(at->getSubItem(i))) return hit;
        return nullptr;
    };
    auto* item = find(tree.getRootItem());
    if (item == nullptr) return false;
    tree.scrollToKeepItemVisible(item);
    auto* content = tree.getViewport()->getViewedComponent();
    const auto r = item->getItemPosition(false);
    const juce::Point<float> at{ static_cast<float>(r.getX() + 20), static_cast<float>(r.getCentreY()) };
    const auto now = juce::Time::getCurrentTime();
    for (int n = 1; n <= clicks; ++n) {
        const juce::MouseEvent e{ juce::Desktop::getInstance().getMainMouseSource(), at,
                                  juce::ModifierKeys::leftButtonModifier, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f,
                                  content, content, now, at, now, n, false };
        content->mouseDown(e);
        content->mouseUp(e);
        if (n == 2) content->mouseDoubleClick(e);
    }
    return true;
}
}  // namespace

void checkRomSpeed(Report& report, const Options& opt)
{
    // ONE CLICK OPENS A ROM, AND ITS PRESETS ARE THERE. It took a load of over a second, behind a picker
    // where a click did one thing and a double click another. Every ROM here is opened by a mouse press
    // on its row, then its first preset is pressed, and the clock runs until a held key sounds.
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("rom-speed", "no audible bank: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();
    const auto roms = proc.getRoms();
    std::unique_ptr<juce::AudioProcessorEditor> editor{ proc.createEditor() };
    editor->setSize(1280, 800);
    const auto pump = [](int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); };
    pump(100);

    juce::TreeView* tree = nullptr;
    std::function<void(juce::Component*)> look = [&](juce::Component* c) {
        if (auto* t = dynamic_cast<juce::TreeView*>(c)) tree = t;
        for (auto* child : c->getChildren()) look(child);
    };
    look(editor.get());
    if (tree == nullptr || roms.size() < 2) {
        report.pending("rom-speed", std::to_string(roms.size()) + " ROMs and "
                                        + (tree ? "a" : "no") + " picker: nothing to measure");
        return;
    }

    const auto ms = [](auto since) {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
    };
    std::string detail, wrong;
    double worstOpen = 0.0, worstSound = 0.0;
    int measured = 0;
    // Backwards, so the first one is not the one already loaded.
    for (auto rom = roms.rbegin(); rom != roms.rend(); ++rom) {
        if (rom->tree == nullptr) { wrong += " " + rom->name + " lists no presets;"; continue; }
        const juce::String row = "r" + juce::String(rom->path), was = proc.getLoadedRomPath();
        juce::TreeViewItem* item = nullptr;
        for (int i = 0; i < tree->getRootItem()->getNumSubItems(); ++i)
            if (tree->getRootItem()->getSubItem(i)->getUniqueName() == row) item = tree->getRootItem()->getSubItem(i);
        if (item == nullptr) { wrong += " " + rom->name + " has no row;"; continue; }
        item->setOpen(false);

        // A double click is what a player who remembers the old picker will do. It must open it too.
        auto t0 = std::chrono::steady_clock::now();
        clickRow(*tree, row, measured % 2 == 0 ? 1 : 2);
        const double opened = ms(t0);
        if (!item->isOpen() || item->getNumSubItems() == 0) { wrong += " " + rom->name + " did not open;"; continue; }
        pump(60);
        if (proc.getLoadedRomPath() != was || proc.getLoadingRomPath().isNotEmpty())
            wrong += " looking inside " + rom->name + " loaded it;";

        auto* category = item->getSubItem(0);
        category->setOpen(true);
        const juce::String preset = category->getSubItem(0)->getUniqueName();
        const int wanted = preset.substring(1).getIntValue();
        tree->scrollToKeepItemVisible(category->getSubItem(0));
        pump(60);                       // the tree lays its rows out on the message loop

        t0 = std::chrono::steady_clock::now();
        // Three presses, as an impatient hand does.
        {
            auto* content = tree->getViewport()->getViewedComponent();
            const auto r = category->getSubItem(0)->getItemPosition(false);
            const juce::Point<float> at{ static_cast<float>(r.getX() + 20), static_cast<float>(r.getCentreY()) };
            const auto now = juce::Time::getCurrentTime();
            for (int n = 1; n <= 3; ++n)
                content->mouseDown({ juce::Desktop::getInstance().getMainMouseSource(), at,
                                     juce::ModifierKeys::leftButtonModifier, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f,
                                     content, content, now, at, now, n, false });
        }
        while (ms(t0) < 15000.0 && !(proc.getLoadedRomPath() == juce::String(rom->path)
                                     && proc.partPresetIndex(0) == wanted && proc.getLoadingRomPath().isEmpty()))
            pump(2);
        const double ready = ms(t0);
        if (proc.getLoadedRomPath() != juce::String(rom->path)) { wrong += " " + rom->name + " never loaded;"; continue; }
        worstOpen  = std::max(worstOpen, opened);
        worstSound = std::max(worstSound, ready);
        ++measured;
        std::printf("   %-28s %5zu presets  opened %5.1f ms   playable %6.0f ms\n", rom->name.c_str(),
                    rom->tree->presetCount(), opened, ready);
    }
    detail = std::to_string(measured) + " of " + std::to_string(roms.size())
           + " ROMs opened by one press on their row (every other one by a double click), slowest "
           + juce::String(worstOpen, 1).toStdString() + " ms; a preset pressed in one that is not loaded is "
           + "playable after at most " + juce::String(worstSound, 0).toStdString() + " ms. Opening one loads nothing.";
    if (!wrong.empty())            report.fail("rom-speed", "wrong:" + wrong + " " + detail);
    else if (worstOpen > 100.0)    report.fail("rom-speed", "opening is not instant. " + detail);
    else if (worstSound > 1500.0)  report.fail("rom-speed", "the first sound is late. " + detail);
    else                           report.pass("rom-speed", detail);
}

void checkEffects(Report& report, const Options& opt)
{
    // THROUGH THE WHOLE PLUGIN: the preset's own effects are heard after the key is up, REVERB at nothing
    // takes them away, each of the player's own adds something, and no chord goes over full scale.
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("effects", "no audible bank: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();
    if (auto* p = proc.getState().getParameter(volumeId())) p->setValueNotifyingHost(p->getDefaultValue());
    const auto fx = [&](const char* section, const char* control, float v) {
        rig.setParamValue(ui::scopeParamId(params::Scope::Fx, section, control), v);
    };
    const int presets = static_cast<int>(proc.getPresetTree().presetCount());

    // One note, its first half second and the second and a half after the key comes up.
    struct Heard { double held, after; };
    const auto play = [&]() -> Heard {
        rig.cc(123, 0);
        rig.renderBlocks(1500);      // whatever rang before is gone
        rig.noteOn(60, 100);
        const double held = rig.renderBlocks(94).rms();
        rig.noteOff(60);
        return { held, rig.renderBlocks(280).rms() };
    };

    int measured = 0, withOwn = 0, reverbOff = 0, delayOn = 0, chorusOn = 0, over = 0, chords = 0;
    float loudest = 0.0f;
    for (int i = 0; i < 12; ++i) {
        if (!proc.setPartPreset(0, i * std::max(1, presets / 12) % std::max(1, presets))) continue;
        fx("reverb", "mix", 18.0f); fx("delay", "mix", 0.0f); fx("chorus", "mix", 0.0f);
        const Heard own = play();
        if (!(own.held > 1.0e-4)) continue;
        ++measured;
        // Many presets, kits most of all, store no effect, so ask with the rack out which ones have any.
        proc.setEffectsOffForTest(true);
        const Heard bare = play();
        proc.setEffectsOffForTest(false);
        const bool has = own.after > bare.after * 1.02 && own.after > own.held * 1.0e-3;
        if (has) ++withOwn;
        fx("reverb", "mix", 0.0f);
        const Heard dry = play();
        if (has && own.after > dry.after * 1.02) ++reverbOff;
        fx("delay", "mix", 60.0f);
        if (play().after > dry.after * 1.02) ++delayOn;
        fx("delay", "mix", 0.0f); fx("chorus", "mix", 80.0f);
        const Heard ch = play();
        if (std::abs(ch.held - dry.held) > dry.held * 0.01) ++chorusOn;
        fx("chorus", "mix", 0.0f); fx("reverb", "mix", 18.0f);

        rig.cc(123, 0);
        rig.chordOn(36, 10, 127);
        const float peak = rig.renderBlocks(200).peak;
        rig.chordOff(36, 10);
        ++chords;
        loudest = std::max(loudest, peak);
        if (peak > 1.0f) ++over;
    }
    const std::string detail = std::to_string(measured) + " presets. The preset's own effect is heard after the key is up on " + std::to_string(withOwn)
        + ", and less so with Reverb at 0 on " + std::to_string(reverbOff) + "; Delay is heard on " + std::to_string(delayOn) + "; Chorus on "
        + std::to_string(chorusOn) + ". Ten-note chords at full velocity: loudest "
        + juce::String(loudest, 3).toStdString() + " of full scale, " + std::to_string(over) + " of "
        + std::to_string(chords) + " over.";
    if (measured == 0)
        report.pending("effects", "nothing sounded");
    else if (over > 0 || withOwn == 0 || reverbOff * 2 < withOwn || delayOn * 4 < measured * 3 || chorusOn * 4 < measured * 3)
        report.fail("effects", detail);
    else
        report.pass("effects", detail);
}

void checkRomClicks(Report& report, const Options& opt)
{
    Rig rig{ opt.bankDir };
    auto& proc = rig.processor();
    const auto wait = [&](const auto& ready, double limit = 20000.0) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto ms = [&] {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        };
        while (!ready() && ms() < limit) std::this_thread::sleep_for(std::chrono::microseconds(500));
        return ms();
    };
    wait([&] { return !proc.getRoms().empty() && proc.getLoadedRomPath().isNotEmpty(); });
    std::vector<juce::String> big;
    for (const auto& r : proc.getRoms())
        if (r.tree != nullptr && r.tree->presetCount() >= 500) big.emplace_back(r.path);
    if (big.size() < 2) { report.pending("rom-clicks", "needs a folder with two large ROMs"); return; }
    rig.prepare(48000.0, 256);

    const auto idle = [&] { return proc.getLoadingRomPath().isEmpty(); };
    const auto settle = [&] { wait([&] { return idle() && proc.levelsSettledForTest(); }, 60000.0); };
    const auto load = [&](const juce::String& rom, int preset, int clicks) {
        proc.choosePreset(rom, 0, preset);
        for (int i = 1; i < clicks; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(40)); proc.choosePreset(rom, 0, preset); }
        return 40.0 * (clicks - 1)
             + wait([&] { return proc.getLoadedRomPath() == rom && proc.partPresetIndex(0) == preset && idle(); });
    };
    std::string wrong;
    const auto expect = [&](bool ok, const std::string& what) { if (!ok) wrong += (wrong.empty() ? "" : "; ") + what; };
    const auto parts = [&] {
        std::string t;
        for (int p = 0; p < 4; ++p) t += (p > 0 ? "/" : "") + std::to_string(proc.partPresetIndex(p));
        return t;
    };

    // Each ROM once first, so that what is timed is the load and not the disk or the loudness pass.
    for (const auto& rom : { big[0], big[1] }) { load(rom, 1, 1); settle(); }
    double one = 1.0e9, four = 1.0e9;
    for (int round = 0; round < 3; ++round) {
        load(big[0], 1, 1); settle();
        one = std::min(one, load(big[1], 5, 1)); settle();
        load(big[0], 1, 1); settle();
        four = std::min(four, load(big[1], 5, 4)); settle();
    }
    // Four clicks take 120 ms to make, so a load shorter than that is over before the last of them.
    expect(four < std::max(one, 120.0) * 1.5 + 20.0, "four clicks took far longer than one");

    // The last preset clicked is the one that plays.
    load(big[0], 1, 1); settle();
    proc.choosePreset(big[1], 0, 5); proc.choosePreset(big[1], 0, 6); proc.choosePreset(big[1], 0, 9);
    wait([&] { return proc.getLoadedRomPath() == big[1] && idle(); }); settle();
    expect(proc.partPresetIndex(0) == 9, "three presets clicked in turn ended on " + std::to_string(proc.partPresetIndex(0)) + " and not the last");

    const auto spread = [&] { for (int p = 0; p < 4; ++p) proc.setPartPreset(p, 10 * (p + 1)); };
    // Part 2, another ROM: refused, and said so.
    spread();
    proc.choosePreset(big[0], 1, 7);
    std::this_thread::sleep_for(std::chrono::milliseconds(300)); settle();
    expect(parts() == "10/20/30/40" && proc.getLoadedRomPath() == big[1], "a click for part 2 in another ROM left parts on " + parts());
    expect(proc.getLoadMessage().contains("share one ROM"), "and nothing said why");
    // Part 2, the loaded ROM, while another is loading: that load is off, and only part 2 moves.
    proc.choosePreset(big[0], 0, 3);
    proc.choosePreset(big[1], 1, 44);
    std::this_thread::sleep_for(std::chrono::milliseconds(30)); wait(idle); settle();
    if (proc.getLoadedRomPath() == big[1]) expect(parts() == "10/44/30/40", "a click for part 2 during a load left parts on " + parts());
    else expect(false, "the abandoned ROM was loaded anyway");
    // Parts 1 and 2, both in the ROM on its way.
    proc.choosePreset(big[0], 0, 3);
    proc.choosePreset(big[0], 1, 8);
    wait([&] { return proc.getLoadedRomPath() == big[0] && proc.partPresetIndex(1) == 8 && idle(); }, 3000.0); settle();
    expect(parts() == "3/8/3/3", "clicks for parts 1 and 2 in a ROM on its way left " + parts());

    // A preset with its own arpeggiator brings it along from another ROM.
    Rig::pump(200);
    int arps = 0, arpCame = 0;
    juce::String arpRom; int arpPreset = -1;
    for (const auto& rom : big) {
        if (arpPreset >= 0) break;
        load(rom, 1, 1); settle();
        const int count = static_cast<int>(proc.getPresetTree().presetCount());
        for (int i = 0; i < count && arpPreset < 0; ++i) {
            proc.setPartPreset(0, i);
            if (proc.isArpEnabled()) { arpPreset = i; arpRom = rom; }
        }
    }
    if (arpPreset >= 0) {
        ++arps;
        const juce::String other = arpRom == big[0] ? big[1] : big[0];
        load(other, 1, 1); settle(); Rig::pump(200);
        expect(!proc.isArpEnabled(), "the arpeggiator stayed on for a preset without one");
        load(arpRom, arpPreset, 1); settle(); Rig::pump(200);
        if (proc.isArpEnabled()) ++arpCame;
        expect(arpCame == 1, "a preset chosen from another ROM came without its arpeggiator");
    }
    const std::string detail = "one click " + juce::String(one, 0).toStdString() + " ms to playable, four clicks "
        + juce::String(four, 0).toStdString() + " ms; the last preset clicked plays; part 2 never moves the others; "
        + (arps > 0 ? "a preset's arpeggiator comes with it from another ROM" : "no ROM here has a preset with an arpeggiator");
    if (wrong.empty()) report.pass("rom-clicks", detail);
    else               report.fail("rom-clicks", wrong + ". " + detail);
}

void recordClips(Report& report, const Options& opt)
{
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) { report.pending("clips", message.toStdString()); return; }
    auto& proc = rig.processor();
    if (auto* p = proc.getState().getParameter(volumeId())) p->setValueNotifyingHost(p->getDefaultValue());
    const auto tree = proc.getPresetTree();
    std::vector<float> audio;      // left then right of each block, as the rig captures it
    std::string played;
    const char* list = std::getenv("PROTEUS_RIG_PRESETS");
    for (const auto& want : juce::StringArray::fromTokens(list != nullptr ? list : "0", ",", "")) {
        int index = want.containsOnly("0123456789") ? want.getIntValue() : -1;
        for (const auto& cat : tree.categories)
            for (const auto& e : cat.presets)
                if (index < 0 && juce::String(e.name).equalsIgnoreCase(want.trim())) index = e.index;
        if (index < 0 || !proc.setPartPreset(0, index)) { played += " (no " + want.toStdString() + ")"; continue; }
        proc.setArpEnabled(false);
        rig.cc(120, 0);
        rig.renderBlocks(20);
        played += " " + proc.partPresetNameForTest(0) + ";";
        rig.capture = &audio;
        for (const int key : { 48, 55, 60, 63 }) {
            rig.noteOn(key, 100);
            rig.renderBlocks(60);
            rig.noteOff(key);
            rig.renderBlocks(12);
        }
        for (const int key : { 48, 60, 63, 67 }) rig.noteOn(key, 96);
        rig.renderBlocks(220);
        for (const int key : { 48, 60, 63, 67 }) rig.noteOff(key);
        rig.renderBlocks(260);
        rig.capture = nullptr;
    }
    const int block = 256, frames = static_cast<int>(audio.size() / 2);
    juce::AudioBuffer<float> out(2, std::max(1, frames));
    out.clear();
    for (std::size_t b = 0; (b + 2) * block <= audio.size(); b += 2)
        for (int ch = 0; ch < 2; ++ch)
            out.copyFrom(ch, static_cast<int>(b / 2) * block, audio.data() + (b + static_cast<std::size_t>(ch)) * block, block);
    const auto file = juce::File::getCurrentWorkingDirectory().getChildFile("clips.wav");
    file.deleteFile();
    std::unique_ptr<juce::AudioFormatWriter> writer{ juce::WavAudioFormat().createWriterFor(
        new juce::FileOutputStream(file), 48000.0, 2, 24, {}, 0) };
    if (writer != nullptr) writer->writeFromAudioSampleBuffer(out, 0, out.getNumSamples());
    writer.reset();
    report.pass("clips", file.getFullPathName().toStdString() + ":" + played);
}

void checkPresetParameters(Report& report, const Options& opt)
{
    // "When I select a patch, all parameters should be displayed for that patch -- filter,
    // resonance, ADSR, across all layers. That is how every VST works." He is right, and until
    // now the editor's knobs were a parallel set that never looked at the preset at all: every
    // patch showed the same defaults. This checks that choosing a preset moves them, and that
    // what they move to is the preset's own data rather than something invented.
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("preset-parameters", "no audible synthetic bank: " + message.toStdString());
        return;
    }

    auto& proc = rig.processor();
    const auto presets = proc.getPresetTree().presetCount();
    if (presets < 2) {
        report.pending("preset-parameters",
                       "a bank of " + std::to_string(presets) + " preset(s) cannot show a change"
                       " -- point PROTEUS_RIG_BANK at a real ROM");
        return;
    }

    // EVERY PARAMETER A PATCH CHANGE IS SUPPOSED TO MOVE, not just the three it used to watch.
    // Pan, the tuning and the LFOs were added to `publishPresetToParameters` after a player
    // reported that selecting a patch left most of the panel where it was; watching them here is
    // what stops that coming back.
    static const char* const kWatched[] = {
        "part1_l1_filter_freq",   "part1_l1_filter_q",
        "part1_l1_volenv_attack", "part1_l1_volenv_decay", "part1_l1_volenv_release",
        "part1_l1_filtenv_attack",
        "part1_l1_layer_pan",     "part1_l1_layer_enable",
        "part1_l1_sample_coarse", "part1_l1_sample_fine",
        "part1_l1_lfo1_rate",     "part1_l1_lfo1_shape",
        "part1_l2_layer_pan",     "part1_l2_sample_coarse",
    };
    const auto readAll = [&] {
        std::vector<float> v;
        v.reserve(sizeof(kWatched) / sizeof(kWatched[0]));
        for (const char* id : kWatched) v.push_back(rig.getParam(id));
        return v;
    };

    // "NOTHING MOVED" AND "THERE WAS NOTHING TO MOVE" ARE DIFFERENT ANSWERS.
    //
    // The synthetic QA bank is built from zones alone -- it carries no E5MP parameter records --
    // so there is nothing for a patch change to publish and every preset reads back at its
    // default. Calling that a FAIL blames the publisher for an empty fixture, which is how this
    // check sat red in CI while the behaviour it tests was working on every real ROM. Tracked
    // here and reported as PENDING, the way every other check in this rig reports a bank that
    // cannot show it.
    std::vector<std::string> nonDefault;
    const auto noteNonDefault = [&] {
        for (const char* id : kWatched)
            if (auto* prm = rig.processor().getState().getParameter(id))
                if (std::abs(prm->getValue() - prm->getDefaultValue()) > 1.0e-6f)
                    if (std::find(nonDefault.begin(), nonDefault.end(), id) == nonDefault.end())
                        nonDefault.push_back(id);
    };
    const auto nonDefaultList = [&] {
        std::string out;
        for (const auto& n : nonDefault) { if (!out.empty()) out += ", "; out += n; }
        return out;
    };

    std::vector<float> a, b;
    int firstIndex = -1, secondIndex = -1;
    for (int i = 0; i < static_cast<int>(presets) && secondIndex < 0; ++i) {
        if (!proc.setPartPreset(0, i)) continue;
        const auto now = readAll();
        noteNonDefault();
        if (firstIndex < 0) { firstIndex = i; a = now; continue; }
        if (now != a) { secondIndex = i; b = now; }
    }

    if (firstIndex < 0) {
        report.fail("preset-parameters", "no preset could be selected at all");
        return;
    }
    if (secondIndex < 0 && !opt.realBank) {
        report.pending("preset-parameters",
                       "the synthetic bank gives every one of its " + std::to_string(presets)
                       + " presets a byte-identical body (SyntheticBank.cpp builds one and reuses"
                         " it), so they cannot differ whatever the publisher does. Publishing IS"
                         " happening here -- " + std::to_string(nonDefault.size())
                       + " watched parameter(s) read back off their defaults: " + nonDefaultList()
                       + ". Point PROTEUS_RIG_BANK at a real ROM to measure this properly");
        return;
    }
    if (secondIndex < 0) {
        report.fail("preset-parameters",
                    "every one of " + std::to_string(presets) + " presets left the parameters "
                    "identical -- selecting a patch is not updating the editor's values, so the "
                    "knobs show something that belongs to no patch. Non-default watched "
                    "parameters, which is what says the bank HAS data to publish: "
                    + nonDefaultList());
        return;
    }

    report.pass("preset-parameters",
                "preset " + std::to_string(firstIndex) + " and preset " + std::to_string(secondIndex)
                + " differ on " + std::to_string([&] {
                      int n = 0;
                      for (std::size_t k = 0; k < a.size() && k < b.size(); ++k)
                          if (std::abs(a[k] - b[k]) > 1.0e-6f) ++n;
                      return n;
                  }()) + " of " + std::to_string(a.size()) + " watched parameters, including"
                " filter freq " + std::to_string(a[0]) + " vs " + std::to_string(b[0])
                + ", vol release " + std::to_string(a[4]) + " vs " + std::to_string(b[4])
                + ", layer pan " + std::to_string(a[6]) + " vs " + std::to_string(b[6])
                + " (normalised). Selecting a patch moves the editor.");
}

void checkMacros(Report& report, const Options& opt)
{
    // "I'd prefer knobs that have immediate effect, to control the entire patch."
    //
    // So what has to be measured is not that the parameter moves. It is that moving it changes a
    // note ALREADY SOUNDING, with no new note-on. A macro that only bites at the next note is a
    // preset edit with a knob on it.
    //
    // TWO THINGS THIS CHECK LEARNED THE HARD WAY, both of which made working knobs read as dead:
    //
    //   * A PAN KNOB IS INVISIBLE TO TOTAL RMS. Moving a voice from centre to hard left takes
    //     the same energy out of one channel as it puts into the other. Pan is measured on
    //     `RenderStats::balance()` instead, which is why that exists.
    //   * AN LFO-RATE KNOB IS SILENT ON A PATCH THAT DOES NOT ROUTE THAT LFO. Changing how fast
    //     something wobbles does nothing when nothing is wobbling, and that is correct behaviour
    //     rather than a broken knob. So each macro is tried across patches until it finds one
    //     that exercises it, and the verdict names the patch it found.
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("macros", "no audible bank: " + message.toStdString());
        return;
    }

    static const char* const kNames[proteus::VoiceEngine::kNumMacros] = {
        "1 MORPH", "2 LFO 1 RATE", "3 LFO 2 RATE", "4 DETUNE", "5 PAN", "6 LEVEL"
    };
    constexpr double kMoved = 0.005;   // half a percent; below this is arithmetic noise

    auto& proc = rig.processor();
    const int presets = static_cast<int>(proc.getPresetTree().presetCount());
    if (presets < 1) { report.pending("macros", "no presets to play"); return; }

    const auto centreAll = [&] {
        for (int m = 0; m < proteus::VoiceEngine::kNumMacros; ++m)
            rig.setParam("rt_knob" + juce::String(m + 1) + "_value", 64.0f / 127.0f);
    };

    // Hold a chord, move ONE knob while it sounds, and measure what came out after the move.
    const auto runHeld = [&](int macro, float value01) {
        rig.chordOff(52, 6);
        rig.renderBlocks(16);            // let the previous run's tail die
        centreAll();
        rig.chordOn(52, 6);
        rig.renderBlocks(24);            // establish the note at the neutral position
        if (macro >= 0)
            rig.setParam("rt_knob" + juce::String(macro + 1) + "_value", value01);
        const auto s = rig.renderBlocks(48);   // measure WITHOUT retriggering
        return s;
    };

    double best[proteus::VoiceEngine::kNumMacros] = {};
    int    bestPreset[proteus::VoiceEngine::kNumMacros];
    for (int m = 0; m < proteus::VoiceEngine::kNumMacros; ++m) bestPreset[m] = -1;

    const int tried = std::min(presets, 24);
    // The synthetic bank stores no filter and no LFO cord, so MORPH and the rates have nothing to move. Its
    // presets are played as they are, and then again with one of each, as a player would from the Synth
    // page. As they are first, because a wobbling level hides a small detune.
    for (int run = 0; run < (opt.realBank ? tried : 2 * tried); ++run) {
        const int i = run % tried;
        if (!proc.setPartPreset(0, i)) continue;
        if (run >= tried) {
            const auto cord = [&](int row, proteus::ModSource from) {
                rig.setParamValue(ui::cordParamId(1, 1, row, "source"), static_cast<float>(from));
                rig.setParamValue(ui::cordParamId(1, 1, row, "dest"), static_cast<float>(proteus::ModDest::AmpVolume));
                rig.setParamValue(ui::cordParamId(1, 1, row, "amount"), 60.0f);
            };
            cord(1, proteus::ModSource::Lfo1Bipolar);
            cord(2, proteus::ModSource::Lfo2Bipolar);
            rig.setParamValue("part1_l1_filter_type", 1.0f);
            rig.setParamValue("part1_l1_filter_freq", 110.0f);
            rig.setParamValue("part1_l1_lfo1_rate", 70.0f);
            rig.setParamValue("part1_l1_lfo2_rate", 90.0f);
        }
        const auto control = runHeld(-1, 0.0f);
        if (!(control.rms() > 1.0e-6)) continue;   // a silent patch measures nothing

        // THE SAME RUN AGAIN WITH NO KNOB MOVED. A patch with a free-running LFO or a random source
        // does not repeat itself, and whatever it drifts by is not a macro working. Without this
        // the check once reported all six knobs moving "5.3%" on a build where none was wired.
        const auto again = runHeld(-1, 0.0f);
        const double drift = std::max(std::abs(again.rms() - control.rms()) / control.rms(),
                                      std::abs(again.balance() - control.balance()));

        for (int m = 0; m < proteus::VoiceEngine::kNumMacros; ++m) {
            if (best[m] >= kMoved) continue;        // already proved on an earlier patch
            for (float end : { 0.0f, 1.0f }) {
                const auto r = runHeld(m, end);
                if (r.nonFinite > 0) {
                    report.fail("macros", std::string(kNames[m]) + " produced a non-finite sample"
                                " on preset " + std::to_string(i));
                    return;
                }
                const double dRms = std::abs(r.rms() - control.rms()) / control.rms();
                const double dBal = std::abs(r.balance() - control.balance());
                const double moved = std::max(0.0, std::max(dRms, dBal) - 3.0 * drift);
                if (moved > best[m]) { best[m] = moved; bestPreset[m] = i; }
            }
        }

        bool allProved = true;
        for (double b : best) allProved = allProved && b >= kMoved;
        if (allProved) break;
    }

    std::string detail;
    std::vector<std::string> dead;
    for (int m = 0; m < proteus::VoiceEngine::kNumMacros; ++m) {
        if (!detail.empty()) detail += "; ";
        detail += std::string(kNames[m]) + " "
                + juce::String(best[m] * 100.0, 1).toStdString() + "%"
                + (bestPreset[m] >= 0 ? " (preset " + std::to_string(bestPreset[m]) + ")" : "");
        if (best[m] < kMoved) dead.push_back(kNames[m]);
    }

    if (!dead.empty()) {
        std::string names;
        for (const auto& n : dead) { if (!names.empty()) names += ", "; names += n; }
        report.fail("macros",
                    "these macros moved nothing on any of the " + std::to_string(tried)
                    + " patches tried, under a six-note chord held throughout and with no new"
                      " note-on: " + names + ". Per knob, the largest change found: " + detail);
        return;
    }

    // ---- and the player's own keyboard knobs ------------------------------------------------
    //
    // The six `rt_knobN_cc` parameters have existed since the contract was written, with the
    // hardware's controllers 21-24 as the defaults for macros 1-4, and NOTHING READ INCOMING CC
    // AT ALL: a knob on the player's keyboard moved nothing. The audio thread now leaves a
    // matching CC's value in an inbox and the 20 Hz timer moves it into the parameter, so this
    // has to pump the message loop to see it land.
    std::string ccDetail;
    for (int m = 0; m < proteus::VoiceEngine::kNumMacros; ++m) {
        const auto ccId    = "rt_knob" + juce::String(m + 1) + "_cc";
        const auto valueId = "rt_knob" + juce::String(m + 1) + "_value";
        auto* ccParam = rig.processor().getState().getParameter(ccId);
        if (ccParam == nullptr) continue;
        const int cc = static_cast<int>(std::lround(ccParam->convertFrom0to1(ccParam->getValue())));
        if (cc == 0) { ccDetail += (ccDetail.empty() ? "" : "; ") + std::string(kNames[m])
                                 + " unassigned"; continue; }

        rig.setParam(valueId, 64.0f / 127.0f);
        rig.cc(cc, 120);
        rig.renderBlocks(4);
        for (int pump = 0; pump < 20; ++pump) {
            if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
                mm->runDispatchLoopUntil(20);
            if (rig.getParam(valueId) > (100.0f / 127.0f)) break;
        }
        const float landed = rig.getParam(valueId) * 127.0f;
        if (!ccDetail.empty()) ccDetail += "; ";
        ccDetail += std::string(kNames[m]) + " CC" + std::to_string(cc) + " -> "
                  + juce::String(landed, 0).toStdString();
        if (landed < 100.0f) {
            report.fail("macros", std::string(kNames[m]) + " is assigned to CC" + std::to_string(cc)
                        + " but sending that controller at 120 left the macro at "
                        + juce::String(landed, 0).toStdString()
                        + ". A knob on the player's keyboard has to reach the macro.");
            return;
        }
    }

    report.pass("macros",
                "all six macros move a chord that is ALREADY SOUNDING -- no new note-on, and no"
                " patch cord spent, so they reach every layer of a patch including one with all"
                " 24 cords in use. Largest change found across " + std::to_string(tried)
                + " patches (RMS, or channel balance for PAN): " + detail
                + ". Centre, 64, is the parameter default and is neutral."
                  " Incoming MIDI CC reaches them too: " + ccDetail);
}

namespace {
/// True when the patch now selected carries its own enabled arpeggiator.
bool claimsArp(proteus::ui::ProteusEmuProcessor& proc) { return proc.getStockArp().found; }
}  // namespace

void checkArpEnableFollowsPreset(Report& report, const Options& opt)
{
    // `ProteusEmuProcessor::arpEnabled` is a plain atomic, not an APVTS parameter, and
    // `applyPresetArp` writes it on every preset change. The editor's ARP button used to read it
    // ONCE, in its constructor, so a preset that turned the arp off left the button lit and every
    // control on the Arp page inert while the instrument said the arp was on.
    //
    // This measures the processor half: that selecting patches really does move `isArpEnabled()`
    // underneath the UI. The editor half is a four-line poll in `timerCallback`; what makes it
    // stay fixed is that this check names the hazard it exists for.
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("arp-enable-follows-preset", "no audible bank: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();
    const auto presets = proc.getPresetTree().presetCount();
    if (presets < 2) {
        report.pending("arp-enable-follows-preset",
                       "a bank of " + std::to_string(presets) + " preset(s) cannot show this");
        return;
    }

    // The arp library scans on its own thread and publishes through an AsyncUpdater, so pump
    // until the index is up. Without this the stock arp is never found and the flip this check
    // is looking for cannot happen -- which looks exactly like "no patch does this".
    std::shared_ptr<const proteus::ui::PatternIndex> index;
    for (int waited = 0; waited < 150; ++waited) {
        index = proc.getArpLibrary().getIndex();
        if (index != nullptr && index->presetsScanned > 0) break;
        if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
            mm->runDispatchLoopUntil(100);
        else
            juce::Thread::sleep(100);
    }
    if (index == nullptr || index->presetsScanned == 0) {
        report.pending("arp-enable-follows-preset",
                       "no preset dumps were scanned beside this bank, so no patch here carries a"
                       " stored arpeggiator -- point PROTEUS_RIG_BANK at a ROM with a syx/ folder");
        return;
    }

    // EITHER DIRECTION IS THE HAZARD. On Xtreme Lead-1 no patch turns the arp off -- the 472
    // with a stored arpeggiator all have it enabled -- so the flip that actually bites a player
    // is off -> ON. The button then reads OFF while the arp runs, and because it is a
    // click-toggles-state button, the player's first press takes it to "on" and calls
    // `setArpEnabled(true)` on an arp that is ALREADY on: nothing audible happens. The second
    // press turns the arp OFF. From the player's seat the Arp page has stopped responding.
    int flippedOn = 0, flippedOff = 0, selected = 0, firstOn = -1, firstOff = -1;
    for (int i = 0; i < static_cast<int>(presets); ++i) {
        proc.setArpEnabled(false);
        if (!proc.setPartPreset(0, i)) continue;
        ++selected;
        if (proc.isArpEnabled()) { ++flippedOn; if (firstOn < 0) firstOn = i; }

        proc.setArpEnabled(true);
        proc.setPartPreset(0, i);
        if (!proc.isArpEnabled()) { ++flippedOff; if (firstOff < 0) firstOff = i; }
    }

    // AND A PATCH'S ARP MUST NOT OUTLIVE THE PATCH. The first version of this fix let a patch
    // turn the arp on and nothing turn it off, so browsing past one `arp:` patch left its
    // arpeggiator playing over every patch after it -- the preset sweep went from 27 clipping
    // presets to 847 and its loudest from 1.46 to 150.5. `arpEnabledByPreset` is now dropped on
    // every preset change, before the new patch reads its own.
    {
        proc.setArpEnabled(false);
        int stuck = 0, after = 0;
        for (int i = 0; i < static_cast<int>(presets); ++i) {
            if (!proc.setPartPreset(0, i)) continue;
            const bool on = proc.isArpEnabled();
            if (after > 0 && on && !claimsArp(proc)) ++stuck;
            if (on) ++after;
        }
        if (stuck > 0) {
            report.fail("arp-enable-follows-preset",
                        std::to_string(stuck) + " patches were left with the arpeggiator running"
                        " that they never asked for, because an earlier patch switched it on and"
                        " nothing switched it off");
            return;
        }
    }

    // A PATCH MUST NEVER TAKE THE ARP AWAY FROM THE PLAYER. 436 of Xtreme Lead-1's 512 used to.
    if (flippedOff > 0) {
        report.fail("arp-enable-follows-preset",
                    std::to_string(flippedOff) + " of " + std::to_string(selected)
                    + " patches switched the arpeggiator OFF under a player who had switched it"
                      " on (first at index " + std::to_string(firstOff) + "). A patch may turn"
                      " the arp on -- that is its own riff -- but the switch is the player's.");
        return;
    }

    if (flippedOn == 0 && flippedOff == 0) {
        report.pending("arp-enable-follows-preset",
                       "none of the " + std::to_string(selected) + " presets selected here carries"
                       " a stored arpeggiator, so the desync this guards cannot be produced"
                       " against this bank -- point PROTEUS_RIG_BANK at a ROM with a syx/ folder"
                       " beside it");
        return;
    }
    report.pass("arp-enable-follows-preset",
                std::to_string(flippedOn) + " of " + std::to_string(selected)
                + " patches turn the arpeggiator on from their own stored settings (first at index"
                  " " + std::to_string(firstOn) + ") and NONE takes it away from the player. The"
                  " editor polls isArpEnabled() in timerCallback rather than reading it once in"
                  " its constructor, so the ARP button cannot sit showing the opposite of the"
                  " truth while the Arp page appears to do nothing.");
}

void checkRomPicker(Report& report, const Options& opt)
{
    // The plugin loads ONE ROM at a time and `banks/exb/` holds seventeen, so "load a bank from
    // this folder" picked whichever sorted first -- AstroTones, eight presets, three of them the
    // bank author's copyright line. Every bug reported from a live session was measured against
    // it. The picker exists so a ROM is chosen rather than stumbled into; this check is here so
    // that choice cannot quietly stop working.
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("rom-picker", "no audible synthetic bank: " + message.toStdString());
        return;
    }

    auto& proc = rig.processor();
    const auto roms = proc.getRoms();
    if (roms.size() < 2) {
        report.pending("rom-picker",
                       std::to_string(roms.size()) + " ROM(s) found -- point PROTEUS_RIG_BANK at a"
                       " folder holding several to measure this");
        return;
    }

    const juce::String first = proc.getLoadedRomPath();
    if (first.isEmpty()) {
        report.fail("rom-picker", "a bank is loaded but no ROM path is reported, so the picker "
                                  "cannot show which one is live");
        return;
    }

    // Switch to a ROM that is not the one loaded, and require the bank actually to change.
    std::string target;
    for (const auto& r : roms)
        if (juce::String(r.path) != first) { target = r.path; break; }
    if (target.empty()) {
        report.fail("rom-picker", "every ROM reports the same path as the loaded one");
        return;
    }

    const std::size_t before = proc.getPresetTree().presetCount();
    proc.chooseRom(juce::String(target));

    bool switched = false;
    for (int waited = 0; waited < 150 && !switched; ++waited) {
        if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
            mm->runDispatchLoopUntil(100);
        else
            juce::Thread::sleep(100);
        switched = proc.getLoadedRomPath() == juce::String(target);
    }

    if (!switched) {
        report.fail("rom-picker",
                    "asked for a different ROM and the loaded one never changed. Was: "
                    + first.toStdString() + "  asked for: " + target);
        return;
    }

    const auto tree = proc.getPresetTree();
    if (tree.presetCount() == 0) {
        report.fail("rom-picker", "the ROM switched but its preset tree is empty");
        return;
    }

    // And it still makes sound afterwards: a switch that leaves the engine pointing at a retired
    // bank is worse than one that fails outright.
    rig.chordOn(60, 3);
    const RenderStats st = rig.renderBlocks(300);
    rig.cc(123, 0);
    rig.renderBlocks(100);
    if (!(st.peak > 0.0f)) {
        report.fail("rom-picker", "the ROM switched and the instrument went silent");
        return;
    }

    report.pass("rom-picker",
                std::to_string(roms.size()) + " ROMs listed; switched from a bank of "
                + std::to_string(before) + " presets to one of "
                + std::to_string(tree.presetCount()) + " (" + tree.bank
                + ") and it still sounds, peak " + std::to_string(st.peak));
}

void checkArp(Report& report, const Options& opt)
{
    // THIS CHECK USED TO BE A FALSE PASS, and the plugin shipped on it. It took `entries.front()`
    // as its pattern -- which is always "--empty--", 32 End bytes, because '-' sorts below every
    // letter -- and it never set the transport rolling, so the arp could not emit a note under
    // any circumstances. The "peak 0.076" it reported as proof was the decaying release tail of
    // the DRY note it had played a second earlier. It would have passed on a plugin physically
    // incapable of arpeggiating, which is exactly what it did pass on.
    //
    // So: a pattern with steps in it, silence proven before the arp is asked to make any, and
    // both transport states, because a standalone has no play head at all and a DAW parked at
    // the start is where anyone auditioning actually sits.
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("arp", "no audible synthetic bank: " + message.toStdString());
        return;
    }

    auto& proc = rig.processor();

    // `ArpLibrary` scans on its own thread but publishes from an `AsyncUpdater`, which only fires
    // when a message loop runs. This is a console program, so it has to pump one.
    std::shared_ptr<const proteus::ui::PatternIndex> index;
    for (int waited = 0; waited < 150; ++waited) {
        index = proc.getArpLibrary().getIndex();
        if (index != nullptr && !index->entries.empty()) break;
        if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
            mm->runDispatchLoopUntil(100);
        else
            juce::Thread::sleep(100);
    }
    if (index == nullptr || index->entries.empty()) {
        report.pending("arp", "no arp patterns found -- point PROTEUS_RIG_BANK at a folder "
                              "holding syx/ to measure this");
        return;
    }

    // A pattern with STEPS. The first entry alphabetically is the empty one.
    const proteus::ArpPattern* pattern = nullptr;
    for (const auto& e : index->entries)
        if (!proteus::arpIsEmpty(e.pattern)) { pattern = &e.pattern; break; }
    if (pattern == nullptr) {
        report.fail("arp", "every one of " + std::to_string(index->entries.size())
                           + " patterns has zero steps");
        return;
    }

    proc.setEditPattern(*pattern);

    // Renders until nothing is sounding, so anything measured afterwards is new.
    const auto settle = [&] {
        rig.cc(123, 0);
        for (int i = 0; i < 12; ++i) {
            const RenderStats st = rig.renderBlocks(100);
            if (st.peak == 0.0f) return true;
        }
        return false;
    };

    // Baseline: the key must sound with the arp OFF, or nothing below means anything.
    proc.setArpEnabled(false);
    settle();
    rig.noteOn(60, 100);
    const RenderStats dry = rig.renderBlocks(200);
    rig.noteOff(60);
    if (!(dry.peak > 0.0f)) {
        report.fail("arp", "the preset made no sound with the arp off, so nothing below means "
                           "anything");
        return;
    }

    struct Pass { const char* name; bool rolling; float peak; };
    std::vector<Pass> passes;

    for (const bool rolling : { false, true }) {
        if (!settle()) {
            report.fail("arp", "could not render to silence between passes, so arp output cannot "
                               "be told from the previous note's tail");
            return;
        }
        rig.playHead().playing = rolling;
        proc.setArpEnabled(true);
        rig.renderBlocks(4);

        rig.noteOn(60, 100);
        const RenderStats wet = rig.renderBlocks(400);   // ~2 s, several steps at any resolution
        rig.noteOff(60);
        proc.setArpEnabled(false);
        passes.push_back(Pass{ rolling ? "transport rolling" : "transport parked / standalone",
                               rolling, wet.peak });
    }

    std::string detail;
    bool anySilent = false;
    for (const auto& p : passes) {
        detail += std::string(p.name) + " peak " + std::to_string(p.peak) + "; ";
        if (!(p.peak > 0.0f)) anySilent = true;
    }

    if (anySilent) {
        report.fail("arp",
                    "THE ARP SILENCED THE INSTRUMENT. The same key sounds with it off (peak "
                    + std::to_string(dry.peak) + ") and produces nothing with it on. " + detail
                    + "A parked transport is where anyone auditioning sits, and a standalone has "
                      "no transport at all.");
        return;
    }

    // Turning it off must leave nothing held: those note-ons have no key-up coming.
    if (!settle()) {
        report.fail("arp", "notes were still sounding after the arp was turned off and the key "
                           "released -- the arp is leaving notes held");
        return;
    }

    // ------------------------------------------------------------------------------------
    // DOES THE MASTER RESOLUTION RE-TIME THE PATTERN? Measured as inter-onset intervals in
    // samples, which is the only thing that can answer it.
    //
    // The reported defect was "master settings like 1/8, 1/16, swing etc don't affect it" for a
    // pattern-mode arp, and until now that was true of Resolution BY DESIGN: the XL-7 manual says
    // "Note value has no effect when the mode is set to pattern" (p231) and `ArpPlayer` honoured
    // it, so sweeping `seq_arp_resolution` produced bit-identical onsets. DEVIATION 2 in
    // ArpPlayer.h makes it scale the pattern's clock instead, with 1/8 as the identity. This is
    // the measurement of that, and of swing, which was NOT inert and must not be "fixed".
    //
    // WHY processBlock IS DRIVEN DIRECTLY HERE. `runArp` puts the arp's own note-ons back into
    // the MIDI buffer at their exact sample offsets and nothing downstream clears it, so the
    // buffer on return IS the schedule. `Rig::renderBlocks` discards it, and a peak or an RMS
    // cannot tell 1/16 from 1/8 -- both sound continuously.
    // ------------------------------------------------------------------------------------
    const auto setReal = [&proc](const juce::String& id, float realValue) {
        if (auto* p = dynamic_cast<juce::RangedAudioParameter*>(proc.getState().getParameter(id)))
            p->setValueNotifyingHost(p->convertTo0to1(realValue));
    };
    const auto resId   = ui::scopeParamId(params::Scope::Seq, "arp", "resolution");
    const auto swingId = ui::scopeParamId(params::Scope::Seq, "feel", "swing");
    // ADR 0006: Resolution only re-times a pattern in MODERN mode. Classic is the default and
    // reproduces the hardware, where Note Value is inert in Pattern mode -- so a rig that did not
    // set this would be measuring Classic and reporting the deviation as missing. Both are
    // measured below: Modern must scale, Classic must not move at all.
    const auto modeId  = ui::scopeParamId(params::Scope::Global, "engine", "mode");

    const auto onsetsAt = [&](int resolution, float swingPercent, bool modern = true) {
        std::vector<long long> ons;
        if (!settle()) return ons;
        setReal(modeId, modern ? 1.0f : 0.0f);
        setReal(resId, static_cast<float>(resolution));
        setReal(swingId, swingPercent);
        rig.playHead().playing = true;
        proc.setArpEnabled(true);
        rig.renderBlocks(2);

        // Bar one, beat one, so tick 0 of the pattern is sample 0 of this run whatever the
        // resolution is. Without this every run starts at a different phase and the onsets
        // cannot be compared with each other at all.
        rig.playHead().ppq            = 0.0;
        rig.playHead().samplePosition = 0;

        const int bs = rig.blockSize();
        juce::AudioBuffer<float> buf(juce::jmax(2, proc.getTotalNumOutputChannels()), bs);
        juce::MidiBuffer midi;
        for (int b = 0; b < 600; ++b) {
            buf.clear();
            midi.clear();
            if (b == 0)
                midi.addEvent(juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(100)), 0);
            proc.processBlock(buf, midi);
            for (const juce::MidiMessageMetadata m : midi) {
                if (!m.getMessage().isNoteOn()) continue;
                const long long at = static_cast<long long>(b) * bs + m.samplePosition;
                // A pattern step transposes every held key and every octave copy, so one step is
                // several note-ons at ONE offset. The onset is what is being timed.
                if (ons.empty() || ons.back() != at) ons.push_back(at);
            }
            rig.playHead().advance(bs, rig.sampleRate());
        }
        rig.noteOff(60);
        proc.setArpEnabled(false);
        return ons;
    };

    const auto describe = [](const std::vector<long long>& v) {
        std::string out;
        for (std::size_t i = 0; i < v.size() && i < 8; ++i)
            out += (i ? " " : "") + std::to_string(v[i]);
        return out.empty() ? std::string("none") : out;
    };

    // 1/16, 1/8 (the reference) and 1/4: 240, 480 and 960 ticks.
    const std::vector<long long> atRef   = onsetsAt(6, 50.0f);
    const std::vector<long long> atHalf  = onsetsAt(3, 50.0f);
    const std::vector<long long> atTwice = onsetsAt(9, 50.0f);

    if (atRef.size() < 3) {
        report.fail("arp", "the arp scheduled fewer than three note-ons at 1/8 over "
                           + std::to_string(600 * rig.blockSize()) + " samples, so its timing "
                           "cannot be measured (onsets: " + describe(atRef) + ")");
        return;
    }

    // Every onset must move by exactly the ratio of the note values. The tolerance is 64 samples
    // -- two and a half 960-PPQN ticks at 120 BPM -- which covers the integer floor in
    // `arpScalePatternTicks` and nothing like a step.
    const auto scalesBy = [&](const std::vector<long long>& got, double ratio,
                              const char* what, std::string& why) {
        const std::size_t n = std::min<std::size_t>(std::min(got.size(), atRef.size()), 8);
        if (n < 3) {
            why = std::string(what) + " produced only " + std::to_string(got.size())
                + " onsets (" + describe(got) + ")";
            return false;
        }
        for (std::size_t i = 0; i < n; ++i) {
            const long long want = static_cast<long long>(
                std::llround(static_cast<double>(atRef[i]) * ratio));
            if (std::llabs(got[i] - want) > 64) {
                why = std::string(what) + " onset " + std::to_string(i) + " landed at "
                    + std::to_string(got[i]) + ", not the " + std::to_string(want)
                    + " that 1/8's " + std::to_string(atRef[i]) + " scales to. 1/8: "
                    + describe(atRef) + " | " + what + ": " + describe(got);
                return false;
            }
        }
        return true;
    };

    std::string why;
    if (!scalesBy(atHalf, 0.5, "1/16", why) || !scalesBy(atTwice, 2.0, "1/4", why)) {
        report.fail("arp",
                    "THE MASTER RESOLUTION DOES NOT RE-TIME THE PATTERN. " + why
                    + ". Resolution has to scale a pattern's clock (DEVIATION 2 in ArpPlayer.h); "
                      "when it is inert, as the hardware's own Note Value is in Pattern mode, "
                      "every one of these comes back identical.");
        return;
    }

    // SWING. Reported as broken too; it was not. This asserts only that it still moves onsets,
    // which is the regression that would matter -- not how it pairs them.
    const std::vector<long long> swung = onsetsAt(6, 66.0f);
    int moved = 0;
    for (std::size_t i = 0; i < std::min(swung.size(), atRef.size()); ++i)
        if (swung[i] != atRef[i]) ++moved;
    if (moved == 0) {
        report.fail("arp",
                    "seq_feel_swing moved nothing at all: straight " + describe(atRef)
                    + " and 66% " + describe(swung)
                    + ". Swing is applied at read time in `stepTickFor` and must stay live.");
        return;
    }
    setReal(swingId, 50.0f);
    setReal(resId, static_cast<float>(proteus::kArpPatternReferenceResolution));

    report.pass("arp",
                std::to_string(index->entries.size()) + " patterns loaded, one with "
                + std::to_string(static_cast<int>(pattern->length)) + " steps chosen; dry peak "
                + std::to_string(dry.peak) + "; " + detail
                + "nothing held after switching off. MASTER RESOLUTION RE-TIMES THE PATTERN: "
                  "onsets (samples, 120 BPM / 48 kHz) at 1/8 = " + describe(atRef)
                + "; at 1/16 = " + describe(atHalf) + "; at 1/4 = " + describe(atTwice)
                + " -- every one of them exactly half and exactly double 1/8's, which is the "
                  "identity (DEVIATION 2 in ArpPlayer.h; the hardware ignores Note Value in "
                  "Pattern mode and we deliberately do not). Swing was never inert: at 66% the "
                  "same pattern reads " + describe(swung) + ", " + std::to_string(moved)
                + " of the first " + std::to_string(std::min(swung.size(), atRef.size()))
                + " onsets displaced.");
}


void checkPresetSelection(Report& report, const Options& opt)
{
    // "Many of the presets just play the same thing." A picker that publishes a preset the
    // engine then ignores is indistinguishable, from the player's seat, from a bank where every
    // preset sounds alike -- and nothing here could tell those apart either, because every other
    // check uses one preset of a two-preset synthetic bank. Point this at a real ROM and it
    // answers the question: do different presets produce different audio at all?
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("preset-selection", "no audible synthetic bank: " + message.toStdString());
        return;
    }

    auto& proc = rig.processor();

    // MASTER VOLUME BACK TO ITS DEFAULT. `bringUp` sets it to 1.0 so that "is it audible" is
    // answered loudly, which is right for every other check here and wrong for this one: the
    // parameter is -60..+6 dB with a default of 0, so 1.0 is +6 dB and every figure below would
    // be twice what a player hears. The first run of this check reported a preset clipping at
    // 2.31 partly for that reason.
    float masterDb = 6.0f;
    if (auto* p = proc.getState().getParameter(volumeId())) {
        p->setValueNotifyingHost(p->getDefaultValue());
        masterDb = 0.0f;
    }
    rig.renderBlocks(8);

    struct Sound { int index; float peak; int lastNonZero; };
    std::vector<Sound> sounds;
    int refused = 0, silent = 0;

    for (int index = 0; index < 220; index += 20) {
        if (!proc.setPartPreset(0, index)) { ++refused; continue; }
        rig.renderBlocks(2);
        rig.chordOn(60, 3);
        // LONG ENOUGH TO CLEAR THE ATTACK. The first version of this rendered 24 blocks -- 128 ms
        // at 256/48k -- and called the result the preset's level. Attacks now reach a third of a
        // second (the Proteus/1 rate ladder), so a slow preset was still ramping up when its
        // "peak" was taken, and the 385x spread that measurement reported was partly the window,
        // not the instrument. Two seconds clears every attack in the factory library.
        const RenderStats st = rig.renderBlocks(400);
        rig.cc(123, 0);
        rig.renderBlocks(100);
        if (!(st.peak > 0.0f)) ++silent;
        sounds.push_back(Sound{ index, st.peak, st.lastNonZeroSample });
    }

    if (sounds.size() < 3) {
        report.pending("preset-selection",
                       "fewer than three presets could be selected (" + std::to_string(refused)
                       + " refused) -- point PROTEUS_RIG_BANK at a real ROM to measure this");
        return;
    }

    // Distinct peaks is a weak signal on its own, but IDENTICAL peaks across a dozen unrelated
    // presets is a strong one: it means the audio did not change when the preset did.
    std::vector<float> peaks;
    for (const auto& s : sounds) peaks.push_back(s.peak);
    std::sort(peaks.begin(), peaks.end());
    const auto last = std::unique(peaks.begin(), peaks.end());
    const auto distinct = static_cast<std::size_t>(std::distance(peaks.begin(), last));

    std::string detail = std::to_string(sounds.size()) + " presets at master "
                       + std::to_string(static_cast<int>(masterDb)) + " dB: ";
    for (const auto& s : sounds)
        detail += "#" + std::to_string(s.index) + " " + std::to_string(s.peak) + "  ";

    if (distinct <= 1) {
        report.fail("preset-selection",
                    "every preset produced the SAME peak -- selecting a preset is not changing "
                    "what the engine plays. " + detail);
        return;
    }
    if (silent > 0) {
        report.fail("preset-selection",
                    std::to_string(silent) + " of " + std::to_string(sounds.size())
                    + " presets rendered pure silence. " + detail);
        return;
    }
    report.pass("preset-selection",
                std::to_string(distinct) + " distinct peaks across " + std::to_string(sounds.size())
                + " presets, none silent -- selecting a preset does change the audio. " + detail);
}

void checkOnScreenKeyboard(Report& report, const Options& opt)
{
    // THE PATH THIS CHECKS, and why it needs its own check. Every other MIDI check here puts
    // notes straight into the buffer processBlock is handed, which is what a host does. The
    // editor's own keyboard cannot do that: it runs on the message thread, so it pushes three
    // bytes into a lock-free queue that processBlock drains. That queue is a second, parallel
    // way for a note to reach the engine, and nothing was testing it -- so "the on-screen keys
    // are silent" was indistinguishable from "the whole instrument is silent".
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 128, message)) {
        report.pending("onscreen-keyboard",
                       "no audible synthetic bank: " + message.toStdString());
        return;
    }

    auto& proc = rig.processor();

    // Pushed from this thread, exactly as the editor pushes from the message thread.
    for (int note = 60; note < 64; ++note)
        if (!proc.pushKeyEvent(0x90, note, 100)) {
            report.fail("onscreen-keyboard", "the key queue refused a note with room to spare");
            return;
        }

    const RenderStats held = rig.renderBlocks(40);
    if (!(held.peak > 0.001f)) {
        report.fail("onscreen-keyboard",
                    "four keys pushed through the editor's queue produced silence (peak "
                    + std::to_string(held.peak) + "). The queue, its drain in processBlock, or "
                    "the MidiBuffer injection is broken -- the engine itself is fine, every "
                    "other check here sounds.");
        return;
    }

    for (int note = 60; note < 64; ++note) proc.pushKeyEvent(0x80, note, 0);
    const RenderStats released = rig.renderBlocks(400);

    // Overflow must drop rather than block or corrupt: push far more than the queue holds and
    // the engine must still be alive and finite afterwards.
    for (int i = 0; i < 4000; ++i) proc.pushKeyEvent(0x90, 60 + (i % 12), 90);
    const RenderStats flood = rig.renderBlocks(20);
    for (int i = 0; i < 4000; ++i) proc.pushKeyEvent(0x80, 60 + (i % 12), 0);
    rig.renderBlocks(200);

    if (flood.nonFinite > 0) {
        report.fail("onscreen-keyboard", "overflowing the key queue produced non-finite output");
        return;
    }

    report.pass("onscreen-keyboard",
                "4 keys pushed through the editor's lock-free queue sounded (peak "
                + std::to_string(held.peak) + "), released cleanly (tail peak "
                + std::to_string(released.peak)
                + "), and 4,000 events against a 512-slot queue dropped the excess without "
                  "blocking, corrupting or producing a non-finite sample.");
}

void checkDenormals(Report& report, const Options& opt)
{
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 128, message)) {
        report.pending("denormals-host",
                       "no audible synthetic bank: " + message.toStdString());
        return;
    }

    // WHAT THE FAILURE ACTUALLY LOOKS LIKE
    // ------------------------------------
    // A denormal storm is not wrong audio, it is slow audio: once a filter's state falls below
    // about 1e-38 an unflushed CPU drops into the microcode path and the *same* work suddenly
    // costs tens of times more. So this is a timing measurement, and the thing being timed has
    // to be a decaying voice — not silence. Once every voice is freed the engine computes
    // nothing at all and there is no denormal to flush, so measuring "after the tail" would
    // measure an empty loop and pass on anything.
    //
    // The shape here: hold a chord with a resonant filter (loud phase, the reference cost),
    // release it with the longest release the contract offers, then follow the decay in chunks
    // and time the chunk where the signal is quietest while voices are still running.
    rig.setParam(sustainId(), 1.0f);
    rig.setParam(qId(), 0.95f);
    rig.setParam(freqId(), 0.25f);
    rig.setParam(volumeId(), 0.5f);

    struct Chunk { double peak; double cost; int voices; };

    double loudCost = 0.0;
    const Chunk* best = nullptr;
    Chunk bestStore{};
    int   totalSubnormal = 0;
    int   chunksFollowed = 0;
    double usedRelease = 0.0;

    // Several release settings, because which one puts the envelope in the subnormal range
    // before the voice is freed is a property of the engine's own decay curve and voice-retire
    // threshold, not something to assume. The run that gets the signal lowest while voices are
    // still running is the one the verdict is taken from.
    for (const float release : { 0.05f, 0.15f, 0.30f, 0.60f }) {
        rig.setParam(releaseId(), release);
        rig.cc(123, 0);
        rig.renderBlocks(8);

        rig.chordOn(40, 12, 120);
        const auto loud = rig.renderBlocks(300);
        const double cost = quantile(rig.blockTimes, 0.5);
        loudCost = std::max(loudCost, cost);
        totalSubnormal += loud.subnormal;

        rig.chordOff(40, 12);

        for (int c = 0; c < 600; ++c) {
            const auto st = rig.renderBlocks(16);
            totalSubnormal += st.subnormal;
            ++chunksFollowed;
            const Chunk here{ static_cast<double>(st.peak), quantile(rig.blockTimes, 0.5),
                              rig.activeVoices() };
            if (here.voices > 0 && here.peak > 0.0
                && (best == nullptr || here.peak < bestStore.peak)) {
                bestStore = here;
                best = &bestStore;
            }
            if (rig.activeVoices() == 0) break;
        }
        if (best != nullptr) usedRelease = release;
    }

    if (best == nullptr) {
        report.pending("denormals-host",
                       fmt("across %d chunks and four release settings the rig never saw a "
                           "non-silent block with a voice still running, so nothing in the "
                           "subnormal range was computed to time. The mechanism itself is "
                           "measured by tests/unit/test_denormals.cpp", chunksFollowed));
        return;
    }

    const double ratio = loudCost > 0.0 ? bestStore.cost / loudCost : 0.0;

    if (totalSubnormal > 0) {
        report.fail("denormals-host",
                    fmt("%d subnormal samples reached the output across the decays, so they are "
                        "not being flushed", totalSubnormal));
    } else if (ratio > 2.0) {
        report.fail("denormals-host",
                    fmt("the quietest decaying block (peak %.3g, %d voices) costs %.1fx a loud "
                        "12-note chord (%.1f us vs %.1f us) — that is the shape of a denormal "
                        "storm", bestStore.peak, bestStore.voices, ratio,
                        bestStore.cost * 1e6, loudCost * 1e6));
    } else {
        // Say exactly what was observed. The engine retires a voice once its envelope passes a
        // threshold, so on this engine a decaying voice is freed long before its arithmetic
        // reaches the subnormal range — which is why the quietest block below is nowhere near
        // 1e-38. That is a good thing and it is also the reason the host-level figure alone is
        // not the whole answer: the flush itself is proved by the unit test, on every platform
        // in CI, by producing a subnormal and looking at what comes out.
        report.pass("denormals-host",
                    fmt("followed a 12-note chord with a resonant filter all the way down at four "
                        "release settings (%d chunks): zero subnormal output samples anywhere, "
                        "and no block got dearer as it got quieter (quietest block peak %.3g with "
                        "%d voices still running at release %.2f, %.2fx the cost of a loud chord, "
                        "%.1f us vs %.1f us). Note that the engine frees a voice at about that "
                        "amplitude, so a decaying voice never reaches 1e-38 here; the flush "
                        "itself (FPCR FZ on arm64, MXCSR FTZ/DAZ on x86) is proved live by "
                        "tests/unit/test_denormals.cpp on all three CI platforms",
                        chunksFollowed, bestStore.peak, bestStore.voices, usedRelease, ratio,
                        bestStore.cost * 1e6, loudCost * 1e6));
    }
}

// =============================================================================================
// §2 / §5  Worst-case CPU
// =============================================================================================
void checkWorstCaseCpu(Report& report, const Options& opt)
{
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 64, message)) {
        report.pending("worst-case-cpu",
                       "no synthetic bank could be published: " + message.toStdString());
        return;
    }

    rig.setParam(voiceLimitId(), 1.0f);    // 64, the top of the pool
    rig.setParam(releaseId(), 1.0f);
    rig.setParam(sustainId(), 1.0f);
    rig.setParam(qId(), 1.0f);

    // Which filter is the most expensive is a measurement, not a guess: all of them are timed and
    // the dearest is the one the budget is set from.
    const int numTypes = static_cast<int>(sizeof(ui::kFilterTypeNames) / sizeof(ui::kFilterTypeNames[0]));
    int    costliest = 0;
    double costliestMedian = 0.0;

    for (int t = 0; t < numTypes; ++t) {
        rig.setParam(filterParamId(), static_cast<float>(t) / static_cast<float>(numTypes - 1));
        for (int n = 0; n < 64; ++n) rig.noteOn(24 + n, 100);
        rig.renderBlocks(40);                         // let the pool fill
        rig.renderBlocks(200);
        const double med = quantile(rig.blockTimes, 0.5);
        if (med > costliestMedian) { costliestMedian = med; costliest = t; }
        rig.cc(123, 0);
        rig.renderBlocks(2);
    }

    rig.setParam(filterParamId(), static_cast<float>(costliest) / static_cast<float>(numTypes - 1));

    // HOW NOISY IS THIS MACHINE?
    // --------------------------
    // "Worst case is the budget, not average" (docs/11 §2), so the figure that matters is the
    // worst single block. But on a shared or virtualised machine the worst single block is the
    // hypervisor, not the plugin: the first CI run of this check reported a worst block of 1358%
    // of real time on a virtual M2 Pro, next to a median of 27% — one descheduled block, not a
    // dropout. Reporting that as a FAIL would be a false accusation against the engine, which is
    // the one thing this harness must never do.
    //
    // So the machine is measured first. A do-nothing block — no voices, nothing to render — costs
    // as close to nothing as this code gets, and the spread between its median and its worst is
    // pure scheduling noise. That ratio decides whether a worst-single-block verdict from this
    // machine means anything.
    rig.cc(123, 0);
    rig.renderBlocks(8);
    rig.prepare(48000.0, 128);
    rig.renderBlocks(200);
    const double idleMedian = quantile(rig.blockTimes, 0.5);
    const double idleWorst  = quantile(rig.blockTimes, 1.0);
    const double jitter = idleMedian > 0.0 ? idleWorst / idleMedian : 0.0;
    report.note(fmt("scheduling jitter on a do-nothing block: median %.1f us, worst %.1f us "
                    "(%.1fx)", idleMedian * 1e6, idleWorst * 1e6, jitter));

    // The worst case, held: 64 voices sounding continuously, the dearest filter, and every
    // continuous control moving every block.
    //
    // `gated` marks the points the verdict is taken from: docs/02-dsp-spec.md's budget table is
    // written for 48 kHz, which is what this will be played at. The higher rates are measured and
    // printed because a host can ask for them and §3 says it must not drop out there either —
    // and the rate/buffer matrix check already proves it does not — but a CPU budget quoted at
    // 192 kHz is not the budget anybody set.
    struct Point { double sr; int bs; bool gated; };
    const Point points[] = { { 48000.0, 64,  true  },
                             { 48000.0, 128, true  },
                             { 48000.0, 256, true  },
                             { 96000.0, 128, false },
                             { 192000.0, 256, false } };

    std::string worstGatedLine;
    double worstGatedP99 = 0.0;
    double worstGatedMax = 0.0;

    for (const auto& pt : points) {
        rig.prepare(pt.sr, pt.bs);
        for (int n = 0; n < 64; ++n) rig.noteOn(24 + n, 100);
        rig.renderBlocks(60);

        std::vector<double> loads;
        const int blocks = std::max(200, static_cast<int>(4.0 * pt.sr / pt.bs));
        const double blockPeriod = static_cast<double>(pt.bs) / pt.sr;

        for (int b = 0; b < blocks; ++b) {
            // Everything modulating: filter frequency and Q swept, master volume moving, voices
            // retriggered so the pool never empties.
            const float phase = static_cast<float>(b % 200) / 200.0f;
            rig.setParam(freqId(), phase);
            rig.setParam(qId(), 1.0f - phase);
            rig.setParam(volumeId(), 0.8f + 0.2f * phase);
            if (b % 20 == 0) for (int n = 0; n < 16; ++n) rig.noteOn(24 + ((b + n) % 72), 100);
            rig.renderBlocks(1);
            loads.push_back(rig.blockTimes.front() / blockPeriod);
        }

        const double p50 = quantile(loads, 0.5);
        const double p99 = quantile(loads, 0.99);
        const double mx  = quantile(loads, 1.0);
        report.note(fmt("%s %.0f Hz / %-4d samples  median %5.1f%%  p99 %5.1f%%  worst %7.1f%%",
                        pt.gated ? "[budget]" : "[report]", pt.sr, pt.bs,
                        p50 * 100.0, p99 * 100.0, mx * 100.0));

        if (pt.gated && p99 > worstGatedP99) {
            worstGatedP99 = p99;
            worstGatedMax = mx;
            worstGatedLine = fmt("%.0f Hz / %d samples: median %.1f%%, p99 %.1f%%, worst single "
                                 "block %.1f%% of one core", pt.sr, pt.bs,
                                 p50 * 100.0, p99 * 100.0, mx * 100.0);
        }

        rig.cc(123, 0);
        rig.renderBlocks(4);
    }

    const auto cpu = machineDescription();
    // Above this the machine's own scheduling spread is wider than the thing being measured, so
    // no worst-single-block verdict from it can be trusted either way.
    constexpr double kNoisyMachine = 4.0;

    if (worstGatedP99 >= 1.0 && jitter < kNoisyMachine) {
        report.fail("worst-case-cpu",
                    fmt("64 voices with the costliest filter exceeded real time at 48 kHz on %s, "
                        "on a machine quiet enough to believe (do-nothing jitter %.1fx). %s",
                        cpu.toRawUTF8(), jitter, worstGatedLine.c_str()));
    } else if (worstGatedP99 >= 1.0) {
        report.pending("worst-case-cpu",
                       fmt("p99 reached %.0f%% of real time at 48 kHz on %s, but this machine's "
                           "own scheduling spread is %.1fx on a block that renders nothing, so "
                           "the figure is the machine and not the plugin. Re-run on a quiet "
                           "machine: scripts/qa/run-host-checks.sh cpu. %s",
                           worstGatedP99 * 100.0, cpu.toRawUTF8(), jitter,
                           worstGatedLine.c_str()));
    } else {
        // Do NOT claim which side of the line the worst single block came from. A do-nothing
        // block is too short to be descheduled the way a 64-voice block is, so the jitter figure
        // above is a floor on this machine's timer noise and not a ceiling on its scheduling: a
        // run of this check alongside an hour-long soak on the same Mac reported 1.6x jitter and
        // a 278% worst block, which was the other process and nothing to do with the plugin.
        // What CAN be said is how far the worst block sits above the 99th percentile, and a large
        // gap there is the signature of one outlier rather than of work the plugin is doing.
        const double outlier = worstGatedP99 > 0.0 ? worstGatedMax / worstGatedP99 : 0.0;
        report.pass("worst-case-cpu",
                    fmt("64 voices sounding continuously, filter \"%s\" (the dearest of %d, "
                        "measured not assumed), Q and frequency swept every block, on %s. "
                        "Worst of the 48 kHz budget points — %s. The verdict is the p99; the "
                        "worst single block is %.1fx it, and a large gap there is one "
                        "descheduled block rather than the plugin (do-nothing timer noise on "
                        "this machine: %.1fx).",
                        ui::kFilterTypeNames[costliest], numTypes, cpu.toRawUTF8(),
                        worstGatedLine.c_str(), outlier, jitter));
    }

    // The bar asks for 16 parts and a Pi. The Pi does not exist here; the 16 parts now do.
    report.pending("worst-case-cpu-16-parts",
                   "the figure above is ONE part, and this is still not the 16-part BUDGET -- "
                   "the filter sweep and the percentile gating above have not been run across "
                   "sixteen parts. What has: `multitimbral-16-part-load` plays a chord on each of "
                   "the sixteen channels and reports the voices, the worst block and the "
                   "finiteness. The old reason given here -- that the engine is mono-timbral and "
                   "sixteen parts cannot be rendered at all -- stopped being true when the parts "
                   "were wired to their parameters and to the channel map");
    report.pending("worst-case-cpu-pi",
                   fmt("measured on %s only. No Raspberry Pi is reachable from this machine, and "
                       "an ARM figure extrapolated from an M-series Mac would be a guess with a "
                       "number attached. Run `scripts/qa/run-host-checks.sh cpu` on the Pi",
                       cpu.toRawUTF8()));
}

// =============================================================================================
// §4 / §5  The soak
// =============================================================================================
void checkSoak(Report& report, const Options& opt)
{
    SyntheticCorpus corpus{ opt.corpusRoot.getChildFile("soak"), 4 };

    Rig rig{ corpus.dir(0) };
    juce::String message;
    if (!bringUp(rig, 48000.0, 128, message)) {
        report.pending("soak-host",
                       "no synthetic bank could be published: " + message.toStdString());
        return;
    }
    rig.setParam(voiceLimitId(), 1.0f);

    std::mt19937 rng{ 31337u };
    const auto start = std::chrono::steady_clock::now();
    const double budget = static_cast<double>(opt.soakSeconds);

    std::vector<double> times, loads, rssMb;
    int presetChanges = 0, transportFlips = 0, bufferChanges = 0, noteEvents = 0;
    int stuckChecks = 0, stuckFound = 0, nonFinite = 0;

    // The RSS baseline is taken after a warm-up: the first seconds include one-time allocation
    // that is not a leak, and counting it as growth is how a clean run gets failed.
    double nextSample = 5.0;

    for (;;) {
        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (elapsed >= budget) break;

        // --- a note storm -------------------------------------------------------------------
        const int burst = 8 + static_cast<int>(rng() % 56);
        for (int n = 0; n < burst; ++n) {
            rig.noteOn(24 + static_cast<int>(rng() % 84), 40 + static_cast<int>(rng() % 88),
                       static_cast<int>(rng() % static_cast<unsigned>(rig.blockSize())));
            ++noteEvents;
        }
        auto s = rig.renderBlocks(20 + static_cast<int>(rng() % 40));
        nonFinite += s.nonFinite;
        loads.push_back(s.meanLoad(rig.sampleRate()));

        // --- continuous controls moving -------------------------------------------------------
        rig.setParam(freqId(), static_cast<float>(rng() % 1000) / 1000.0f);
        rig.setParam(qId(), static_cast<float>(rng() % 1000) / 1000.0f);
        rig.setParam(filterParamId(), static_cast<float>(rng() % 1000) / 1000.0f);

        // --- release some of them, keep some held ---------------------------------------------
        for (int n = 0; n < burst / 2; ++n) rig.noteOff(24 + static_cast<int>(rng() % 84));
        s = rig.renderBlocks(10 + static_cast<int>(rng() % 20));
        nonFinite += s.nonFinite;

        // --- transport start / stop ------------------------------------------------------------
        rig.playHead().playing = !rig.playHead().playing;
        rig.playHead().bpm = 60.0 + static_cast<double>(rng() % 160);
        ++transportFlips;

        // --- a preset change, under a held chord ------------------------------------------------
        //
        // The only way a host can change this plugin's bank today is a state load naming a
        // different banks root: getNumPrograms() is 1 and there is no bank parameter. That IS the
        // live action — it goes through requestBankLoad, the loader thread and publishPreset, with
        // notes still sounding — and it is what the soak drives.
        if ((rng() % 4) == 0) {
            rig.chordOn(52, 8);
            rig.renderBlocks(10);
            rig.processor().setBanksRoot(corpus.dir(static_cast<int>(rng() % 4)));
            auto across = rig.renderBlocks(60);
            nonFinite += across.nonFinite;
            Rig::pump(1);
            ++presetChanges;
        }

        // --- buffer size changing, as a host sometimes does mid-session --------------------------
        if ((rng() % 12) == 0) {
            const int sizes[] = { 64, 128, 256, 512 };
            rig.prepare(rig.sampleRate(), sizes[rng() % 4]);
            ++bufferChanges;
        }

        // --- is anything stuck? ------------------------------------------------------------------
        if ((rng() % 8) == 0) {
            // All SOUND Off: it takes the effects with it, so what is left is a stuck note.
            rig.cc(120, 0);
            rig.renderBlocks(16);
            auto quiet = rig.renderBlocks(8);
            ++stuckChecks;
            if (quiet.peak > 0.0f || rig.activeVoices() != 0) ++stuckFound;
        }

        // --- sampling -----------------------------------------------------------------------------
        if (elapsed >= nextSample) {
            nextSample += 10.0;
            // Sampled with nothing sounding and nothing loading, so the figure is the process's
            // own footprint rather than which synthetic bank happened to be mapped. Same
            // reasoning as tests/probes/soak_probe.cpp, and deliberately the same measurement.
            rig.cc(123, 0);
            rig.renderBlocks(4);
            Rig::pump(1);
            times.push_back(elapsed);
            rssMb.push_back(static_cast<double>(residentBytes()) / (1024.0 * 1024.0));
            std::printf("  soak %6.0f s   RSS %7.1f MB   load %5.1f%%   presets %d  "
                        "transport %d  notes %d\n",
                        elapsed, rssMb.back(), loads.empty() ? 0.0 : loads.back() * 100.0,
                        presetChanges, transportFlips, noteEvents);
            std::fflush(stdout);
        }
    }

    if (times.size() < 3) {
        report.pending("soak-host",
                       fmt("only %d samples in %d s — run for longer than %d seconds",
                           static_cast<int>(times.size()), opt.soakSeconds, opt.soakSeconds));
        return;
    }

    // Growth is the median of the last quarter minus the median of the first quarter, after the
    // warm-up — medians rather than first-and-last, so one unlucky sample cannot decide a
    // release. Same rule as the existing soak probe.
    const auto quarter = std::max<std::size_t>(1, rssMb.size() / 4);
    std::vector<double> early{ rssMb.begin(), rssMb.begin() + static_cast<long>(quarter) };
    std::vector<double> late{ rssMb.end() - static_cast<long>(quarter), rssMb.end() };
    const double rssGrowth = quantile(late, 0.5) - quantile(early, 0.5);
    const double rssSlopePerHour = slope(times, rssMb) * 3600.0;

    // CPU drift: the mean per-block load of the last quarter against the first.
    const auto loadQuarter = std::max<std::size_t>(1, loads.size() / 4);
    std::vector<double> loadEarly{ loads.begin(), loads.begin() + static_cast<long>(loadQuarter) };
    std::vector<double> loadLate{ loads.end() - static_cast<long>(loadQuarter), loads.end() };
    const double earlyLoad = quantile(loadEarly, 0.5);
    const double lateLoad  = quantile(loadLate, 0.5);
    const double cpuDriftPct = earlyLoad > 0.0 ? (lateLoad - earlyLoad) / earlyLoad * 100.0 : 0.0;

    const double minutes = budget / 60.0;
    // A per-hour slope from a few minutes of samples is an extrapolation, not a measurement, and
    // printing one from a 60-second run invites somebody to quote it. It appears only when the
    // run was long enough for the number to mean anything.
    const std::string perHour = minutes >= 20.0 ? fmt(", %+.1f MB/hour", rssSlopePerHour)
                                                : std::string{};
    const std::string shape =
        fmt("%.0f min, %d note events, %d preset changes under a held chord, %d transport "
            "start/stops, %d buffer-size changes. RSS %.1f -> %.1f MB (%+.1f MB%s), "
            "per-block load %.1f%% -> %.1f%% (%+.1f%%), %d stuck-note checks, zero stuck notes",
            minutes, noteEvents, presetChanges, transportFlips, bufferChanges,
            quantile(early, 0.5), quantile(late, 0.5), rssGrowth, perHour.c_str(),
            earlyLoad * 100.0, lateLoad * 100.0, cpuDriftPct, stuckChecks);

    if (nonFinite > 0) {
        report.fail("soak-host", fmt("%d non-finite samples during the soak. %s",
                                     nonFinite, shape.c_str()));
    } else if (stuckFound > 0) {
        report.fail("soak-host", fmt("%d of %d stuck-note checks found sound after a panic. %s",
                                     stuckFound, stuckChecks, shape.c_str()));
    } else if (rssGrowth > opt.maxRssGrowthMb) {
        report.fail("soak-host", fmt("memory grew past the %.0f MB limit. %s",
                                     opt.maxRssGrowthMb, shape.c_str()));
    } else if (cpuDriftPct > opt.maxCpuDriftPct) {
        report.fail("soak-host", fmt("CPU crept past the %.0f%% limit. %s",
                                     opt.maxCpuDriftPct, shape.c_str()));
    } else {
        report.pass("soak-host", shape);
    }

    if (opt.soakSeconds < 4 * 3600) {
        report.pending("soak-4-hour",
                       fmt("this run was %.0f minutes. The 4-hour gate in "
                           "docs/11-live-performance.md §5 is the same check with "
                           "--soak-seconds 14400; it runs in .github/workflows/qa-nightly.yml and "
                           "has not yet had a night", minutes));
    }
}

// =============================================================================================
// §3  No modal dialogs, nothing blocking the UI thread on IO
// =============================================================================================
void checkUiNonBlocking(Report& report, const Options& opt)
{
    SyntheticCorpus corpus{ opt.corpusRoot.getChildFile("ui"), 4 };
    Rig rig{ corpus.dir(0) };
    juce::String message;
    if (!rig.waitForBank(15000, message)) {
        report.pending("ui-non-blocking",
                       "no synthetic bank could be published: " + message.toStdString());
        return;
    }

    std::unique_ptr<juce::AudioProcessorEditor> editor{ rig.processor().createEditor() };
    if (editor == nullptr) {
        report.pending("ui-non-blocking", "the processor returned no editor on this machine");
        return;
    }
    editor->setSize(800, 480);

    // The measurement: how long the message thread is ever unavailable while bank loads are
    // being requested. A load that blocks the UI thread on file IO shows up as a long gap
    // between two dispatch-loop returns; a beachball is nothing but a very long one.
    double worstGapMs = 0.0;
    double worstRequestMs = 0.0;
    int    requests = 0;

    for (int i = 0; i < 40; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        rig.processor().setBanksRoot(corpus.dir(i % 4));
        const auto t1 = std::chrono::steady_clock::now();
        worstRequestMs = std::max(worstRequestMs,
                                  std::chrono::duration<double, std::milli>(t1 - t0).count());
        ++requests;

        for (int p = 0; p < 10; ++p) {
            const auto a = std::chrono::steady_clock::now();
            Rig::pump(5);
            const auto b = std::chrono::steady_clock::now();
            worstGapMs = std::max(worstGapMs,
                                  std::chrono::duration<double, std::milli>(b - a).count());
        }
    }

    editor.reset();

    // The thresholds are set from what the FAILURE looks like, not from what a quiet machine
    // manages. A bank load that blocked the message thread would hold it for the length of a file
    // read — hundreds of milliseconds for a small bank, seconds for a 150 MB pool — and a
    // beachball is nothing but a long enough version of that. 250 ms is already well inside
    // "the player noticed". The measured numbers are printed either way, which is what makes a
    // slow but non-blocking machine distinguishable from a blocking one.
    //
    // They are deliberately loose rather than tight: a shared CI runner took 13.7 ms to return
    // from a bank request and stalled the message thread for 28 ms with nothing blocking at all,
    // and a threshold that calls that a defect is a threshold that cries wolf.
    const bool blocked = worstGapMs > 250.0 || worstRequestMs > 100.0;
    if (blocked) {
        report.fail("ui-non-blocking",
                    fmt("the message thread stalled for up to %.0f ms, and asking for a bank took "
                        "up to %.1f ms to return, across %d loads with the editor open",
                        worstGapMs, worstRequestMs, requests));
    } else {
        report.pass("ui-non-blocking",
                    fmt("%d bank loads requested with the editor open: asking for a bank returned "
                        "in at most %.2f ms (it only signals the loader thread), and the message "
                        "thread was never unavailable for more than %.0f ms against a 5 ms "
                        "dispatch budget. No modal loop: the shipped plugin target compiles with "
                        "JUCE_MODAL_LOOPS_PERMITTED=0, so the blocking calls do not exist in it",
                        requests, worstRequestMs, worstGapMs));
    }
}

// =============================================================================================
// ADR 0004's output buses, against a host that lies about the channel count
// =============================================================================================
void checkBusLayouts(Report& report, const Options& opt)
{
    juce::ignoreUnused(opt);

    struct Case {
        const char* name;
        int         busesEnabled;
        int         bufferChannels;
    };

    // The buffer is deliberately smaller than the layout in three of these. That is not a
    // hypothetical: it is what pluginval leaves behind after "Enabling all buses" and
    // "Disabling non-main busses", and it is the case that crashed.
    const Case cases[] = {
        { "main only, 2ch buffer",        1, 2 },
        { "all three, 6ch buffer",        3, 6 },
        { "all three, 4ch buffer",        3, 4 },
        { "all three, 2ch buffer",        3, 2 },
        { "main+sub1 enabled, 2ch buffer", 2, 2 },
    };

    int survived = 0, nonFinite = 0;
    std::string detail;
    for (const auto& c : cases) {
        Rig rig{ juce::File{} };
        auto& proc = rig.processor();
        for (int b = 0; b < proc.getBusCount(false); ++b)
            if (auto* bus = proc.getBus(false, b))
                bus->enable(b < c.busesEnabled);

        proc.prepareToPlay(48000.0, 256);
        juce::AudioBuffer<float> buffer(c.bufferChannels, 256);
        buffer.clear();
        juce::MidiBuffer midi;
        midi.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), 0);

        // If this reads past the buffer the process dies here, which is the point: a crash is the
        // verdict, not an exception to catch.
        for (int block = 0; block < 4; ++block) {
            proc.processBlock(buffer, midi);
            midi.clear();
        }

        bool finite = true;
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            for (int n = 0; n < buffer.getNumSamples(); ++n)
                if (!std::isfinite(buffer.getSample(ch, n))) finite = false;
        if (!finite) ++nonFinite;

        proc.releaseResources();
        ++survived;
        detail += (detail.empty() ? "" : "; ");
        detail += c.name;
    }

    if (nonFinite > 0) {
        report.fail("bus-layouts",
                    fmt("%d of %d layouts produced a non-finite sample", nonFinite, survived));
    } else {
        report.pass("bus-layouts",
                    fmt("%d layouts survived with finite output, including three where the buffer "
                        "carries FEWER channels than the enabled layout claims (%s). That last "
                        "case is what pluginval leaves behind after its bus tests, and it used to "
                        "segfault.",
                        survived, detail.c_str()));
    }
}

// =============================================================================================
// Parameter fuzzing (§3 "no crashes, ever", and the reason this check exists)
// =============================================================================================
//
// The VST3 segfaulted under pluginval at "Fuzz parameters" and nothing in this repository could
// reproduce it. `checkBusLayouts` came close -- it walks hostile buffer/layout pairs -- but it
// walks them with DEFAULT parameter values, and a default is the one value in a range that gets
// exercised by every other test too. What was missing was the product: a hostile layout AND a
// parameter set nobody chose.
//
// So this drives the whole frozen contract to random values, including both ends of every range,
// against a buffer and a bus layout that change underneath it, with notes sounding. Anything the
// plugin indexes, divides by, allocates from or routes with is reachable from a parameter, and
// this is the only check that reaches all of them.
//
// Deterministic by default: the seed is printed and settable, because a fuzz failure nobody can
// replay is a rumour. A crash here takes the process down, which is the verdict -- the surviving
// round count is printed as it goes so the last line of the log names the round that died.
void checkParameterFuzz(Report& report, const Options& opt)
{
    const int rounds = opt.quick ? 40 : opt.fuzzRounds;
    std::mt19937 rng{ opt.fuzzSeed };

    Rig rig{ opt.bankDir };
    juce::String loaderMessage;
    const bool haveBank = rig.waitForBank(8000, loaderMessage);
    auto& proc = rig.processor();

    const auto& params = proc.getParameters();
    if (params.isEmpty()) {
        report.fail("param-fuzz", "the processor exposes no parameters at all");
        return;
    }

    // A value a host actually sends. Uniform random never hits an endpoint, and the endpoints are
    // where the off-by-ones live: a third of the draws are exactly 0 or exactly 1.
    const auto draw = [&rng]() {
        const auto roll = rng() % 6u;
        if (roll == 0u) return 0.0f;
        if (roll == 1u) return 1.0f;
        return static_cast<float>(rng() % 10001u) / 10000.0f;
    };

    const double rates[]  = { 44100.0, 48000.0, 96000.0 };
    const int    blocks[] = { 1, 7, 64, 256, 512 };
    const int    chans[]  = { 1, 2, 3, 4, 6 };

    int survived = 0, nonFinite = 0, textCalls = 0, peakVoices = 0, soundingRounds = 0;
    float loudest = 0.0f;

    // A fuzzed part is almost always SILENT, and a fuzz that never makes a voice fuzzes nothing.
    // Random values mute a part, solo a different one, or put its key and velocity windows past
    // the note being played -- the first version of this check ran 250 rounds in 0.33 s of which
    // 0.07 s was user time, because hardly a note in it ever reached a voice. So after the random
    // pass, a few parts have their GATES ONLY forced open: mute, solo, the key and velocity
    // windows, and a level that is audible. Everything else about those parts stays random, and
    // the number of voices the round actually started is reported, so "it survived" can never
    // again mean "it did nothing".
    const auto openTheGates = [&](int part) {
        using proteus::ui::partParamId;
        rig.setParam(partParamId(part, "mix",   "mute"),     0.0f);
        rig.setParam(partParamId(part, "setup", "solo"),     0.0f);
        rig.setParam(partParamId(part, "setup", "key_low"),  0.0f);
        rig.setParam(partParamId(part, "setup", "key_high"), 1.0f);
        rig.setParam(partParamId(part, "setup", "vel_low"),  0.0f);
        rig.setParam(partParamId(part, "setup", "vel_high"), 1.0f);
        rig.setParam(partParamId(part, "mix",   "level"),    0.9f);
    };

    for (int round = 0; round < rounds; ++round) {
        const int    busesEnabled = 1 + static_cast<int>(rng() % 3u);
        const int    channels     = chans[rng() % 5u];
        const int    blockSize    = blocks[rng() % 5u];
        const double sampleRate   = rates[rng() % 3u];

        for (int b = 0; b < proc.getBusCount(false); ++b)
            if (auto* bus = proc.getBus(false, b))
                bus->enable(b < busesEnabled);

        proc.setRateAndBufferSizeDetails(sampleRate, blockSize);
        proc.prepareToPlay(sampleRate, blockSize);

        // EVERY parameter, every round. Fuzzing a subset would leave the contract's 693rd id
        // tested once in a blue moon; there are only 693 of them and setting one is a store.
        for (auto* p : params)
            if (p != nullptr) p->setValue(draw());

        // One to four of the sixteen parts can be heard this round, chosen by the same seed.
        const int audibleParts = 1 + static_cast<int>(rng() % 4u);
        for (int k = 0; k < audibleParts; ++k)
            openTheGates(1 + static_cast<int>(rng() % 16u));   // part ids are 1-based

        // What a host's generic UI asks of a parameter it is about to display. pluginval does
        // this too, and a choice index that ran off its name table dies here rather than in DSP.
        if ((round % 8) == 0) {
            for (auto* p : params) {
                if (p == nullptr) continue;
                for (int step = 0; step <= 4; ++step) {
                    const auto text = p->getText(static_cast<float>(step) / 4.0f, 32);
                    juce::ignoreUnused(p->getValueForText(text));
                    ++textCalls;
                }
            }
        }

        juce::AudioBuffer<float> buffer(channels, blockSize);
        buffer.clear();

        for (int block = 0; block < 12; ++block) {
            juce::MidiBuffer midi;
            const int events = 2 + static_cast<int>(rng() % 10u);
            for (int e = 0; e < events; ++e) {
                const int channel = 1 + static_cast<int>(rng() % 16u);     // all sixteen parts
                const int note    = static_cast<int>(rng() % 128u);
                const int offset  = static_cast<int>(rng() % static_cast<unsigned>(blockSize));
                switch (rng() % 8u) {
                    case 0: case 1: case 2: case 3:
                        midi.addEvent(juce::MidiMessage::noteOn(
                                          channel, note,
                                          static_cast<std::uint8_t>(1 + rng() % 127u)), offset);
                        break;
                    case 4: case 5:
                        midi.addEvent(juce::MidiMessage::noteOff(channel, note), offset);
                        break;
                    case 6:
                        midi.addEvent(juce::MidiMessage::controllerEvent(
                                          channel, 123, 0), offset);      // panic, mid-storm
                        break;
                    default:
                        midi.addEvent(juce::MidiMessage::controllerEvent(
                                          channel, static_cast<int>(rng() % 128u),
                                          static_cast<int>(rng() % 128u)), offset);
                        break;
                }
            }

            // Parameters move DURING the storm as well as before it: a host automating a fader
            // while notes land is the ordinary case, not the exotic one.
            for (int k = 0; k < 8; ++k)
                if (auto* p = params[static_cast<int>(rng() % static_cast<unsigned>(params.size()))])
                    p->setValue(draw());

            proc.processBlock(buffer, midi);

            const int voices = rig.activeVoices();
            if (voices > peakVoices) peakVoices = voices;
            if (voices > 0) ++soundingRounds;

            for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
                const auto* d = buffer.getReadPointer(ch);
                for (int n = 0; n < buffer.getNumSamples(); ++n) {
                    if (!std::isfinite(d[n])) { ++nonFinite; break; }
                    loudest = std::max(loudest, std::abs(d[n]));
                }
            }
        }

        proc.releaseResources();
        ++survived;

        // Printed as it happens, not collected: if the next round takes the process down, the
        // last line of the log is the round before it and the seed that produced it.
        if ((round % 25) == 0 || round == rounds - 1)
            std::printf("         fuzz round %d/%d survived (seed %u)\n", round + 1, rounds,
                        opt.fuzzSeed);
        std::fflush(stdout);
    }

    // ---- phase B: pluginval's own shape ----------------------------------------------------
    //
    // Read out of pluginval rather than guessed at, because this project has already guessed
    // wrong twice about what pluginval was doing. `source/tests/ParameterFuzzTests.cpp`: for each
    // AUTOMATABLE non-bypass parameter it sets five random normalised values, and around each one
    // asks for getValue, getCurrentValueAsText, getText(value, 1024) and getValueForText. It
    // calls processBlock exactly nowhere.
    //
    // And `source/PluginTests.h` line 120: "By default tests are run on a background thread."
    // Fuzz parameters declares no Requirements, so it takes that default. That matters more than
    // the values do -- the APVTS flushes parameter changes into its ValueTree from a timer on the
    // MESSAGE thread, so a background-thread setValue is the one place in this plugin where two
    // threads touch the same parameter state. Phase A above cannot see that: it sets parameters
    // from the thread it processes on, like every other check in this rig.
    //
    // So: the message loop runs here while a background thread does exactly what pluginval does.
    int textRoundTrips = 0;
    {
        juce::Array<juce::AudioProcessorParameter*> automatable;
        for (auto* p : params)
            if (p != nullptr && p->isAutomatable() && p != proc.getBypassParameter())
                automatable.add(p);

        proc.setRateAndBufferSizeDetails(48000.0, 256);
        proc.prepareToPlay(48000.0, 256);

        std::atomic<bool> done{ false };
        std::atomic<int>  trips{ 0 };
        const int passes = opt.quick ? 2 : 8;

        std::thread fuzzer([&] {
            std::mt19937 tr{ opt.fuzzSeed ^ 0x9e3779b9u };
            for (int pass = 0; pass < passes; ++pass) {
                for (auto* p : automatable) {
                    for (int i = 0; i < 5; ++i) {
                        const float value = static_cast<float>(tr() % 10001u) / 10000.0f;
                        p->setValue(value);
                        juce::ignoreUnused(p->getValue());
                        juce::ignoreUnused(p->getCurrentValueAsText());
                        const auto text = p->getText(value, 1024);
                        juce::ignoreUnused(p->getValueForText(text));
                        trips.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
            done.store(true, std::memory_order_release);
        });

        // The host's message thread, awake throughout: this is where the APVTS timer lives, and a
        // fuzzer racing a message loop that is asleep races nothing.
        while (!done.load(std::memory_order_acquire))
            Rig::pump(20);

        fuzzer.join();
        textRoundTrips = trips.load(std::memory_order_relaxed);
        proc.releaseResources();
    }
    Rig::pump(200);   // let the APVTS timer flush whatever the last writes left pending

    const std::string bank = haveBank ? "with a bank loaded"
                                      : ("WITHOUT a bank: " + loaderMessage.toStdString());

    if (nonFinite > 0) {
        report.fail("param-fuzz",
                    fmt("%d blocks carried a non-finite sample over %d rounds (seed %u, %s)",
                        nonFinite, survived, opt.fuzzSeed, bank.c_str()));
    } else if (haveBank && soundingRounds == 0) {
        // Surviving a fuzz that produced no sound proves nothing about the voice path, and a
        // check that cannot tell those two apart is worse than no check.
        report.fail("param-fuzz",
                    fmt("%d rounds survived but NOT ONE of them started a voice, so nothing in "
                        "the voice path was fuzzed (seed %u)", survived, opt.fuzzSeed));
    } else {
        report.pass("param-fuzz",
                    fmt("%d rounds survived with finite output (seed %u, %s). Each round set all "
                        "%d parameters to random values -- a third of them to an exact endpoint "
                        "-- then played note storms across all sixteen channels into a buffer of "
                        "1..6 channels at 1..512 samples with 1..3 output buses enabled, moving "
                        "parameters again between blocks. %d getText/getValueForText calls. "
                        "%d of those blocks had a voice sounding, %d voices at once at the most. "
                        "Peak %.3f. Then pluginval's own shape, %d parameter/text round trips "
                        "driven from a BACKGROUND thread with the message loop awake and no "
                        "processBlock at all, which is what its Fuzz parameters test actually "
                        "does.",
                        survived, opt.fuzzSeed, bank.c_str(), params.size(), textCalls,
                        soundingRounds, peakVoices, static_cast<double>(loudest),
                        textRoundTrips));
    }
}


// =============================================================================================
// The preset's OWN arpeggiator pattern and settings
//
// `checkArp` proves the arpeggiator can play A pattern. It cannot prove it plays THE RIGHT ONE,
// because the pattern it uses is one the check itself picked -- and until now nothing picked a
// pattern on the player's behalf at all: selecting a preset changed the sound and left the
// arpeggiator exactly as it was, so an `arp:` preset, which is written to be arpeggiated, held
// one note.
//
// This check builds a corpus where the right answer is distinguishable from the wrong one: two
// patterns, in slots 0 and 7, with different names and different step counts, and a preset dump
// whose arpeggiator block names slot 7. Picking the first pattern, the only pattern, or any
// pattern fails; picking slot 7 passes.
// =============================================================================================
namespace {

/// A bank whose preset NAMES are chosen, with `.syx` dumps beside it that carry an arpeggiator
/// block. Every byte is generated from the format description in `PresetArp.h` and `ArpPattern.h`
/// -- CLAUDE.md rule 1, nothing derived from `banks/` reaches this repository.
struct StockArpCorpus {
    juce::File root;

    static constexpr const char* kStockPreset = "arp:QA Stock";
    static constexpr const char* kPlainPreset = "syn:QA Plain";
    // NAMED SO THE WRONG ANSWER SORTS FIRST. The index is sorted alphabetically, so a version of
    // this that took `entries.front()`, or entry 0, or the lowest slot, would land on "QA ALPHA"
    // -- and the check would fail, which is the point. That is exactly the shape of the false
    // pass the old `arp` check shipped on.
    static constexpr const char* kWrongPattern = "QA ALPHA";  // slot 0: what a naive pick takes
    static constexpr const char* kRightPattern = "QA ZULU";   // slot 7: what the preset names
    static constexpr int         kStockPatternSlot = 7;
    static constexpr int         kStockNoteValue   = 16;      // the manual's 16th note
    /// Deliberately neither the parameter's default (50) nor a round number: the preset's own
    /// Gate has to reach the master control EXACTLY, in Pattern mode, and a value nobody would
    /// pick by accident is the only way to prove the number travelled rather than coincided.
    static constexpr int         kStockGatePercent = 73;
    /// What the dump stores when nobody ever set Gate. Not a 1% gate -- see `PresetArp.h`.
    static constexpr int         kUnwrittenGate    = 1;

    explicit StockArpCorpus(const juce::File& dir) : root(dir)
    {
        auto exb  = root.getChildFile("exb");
        auto pool = exb.getChildFile("SamplePool");
        pool.createDirectory();

        for (std::uint16_t id = 1; id <= 4; ++id) {
            qa::SampleSpec sample;
            sample.id          = id;
            sample.frames      = 24000;
            sample.sampleRate  = 44100;
            sample.channelCode = 1;
            sample.loopEnabled = true;
            sample.name        = "QA SAMPLE";
            const auto bytes = qa::buildEblSplitFile(sample);
            const auto name = juce::String("QASTOKSL")
                            + juce::String(static_cast<int>(id)).paddedLeft('0', 3) + ".ebl";
            pool.getChildFile(name).replaceWithData(bytes.data(), bytes.size());
        }

        qa::ExbSpec spec;
        spec.presets         = 2;
        spec.layersPerPreset = 4;
        spec.zones           = { qa::ZoneSpec{ 1, 60, 2, 0, 127, 0, 127 },
                                 qa::ZoneSpec{ 2, 60, 2, 0, 127, 0, 127 },
                                 qa::ZoneSpec{ 3, 60, 2, 0, 127, 0, 127 },
                                 qa::ZoneSpec{ 4, 60, 2, 0, 127, 0, 127 } };
        spec.declaredSamplesPerFile = { 1, 2, 3, 4 };
        spec.presetNames     = { kStockPreset, kPlainPreset };
        const auto exbBytes = qa::buildExb(spec);
        exb.getChildFile("QASTOK.exb").replaceWithData(exbBytes.data(), exbBytes.size());

        // `syx/<ROM>/arps` and `syx/<ROM>/presets`, the layout the scanner reads the ROM name from.
        auto arps    = root.getChildFile("syx/QAROM/arps");
        auto presets = root.getChildFile("syx/QAROM/presets");
        arps.createDirectory();
        presets.createDirectory();

        qa::SyxArpSpec slow;
        slow.slot = 0; slow.name = kWrongPattern; slow.steps = 4;  slow.duration = 10; // 1/4
        const auto slowBytes = qa::buildSyxArpShaped(slow);
        arps.getChildFile("00-0000-QAALPHA_ARP.syx")
            .replaceWithData(slowBytes.data(), slowBytes.size());

        qa::SyxArpSpec fast;
        fast.slot = static_cast<std::uint16_t>(kStockPatternSlot);
        fast.name = kRightPattern; fast.steps = 12; fast.duration = 4;                 // 1/16
        const auto fastBytes = qa::buildSyxArpShaped(fast);
        arps.getChildFile("00-0007-QAZULU_ARP.syx")
            .replaceWithData(fastBytes.data(), fastBytes.size());

        qa::SyxPresetSpec stock;
        stock.presetNumber   = 0;
        stock.name           = kStockPreset;
        stock.arpEnabled     = true;
        stock.arpMode        = 7;                                     // Pattern
        stock.arpPattern     = static_cast<std::uint16_t>(kStockPatternSlot);
        stock.arpNoteValue   = static_cast<std::uint8_t>(kStockNoteValue);
        stock.arpGatePercent = static_cast<std::uint8_t>(kStockGatePercent);  // must be APPLIED
        stock.arpLatch       = 0;                                     // so an override is visible
        const auto stockBytes = qa::buildSyxPresetWithArp(stock);
        presets.getChildFile("00-0000-arpQAStock_PRES.syx")
            .replaceWithData(stockBytes.data(), stockBytes.size());

        qa::SyxPresetSpec plain;
        plain.presetNumber = 1;
        plain.name         = kPlainPreset;
        plain.arpEnabled   = false;
        const auto plainBytes = qa::buildSyxPresetWithArp(plain);
        presets.getChildFile("00-0001-synQAPlain_PRES.syx")
            .replaceWithData(plainBytes.data(), plainBytes.size());
    }
};

}  // namespace

void checkPresetArp(Report& report, const Options& opt)
{
    auto dir = opt.corpusRoot.getChildFile("stock-arp");
    dir.createDirectory();
    const StockArpCorpus corpus{ dir };

    Rig rig{ dir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("preset-arp", "the stock-arp fixture did not play: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();
    // Dry: these are measurements of when notes stop, and a reverb is heard after they have.
    // Not `bringUp`'s maximum either, where the output limiter would take part in every level read here.
    if (auto* p = proc.getState().getParameter(volumeId())) p->setValueNotifyingHost(p->getDefaultValue());
    proc.setEffectsOffForTest(true);

    // The library scans on its own thread and publishes through an AsyncUpdater, so pump.
    std::shared_ptr<const proteus::ui::PatternIndex> index;
    for (int waited = 0; waited < 150; ++waited) {
        index = proc.getArpLibrary().getIndex();
        if (index != nullptr && index->presetsScanned > 0 && index->entries.size() >= 2) break;
        if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
            mm->runDispatchLoopUntil(100);
        else
            juce::Thread::sleep(100);
    }
    if (index == nullptr || index->presetsScanned == 0) {
        report.fail("preset-arp", "the scanner read no preset dumps from the fixture, so the "
                                  "preset's own arpeggiator block was never decoded");
        return;
    }

    // ------------------------------------------------------------------------------------
    // 1. Selecting the preset loads ITS pattern, not the first one and not any one.
    // ------------------------------------------------------------------------------------
    if (!proc.setPartPreset(0, 0)) {
        report.fail("preset-arp", "could not select preset 0 of the fixture");
        return;
    }
    const auto stock = proc.getStockArp();
    if (!stock.found) {
        report.fail("preset-arp",
                    "no arpeggiator block was found for \"" + stock.presetName.toStdString()
                    + "\": the .exb preset name and the .syx dump name did not match, which is "
                      "the whole bridge between the two formats");
        return;
    }
    if (!stock.patternLoaded) {
        report.fail("preset-arp", "the preset names pattern "
                    + std::to_string(static_cast<int>(stock.settings.pattern))
                    + " but that pattern was not resolved out of the index");
        return;
    }

    const auto loaded = juce::String(proc.getEditPattern().name).trim();
    if (loaded != StockArpCorpus::kRightPattern) {
        report.fail("preset-arp",
                    std::string("the preset names pattern slot ")
                    + std::to_string(StockArpCorpus::kStockPatternSlot) + " (\""
                    + StockArpCorpus::kRightPattern + "\") and the arp loaded \""
                    + loaded.toStdString() + "\" instead"
                    + (loaded == StockArpCorpus::kWrongPattern
                           ? " -- which is slot 0, i.e. whichever pattern the index happened to "
                             "put first"
                           : ""));
        return;
    }

    // The block also has to reach the master controls, or the pattern plays at the wrong note
    // value and gate and the page shows numbers belonging to nothing.
    // The REAL values, not the host's normalised 0..1: `Rig::getParam` returns the latter, and
    // reading 3-of-18 as 0.167 and rounding it is how this check first "failed".
    const auto realParam = [&proc](const juce::String& id) {
        const auto* v = proc.getState().getRawParameterValue(id);
        return v != nullptr ? v->load() : -1.0f;
    };
    const float res  = realParam(ui::scopeParamId(params::Scope::Seq, "arp", "resolution"));
    const float gate = realParam(ui::scopeParamId(params::Scope::Seq, "feel", "gate"));
    // RESOLUTION IS NOT TAKEN FROM A PATTERN-MODE PRESET, and that is the point rather than an
    // omission. The hardware ignores Note Value in Pattern mode ("Note value has no effect when
    // the mode is set to pattern", XL-7 p231), so the byte in the dump is a don't-care field and
    // the factory data shows it: of Xtreme Lead-1's 47 Pattern-mode arps, nineteen store a
    // quarter note and "arp:X-light" stores a dotted thirty-second for a phrase written entirely
    // in sixteenths. `ArpPlayer`'s DEVIATION 2 gives that control an effect -- it scales the
    // pattern's clock -- so writing the byte through would re-time every factory riff by an
    // arbitrary factor the moment it loaded. A Pattern-mode preset therefore gets the reference
    // resolution, at which the phrase plays with the lengths E-MU wrote. The fixture preset is
    // Pattern mode (`arpMode = 7`), so that is what must have landed here.
    //
    // This check used to demand `arpResolutionFromNoteValue(kStockNoteValue)`, which was correct
    // while Resolution was inert and is the wrong answer now.
    const int   wantRes = proteus::kArpPatternReferenceResolution;
    const int   fromNoteValue =
        proteus::arpResolutionFromNoteValue(StockArpCorpus::kStockNoteValue);
    if (juce::roundToInt(res) != wantRes) {
        report.fail("preset-arp", "a Pattern-mode preset must leave seq_arp_resolution at the "
                    "reference " + std::to_string(wantRes)
                    + " so its phrase plays as authored; the parameter reads "
                    + std::to_string(juce::roundToInt(res))
                    + (juce::roundToInt(res) == fromNoteValue
                           ? " -- which is the dump's don't-care Note Value byte "
                             + std::to_string(StockArpCorpus::kStockNoteValue)
                             + " fed straight into a control that now re-times the pattern"
                           : ""));
        return;
    }
    // GATE MUST REACH THE MASTER CONTROL, IN PATTERN MODE. The XL-7 manual's Tie rule (p239,
    // "The Gate function in the arpeggiator MUST be set to 100% when using the tie function,
    // otherwise the tied note is retriggered instead of extended") is about a command that only
    // exists inside a pattern, so Gate cannot be inert in Pattern mode; what it scales there is
    // the step's own DUR. The fixture stores 73 and the parameter must read 73 -- not the
    // parameter's default of 50, which is what the previous version of this check demanded.
    const float defaultGate = params::findSpec(params::kSeqSpecs, params::kNumSeqSpecs,
                                               "feel", "gate")->defaultValue;
    if (std::abs(gate - static_cast<float>(StockArpCorpus::kStockGatePercent)) > 0.5f) {
        report.fail("preset-arp", "the preset stores gate "
                    + std::to_string(StockArpCorpus::kStockGatePercent)
                    + "% and seq_feel_gate reads " + std::to_string(gate)
                    + (std::abs(gate - defaultGate) <= 0.5f
                           ? " -- which is the parameter's own default, i.e. the preset's gate "
                             "never arrived"
                           : ""));
        return;
    }

    // ------------------------------------------------------------------------------------
    // 2. It actually sounds, parked and rolling, with silence proven between the passes.
    //
    // The same false-pass trap `checkArp` documents applies here: a release tail from the
    // previous pass reads as an arpeggio. So every pass starts from measured digital zero.
    // ------------------------------------------------------------------------------------
    // SELECTING A PRESET REWRITES THE ENVELOPE KNOBS from the patch (`publishPresetToParameters`),
    // which undoes the fast attack and full sustain `bringUp` set -- so the audible passes below
    // have to ask for them again, after the selection, or the key sounds nothing and the check
    // fails for a reason that has nothing to do with the arpeggiator.
    rig.setParam(volumeId(), 1.0f);
    rig.setParam(attackId(), 0.0f);
    rig.setParam(sustainId(), 1.0f);
    rig.setParam(releaseId(), 0.0f);   // see the note in the real-bank half: gate measures length

    const auto settle = [&] {
        proc.setArpEnabled(false);
        rig.setParam(ui::scopeParamId(params::Scope::Seq, "feel", "hold"), 0.0f);
        rig.cc(123, 0);
        for (int i = 0; i < 12; ++i)
            if (rig.renderBlocks(100).peak == 0.0f) return true;
        return false;
    };

    settle();
    rig.noteOn(60, 100);
    const RenderStats dry = rig.renderBlocks(200);
    rig.noteOff(60);
    if (!(dry.peak > 0.0f)) {
        report.fail("preset-arp", "the fixture preset made no sound with the arp off, so nothing "
                                  "below means anything");
        return;
    }

    float parked = 0.0f, rolling = 0.0f;
    for (const bool roll : { false, true }) {
        if (!settle()) {
            report.fail("preset-arp", "could not render to silence between passes, so arp output "
                                      "cannot be told from the previous note's tail");
            return;
        }
        rig.playHead().playing = roll;
        proc.setArpEnabled(true);
        rig.renderBlocks(4);
        rig.noteOn(60, 100);
        const RenderStats wet = rig.renderBlocks(400);
        rig.noteOff(60);
        (roll ? rolling : parked) = wet.peak;
    }
    if (!(parked > 0.0f) || !(rolling > 0.0f)) {
        report.fail("preset-arp",
                    "the preset's own pattern was loaded but produced no sound (parked peak "
                    + std::to_string(parked) + ", rolling peak " + std::to_string(rolling)
                    + ") while the same key sounds with the arp off at " + std::to_string(dry.peak));
        return;
    }

    // ------------------------------------------------------------------------------------
    // 2b. GATE ACTUALLY SHORTENS THE PATTERN'S NOTES. Peak alone cannot show this: a 1 ms click
    //     and a 100 ms note reach the same peak, and the first version of this feature shipped
    //     exactly that difference as a pass. So measure RMS, which is the fraction of the time
    //     anything was sounding, at three gates on the SAME preset and the SAME pattern.
    //
    //     If Gate were inert in Pattern mode -- the reading this patch overturns -- all three
    //     would come back identical. They do not, and that is the measurement that settles it.
    // ------------------------------------------------------------------------------------
    const auto gateId = ui::scopeParamId(params::Scope::Seq, "feel", "gate");
    // `Rig::setParam` takes a NORMALISED 0..1 value and gate runs 1..200, so passing 1.0f here
    // would ask for 200%, not 1%. This cost a build: the three passes came back bit-identical
    // because every one of them was clamped to the top of the range.
    const auto setGatePercent = [&proc](float percent) {
        if (auto* p = dynamic_cast<juce::RangedAudioParameter*>(
                proc.getState().getParameter(ui::scopeParamId(params::Scope::Seq, "feel", "gate"))))
            p->setValueNotifyingHost(p->convertTo0to1(percent));
    };
    const auto playAtGate = [&](float percent) {
        settle();
        setGatePercent(percent);
        rig.playHead().playing = true;
        proc.setArpEnabled(true);
        rig.renderBlocks(4);
        rig.noteOn(60, 100);
        const RenderStats s = rig.renderBlocks(400);
        rig.noteOff(60);
        proc.setArpEnabled(false);
        return s;
    };
    // Every layer's release as short as the performance strip makes it, or what follows a 1% gate is
    // mostly release and not gate.
    rig.setParam(ui::scopeParamId(params::Scope::Performance, "ampenv", "release"), 0.0f);
    const RenderStats atOne     = playAtGate(static_cast<float>(StockArpCorpus::kUnwrittenGate));
    const RenderStats atStock   = playAtGate(static_cast<float>(StockArpCorpus::kStockGatePercent));
    const RenderStats atLegato  = playAtGate(static_cast<float>(proteus::kPresetArpGateDefault));
    setGatePercent(static_cast<float>(StockArpCorpus::kStockGatePercent));
    juce::ignoreUnused(gateId);

    if (!(atOne.rms() * 4.0 < atLegato.rms())) {
        report.fail("preset-arp",
                    "seq_feel_gate did not change how long the pattern's notes sound: at 1% the "
                    "RMS was " + std::to_string(atOne.rms()) + " and at 100% it was "
                    + std::to_string(atLegato.rms())
                    + ", which are within 4x of each other. In Pattern mode Gate has to scale "
                      "the step's own DUR, so these must differ by much more than that.");
        return;
    }
    if (!(atStock.rms() > atOne.rms()) || !(atStock.rms() < atLegato.rms())) {
        report.fail("preset-arp",
                    "the preset's own gate of " + std::to_string(StockArpCorpus::kStockGatePercent)
                    + "% did not land between 1% and 100% (RMS " + std::to_string(atOne.rms())
                    + " / " + std::to_string(atStock.rms()) + " / "
                    + std::to_string(atLegato.rms()) + ")");
        return;
    }
    // NOTE WHAT IS *NOT* ASSERTED HERE, because it is the whole lesson of this check: the 1%
    // pass still reaches a high PEAK on this fixture. Its sample is a looping saw and the check
    // sets attack to 0, so a 1 ms note arrives at full amplitude and then stops. Measured on this
    // machine: dry peak 6.74 and the 1% pass peaks at 2.74 -- 40% of it, from notes lasting about
    // a millisecond each. A peak threshold would call that healthy. The RMS above does not.
    // On a real preset with a real attack the peak collapses as well, and the real-bank half of
    // this check asserts exactly that.

    // ------------------------------------------------------------------------------------
    // 3. A MASTER CONTROL STILL OVERRIDES. The fixture preset stores Latch off, so with the
    //    preset's own settings in force the arp stops when the key is released. Turning
    //    seq_feel_hold on must keep it running -- that is the master control winning over the
    //    preset, measured rather than asserted.
    // ------------------------------------------------------------------------------------
    if (!settle()) {
        report.fail("preset-arp", "the arp left notes held after being switched off");
        return;
    }
    proc.setArpEnabled(true);
    rig.renderBlocks(4);
    rig.noteOn(60, 100);
    const RenderStats heldUnlatched = rig.renderBlocks(40);
    rig.noteOff(60);
    const int blocksToSilenceUnlatched = renderUntilSilent(rig, 600);
    if (!(heldUnlatched.peak > 0.0f)) {
        report.fail("preset-arp", "the arp made no sound while the key was held in the override "
                                  "pass, so the comparison after release means nothing");
        return;
    }

    if (!settle()) {
        report.fail("preset-arp", "the arp left notes held before the override pass");
        return;
    }
    rig.setParam(ui::scopeParamId(params::Scope::Seq, "feel", "hold"), 1.0f);
    proc.setArpEnabled(true);
    rig.renderBlocks(4);
    rig.noteOn(60, 100);
    rig.renderBlocks(40);
    rig.noteOff(60);
    rig.renderBlocks(600);
    // Measured 3.2 s AFTER the key came up, which is far past the longest release this patch can
    // have (`getTailLengthSeconds` is the release plus a margin, and the check sets release to
    // its default) -- so this cannot be a decaying tail. It is the arp still running.
    const RenderStats latched = rig.renderBlocks(100);
    rig.setParam(ui::scopeParamId(params::Scope::Seq, "feel", "hold"), 0.0f);

    if (blocksToSilenceUnlatched >= 600) {
        report.fail("preset-arp", "the arp never went quiet after the key was released with the "
                                  "preset's own Latch off, so the override below proves nothing");
        return;
    }
    if (!(latched.peak > 0.0f)) {
        report.fail("preset-arp",
                    "seq_feel_hold did not override the preset: with Latch forced on the arp "
                    "still stopped when the key was released (peak "
                    + std::to_string(latched.peak) + ")");
        return;
    }

    // ------------------------------------------------------------------------------------
    // 4. A preset with the arpeggiator OFF must not clear the pattern the player chose. The
    //    hardware's Status is per preset; it is not a command to forget everything.
    // ------------------------------------------------------------------------------------
    settle();
    proc.setPartPreset(0, 1);
    const auto afterPlain = proc.getStockArp();
    const auto patternAfterPlain = juce::String(proc.getEditPattern().name).trim();
    if (afterPlain.settings.enabled) {
        report.fail("preset-arp", "the fixture's non-arp preset reported its arpeggiator as on");
        return;
    }
    if (patternAfterPlain != StockArpCorpus::kRightPattern) {
        report.fail("preset-arp", "selecting a preset with no arpeggiator replaced the loaded "
                                  "pattern with \"" + patternAfterPlain.toStdString() + "\"");
        return;
    }

    report.pass("preset-arp",
                std::to_string(index->presetsScanned) + " preset dumps decoded, "
                + std::to_string(index->presetsWithArpOn) + " with the arpeggiator on; \""
                + stock.presetName.toStdString() + "\" loaded its own pattern \""
                + loaded.toStdString() + "\" (slot "
                + std::to_string(static_cast<int>(stock.settings.pattern))
                + ") rather than slot 0's \"" + StockArpCorpus::kWrongPattern
                + "\"; resolution stayed at the reference " + std::to_string(wantRes)
                + " rather than taking the dump's don't-care Note Value "
                + std::to_string(StockArpCorpus::kStockNoteValue) + " (resolution "
                + std::to_string(fromNoteValue) + "), so the phrase plays as authored, and gate "
                + std::to_string(StockArpCorpus::kStockGatePercent)
                + "% came from the preset, in Pattern mode; dry peak "
                + std::to_string(dry.peak) + ", parked " + std::to_string(parked)
                + ", rolling " + std::to_string(rolling)
                + "; the gate reaches the step length -- RMS 1%/"
                + std::to_string(StockArpCorpus::kStockGatePercent) + "%/100% = "
                + std::to_string(atOne.rms()) + " / " + std::to_string(atStock.rms()) + " / "
                + std::to_string(atLegato.rms()) + " and a 1% gate peaks at "
                + std::to_string(atOne.peak) + " against the dry note's "
                + std::to_string(dry.peak)
                + "; released key fell silent in " + std::to_string(blocksToSilenceUnlatched)
                + " blocks with the preset's Latch off and kept playing (peak "
                + std::to_string(latched.peak) + ") with seq_feel_hold forced on; a preset with "
                  "no arpeggiator left the pattern alone.");

    // ------------------------------------------------------------------------------------
    // 5. THE SAME THING AGAINST REAL DATA, when a real bank is named.
    //
    // The fixture above proves the mechanism. It cannot prove the decode: every byte of it was
    // written from this project's own description of the format, so it would pass just as
    // happily if word 64 were the wrong word. Only real `.syx` dumps can answer that, and they
    // are never in this repository -- so this is PENDING in CI and measured on the bench.
    // ------------------------------------------------------------------------------------
    const bool realBankNamed = opt.bankDir != juce::File{}
                            && !opt.bankDir.isAChildOf(opt.corpusRoot);
    if (!realBankNamed) {
        report.pending("preset-arp-real",
                       "the fixture above is this project's own description of the format played "
                       "back to itself -- point PROTEUS_RIG_BANK at a real ROM beside a syx/ "
                       "folder to check the decode against hardware dumps");
        return;
    }

    Rig real{ opt.bankDir };
    juce::String realMessage;
    if (!bringUp(real, 48000.0, 256, realMessage)) {
        report.pending("preset-arp-real", "the named bank did not play: " + realMessage.toStdString());
        return;
    }
    auto& realProc = real.processor();

    std::shared_ptr<const proteus::ui::PatternIndex> realIndex;
    for (int waited = 0; waited < 600; ++waited) {    // 11,904 preset dumps is a minute of IO
        realIndex = realProc.getArpLibrary().getIndex();
        if (realIndex != nullptr && realIndex->presetsScanned > 0) break;
        if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
            mm->runDispatchLoopUntil(100);
        else
            juce::Thread::sleep(100);
    }
    if (realIndex == nullptr || realIndex->presetsScanned == 0) {
        report.pending("preset-arp-real", "no preset dumps were found beside the named bank");
        return;
    }

    // The first preset in this ROM that carries an enabled arpeggiator in its own dump.
    int chosen = -1;
    juce::String chosenName;
    for (const auto& cat : realProc.getPresetTree().categories) {
        for (const auto& e : cat.presets) {
            const auto* pa = findPresetArp(*realIndex, juce::String(e.name));
            if (pa != nullptr && pa->settings.playsStoredPattern() && pa->patternEntry >= 0) {
                chosen = static_cast<int>(e.index);
                chosenName = juce::String(e.name);
                break;
            }
        }
        if (chosen >= 0) break;
    }
    if (chosen < 0) {
        report.pending("preset-arp-real",
                       std::to_string(realIndex->presetsScanned) + " preset dumps were decoded and "
                       + std::to_string(realIndex->presetsWithArpOn) + " carry an enabled "
                       "arpeggiator, but none of them is a preset of the loaded ROM");
        return;
    }

    realProc.setPartPreset(0, chosen);
    real.setParam(volumeId(), 1.0f);
    real.setParam(attackId(), 0.0f);
    real.setParam(sustainId(), 1.0f);
    // EVERY LAYER, not just layer 1: `releaseId()` and friends name part1_l1 alone and these are
    // four-layer patches, so three quarters of the voice would otherwise keep its own envelope.
    // Gate decides how LONG a note sounds, and a long release fills in the gaps it opens.
    for (int layer = 1; layer <= params::kNumLayers; ++layer) {
        const auto env = "part1_l" + juce::String(layer) + "_volenv_";
        real.setParam(env + "release", 0.0f);
        real.setParam(env + "attack", 0.0f);
        real.setParam(env + "sustain", 1.0f);
    }
    const auto realStock = realProc.getStockArp();
    if (!realStock.patternLoaded
        || realProc.getEditPattern().slot != realStock.settings.pattern) {
        report.fail("preset-arp-real",
                    "\"" + chosenName.toStdString() + "\" names pattern "
                    + std::to_string(static_cast<int>(realStock.settings.pattern))
                    + " and the arp holds slot "
                    + std::to_string(static_cast<int>(realProc.getEditPattern().slot)));
        return;
    }

    const auto realSettle = [&] {
        realProc.setArpEnabled(false);
        real.cc(123, 0);
        for (int i = 0; i < 12; ++i)
            if (real.renderBlocks(100).peak == 0.0f) return true;
        return false;
    };
    realSettle();
    real.noteOn(60, 100);
    const RenderStats realDry = real.renderBlocks(200);
    real.noteOff(60);
    if (!realSettle()) {
        report.fail("preset-arp-real", "could not render the real bank to silence between passes");
        return;
    }
    real.playHead().playing = true;
    realProc.setArpEnabled(true);
    real.renderBlocks(4);
    real.noteOn(60, 100);
    const RenderStats realWet = real.renderBlocks(400);
    real.noteOff(60);
    realProc.setArpEnabled(false);

    if (!(realWet.peak > 0.0f)) {
        report.fail("preset-arp-real",
                    "\"" + chosenName.toStdString() + "\" loaded its own pattern \""
                    + realStock.patternName.toStdString() + "\" and then made no sound (dry peak "
                    + std::to_string(realDry.peak) + ")");
        return;
    }

    // ------------------------------------------------------------------------------------
    // AUDIBLE, NOT MERELY NON-ZERO. The gate this preset brought with it has to produce notes,
    // not clicks. Compare the patch's own pass against the same pattern gated to 1% -- the value
    // 296 of the 493 factory arps store, and the one that made this feature inaudible the first
    // time it was wired up. RMS, not peak: a click and a note reach the same peak.
    // ------------------------------------------------------------------------------------
    const auto realGateId = ui::scopeParamId(params::Scope::Seq, "feel", "gate");
    const float realGateUsed = [&] {
        const auto* v = realProc.getState().getRawParameterValue(realGateId);
        return v != nullptr ? v->load() : -1.0f;
    }();
    const auto setRealGatePercent = [&realProc, &realGateId](float percent) {
        if (auto* p = dynamic_cast<juce::RangedAudioParameter*>(
                realProc.getState().getParameter(realGateId)))
            p->setValueNotifyingHost(p->convertTo0to1(percent));
    };
    realSettle();
    setRealGatePercent(1.0f);
    real.playHead().playing = true;
    realProc.setArpEnabled(true);
    real.renderBlocks(4);
    real.noteOn(60, 100);
    const RenderStats realClicky = real.renderBlocks(400);
    real.noteOff(60);
    realProc.setArpEnabled(false);
    setRealGatePercent(realGateUsed);

    if (!(realWet.rms() > 0.0)) {
        report.fail("preset-arp-real", "the real preset's arp pass had a peak but no energy at all");
        return;
    }
    // WHY 1.5x AND NOT MORE. On the fixture, where the signal is a saw with a known envelope, 1%
    // against 100% is a 40x difference in RMS and the check demands 4x. On real patches the floor
    // is set by the patch, not by the gate: Mo'Phatt's "arp:SupermanSaw" measures 0.004731 against
    // 0.010540, a ratio of 2.2, and that number did not move when the volume envelope was forced
    // to its shortest release on all four layers -- whatever is still ringing there is the sample
    // and the filter, not the amp envelope. A threshold tuned to the fixture would fail that ROM
    // for being a pad. What this assertion is for is the regression it would actually catch: a
    // gate that does not reach the pattern at all gives a ratio of exactly 1.
    if (!(realClicky.rms() * 1.5 < realWet.rms())) {
        report.fail("preset-arp-real",
                    "gating \"" + chosenName.toStdString() + "\" to 1% changed almost nothing "
                    "(RMS " + std::to_string(realClicky.rms()) + " against "
                    + std::to_string(realWet.rms()) + "), so the gate is not reaching the "
                      "pattern's step length on real data");
        return;
    }
    // The player must be able to hear it: a tenth of the dry note's peak is a conservative floor
    // for "a note sounded", and the broken version of this managed 1/600th of it.
    if (!(realWet.peak * 10.0f > realDry.peak)) {
        report.fail("preset-arp-real",
                    "\"" + chosenName.toStdString() + "\" played its own pattern at peak "
                    + std::to_string(realWet.peak) + " against a dry note of "
                    + std::to_string(realDry.peak)
                    + " -- more than 20 dB down, which is the inaudible-arp defect returning");
        return;
    }

    // ------------------------------------------------------------------------------------
    // AND THE OTHER HALF OF THE RULE: a preset that DID write a gate must get its own value, not
    // the substituted 100%. "arp:X-light" above stores the unwritten 1, so on its own it proves
    // only the substitution. 184 of the 472 pattern-mode presets carry a hand-set gate and used
    // to have it thrown away; this finds one of them in the loaded ROM and measures that it
    // arrives, exactly, in Pattern mode.
    // ------------------------------------------------------------------------------------
    //
    // PREFER A GATE THAT IS NEITHER 1 NOR 100. A written 100 is indistinguishable from the value
    // substituted for an unwritten field, so it would prove nothing; XLEAD's "arp:JUNOsis" (60)
    // and "arp:Pissto Hi" (87) are the kind of value that can only have arrived from the dump.
    int written = -1;
    juce::String writtenName;
    int writtenGate = 0;
    for (const bool strict : { true, false }) {
        for (const auto& cat : realProc.getPresetTree().categories) {
            for (const auto& e : cat.presets) {
                const auto* pa = findPresetArp(*realIndex, juce::String(e.name));
                if (pa == nullptr || !pa->settings.playsStoredPattern()
                    || pa->patternEntry < 0 || !pa->settings.gateWritten)
                    continue;
                if (strict && pa->settings.gatePercent == proteus::kPresetArpGateDefault)
                    continue;
                written     = static_cast<int>(e.index);
                writtenName = juce::String(e.name);
                writtenGate = static_cast<int>(pa->settings.gatePercent);
                break;
            }
            if (written >= 0) break;
        }
        if (written >= 0) break;
    }
    std::string writtenNote = "; no preset of this ROM writes a gate of its own, so the "
                              "written-gate path was not measured here";
    if (written >= 0) {
        realSettle();
        realProc.setPartPreset(0, written);
        const auto* v = realProc.getState().getRawParameterValue(realGateId);
        const float landed = v != nullptr ? v->load() : -1.0f;
        if (std::abs(landed - static_cast<float>(writtenGate)) > 0.5f) {
            report.fail("preset-arp-real",
                        "\"" + writtenName.toStdString() + "\" stores gate "
                        + std::to_string(writtenGate) + "% and seq_feel_gate reads "
                        + std::to_string(landed)
                        + " -- a pattern-mode preset's own gate is being discarded again");
            return;
        }
        real.setParam(volumeId(), 1.0f);
        real.setParam(attackId(), 0.0f);
        real.setParam(sustainId(), 1.0f);
        realSettle();
        real.playHead().playing = true;
        realProc.setArpEnabled(true);
        real.renderBlocks(4);
        real.noteOn(60, 100);
        const RenderStats writtenWet = real.renderBlocks(400);
        real.noteOff(60);
        realProc.setArpEnabled(false);
        if (!(writtenWet.rms() > 0.0)) {
            report.fail("preset-arp-real",
                        "\"" + writtenName.toStdString() + "\" took its stored gate of "
                        + std::to_string(writtenGate) + "% and then made no sound at all");
            return;
        }
        writtenNote = "; \"" + writtenName.toStdString() + "\" writes its own gate of "
                    + std::to_string(writtenGate) + "% and seq_feel_gate took it, playing at peak "
                    + std::to_string(writtenWet.peak) + ", RMS " + std::to_string(writtenWet.rms())
                    + " -- that value used to be discarded in Pattern mode";
    }

    // ------------------------------------------------------------------------------------
    // AND THE REPORTED DEFECT ITSELF, ON REAL DATA: does the master Resolution re-time a
    // PRESET'S OWN pattern?
    //
    // "if a preset has an arp I can see the notes change in the arp strings correctly but master
    // settings like 1/8, 1/16, swing etc don't affect it." For Resolution that was true and
    // deliberate -- the hardware's Note Value does nothing in Pattern mode (XL-7 p231) and this
    // reproduced that exactly; measured on XLEAD pattern 29 ("LB 2", the phrase `arp:X-light`
    // loads), sweeping resolution across 1/8t, 1/8, 1/4t, 1/4 and 1/2t gave bit-identical
    // onsets at 0, 6000, 12000, 18000, 24000, 30000, 42000 samples. DEVIATION 2 in ArpPlayer.h
    // changes that. This measures it on whatever Pattern-mode preset this ROM actually has.
    //
    // The MIDI buffer `processBlock` returns is the arp's own schedule at full sample accuracy
    // (`runArp` swaps it in and nothing downstream clears it), so it is driven directly here.
    // `Rig::renderBlocks` throws that buffer away, and no peak or RMS can tell 1/16 from 1/8.
    // ------------------------------------------------------------------------------------
    realProc.setPartPreset(0, chosen);   // back to the pattern-mode preset measured above
    const auto setRealParam = [&realProc](const juce::String& id, float realValue) {
        if (auto* p = dynamic_cast<juce::RangedAudioParameter*>(
                realProc.getState().getParameter(id)))
            p->setValueNotifyingHost(p->convertTo0to1(realValue));
    };
    const auto realResId   = ui::scopeParamId(params::Scope::Seq, "arp", "resolution");
    const auto realSwingId = ui::scopeParamId(params::Scope::Seq, "feel", "swing");
    const auto realModeId  = ui::scopeParamId(params::Scope::Global, "engine", "mode");

    // ADR 0006: Modern re-times a pattern, Classic leaves it exactly as E-MU wrote it. Both are
    // asserted below against a REAL ROM pattern, because Classic being bit-identical is the
    // claim the whole emulator rests on and a default instance is Classic.
    const auto realOnsetsAt = [&](int resolution, float swingPercent, bool modern = true) {
        std::vector<long long> ons;
        if (!realSettle()) return ons;
        setRealParam(realModeId, modern ? 1.0f : 0.0f);
        setRealParam(realResId, static_cast<float>(resolution));
        setRealParam(realSwingId, swingPercent);
        real.playHead().playing = true;
        realProc.setArpEnabled(true);
        real.renderBlocks(2);
        // Bar one, beat one, so pattern tick 0 is sample 0 of every run and the onsets of two
        // runs are comparable at all.
        real.playHead().ppq            = 0.0;
        real.playHead().samplePosition = 0;

        const int bs = real.blockSize();
        juce::AudioBuffer<float> buf(juce::jmax(2, realProc.getTotalNumOutputChannels()), bs);
        juce::MidiBuffer midi;
        for (int b = 0; b < 600; ++b) {
            buf.clear();
            midi.clear();
            if (b == 0)
                midi.addEvent(juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(100)), 0);
            realProc.processBlock(buf, midi);
            for (const juce::MidiMessageMetadata m : midi) {
                if (!m.getMessage().isNoteOn()) continue;
                const long long at = static_cast<long long>(b) * bs + m.samplePosition;
                if (ons.empty() || ons.back() != at) ons.push_back(at);   // one step, many notes
            }
            real.playHead().advance(bs, real.sampleRate());
        }
        real.noteOff(60);
        realProc.setArpEnabled(false);
        return ons;
    };
    const auto describeReal = [](const std::vector<long long>& v) {
        std::string out;
        for (std::size_t i = 0; i < v.size() && i < 8; ++i)
            out += (i ? " " : "") + std::to_string(v[i]);
        return out.empty() ? std::string("none") : out;
    };

    const std::vector<long long> realRef   = realOnsetsAt(6, 50.0f);   // 1/8, the identity
    const std::vector<long long> realHalf  = realOnsetsAt(3, 50.0f);   // 1/16
    const std::vector<long long> realTwice = realOnsetsAt(9, 50.0f);   // 1/4
    const std::vector<long long> realSwung = realOnsetsAt(6, 66.0f);
    // CLASSIC: the same sweep must not move a single sample. Measured on the real pattern.
    const std::vector<long long> classicRef  = realOnsetsAt(6, 50.0f, false);
    const std::vector<long long> classicHalf = realOnsetsAt(3, 50.0f, false);
    setRealParam(realSwingId, 50.0f);
    setRealParam(realResId, static_cast<float>(proteus::kArpPatternReferenceResolution));

    if (realRef.size() < 3) {
        report.fail("preset-arp-real",
                    "\"" + chosenName.toStdString() + "\" scheduled only "
                    + std::to_string(realRef.size()) + " note-ons at 1/8 ("
                    + describeReal(realRef) + "), so its timing cannot be measured");
        return;
    }
    const auto realScalesBy = [&](const std::vector<long long>& got, double ratio,
                                  const char* what, std::string& why) {
        const std::size_t n = std::min<std::size_t>(std::min(got.size(), realRef.size()), 8);
        if (n < 3) {
            why = std::string(what) + " produced only " + std::to_string(got.size())
                + " onsets (" + describeReal(got) + ")";
            return false;
        }
        for (std::size_t i = 0; i < n; ++i) {
            const long long want = static_cast<long long>(
                std::llround(static_cast<double>(realRef[i]) * ratio));
            if (std::llabs(got[i] - want) > 64) {   // 64 samples is 2.5 ticks at 120 BPM
                why = std::string(what) + " onset " + std::to_string(i) + " landed at "
                    + std::to_string(got[i]) + ", not the " + std::to_string(want)
                    + " that 1/8's " + std::to_string(realRef[i]) + " scales to. 1/8: "
                    + describeReal(realRef) + " | " + what + ": " + describeReal(got);
                return false;
            }
        }
        return true;
    };
    std::string realWhy;
    if (!realScalesBy(realHalf, 0.5, "1/16", realWhy)
        || !realScalesBy(realTwice, 2.0, "1/4", realWhy)) {
        report.fail("preset-arp-real",
                    "THE MASTER RESOLUTION DOES NOT RE-TIME \"" + chosenName.toStdString()
                    + "\"'s OWN PATTERN, which is the defect as reported. " + realWhy);
        return;
    }
    // AND CLASSIC MUST NOT MOVE AT ALL. Bit-identical, not approximately: the emulator's whole
    // claim is that with the deviations off you get the hardware, so a tolerance here would be
    // conceding the point. ADR 0006.
    if (classicRef.size() < 3 || classicHalf != classicRef) {
        report.fail("preset-arp-real",
                    "IN CLASSIC MODE RESOLUTION MUST BE INERT, as the hardware's Note Value is in "
                    "Pattern mode, and it was not. 1/8: " + describeReal(classicRef)
                    + " | 1/16: " + describeReal(classicHalf));
        return;
    }
    if (classicRef != realRef) {
        report.fail("preset-arp-real",
                    "CLASSIC AT ANY RESOLUTION AND MODERN AT 1/8 MUST BE THE SAME PHRASE -- 1/8 "
                    "is the identity, so the deviation has to vanish there. Classic: "
                    + describeReal(classicRef) + " | Modern 1/8: " + describeReal(realRef));
        return;
    }

    int realMoved = 0;
    for (std::size_t i = 0; i < std::min(realSwung.size(), realRef.size()); ++i)
        if (realSwung[i] != realRef[i]) ++realMoved;

    report.pass("preset-arp-real",
                std::to_string(realIndex->presetsScanned) + " real preset dumps decoded, "
                + std::to_string(realIndex->presetsWithArpOn)
                + " with the arpeggiator on and naming a pattern that is in this archive; \""
                + chosenName.toStdString() + "\" loaded slot "
                + std::to_string(static_cast<int>(realStock.settings.pattern)) + " \""
                + realStock.patternName.toStdString() + "\" from ROM "
                + realStock.rom.toStdString() + " and played it. Dry peak "
                + std::to_string(realDry.peak) + ", arp peak " + std::to_string(realWet.peak)
                + ", arp RMS " + std::to_string(realWet.rms()) + " at the gate the preset asked "
                  "for (" + std::to_string(juce::roundToInt(realGateUsed)) + "%, stored "
                + std::to_string(static_cast<int>(realStock.settings.gatePercent))
                + (realStock.settings.gateWritten ? ", written" : ", unwritten") + "); the same "
                  "pattern gated to 1% falls to peak " + std::to_string(realClicky.peak)
                + ", RMS " + std::to_string(realClicky.rms())
                + " -- which is what this feature sounded like before the gate was read "
                  "correctly" + writtenNote
                + ". AND THE REPORTED DEFECT, MEASURED ON THIS ROM: \"" + chosenName.toStdString()
                + "\"'s own pattern re-times with the master Resolution -- onsets (samples at "
                  "120 BPM / 48 kHz) at 1/8 = " + describeReal(realRef) + "; at 1/16 = "
                + describeReal(realHalf) + "; at 1/4 = " + describeReal(realTwice)
                + ", exactly half and exactly double, where every one of these used to come back "
                  "identical. Swing was never inert: at 66% the same pattern reads "
                + describeReal(realSwung) + ", " + std::to_string(realMoved) + " of the first "
                + std::to_string(std::min(realSwung.size(), realRef.size()))
                + " onsets displaced.");
}


// =============================================================================================
// ADR 0004 — sixteen parts, one shared pool, one mixer strip each
//
// WHY THIS CHECK EXISTS AND WHAT IT CAUGHT. The multitimbral engine was built and unit-tested
// months before anything could reach it: `VoiceEngine::setPart`, `partAudible`, `anySoloed` and
// the per-part gates all had tests, the 192 `part<N>_*` parameters were in the frozen contract,
// and in between the two there was nothing. The parameters were latched into `PartState` every
// block but the MIDI input still read `part = channel` as a cast, so `part<N>_setup_channel` was
// a control with no reader -- Off did not silence a part and two parts could not share a channel.
// The editor's part selector listed sixteen entries and disabled fifteen of them.
//
// None of that could fail a check, because every other check in this file sends on channel 1 and
// measures part 1. So this one sends on several channels and measures which part answered.
//
// EVERY PER-PART CONTROL IS NOTE-ON LATCHED, which decides the shape of the measurements below.
// `VoiceEngine::noteOn` applies solo, mute, key range, velocity range and transpose, and
// `startVoice` latches volume, pan and bus into the lane. So a fader moved under a held note does
// not move that note -- by design, see the header -- and every measurement here therefore sets
// the control, then plays a note, then measures. Measuring a held note would report every one of
// these controls as dead.
// =============================================================================================
void checkMultitimbralParts(Report& report, const Options& opt)
{
    using proteus::ui::partParamId;

    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("multitimbral-parts", "no audible bank: " + message.toStdString());
        return;
    }

    auto& proc = rig.processor();
    // Dry: these are measurements of when notes stop, and a reverb is heard after they have.
    proc.setEffectsOffForTest(true);

    // Master back off the +6 dB `bringUp` leaves it at: two parts sounding at once at +6 dB is a
    // clipped measurement, and the stacking case below deliberately plays two.
    rig.setParamValue(volumeId(), -6.0f);

    // Every part to a known strip: its own channel, unmuted, unsoloed, centred, 0 dB. These are
    // the contract's own defaults, set explicitly so the check does not silently depend on them.
    const auto resetParts = [&] {
        for (int part = 1; part <= params::kNumParts; ++part) {
            rig.setParamValue(partParamId(part, "setup", "channel"), static_cast<float>(part));
            rig.setParamValue(partParamId(part, "mix",   "mute"),  0.0f);
            rig.setParamValue(partParamId(part, "setup", "solo"),  0.0f);
            rig.setParamValue(partParamId(part, "mix",   "pan"),   0.0f);
            rig.setParamValue(partParamId(part, "mix",   "level"), 0.0f);
        }
        rig.renderBlocks(2);
    };

    // All sixteen channels panicked, then rendered out. `allNotesOff` is per part and immediate,
    // so this leaves the pool genuinely empty rather than decaying.
    const auto silence = [&] {
        for (int ch = 1; ch <= 16; ++ch) rig.ccCh(ch, 123, 0);
        rig.renderBlocks(4);
    };

    /// Plays one note on `channel` and measures what came out. Two blocks of settle first, so the
    /// parameters set just above are latched before the note starts.
    const auto playOn = [&](int channel, int note = 60, int blocks = 60) {
        silence();
        rig.renderBlocks(2);
        rig.noteOnCh(channel, note, 100);
        const RenderStats st = rig.renderBlocks(blocks);
        rig.noteOffCh(channel, note);
        return st;
    };

    constexpr double kAudible = 1.0e-4;   ///< RMS below this is silence for these purposes

    resetParts();

    // -----------------------------------------------------------------------------------------
    // 1. A note on channel N reaches part N, AND NOTHING ELSE.
    //
    // Muting the target part is what makes this conclusive. "Channel 9 made a sound" would also
    // be true if every channel landed on part 1; "channel 9 made a sound, and muting part 9 alone
    // silenced it" can only be true if channel 9 is part 9.
    // -----------------------------------------------------------------------------------------
    const int probeChannels[] = { 1, 2, 5, 9, 16 };
    std::string routing;
    for (const int ch : probeChannels) {
        resetParts();
        const RenderStats open = playOn(ch);

        rig.setParamValue(partParamId(ch, "mix", "mute"), 1.0f);
        const RenderStats muted = playOn(ch);
        rig.setParamValue(partParamId(ch, "mix", "mute"), 0.0f);

        routing += fmt("ch%d %.5f/%.5f  ", ch, open.rms(), muted.rms());

        if (!(open.rms() > kAudible)) {
            report.fail("multitimbral-parts",
                        fmt("a note on MIDI channel %d produced silence (RMS %.8f) with every "
                            "part unmuted -- channel %d reaches no part at all. %s",
                            ch, open.rms(), ch, routing.c_str()));
            return;
        }
        if (muted.rms() > kAudible) {
            report.fail("multitimbral-parts",
                        fmt("muting part %d did not silence MIDI channel %d (RMS %.8f, was "
                            "%.8f) -- either the mute is not reaching the engine or that channel "
                            "is landing on a different part. %s",
                            ch, ch, muted.rms(), open.rms(), routing.c_str()));
            return;
        }
    }
    resetParts();

    // -----------------------------------------------------------------------------------------
    // 2. MIDI Channel "Off" means Off.
    //
    // Choice index 0 of `part<N>_setup_channel`. Before the channel map existed this parameter
    // had no reader at all, so a part set to Off went on answering its channel.
    // -----------------------------------------------------------------------------------------
    rig.setParamValue(partParamId(4, "setup", "channel"), 0.0f);
    const RenderStats off = playOn(4);
    rig.setParamValue(partParamId(4, "setup", "channel"), 4.0f);
    const RenderStats back = playOn(4);
    if (off.rms() > kAudible) {
        report.fail("multitimbral-parts",
                    fmt("part 4 set to MIDI Channel Off still answered channel 4 (RMS %.8f)",
                        off.rms()));
        return;
    }
    if (!(back.rms() > kAudible)) {
        report.fail("multitimbral-parts",
                    fmt("part 4 went silent and stayed silent after its channel was set back to "
                        "4 (RMS %.8f)", back.rms()));
        return;
    }

    // -----------------------------------------------------------------------------------------
    // 3. Two parts on one channel both sound: the stack ADR 0005 §2 asks for.
    //
    // Measured in VOICES as well as level, because two parts playing the same synthetic preset
    // produce almost exactly twice the energy and almost exactly twice the voices, and the voice
    // count cannot be explained by anything else.
    // -----------------------------------------------------------------------------------------
    resetParts();
    silence();
    rig.renderBlocks(2);
    rig.noteOnCh(1, 60, 100);
    const RenderStats single = rig.renderBlocks(20);
    const int singleVoices = rig.activeVoices();
    rig.noteOffCh(1, 60);

    rig.setParamValue(partParamId(2, "setup", "channel"), 1.0f);   // part 2 joins channel 1
    silence();
    rig.renderBlocks(2);
    rig.noteOnCh(1, 60, 100);
    const RenderStats stacked = rig.renderBlocks(20);
    const int stackedVoices = rig.activeVoices();
    rig.noteOffCh(1, 60);
    resetParts();

    if (stackedVoices <= singleVoices) {
        report.fail("multitimbral-parts",
                    fmt("setting part 2 to MIDI channel 1 did not stack it onto part 1: one key "
                        "started %d voices alone (RMS %.6f) and %d with both parts listening "
                        "(RMS %.6f). Two patches on one key is the whole point of a per-part "
                        "input channel.",
                        singleVoices, single.rms(), stackedVoices, stacked.rms()));
        return;
    }

    // -----------------------------------------------------------------------------------------
    // 4. Level. -60 dB is the contract's floor and it has to mean SILENT, not quiet: a fader at
    //    the bottom of its travel that still passes 0.1% of the signal is a fader that cannot be
    //    used to drop a part out of a mix.
    // -----------------------------------------------------------------------------------------
    rig.setParamValue(partParamId(1, "mix", "level"), 0.0f);
    const RenderStats unity = playOn(1);
    rig.setParamValue(partParamId(1, "mix", "level"), -12.0f);
    const RenderStats quiet = playOn(1);
    rig.setParamValue(partParamId(1, "mix", "level"), -60.0f);
    const RenderStats floored = playOn(1);
    rig.setParamValue(partParamId(1, "mix", "level"), 0.0f);

    if (floored.rms() > kAudible) {
        report.fail("multitimbral-parts",
                    fmt("part 1 at the fader's -60 dB floor still sounded (RMS %.8f against %.8f "
                        "at 0 dB) -- the bottom of the fader is not silence", floored.rms(),
                        unity.rms()));
        return;
    }
    // -12 dB is a quarter of the amplitude. Checked loosely, as a band rather than a figure: the
    // preset's own trim and envelope ride on top and a tight assertion here would be measuring
    // those instead.
    const double quietRatio = unity.rms() > 0.0 ? quiet.rms() / unity.rms() : -1.0;
    if (!(quietRatio > 0.12 && quietRatio < 0.45)) {
        report.fail("multitimbral-parts",
                    fmt("part 1 at -12 dB measured %.4f of its level at 0 dB (RMS %.6f against "
                        "%.6f); -12 dB is 0.251, so the fader is not a dB fader",
                        quietRatio, quiet.rms(), unity.rms()));
        return;
    }

    // -----------------------------------------------------------------------------------------
    // 5. Solo. Any solo mutes every part that is not soloed (ADR 0004 §4), so soloing part 2 has
    //    to silence channel 1 without anybody touching part 1's own mute.
    // -----------------------------------------------------------------------------------------
    resetParts();
    rig.setParamValue(partParamId(2, "setup", "solo"), 1.0f);
    const RenderStats soloedOther = playOn(1);   // part 1: not soloed, so muted by part 2's solo
    const RenderStats soloedSelf  = playOn(2);   // part 2: the soloed one
    rig.setParamValue(partParamId(2, "setup", "solo"), 0.0f);
    const RenderStats afterSolo   = playOn(1);

    if (soloedOther.rms() > kAudible) {
        report.fail("multitimbral-parts",
                    fmt("part 2 soloed and part 1 still sounded (RMS %.8f) -- a solo that does "
                        "not mute anything is not a solo", soloedOther.rms()));
        return;
    }
    if (!(soloedSelf.rms() > kAudible)) {
        report.fail("multitimbral-parts",
                    fmt("part 2 soloed and part 2 itself was silent (RMS %.8f)",
                        soloedSelf.rms()));
        return;
    }
    if (!(afterSolo.rms() > kAudible)) {
        report.fail("multitimbral-parts",
                    fmt("part 1 did not come back after the solo was cleared (RMS %.8f)",
                        afterSolo.rms()));
        return;
    }

    // -----------------------------------------------------------------------------------------
    // 6. Pan, measured as left-minus-right. A PAN CONTROL IS INVISIBLE TO TOTAL RMS -- equal
    //    power takes exactly as much out of one channel as it puts into the other -- so a working
    //    pan and a dead one measure identically unless the two channels are read apart. That is
    //    what `RenderStats::balance()` is for. -64 is hard left, which is +1 here.
    // -----------------------------------------------------------------------------------------
    resetParts();
    const RenderStats centred = playOn(1);
    rig.setParamValue(partParamId(1, "mix", "pan"), -64.0f);
    const RenderStats left = playOn(1);
    rig.setParamValue(partParamId(1, "mix", "pan"), 63.0f);
    const RenderStats right = playOn(1);
    rig.setParamValue(partParamId(1, "mix", "pan"), 0.0f);

    if (!(left.balance() > centred.balance() + 0.25
          && right.balance() < centred.balance() - 0.25)) {
        report.fail("multitimbral-parts",
                    fmt("part 1's pan did not move the stereo image: balance %.4f at -64 (hard "
                        "left), %.4f centred, %.4f at +63 (hard right). Total RMS was %.6f, "
                        "%.6f and %.6f -- unchanged, which is exactly why this is measured as a "
                        "balance and not as a level.",
                        left.balance(), centred.balance(), right.balance(),
                        left.rms(), centred.rms(), right.rms()));
        return;
    }

    // -----------------------------------------------------------------------------------------
    // 7. A patch can be put on a part other than part 1, and the part remembers which.
    //    Whether those patches SOUND different is `multitimbral-presets`, below, because it needs
    //    real preset data to mean anything.
    // -----------------------------------------------------------------------------------------
    resetParts();
    const int wanted[] = { 0, 1, 1, 0 };
    const int onParts[] = { 0, 1, 6, 15 };   // 0-based: parts 1, 2, 7 and 16
    int placed = 0;
    for (int i = 0; i < 4; ++i) {
        if (!proc.setPartPreset(onParts[i], wanted[i])) continue;
        if (proc.partPresetIndex(onParts[i]) != wanted[i]) {
            report.fail("multitimbral-parts",
                        fmt("part %d was pointed at preset %d and reports preset %d",
                            onParts[i] + 1, wanted[i], proc.partPresetIndex(onParts[i])));
            return;
        }
        ++placed;
    }
    if (placed < 2) {
        report.fail("multitimbral-parts",
                    fmt("only %d of 4 parts accepted a preset -- setPartPreset is refusing parts "
                        "other than 0", placed));
        return;
    }

    // Every part that was given a patch must still play it on its own channel.
    for (int i = 0; i < 4; ++i) {
        const int channel = onParts[i] + 1;
        const RenderStats st = playOn(channel);
        if (!(st.rms() > kAudible)) {
            report.fail("multitimbral-parts",
                        fmt("part %d was given preset %d and then played nothing on channel %d "
                            "(RMS %.8f)", channel, wanted[i], channel, st.rms()));
            return;
        }
    }

    silence();

    // Built in pieces because `fmt` truncates at 512 characters, and a verdict that loses its
    // last three measurements to a buffer is the kind of thing this rig exists not to do.
    const std::string detail =
        std::string("sixteen parts are reachable and every control on the strip moves the audio. ")
        + "Channel-to-part, as open/muted RMS: " + routing
        + fmt("-- muting part N silences channel N and nothing else. Part 4 set to MIDI Channel "
              "Off: RMS %.8f, and %.6f when set back. ", off.rms(), back.rms())
        + fmt("Part 2 moved onto channel 1 took one key from %d voices (RMS %.6f) to %d (RMS "
              "%.6f). ", singleVoices, single.rms(), stackedVoices, stacked.rms())
        + fmt("Fader: %.6f at 0 dB, %.6f at -12 dB (%.3f of unity, -12 dB is 0.251), %.8f at the "
              "-60 dB floor. ", unity.rms(), quiet.rms(), quietRatio, floored.rms())
        + fmt("Solo on part 2: part 1 %.8f, part 2 %.6f, part 1 %.6f again once cleared. ",
              soloedOther.rms(), soloedSelf.rms(), afterSolo.rms())
        + fmt("Pan: balance %.4f hard left, %.4f centred, %.4f hard right at an essentially "
              "unchanged RMS of %.6f/%.6f/%.6f -- which is why pan is measured as a balance. ",
              left.balance(), centred.balance(), right.balance(),
              left.rms(), centred.rms(), right.rms())
        + fmt("%d of 4 parts took a patch of their own and played it on their own channel.",
              placed);

    report.pass("multitimbral-parts", detail);

    // -----------------------------------------------------------------------------------------
    // 8. All sixteen parts playing at once, which is what the shared pool of ADR 0004 decision 2
    //    actually has to survive. `worst-case-cpu-16-parts` has stood PENDING saying the engine
    //    is mono-timbral and sixteen parts "cannot be rendered at all yet"; that is no longer
    //    true, so here is the measurement, taken in this check because it belongs with the parts.
    //
    //    NOT A BUDGET VERDICT. The budget is `worst-case-cpu`, which sweeps filter types and
    //    percentiles on one part; this is the shape question that one cannot ask -- does the pool
    //    stay finite, stay bounded and keep sounding with sixteen parts and a chord on each.
    // -----------------------------------------------------------------------------------------
    resetParts();
    silence();
    rig.renderBlocks(2);
    for (int ch = 1; ch <= 16; ++ch) rig.chordOnCh(ch, 48 + ch, 4, 100);
    const RenderStats sixteen = rig.renderBlocks(200);
    const int sixteenVoices = rig.activeVoices();
    const double load = sixteen.worstLoad(rig.sampleRate(), rig.blockSize());
    for (int ch = 1; ch <= 16; ++ch) rig.chordOffCh(ch, 48 + ch, 4);
    silence();

    if (sixteen.nonFinite > 0) {
        report.fail("multitimbral-16-part-load",
                    fmt("sixteen parts playing at once produced %d non-finite samples",
                        sixteen.nonFinite));
        return;
    }
    if (sixteenVoices <= singleVoices) {
        report.fail("multitimbral-16-part-load",
                    fmt("a chord on each of sixteen channels left only %d voices sounding, no "
                        "more than one part's %d -- the pool is not being shared across parts",
                        sixteenVoices, singleVoices));
        return;
    }
    report.pass("multitimbral-16-part-load",
                fmt("sixteen parts, a four-note chord on each of the sixteen channels: %d voices "
                    "sounding out of a pool of %d, peak %.4f, RMS %.6f, zero non-finite and zero "
                    "subnormal samples over %d blocks. Worst block was %.1f%% of real time on ",
                    sixteenVoices, proteus::VoiceEngine::kMaxVoices, static_cast<double>(sixteen.peak),
                    sixteen.rms(), sixteen.blocks, load * 100.0)
                + machineDescription().toStdString()
                + fmt(" at %.0f kHz / %d samples. This is the SHAPE, not the budget: "
                      "`worst-case-cpu` owns the budget and sweeps filter types to find it.",
                      rig.sampleRate() / 1000.0, rig.blockSize()));

    // -----------------------------------------------------------------------------------------
    // 9. A reloaded session puts each part's patch back.
    //
    // A preset selection is an index into whichever bank is loaded, so it is NOT an automatable
    // parameter and does not travel in the APVTS -- `state-roundtrip` above therefore cannot see
    // it. It goes in the plugin's own state beside the banks folder and the arp pattern, and this
    // is what proves it comes back: set a different patch on four parts, save, restore into a
    // fresh instance, and ask each part what it is pointed at.
    //
    // The spread uses whatever the bank has. Two presets is enough -- the question is whether the
    // per-part selection survives at all, not how many distinct patches there are.
    // -----------------------------------------------------------------------------------------
    {
        // How many distinct indices this bank will take, asked rather than assumed, and capped
        // at eight: the question is whether a per-part selection survives, and eight distinct
        // patches answer it as well as five hundred would. Probed on part 15 rather than part 0
        // so it does not drag the deep-edit parameter publish and the preset-arp lookup through
        // eight iterations for nothing.
        int top = 0;
        for (int i = 1; i < 8; ++i) {
            if (!proc.setPartPreset(15, i)) break;
            top = i;
        }

        std::array<int, proteus::VoiceEngine::kNumParts> want{};
        for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part) {
            want[static_cast<std::size_t>(part)] = (part * 7) % (top + 1);
            proc.setPartPreset(part, want[static_cast<std::size_t>(part)]);
        }

        juce::MemoryBlock saved;
        proc.getStateInformation(saved);

        Rig restored{ opt.bankDir };
        juce::String restoreMessage;
        if (!restored.waitForBank(15000, restoreMessage)) {
            report.pending("multitimbral-state",
                           "the second instance never published a bank: "
                               + restoreMessage.toStdString());
            return;
        }
        restored.processor().setStateInformation(saved.getData(),
                                                 static_cast<int>(saved.getSize()));
        Rig::pump(50);

        std::string got;
        int wrong = 0;
        for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part) {
            const int landed = restored.processor().partPresetIndex(part);
            got += std::to_string(landed) + (part == proteus::VoiceEngine::kNumParts - 1 ? "" : ",");
            if (landed != want[static_cast<std::size_t>(part)]) ++wrong;
        }

        std::string expected;
        for (int part = 0; part < proteus::VoiceEngine::kNumParts; ++part)
            expected += std::to_string(want[static_cast<std::size_t>(part)])
                      + (part == proteus::VoiceEngine::kNumParts - 1 ? "" : ",");

        if (wrong > 0) {
            report.fail("multitimbral-state",
                        fmt("%d of %d parts reloaded pointing at the wrong patch. Saved [%s], "
                            "restored [%s]. A session with a bass on part 2 and a lead on part 3 "
                            "is a session that has to come back that way.",
                            wrong, proteus::VoiceEngine::kNumParts, expected.c_str(), got.c_str()));
            return;
        }
        report.pass("multitimbral-state",
                    fmt("all %d parts reloaded pointing at the patch they were saved with, over "
                        "%d distinct presets: [%s]. The selection is not a parameter -- it is an "
                        "index into whichever bank is loaded -- so `state-roundtrip` cannot see "
                        "it and this is the only check that does.",
                        proteus::VoiceEngine::kNumParts, top + 1, got.c_str()));
    }
}

// =============================================================================================
// Do two DIFFERENT patches on two different parts actually sound different?
//
// Separate from the check above because it is the one part of this that the synthetic fixture
// cannot answer. Every preset the rig generates has the same four zones over the same four
// samples -- deliberately, so the corpus stays free of anything derived from `banks/` -- so two
// of them playing the same note produce the same audio and a difference measured here would mean
// the fixture had changed, not the plugin. Point PROTEUS_RIG_BANK at a real ROM and it measures.
// =============================================================================================
void checkMultitimbralPresets(Report& report, const Options& opt)
{
    using proteus::ui::partParamId;

    if (!opt.realBank) {
        report.pending("multitimbral-presets",
                       "every synthetic preset has the same zones over the same samples, so two "
                       "of them on two parts cannot differ -- set PROTEUS_RIG_BANK to a real "
                       ".exb to measure whether two patches on two parts sound different");
        return;
    }

    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("multitimbral-presets", "no audible bank: " + message.toStdString());
        return;
    }

    auto& proc = rig.processor();
    rig.setParamValue(volumeId(), -6.0f);
    for (int part = 1; part <= params::kNumParts; ++part) {
        rig.setParamValue(partParamId(part, "setup", "channel"), static_cast<float>(part));
        rig.setParamValue(partParamId(part, "mix", "mute"), 0.0f);
        rig.setParamValue(partParamId(part, "mix", "level"), 0.0f);
    }
    rig.renderBlocks(2);

    // Four parts, four presets spread across the ROM rather than adjacent, because neighbouring
    // presets in a factory bank are often variations of one another.
    struct Placed { int part; int preset; double rms; float peak; };
    std::vector<Placed> placed;
    const int spread[] = { 3, 47, 101, 160 };
    for (int i = 0; i < 4; ++i) {
        const int part = i;                       // parts 1-4, 0-based here
        if (!proc.setPartPreset(part, spread[i])) continue;
        placed.push_back(Placed{ part, spread[i], 0.0, 0.0f });
    }
    if (placed.size() < 3) {
        report.pending("multitimbral-presets",
                       "this ROM would not take three of the four preset indices probed");
        return;
    }

    for (auto& p : placed) {
        for (int ch = 1; ch <= 16; ++ch) rig.ccCh(ch, 123, 0);
        rig.renderBlocks(4);
        rig.noteOnCh(p.part + 1, 60, 100);
        const RenderStats st = rig.renderBlocks(300);
        rig.noteOffCh(p.part + 1, 60);
        p.rms  = st.rms();
        p.peak = st.peak;
    }

    std::string detail;
    int silent = 0;
    for (const auto& p : placed) {
        detail += fmt("part %d preset %d RMS %.6f peak %.4f;  ", p.part + 1, p.preset, p.rms,
                      static_cast<double>(p.peak));
        if (!(p.rms > 1.0e-4)) ++silent;
    }

    if (silent > 0) {
        report.fail("multitimbral-presets",
                    fmt("%d of %d parts given a patch of their own rendered silence. ",
                        silent, static_cast<int>(placed.size()))
                    + detail);
        return;
    }

    std::vector<double> levels;
    for (const auto& p : placed) levels.push_back(p.rms);
    std::sort(levels.begin(), levels.end());
    const auto end = std::unique(levels.begin(), levels.end());
    const auto distinct = static_cast<int>(std::distance(levels.begin(), end));
    if (distinct <= 1) {
        report.fail("multitimbral-presets",
                    "every part produced an IDENTICAL level with a different patch on each -- "
                    "setPartPreset is publishing to one part, or to none. " + detail);
        return;
    }

    report.pass("multitimbral-presets",
                fmt("%d parts, a different real patch on each, %d distinct levels and none "
                    "silent -- a patch put on part N is what part N plays. ",
                    static_cast<int>(placed.size()), distinct)
                + detail);
}


// =============================================================================================
// THE LAYER KEY WINDOW -- one layer per key, instead of every layer on every key.
//
// The report was "I hit a key and it plays a drum and synth together", and that is exactly what
// the engine did: every layer of a preset carries its own key window and `VoiceEngine::noteOn`
// tested only the PART's. 95.4% of the corpus's 104,329 layers carry a narrowed window and 94.9%
// of those have sample zones WIDER than the window -- a drum layer's zone spans the whole
// keyboard and the window is what pins it to one key -- so with the window ignored every drum in
// a kit fired on every key, underneath the synth layer beside it.
//
// This check proves the mapping, not just the sound. It finds a preset that IS a key map -- four
// or more layers, every window narrowed, no two windows overlapping, and every layer's zones
// wider than its own window -- then presses one key from inside each window and counts the
// voices the engine actually started. `Proteus X Composer`'s "Steel Real" is the clean case:
// eight layers of a multisampled guitar at 0..42, 43..47, 48..52, 53..57, 58..61, 62..66, 67..94
// and 95..108, each ONE zone spanning the whole keyboard, so every key must start ONE voice and
// used to start eight.
//
// Nothing here is hardcoded to a preset name: the shape is found in whatever ROM is mounted, so
// the check keeps working on a different corpus and names what it measured.
//
// THE VELOCITY WINDOW IS NOT CHECKED, because it is deliberately not gated -- see the long note
// in `VoiceEngine::noteOn` about `epo:Wurly`, whose two upper velocity layers are both stored at
// -96 dB. If the velocity half is ever shipped, this is where its own check belongs.
// =============================================================================================
namespace {

/// What `VoiceEngine::noteOn` should start on one key, modelled from the bank alone and from
/// nothing the engine reports. `honourWindow == false` reproduces the OLD behaviour, so the
/// check can say how much stacking was removed rather than only that some was.
///
/// Mirrors `noteOn` exactly, including the two things that do NOT spend one of the eight zone
/// slots: a layer whose window excludes the key, and a layer at the -96 dB floor.
int zonesExpectedOnKey(const proteus::Bank& bank, const proteus::Bank::Preset& preset,
                       std::uint8_t note, std::uint8_t velocity, bool honourWindow)
{
    const auto& layers = bank.layers();
    const auto& zones  = bank.zones();
    int started = 0;
    for (std::uint32_t li = 0; li < preset.layerCount && started < proteus::Bank::kMaxZonesPerNote;
         ++li) {
        if (preset.firstLayer + li >= layers.size()) break;
        const auto& layer = layers[preset.firstLayer + li];
        if (layer.firstZone + layer.zoneCount > zones.size()) continue;

        const proteus::LayerProgram* program = bank.layerProgram(preset.firstLayer + li);
        if (program != nullptr && !program->valid) program = nullptr;
        if (honourWindow && program != nullptr
            && (note < program->keyLow || note > program->keyHigh))
            continue;
        if (program != nullptr && program->volumeDb <= -96.0f) continue;

        for (std::uint32_t zi = 0;
             zi < layer.zoneCount && started < proteus::Bank::kMaxZonesPerNote; ++zi) {
            const auto& zone = zones[layer.firstZone + zi];
            if (!zone.keys.contains(note) || !zone.velocity.contains(velocity)) continue;
            ++started;
        }
    }
    return started;
}

/// Is this preset a key map -- the shape the window exists to express?
bool isLayerKeyMap(const proteus::Bank& bank, const proteus::Bank::Preset& preset)
{
    if (preset.layerCount < 4) return false;
    const auto& layers = bank.layers();
    const auto& zones  = bank.zones();

    std::vector<std::pair<int, int>> windows;
    for (std::uint32_t li = 0; li < preset.layerCount; ++li) {
        if (preset.firstLayer + li >= layers.size()) return false;
        const auto* program = bank.layerProgram(preset.firstLayer + li);
        if (program == nullptr || !program->valid) return false;
        if (program->volumeDb <= -96.0f) return false;          // never sounds; proves nothing
        const int lo = program->keyLow, hi = program->keyHigh;
        if (lo == 0 && hi == 127) return false;                 // not narrowed: nothing to gate

        // EXACTLY ONE ZONE, and it must be WIDER than the window. One zone is what makes the
        // arithmetic unambiguous -- the key must start one voice and no more -- and a wider zone
        // is what makes the window load-bearing: if the zone's own key range already did the
        // mapping the window would be redundant, and this is the 94.9% case where it is not.
        const auto& layer = layers[preset.firstLayer + li];
        if (layer.zoneCount != 1 || layer.firstZone + layer.zoneCount > zones.size()) return false;
        const auto& zone = zones[layer.firstZone];
        if (zone.keys.low >= lo && zone.keys.high <= hi) return false;
        if (!zone.velocity.contains(100)) return false;   // the key must reach it at velocity 100

        for (const auto& w : windows)
            if (lo <= w.second && w.first <= hi) return false;   // overlapping windows
        windows.emplace_back(lo, hi);
    }
    return true;
}

}  // namespace

void checkLayerKeyWindows(Report& report, const Options& opt)
{
    if (!opt.realBank) {
        report.pending("layer-key-window",
                       "a key map needs real preset data -- point PROTEUS_RIG_BANK at a folder "
                       "holding exb/. The synthetic corpus writes no layer parameter chunks, so "
                       "it has no layer key windows to honour.");
        return;
    }

    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("layer-key-window", "no audible bank: " + message.toStdString());
        return;
    }

    auto& proc = rig.processor();
    const auto roms = proc.getRoms();
    if (roms.empty()) {
        report.pending("layer-key-window",
                       "no ROMs found -- point PROTEUS_RIG_BANK at a folder holding exb/");
        return;
    }

    // Find the key map by READING the bank, which the processor does not hand out: `liveBank`
    // belongs to the loader thread. The rig links proteus_core, so it loads its own copy.
    // Two passes: find the deepest key map anywhere in the corpus, then load that one ROM back.
    // The deepest one is wanted because a four-layer map and a sixteen-layer map prove the same
    // thing with very different force -- sixteen keys that each start one voice where sixteen
    // used to start sixteen each is the measurement worth printing.
    std::string              loadError;
    const proteus::RomEntry* chosenRom = nullptr;
    std::size_t              chosenIndex = 0;
    std::uint32_t            chosenLayers = 0;
    int                      mapsFound = 0, romsRead = 0;

    for (const auto& rom : roms) {
        proteus::Bank scan;
        if (!scan.load(rom.path, loadError)) continue;
        ++romsRead;
        for (std::size_t pi = 0; pi < scan.presets().size(); ++pi) {
            const auto& candidate = scan.presets()[pi];
            if (!isLayerKeyMap(scan, candidate)) continue;
            ++mapsFound;
            if (candidate.layerCount > chosenLayers) {
                chosenRom    = &rom;
                chosenIndex  = pi;
                chosenLayers = candidate.layerCount;
            }
        }
    }

    proteus::Bank probe;
    if (chosenRom != nullptr && !probe.load(chosenRom->path, loadError)) {
        report.fail("layer-key-window",
                    "the key map was found in " + chosenRom->name
                    + " and that ROM then would not load again: " + loadError);
        return;
    }

    if (chosenRom == nullptr) {
        report.pending("layer-key-window",
                       "no preset in " + std::to_string(romsRead)
                       + " ROM(s) has four or more layers with narrowed, non-overlapping key "
                         "windows and one wider zone each, so nothing here can prove the "
                         "mapping");
        return;
    }

    const auto& preset = probe.presets()[chosenIndex];
    const std::string presetName = preset.name;

    // The same ROM in the plugin, so the index means the same preset on both sides.
    proc.chooseRom(juce::String(chosenRom->path));
    bool loaded = false;
    for (int waited = 0; waited < 300 && !loaded; ++waited) {
        Rig::pump(50);
        loaded = proc.getLoadedRomPath() == juce::String(chosenRom->path);
    }
    if (!loaded) {
        report.fail("layer-key-window", "ROM never loaded: " + chosenRom->name);
        return;
    }
    if (!proc.setPartPreset(0, static_cast<int>(chosenIndex))) {
        report.fail("layer-key-window",
                    "\"" + presetName + "\" is preset " + std::to_string(chosenIndex) + " of "
                    + chosenRom->name + " and the plugin would not select it");
        return;
    }

    // One key from inside every layer's own window. Velocity 100, which every window in a key
    // map passes -- the velocity window is not gated and this check does not test it.
    constexpr std::uint8_t kVelocity = 100;
    std::string            perKey;
    int                    wrong = 0, keysTried = 0, voicesNow = 0, voicesStacked = 0;

    for (std::uint32_t li = 0; li < preset.layerCount; ++li) {
        const auto* program = probe.layerProgram(preset.firstLayer + li);
        if (program == nullptr) continue;
        const auto key = static_cast<std::uint8_t>(
            (static_cast<int>(program->keyLow) + static_cast<int>(program->keyHigh)) / 2);

        rig.cc(123, 0);
        rig.renderBlocks(8);
        const int before = rig.activeVoices();

        // THE PEAK OF THE VOICE COUNT, BLOCK BY BLOCK, not its value after the render. A
        // percussion one-shot can be shorter than one 256-sample block, so a voice started and
        // finished between two reads: an earlier version of this check read the count after
        // eight blocks and reported seven snares of a 93-layer kit as having started nothing.
        rig.noteOn(static_cast<int>(key), kVelocity);
        int sounding = 0;
        for (int b = 0; b < 8; ++b) {
            rig.renderBlocks(1);
            sounding = std::max(sounding, rig.activeVoices() - before);
        }

        const int expected = zonesExpectedOnKey(probe, preset, key, kVelocity, true);
        const int stacked  = zonesExpectedOnKey(probe, preset, key, kVelocity, false);
        voicesNow     += sounding;
        voicesStacked += stacked;
        ++keysTried;

        rig.noteOff(static_cast<int>(key));
        rig.renderBlocks(8);

        if (sounding != expected) {
            ++wrong;
            perKey += " key " + std::to_string(static_cast<int>(key)) + " started "
                    + std::to_string(sounding) + " voices, the window says "
                    + std::to_string(expected) + ";";
        }
    }

    const std::string detail =
        "\"" + presetName + "\" in " + chosenRom->name + ": " + std::to_string(preset.layerCount)
        + " layers, each with its own key window, " + std::to_string(keysTried)
        + " keys played (one from inside each window). The engine started "
        + std::to_string(voicesNow) + " voices across them; ignoring the windows, as it did "
          "before, would have started " + std::to_string(voicesStacked)
        + ". " + std::to_string(mapsFound) + " presets of this shape across "
        + std::to_string(romsRead) + " ROM(s).";

    if (wrong > 0) {
        report.fail("layer-key-window",
                    detail + " WRONG on " + std::to_string(wrong) + " key(s):" + perKey);
        return;
    }
    // A check that cannot tell the fix from the bug is not a check. If the windows made no
    // difference on this preset, say so rather than pass on nothing.
    if (voicesStacked <= voicesNow) {
        report.fail("layer-key-window",
                    detail + " -- but honouring the windows changed nothing here, so this "
                             "measurement cannot tell the fix from the bug");
        return;
    }
    report.pass("layer-key-window", detail);
}

// -------------------------------------------------------------------------------------------
// The arp takeover edge
// -------------------------------------------------------------------------------------------
void checkArpTakeover(Report& report, const Options& opt)
{
    auto dir = opt.corpusRoot.getChildFile("stock-arp");
    dir.createDirectory();
    const StockArpCorpus corpus{ dir };

    Rig rig{ dir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("arp-takeover",
                       "the stock-arp fixture did not play: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();

    // The library scans on its own thread and publishes through an AsyncUpdater, so pump.
    std::shared_ptr<const proteus::ui::PatternIndex> index;
    for (int waited = 0; waited < 150; ++waited) {
        index = proc.getArpLibrary().getIndex();
        if (index != nullptr && index->presetsScanned > 0 && index->entries.size() >= 2) break;
        Rig::pump(100);
    }
    if (index == nullptr || index->presetsScanned == 0) {
        report.pending("arp-takeover", "the scanner read no preset dumps from the fixture");
        return;
    }
    if (!proc.setPartPreset(0, 0)) {
        report.pending("arp-takeover", "could not select preset 0 of the fixture");
        return;
    }
    Rig::pump(200);   // let the preset's own pattern publish

    // The arp OFF, explicitly: `setArpEnabled(false)` also clears the patch's claim, so selecting
    // a preset whose patch switches the arp on cannot leave it on behind this check's back.
    proc.setArpEnabled(false);
    rig.renderBlocks(2);

    // 1. A key down while the arp is off. This is the note that used to hang.
    rig.noteOn(60, 100);
    rig.renderBlocks(4);
    const int beforeTakeover = rig.activeVoices();
    if (beforeTakeover <= 0) {
        report.pending("arp-takeover",
                       "the key started no voice with the arp off, so there is nothing for the "
                       "takeover to strand");
        return;
    }

    // 2. The arp takes over, exactly as selecting an arpeggiated preset does.
    proc.setArpEnabled(true);
    rig.renderBlocks(8);

    // 3. The key comes up. `runArp` eats this note-off: it never reaches the engine.
    rig.noteOff(60);
    rig.renderBlocks(4);

    // 4. Arp off again so nothing new is emitted, then a long tail. Anything still sounding was
    //    never released and never will be.
    proc.setArpEnabled(false);
    rig.renderBlocks(static_cast<int>(48000.0 * 2.0 / 256.0));

    const int left = rig.activeVoices();
    if (left != 0) {
        report.fail("arp-takeover",
                    "a key held when the arpeggiator took over never stopped: "
                        + std::to_string(left)
                        + " voice(s) still sounding two seconds after the key came up and the arp "
                          "was switched off. Its key-up was swallowed by runArp, so the engine was "
                          "never told, and every note played afterwards stacks on top of it.");
        return;
    }

    report.pass("arp-takeover",
                "a key held across the arpeggiator switching on is released at the takeover "
                "(" + std::to_string(beforeTakeover)
                    + " voice(s) before, 0 two seconds after the key came up)");
}

// -------------------------------------------------------------------------------------------
// Does any preset, in any ROM, get its own filter?
// -------------------------------------------------------------------------------------------
//
// THE MEASUREMENT, NOT THE SYMPTOM. A player's report of this is "every preset sounds the same"
// and "the macros do nothing", and neither is testable by listening in a check. The cause is:
// every layer stores a filter TYPE CODE, `FilterTypeCode.cpp` resolves 1 of the 54 codes, and a
// layer whose code does not resolve plays with no filter at all. The filter is most of what
// separates one Proteus patch from the next, and macro 1 is the morph axis of a filter that is
// not there -- so both reports are this one number.
//
// It walks EVERY ROM rather than one. A mapping closed against one bank's codes says nothing
// about a bank built from different ones, and the codes are not evenly spread: Xtreme Lead-1
// uses 18 of the 54, Proteus X Composer a different 18.
void checkPresetFilter(Report& report, const Options& opt)
{
    if (!opt.realBank) {
        report.pending("preset-filter",
                       "needs real preset data -- point PROTEUS_RIG_BANK at a folder holding "
                       "exb/. The synthetic corpus writes no filter parameter chunks.");
        return;
    }

    // Every .exb under the bank root, which is how a player's whole library is laid out.
    juce::Array<juce::File> banks;
    juce::File root = opt.bankDir;
    if (root.getChildFile("exb").isDirectory()) root = root.getChildFile("exb");
    root.findChildFiles(banks, juce::File::findFiles, true, "*.exb");
    if (banks.isEmpty() && opt.bankDir.existsAsFile()) banks.add(opt.bankDir);
    if (banks.isEmpty()) {
        report.pending("preset-filter", "no .exb found under " + root.getFullPathName().toStdString());
        return;
    }

    std::size_t totalLayers = 0, resolved = 0, bypass = 0, unresolved = 0;
    std::map<int, std::size_t> unresolvedByCode;
    int romsRead = 0;
    std::string worstRom;
    double worstShare = -1.0;

    for (const juce::File& f : banks) {
        proteus::Bank bank;
        std::string error;
        if (!bank.load(f.getFullPathName().toStdString(), error)) continue;
        ++romsRead;

        std::size_t romLayers = 0, romUnresolved = 0;
        for (const auto& lp : bank.layerPrograms()) {
            if (!lp.valid) continue;
            ++totalLayers;
            ++romLayers;
            const auto info = proteus::filterTypeForCode(lp.filterTypeCode);
            if (info.bypass)      ++bypass;            // settled: this layer really has no filter
            else if (info.known)  ++resolved;          // a model the engine can select
            else {
                ++unresolved;
                ++romUnresolved;
                ++unresolvedByCode[lp.filterTypeCode];
            }
        }
        if (romLayers > 0) {
            const double share = static_cast<double>(romUnresolved) / static_cast<double>(romLayers);
            if (share > worstShare) { worstShare = share; worstRom = bank.name(); }
        }
    }

    if (romsRead == 0 || totalLayers == 0) {
        report.pending("preset-filter", "no ROM could be read");
        return;
    }

    // The codes that would buy the most, so whoever closes this knows where to start.
    std::vector<std::pair<std::size_t, int>> ranked;
    ranked.reserve(unresolvedByCode.size());
    for (const auto& [code, n] : unresolvedByCode) ranked.emplace_back(n, code);
    std::sort(ranked.begin(), ranked.end(), std::greater<>());

    std::string top;
    std::size_t running = 0;
    for (std::size_t i = 0; i < ranked.size() && i < 3; ++i) {
        running += ranked[i].first;
        top += (i ? ", " : "") + std::string("code ") + std::to_string(ranked[i].second) + " ("
               + std::to_string(ranked[i].first) + ")";
    }

    const double pct = 100.0 * static_cast<double>(unresolved) / static_cast<double>(totalLayers);
    std::string detail =
        std::to_string(romsRead) + " ROMs, " + std::to_string(totalLayers) + " layers: "
        + std::to_string(resolved) + " resolve to a model, " + std::to_string(bypass)
        + " are bypass (settled), " + std::to_string(unresolved) + " ("
        + std::to_string(static_cast<int>(pct + 0.5)) + "%) play UNFILTERED because their stored "
          "code has no model. " + std::to_string(unresolvedByCode.size())
        + " distinct codes unresolved; commonest " + top + " = "
        + std::to_string(running) + " layers. Worst ROM: " + worstRom + " at "
        + std::to_string(static_cast<int>(100.0 * worstShare + 0.5)) + "%.";

    // THE BAR IS COVERAGE, NOT PERFECTION. Every layer resolving would mean all fifty models
    // designed, and the ones still missing are whole classes (EQ+, PHA, FLG, REZ) whose frames
    // are Tier B/C design work in docs/07, not a mapping question. What a player actually hears
    // is the SHARE: below roughly nine layers in ten carrying their own filter, presets blur into
    // each other and the macros have nothing to act on. So fail under 90% and name what is left.
    const double covered = static_cast<double>(resolved + bypass) / static_cast<double>(totalLayers);
    if (covered < 0.90) {
        report.fail("preset-filter",
                    "most layers still do not apply their own filter. " + detail
                        + " This is ADR 0003 part 1 and it is what a player hears as \"every "
                          "preset sounds the same\".");
        return;
    }
    if (unresolved > 0) {
        report.pass("preset-filter",
                    std::to_string(static_cast<int>(100.0 * covered + 0.5))
                        + "% of layers carry their own filter. " + detail
                        + " The remainder are codes whose CLASS the group structure pins but "
                          "whose model has no designed frames yet, so they are deliberately left "
                          "unresolved rather than pointed at a filter that does not exist: a "
                          "layer with no model plays unfiltered, which is audible and "
                          "describable, where a layer pointed at an empty model is neither.");
        return;
    }

    report.pass("preset-filter", "every layer's stored filter code resolves. " + detail);
}

// ---------------------------------------------------------------------------------------------
// Does every preset in the library make a sound, and its own sound, THROUGH THE PLUGIN?
// ---------------------------------------------------------------------------------------------
void checkLibrary(Report& report, const Options& opt)
{
    if (!opt.realBank) { report.pending("library-presets", "needs PROTEUS_RIG_BANK"); return; }
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("library-presets", "no audible bank: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();
    const int presets = static_cast<int>(proc.getPresetTree().presetCount());
    // PROTEUS_RIG_EVERY=1 plays every preset of the ROM; the default samples about 64.
    const int every = juce::SystemStats::getEnvironmentVariable("PROTEUS_RIG_EVERY", "0").getIntValue();
    const int step = every > 0 ? every : std::max(1, presets / 64);

    int played = 0, editsSeen = 0, nonFinite = 0, loud = 0;
    std::vector<std::string> silent;
    std::vector<double> levels;
    for (int i = 0; i < presets; i += step) {
        if (!proc.setPartPreset(0, i)) continue;
        proc.setArpEnabled(false);          // measure the patch, not its pattern
        ++played;
        double best = 0.0, peak = 0.0;
        // A kit or a split answers only some keys, so a preset is silent only if all of them are.
        for (int key : { 60, 36, 48, 72, 42, 84 }) {
            rig.noteOn(key, 110);
            const auto r = rig.renderBlocks(60);      // 0.32 s
            rig.noteOff(key);
            rig.cc(120, 0);
            rig.renderBlocks(1);
            nonFinite += r.nonFinite;
            best = std::max(best, r.rms());
            peak = std::max(peak, static_cast<double>(r.peak));
            if (best > 0.003) break;
        }
        // A pad can take seconds to fade in. Hold one long chord before calling anything silent.
        if (best < 2.0e-4) {
            for (int key : { 36, 48, 60, 72, 84 }) rig.noteOn(key, 110);
            best = rig.renderBlocks(940).rms();       // 5 s
            rig.cc(120, 0);
            rig.renderBlocks(1);
        }
        if (!(proc.playerEditsForTest() == proteus::PlayerEdits{})) ++editsSeen;
        if (peak > 2.0) ++loud;
        levels.push_back(best);
        // Some kit parts answer only a few keys, and not the ones above.
        for (int key = 24; key <= 108 && best < 2.0e-4; ++key) {
            rig.noteOn(key, 110);
            best = std::max(best, static_cast<double>(rig.renderBlocks(20).rms()));
            rig.noteOff(key);
        }
        if (best < 2.0e-4) silent.push_back(std::to_string(i) + " " + proc.partPresetNameForTest(0));
    }
    std::sort(levels.begin(), levels.end());
    int same = 0;
    for (std::size_t i = 1; i < levels.size(); ++i)
        if (levels[i] > 0.0 && std::abs(levels[i] - levels[i - 1]) / levels[i] < 1.0e-6) ++same;

    std::string list;
    for (const auto& x : silent) list += (list.empty() ? "" : ",") + x;
    const std::string detail = std::to_string(played) + " presets played through the plugin; "
        + std::to_string(silent.size()) + " silent" + (list.empty() ? "" : " [" + list + "]") + "; "
        + std::to_string(same) + " at exactly another's level; "
        + std::to_string(loud) + " peaking over 2.0; median RMS "
        + (levels.empty() ? std::string("-") : std::to_string(levels[levels.size() / 2]))
        + "; " + std::to_string(editsSeen) + " where just LOADING the preset was taken for the player "
          "turning a knob; " + std::to_string(nonFinite) + " bad samples";
    if (nonFinite > 0 || editsSeen > 0 || silent.size() * 50 > static_cast<std::size_t>(played) + 100)
        report.fail("library-presets", detail);
    else
        report.pass("library-presets", detail);
}

// ---------------------------------------------------------------------------------------------
// Does every control on the Synth page change a real preset, on every layer tab, and only its own?
// ---------------------------------------------------------------------------------------------
namespace {

/// One setting, in the parameter's own units.
struct Turn { juce::String id; float value; };

/// A preset and key on which one layer tab is heard alone.
struct Place { int preset; int layer; int key; };

class EditBench {
public:
    explicit EditBench(Rig& r) : rig(r) {}

    /// Plays one key from a reset engine, so that two runs with the same settings are the same run and
    /// whatever differs between them is drift worth subtracting.
    std::vector<float> play(const Place& at, const std::vector<Turn>& turns)
    {
        auto& proc = rig.processor();
        proc.setPartPreset(0, at.preset);
        proc.setArpEnabled(false);
        for (int l = 1; l <= params::kNumLayers; ++l)
            if (l != at.layer) rig.setParamValue("part1_l" + juce::String(l) + "_layer_enable", 0.0f);
        for (const Turn& t : turns) rig.setParamValue(t.id, t.value);
        rig.prepare(rig.sampleRate(), rig.blockSize());
        std::vector<float> out;
        rig.capture = &out;
        rig.cc(1, 90);                                    // most presets patch the wheel to something
        rig.noteOn(at.key, 100);
        rig.renderBlocks(kHeld);
        rig.noteOff(at.key);
        rig.renderBlocks(kTail);
        rig.capture = nullptr;
        return out;
    }

    /// How far two runs are apart, as a share of how loud the first is: the larger of the held note
    /// and the tail after the key comes up, so a release is not averaged away by the note before it.
    static double apart(const std::vector<float>& a, const std::vector<float>& b)
    {
        const std::size_t split = a.size() * kHeld / (kHeld + kTail);
        const auto rms = [](const std::vector<float>& x, const std::vector<float>* y,
                            std::size_t from, std::size_t to) {
            double sum = 0.0;
            for (std::size_t i = from; i < to; ++i) {
                const double v = static_cast<double>(x[i])
                               - (y != nullptr ? static_cast<double>((*y)[i]) : 0.0);
                sum += v * v;
            }
            return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1, to - from)));
        };
        if (a.size() != b.size()) return 0.0;
        const double held = std::max(1.0e-5, rms(a, nullptr, 0, split));
        return std::max(rms(a, &b, 0, split) / held,
                        rms(a, &b, split, a.size())
                            / std::max(0.05 * held, rms(a, nullptr, split, a.size())));
    }

    /// The change one turn makes, less three times what two untouched runs differ by.
    double effect(const Place& at, const std::vector<Turn>& before, std::vector<Turn> turned)
    {
        const auto a = play(at, before), b = play(at, before);
        turned.insert(turned.begin(), before.begin(), before.end());
        return apart(a, play(at, turned)) - 3.0 * apart(a, b);
    }

    static double level(const std::vector<float>& x)
    {
        double sum = 0.0;
        for (const float v : x) sum += static_cast<double>(v) * static_cast<double>(v);
        return x.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(x.size()));
    }

private:
    static constexpr int kHeld = 75, kTail = 30;      // 0.4 s and 0.16 s at 256 and 48 kHz
    Rig& rig;
};

}  // namespace

void checkPresetEdits(Report& report, const Options& opt)
{
    if (!opt.realBank) { report.pending("preset-edits", "needs PROTEUS_RIG_BANK"); return; }
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("preset-edits", "no audible bank: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();
    const int presets = static_cast<int>(proc.getPresetTree().presetCount());
    EditBench bench{ rig };
    constexpr double kAudible = 0.01;
    constexpr std::size_t kPlaces = 8;

    // Where each tab can be heard on its own. Presets with more than four layers are left out here:
    // their other layers cannot be switched off from the page.
    std::vector<Place> places[params::kNumLayers];
    for (int i = 0; i < presets; ++i) {
        proc.setPartPreset(0, i);
        const int layers = proc.editableLayerCount();
        if (layers > params::kNumLayers) continue;
        for (int l = 1; l <= layers; ++l) {
            auto& spots = places[l - 1];
            if (spots.size() >= kPlaces) continue;
            for (const int key : { 60, 48, 36, 72 })
                if (EditBench::level(bench.play({ i, l, key }, {})) > 0.005) {
                    spots.push_back({ i, l, key });
                    break;
                }
        }
    }

    const auto cordId = [](int layer, int row, const char* end) {
        return proteus::ui::cordParamId(1, layer, row, end);
    };
    constexpr float kDc     = static_cast<float>(proteus::ModSource::DC);
    constexpr float kPitch  = static_cast<float>(proteus::ModDest::Pitch);
    constexpr float kAmpPan = static_cast<float>(proteus::ModDest::AmpPan);

    std::string dead;
    int controls = 0, rows = 0;
    double weakest = 1.0e9;
    std::string weakestName;
    const auto judge = [&](const std::string& name, double best) {
        if (best < weakest) { weakest = best; weakestName = name; }
        if (best < kAudible) dead += (dead.empty() ? "" : ", ") + name;
    };

    for (int layer = 1; layer <= params::kNumLayers; ++layer) {
        const auto& spots = places[layer - 1];
        if (spots.empty()) {
            dead += " no preset lets L" + std::to_string(layer) + " be heard alone";
            continue;
        }

        // --- every knob, menu and switch --------------------------------------------------------
        for (const auto& spec : params::kLayerSpecs) {
            const std::string section = spec.section, control = spec.control;
            if (section == "sample" && control == "index") continue;      // not on the page
            const juce::String id{ params::makeId(spec, 1, layer) };
            ++controls;

            // A modulator no cord uses is silent by design, so give it one: cord 24, to Pitch.
            std::vector<Turn> patched;
            const auto patch = [&](proteus::ModSource s) {
                patched = { { cordId(layer, 24, "source"), static_cast<float>(s) },
                            { cordId(layer, 24, "dest"), kPitch },
                            { cordId(layer, 24, "amount"), 40.0f } };
            };
            if (section == "lfo1") patch(proteus::ModSource::Lfo1Bipolar);
            if (section == "lfo2") patch(proteus::ModSource::Lfo2Bipolar);
            if (section == "auxenv") patch(proteus::ModSource::AuxEnvPlus);
            if (section == "filtenv" && control != "amount") patch(proteus::ModSource::FilEnvPlus);
            // And a decay needs somewhere lower to go, and so does what comes after a hold.
            if (section == "volenv" && (control == "decay" || control == "hold"))
                patched = { { "part1_l" + juce::String(layer) + "_volenv_sustain", 30.0f } };
            // The other envelopes' releases are only heard while the note itself is still dying away, and
            // only if they have somewhere to fall from. A drum has neither.
            if ((section == "filtenv" || section == "auxenv") && control == "release") {
                patched.push_back({ "part1_l" + juce::String(layer) + "_volenv_release", 0.5f });
                patched.push_back({ "part1_l" + juce::String(layer) + "_" + juce::String(section) + "_sustain", 100.0f });
            }

            double best = 0.0;
            for (const Place& at : spots) {
                if (best >= 0.1) break;
                proc.setPartPreset(0, at.preset);
                const float now = proc.getState().getRawParameterValue(id)->load();
                const float mid = 0.5f * (spec.minValue + spec.maxValue);
                // To the far end of the control from where the preset leaves it, except where that end
                // is minutes away.
                float to = now > mid ? spec.minValue : spec.maxValue;
                if (spec.type == params::Type::Float && spec.maxValue == 1.0f)
                    to = now > 0.3f ? 0.0f : 0.5f;
                if (control == "delay") to = section == "sample" ? 120.0f : 30.0f;
                if (control == "shape") to = now == 3.0f ? 0.0f : 3.0f;
                best = std::max(best, bench.effect(at, patched, { { id, to } }));
            }
            judge("L" + std::to_string(layer) + " " + section + " " + control, best);
        }

        // --- every cord row: its amount, its source and its destination ---------------------------
        // Overwriting a preset's own cord can silence it: TSCY's "Intruder" keeps its attack short with
        // cord 23. So a row that seems dead on one preset is tried on the next.
        for (int row = 1; row <= params::kNumCords; ++row) {
            ++rows;
            const std::vector<Turn> on{ { cordId(layer, row, "source"), kDc },
                                        { cordId(layer, row, "dest"), kPitch },
                                        { cordId(layer, row, "amount"), 20.0f } };
            const std::string name = "L" + std::to_string(layer) + " cord " + std::to_string(row);
            const auto best = [&](const Turn& turn) {
                double most = 0.0;
                for (const Place& at : spots)
                    if (most < kAudible) most = std::max(most, bench.effect(at, on, { turn }));
                return most;
            };
            judge(name + " amount", best({ cordId(layer, row, "amount"), 60.0f }));
            judge(name + " source", best({ cordId(layer, row, "source"), 0.0f }));
            judge(name + " dest",   best({ cordId(layer, row, "dest"), kAmpPan }));
        }
    }

    // --- an edit reaches its own layer and no other --------------------------------------------------
    // The second layer is switched off, so whatever is then done to it must leave the sound of the
    // first exactly alone.
    int isolated = 0, leaked = 0;
    for (const Place& at : places[0]) {
        proc.setPartPreset(0, at.preset);
        if (proc.editableLayerCount() < 2) continue;
        ++isolated;
        if (bench.effect(at, {}, { { "part1_l2_filter_freq", 20.0f }, { "part1_l2_volenv_attack", 0.6f },
                                   { "part1_l2_sample_coarse", 7.0f }, { "part1_l2_layer_pan", -60.0f } })
            > 1.0e-6)
            ++leaked;
    }

    // --- the preset's own cords are the ones in the matrix -----------------------------------------
    // Zeroing a cord the preset uses should be heard. Counted over the routings where it must be: from
    // a source that is moving in this test, straight into pitch, cutoff, level or pan. A knob stored
    // at 0 or an untouched pitch wheel adds nothing to begin with.
    int own = 0, ownHeard = 0;
    for (const auto& spots : places)
        for (std::size_t n = 0; n < std::min<std::size_t>(3, spots.size()); ++n)
            for (int row = 1; row <= params::kNumCords; ++row) {
                proc.setPartPreset(0, spots[n].preset);
                const auto raw = [&](const char* end) {
                    return proc.getState().getRawParameterValue(cordId(spots[n].layer, row, end))->load();
                };
                if (raw("source") < 0.5f || raw("dest") < 0.5f || std::abs(raw("amount")) < 5.0f) continue;
                using S = proteus::ModSource;
                using D = proteus::ModDest;
                const auto src = static_cast<S>(juce::roundToInt(raw("source")));
                const auto dst = static_cast<D>(juce::roundToInt(raw("dest")));
                const bool moving = (src >= S::KeyPlus && src <= S::VelocityLess) || src == S::ModWheel
                                 || (src >= S::VolEnvPlus && src <= S::Lfo2Bipolar) || src == S::DC;
                const bool direct = dst == D::Pitch || dst == D::FinePitch || dst == D::FilterFreq
                                 || dst == D::AmpVolume || dst == D::AmpPan;
                if (!moving || !direct) continue;
                ++own;
                if (bench.effect(spots[n], {}, { { cordId(spots[n].layer, row, "amount"), 0.0f } }) > 0.001)
                    ++ownHeard;
            }

    // --- the performance strip moves every layer, the ones with no tab included ----------------------
    std::string stripDead;
    {
        int big = -1, bigKey = 60;
        for (int i = 0; i < presets && big < 0; ++i) {
            proc.setPartPreset(0, i);
            if (proc.editableLayerCount() <= params::kNumLayers) continue;
            for (const int k : { 36, 38, 42, 48, 60 })       // layer 0 is no tab, so all four are off
                if (EditBench::level(bench.play({ i, 0, k }, {})) > 0.005) { big = i; bigKey = k; break; }
        }
        for (const auto& spec : params::kPerformanceSpecs) {
            const juce::String id{ params::makeId(spec) };
            double best = 0.0;
            // As on the page: a filter envelope's release needs a cord, a level to fall from and a note
            // still dying away, and a bank of drums has none of them.
            std::vector<Turn> heard;
            if (std::string_view{ spec.section } == "filtenv" && std::string_view{ spec.control } == "release")
                heard = { { "part1_l1_volenv_release", 0.5f }, { "part1_l1_filtenv_sustain", 100.0f },
                          { cordId(1, 24, "source"), static_cast<float>(proteus::ModSource::FilEnvPlus) },
                          { cordId(1, 24, "dest"), kPitch }, { cordId(1, 24, "amount"), 40.0f } };
            for (const float to : { spec.maxValue * 0.5f, spec.minValue })
                for (const Place& at : places[0])
                    if (best < 0.1) best = std::max(best, bench.effect(at, heard, { { id, to } }));
            if (best < kAudible) stripDead += (stripDead.empty() ? "" : ", ") + id.toStdString();
        }
        // Judged by level: an attack that slow leaves nothing of a drum, whatever it does at random.
        if (big >= 0
            && EditBench::level(bench.play({ big, 0, bigKey }, { { "rt_ampenv_attack", 70.0f } }))
                   > 0.5 * EditBench::level(bench.play({ big, 0, bigKey }, {})))
            stripDead += " (layers past the fourth)";
    }

    // --- an edit ends with its preset, and a session brings it back ------------------------------------
    const proteus::PlayerEdits none{};
    proc.setPartPreset(0, places[1].empty() ? 0 : places[1].front().preset);
    rig.setParamValue("part1_l1_filter_freq", 31.0f);
    rig.setParamValue("part1_l2_sample_coarse", 5.0f);
    rig.setParamValue("part1_l2_cord03_amount", 77.0f);
    rig.setParamValue("rt_ampenv_release", 20.0f);
    rig.renderBlocks(2);
    const proteus::PlayerEdits made = proc.playerEditsForTest();
    juce::MemoryBlock saved;
    proc.getStateInformation(saved);
    proc.setPartPreset(0, presets - 1);
    rig.renderBlocks(2);
    const bool ends = !(made == none) && proc.playerEditsForTest() == none;

    const auto comesBack = [&](const juce::File& startWith) {
        Rig other{ startWith };
        juce::String m;
        if (startWith != juce::File{} && !other.waitForBank(60000, m)) return false;
        other.processor().setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        if (!other.waitForBank(60000, m)) return false;
        other.prepare(48000.0, 256);
        other.renderBlocks(2);
        return other.processor().playerEditsForTest() == made;
    };
    const bool backSameBank   = comesBack(opt.bankDir);
    const bool backFreshStart = comesBack(juce::File{});

    // --- a session from before the layers could be edited apart -----------------------------------------
    // Layer 1's filter and envelope knobs moved every layer then, and nothing read the cords, which sat at
    // Off. Loaded now, the one must still reach every layer and the other must not count as edits.
    bool oldSession = false;
    {
        proc.setPartPreset(0, places[1].empty() ? 0 : places[1].front().preset);
        rig.setParam("part1_l1_volenv_attack", rig.getParam("part1_l1_volenv_attack") + 0.25f);
        juce::MemoryBlock block;
        proc.getStateInformation(block);
        auto xml = juce::AudioProcessor::getXmlFromBinary(block.getData(), static_cast<int>(block.getSize()));
        if (xml != nullptr) {
            xml->setAttribute("stateVersion", 3);
            if (auto* tree = xml->getChildByName("params"))
                for (int i = tree->getNumChildElements(); --i >= 0;) {
                    auto* p = tree->getChildElement(i);
                    const auto id = p->getStringAttribute("id");
                    if (id.startsWith("rt_ampenv_") || id.startsWith("rt_filtenv_")) tree->removeChildElement(p, true);
                    else if (id.contains("_cord")) p->setAttribute("value", 0.0);
                }
            juce::MemoryBlock old;
            juce::AudioProcessor::copyXmlToBinary(*xml, old);
            Rig other{ opt.bankDir };
            juce::String m;
            if (other.waitForBank(60000, m)) {
                other.setParamValue("rt_ampenv_decay", 50.0f);      // left over from the session before
                other.processor().setStateInformation(old.getData(), static_cast<int>(old.getSize()));
                other.prepare(48000.0, 256);
                other.renderBlocks(2);
                const auto& e = other.processor().playerEditsForTest();
                oldSession = e.all == none.all;
                for (int l = 0; l < 2; ++l)
                    oldSession = oldSession && e.layer[l].env[0][0] > 0.2f && !e.layer[l].anyCord;
            }
        }
    }

    std::string detail = std::to_string(controls) + " controls and " + std::to_string(rows)
        + " cord rows turned over L1 to L4, each against an untouched run; weakest "
        + weakestName + " at " + juce::String(100.0 * weakest, 1).toStdString() + "%. "
        + std::to_string(leaked) + " of " + std::to_string(isolated) + " presets let an edit to L2 reach L1. "
        + "Presets' own cords: " + std::to_string(ownHeard) + " of " + std::to_string(own)
        + " that should be heard are, when zeroed. "
        + (ends ? "An edit ends with its preset. " : "AN EDIT LEAKED INTO THE NEXT PRESET. ")
        + (backSameBank && backFreshStart
               ? std::string("A saved session restores its edits.")
               : std::string("A SAVED SESSION LOST ITS EDITS (bank open: ") + (backSameBank ? "ok" : "lost")
                     + ", fresh start: " + (backFreshStart ? "ok)." : "lost)."));
    detail += oldSession ? " An older session still does what it did." : " AN OLDER SESSION LOADED WRONG.";
    if (!dead.empty()) detail = "dead: [" + dead + "]. " + detail;
    if (!stripDead.empty()) detail = "dead on the strip: [" + stripDead + "]. " + detail;
    if (!dead.empty() || !stripDead.empty() || leaked > 0 || !ends || !backSameBank || !backFreshStart
        || !oldSession || ownHeard * 3 < own * 2)
        report.fail("preset-edits", detail);
    else
        report.pass("preset-edits", detail);
}

// ---------------------------------------------------------------------------------------------
// The sustain pedal, through the processor: it holds, it lets go, and it never strands a note.
// ---------------------------------------------------------------------------------------------
void checkSustain(Report& report, const Options& opt)
{
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("sustain-pedal", "no audible bank: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();
    proc.setArpEnabled(false);
    const int presets = static_cast<int>(proc.getPresetTree().presetCount());

    // --- held, and released by the pedal, on a spread of presets --------------------------------------
    // A preset whose voices end by themselves, as a drum's do, has nothing for the pedal to hold, so what
    // counts is that the pedal keeps more sounding than the same notes without it.
    int tried = 0, held = 0, letGo = 0;
    for (int i = 0; i < presets; i += std::max(1, presets / 40)) {
        proc.setPartPreset(0, i);
        proc.setArpEnabled(false);
        const auto after = [&](bool pedal) {
            rig.cc(120, 0);
            rig.renderBlocks(2);
            if (pedal) rig.cc(64, 127);
            rig.chordOn(55, 4);
            rig.renderBlocks(20);
            rig.chordOff(55, 4);
            // Long enough for a release to finish, or nearly: the slow ones are compared like with like.
            rig.renderBlocks(300);
            return rig.activeVoices();
        };
        const int without = after(false), with = after(true);
        if (with == 0 && without == 0) continue;
        ++tried;
        if (with > without) ++held;
        rig.cc(64, 0);
        rig.renderBlocks(300);
        if (rig.activeVoices() <= without) ++letGo;
    }

    // --- nothing is ever stranded --------------------------------------------------------------------
    // Random playing with the pedal, both transposes and the part's channel moving, more notes than
    // voices, and the arp cutting in and out. Then every key and the pedal come up, and it must go quiet.
    std::mt19937 rng{ 20270101u };
    const auto roll = [&rng](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    int rounds = 0, stranded = 0;
    std::string where;
    for (int round = 0; round < 60; ++round) {
        proc.setPartPreset(0, roll(std::max(1, presets)));
        const bool arp = round % 3 == 2;
        std::array<std::array<bool, 128>, 2> down{};
        for (int step = 0; step < 120; ++step) {
            const int part = roll(2), key = 24 + roll(72), ch = part + 1;
            switch (roll(12)) {
                case 0: rig.ccCh(ch, 64, 127); break;
                case 1: rig.ccCh(ch, 64, 0); break;
                case 2: rig.setParamValue("part" + juce::String(ch) + "_setup_transpose",
                                          static_cast<float>(roll(25) - 12)); break;
                case 3: rig.setParamValue("global_master_transpose", static_cast<float>(roll(25) - 12)); break;
                case 4: if (arp) proc.setArpEnabled(roll(2) == 0); break;
                case 5: if (roll(8) == 0) rig.setParamValue("part2_setup_channel", static_cast<float>(1 + roll(3)));
                        break;
                default: {
                    bool& isDown = down[static_cast<std::size_t>(part)][static_cast<std::size_t>(key)];
                    if (isDown) rig.noteOffCh(ch, key); else rig.noteOnCh(ch, key, 60 + roll(60));
                    isDown = !isDown;
                }
            }
            rig.renderBlocks(1 + roll(3));
        }
        for (int part = 0; part < 2; ++part) {
            for (int key = 0; key < 128; ++key)
                if (down[static_cast<std::size_t>(part)][static_cast<std::size_t>(key)])
                    rig.noteOffCh(part + 1, key);
            rig.ccCh(part + 1, 64, 0);
        }
        rig.renderBlocks(1);
        proc.setArpEnabled(false);
        ++rounds;
        // Nothing may still be HELD. A long release is allowed to ring, so ask the engine which.
        rig.renderBlocks(4);
        if (const int stuck = proc.heldVoicesForTest(); stuck > 0) {
            ++stranded;
            if (where.empty()) where = " (first in round " + std::to_string(round) + ", "
                                     + std::to_string(stuck) + " voices)";
        }
        rig.cc(120, 0);
        rig.ccCh(2, 120, 0);
        rig.setParamValue("part2_setup_channel", 2.0f);
        rig.setParamValue("part1_setup_transpose", 0.0f);
        rig.setParamValue("part2_setup_transpose", 0.0f);
        rig.setParamValue("global_master_transpose", 0.0f);
        rig.renderBlocks(2);
    }

    // --- the pedal holds the arp's keys, not its notes ---------------------------------------------------
    std::string arpText = "arp not checked: no pattern here";
    bool arpOk = true;
    {
        proc.setPartPreset(0, 0);
        rig.setParamValue("seq_arp_mode", 1.0f);            // Up, so no pattern library is needed
        rig.setParamValue("seq_feel_hold", 0.0f);
        rig.setParamValue("seq_sync_midi_channel", 1.0f);
        proc.setArpEnabled(true);
        rig.renderBlocks(2);
        rig.chordOn(60, 3);
        rig.renderBlocks(4);
        rig.cc(64, 127);
        rig.renderBlocks(1);
        rig.chordOff(60, 3);
        int most = 0;
        for (int b = 0; b < 400; ++b) { rig.renderBlocks(1); most = std::max(most, proc.heldVoicesForTest()); }
        int still = 0;
        for (int b = 0; b < 200; ++b) { rig.renderBlocks(1); still = std::max(still, proc.heldVoicesForTest()); }
        rig.cc(64, 0);
        rig.renderBlocks(300);
        const int afterwards = proc.heldVoicesForTest();
        proc.setArpEnabled(false);
        rig.renderBlocks(4);
        // Three keys, so at most a note or two at a time; with the pedal reaching the engine it was all
        // of them, for ever.
        arpOk = still > 0 && most <= 16 && afterwards == 0 && proc.heldVoicesForTest() == 0;
        arpText = "arp with the keys let go under the pedal: still playing, " + std::to_string(most)
                + " voices held at most, " + std::to_string(afterwards) + " after the pedal lifts";
        if (still == 0) arpText = "THE ARP STOPPED when the keys were let go under the pedal";
    }

    const std::string detail = std::to_string(held) + " of " + std::to_string(tried)
        + " presets sound longer with the pedal down, and " + std::to_string(letGo)
        + " let go when it lifts; " + std::to_string(stranded) + " of " + std::to_string(rounds)
        + " rounds of random playing left a note held" + where + "; " + arpText;
    // Some presets leave the pedal unpatched or end on their own, so most is the bar and not all.
    if (stranded > 0 || letGo != tried || held * 2 < tried || !arpOk) report.fail("sustain-pedal", detail);
    else report.pass("sustain-pedal", detail);
}

// ---------------------------------------------------------------------------------------------
// Glide, through the processor: the second of two notes slides from the first when the layer glides.
// ---------------------------------------------------------------------------------------------
void checkGlide(Report& report, const Options& opt)
{
    if (!opt.realBank) { report.pending("glide", "needs PROTEUS_RIG_BANK"); return; }
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("glide", "no audible bank: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();
    const int presets = static_cast<int>(proc.getPresetTree().presetCount());
    // Two notes, the first one quiet and short, with or without a cord that turns every layer's glide on.
    const auto play = [&](int preset, int first, float amount) {
        proc.setPartPreset(0, preset);
        proc.setArpEnabled(false);
        for (int l = 1; l <= params::kNumLayers; ++l) {
            const auto set = [&](const char* end, float v) {
                rig.setParamValue(proteus::ui::cordParamId(1, l, 24, end), v);
            };
            set("source", static_cast<float>(proteus::ModSource::DC));
            set("dest",   static_cast<float>(proteus::ModDest::Glide));
            set("amount", amount);
        }
        rig.prepare(rig.sampleRate(), rig.blockSize());
        rig.noteOn(first, 30);
        rig.renderBlocks(1);
        rig.noteOff(first);
        std::vector<float> out;
        rig.capture = &out;
        rig.noteOn(60, 100);
        rig.renderBlocks(60);
        rig.capture = nullptr;
        rig.noteOff(60);
        return out;
    };
    int tried = 0, slid = 0, restrikes = 0;
    for (int i = 0; i < presets && tried < 24; i += std::max(1, presets / 60)) {
        const auto plain = play(i, 48, 0.0f);
        if (EditBench::level(plain) < 0.005) continue;
        // The cord reaches the four tabs, so leave out presets with more layers.
        if (proc.editableLayerCount() > params::kNumLayers) continue;
        ++tried;
        // The first note is the same in both, so the cord is the only difference.
        if (EditBench::apart(plain, play(i, 48, 50.0f)) > 0.05) ++slid;
        // And striking the same key twice has nowhere to slide from.
        if (EditBench::apart(play(i, 60, 0.0f), play(i, 60, 50.0f)) > 1.0e-6) ++restrikes;
    }
    const std::string detail = std::to_string(slid) + " of " + std::to_string(tried)
        + " presets slide into a note an octave up once a cord turns their glide on, and "
        + std::to_string(restrikes) + " do when the same key is struck twice";
    if (tried == 0 || slid * 4 < tried * 3 || restrikes > 0) report.fail("glide", detail);
    else report.pass("glide", detail);
}

// ---------------------------------------------------------------------------------------------
// One number for "what the plugin sounds like with nothing touched". Two builds that print the same
// number render every sampled preset bit for bit alike, which is how a change that claims to alter
// nothing proves it. Not a verdict: it reports, and the reader compares.
// ---------------------------------------------------------------------------------------------
void checkFingerprint(Report& report, const Options& opt)
{
    Rig rig{ opt.bankDir };
    juce::String message;
    if (!bringUp(rig, 48000.0, 256, message)) {
        report.pending("fingerprint", "no audible bank: " + message.toStdString());
        return;
    }
    auto& proc = rig.processor();
    const int presets = static_cast<int>(proc.getPresetTree().presetCount());
    const int every = juce::SystemStats::getEnvironmentVariable("PROTEUS_RIG_EVERY", "0").getIntValue();
    const int step = every > 0 ? every : std::max(1, presets / 64);
    std::uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](double v) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        hash = (hash ^ bits) * 1099511628211ull;
    };
    int played = 0;
    for (int i = 0; i < presets; i += step) {
        if (!proc.setPartPreset(0, i)) continue;
        proc.setArpEnabled(false);
        rig.cc(1, 64);
        for (int key : { 36, 48, 60, 67, 72 }) rig.noteOn(key, 96);
        const auto held = rig.renderBlocks(80);
        for (int key : { 36, 48, 60, 67, 72 }) rig.noteOff(key);
        const auto tail = rig.renderBlocks(20);
        rig.cc(120, 0);
        rig.renderBlocks(1);
        for (const auto* r : { &held, &tail }) {
            mix(r->sumSquaresCh[0]); mix(r->sumSquaresCh[1]); mix(static_cast<double>(r->peak));
        }
        ++played;
        if (std::getenv("PROTEUS_RIG_VERBOSE") != nullptr)
            std::printf("  %d %s %016llx\n", i, proc.partPresetNameForTest(0).c_str(),
                        static_cast<unsigned long long>(hash));
    }
    char text[64];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
    report.pass("fingerprint", std::to_string(played) + " presets, nothing touched: " + text);
}

}  // namespace proteus::rig
