// test_voice.cpp — acceptance tests for sample playback, the amp envelope and the
// voice engine. Core only: no JUCE, no audio device, no display.
//
// Every number asserted here was measured first and then pinned, in the style of
// test_bank.cpp, and every measurement is printed so the figures end up in the PR
// rather than an adjective. docs/11 is the bar: this plugin is played live.
//
// Tests that need the real corpus run against the user's banks through the
// PROTEUS_TEST_BANKS compile definition:
//
//   cmake -B build -DCMAKE_BUILD_TYPE=Release \
//         -DPROTEUS_TEST_BANKS=/path/to/banks
//
// Without it they SKIP, loudly, because CI has no banks and must not fail for that.
// The envelope, allocation, null-sample and synthetic-waveform tests need no banks
// and always run, so a bank-less CI still exercises the interpolator, the loop
// wrapping, the envelope and the real-time contract.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "proteus/Bank.h"
#include "proteus/Envelope.h"
#include "proteus/SamplePool.h"
#include "proteus/Voice.h"
#include "proteus/VoiceEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <type_traits>
#include <vector>

#if defined(__APPLE__)
  #include <malloc/malloc.h>
#elif defined(__GLIBC__)
  #include <malloc.h>
#endif

namespace {

using namespace proteus;

constexpr double kPiD = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// Bank discovery. Same convention as test_bank.cpp: PROTEUS_TEST_BANKS may name the
// banks/ root or banks/exb, so resolve our own subdirectory from it. A suite that
// silently finds nothing looks identical to a suite that passes.
// ---------------------------------------------------------------------------
#ifdef PROTEUS_TEST_BANKS
const std::string kBanksDir = [] {
    std::error_code ec;
    const std::filesystem::path given{PROTEUS_TEST_BANKS};
    for (const std::filesystem::path& c : {given, given / "exb", given.parent_path() / "exb"})
        if (!c.empty() && std::filesystem::is_directory(c / "Xtreme Lead-1", ec))
            return c.string();
    return given.string();
}();
const bool kHaveBanks = true;
#else
const std::string kBanksDir;
constexpr bool kHaveBanks = false;
#endif

/// Xtreme Lead-1, loaded once. 1,372 samples and 512 presets; rebuilding it per
/// test case would dominate the run.
const Bank* xtremeLead() {
    static Bank bank;
    static const bool ok = [] {
        if (!kHaveBanks) return false;
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::path(kBanksDir) / "Xtreme Lead-1";
        if (!std::filesystem::is_directory(dir, ec)) return false;
        std::string exb;
        for (const auto& item : std::filesystem::directory_iterator(dir, ec))
            if (!ec && item.path().extension() == ".exb") exb = item.path().string();
        if (exb.empty()) return false;
        std::string error;
        if (!bank.load(exb, error)) {
            UNSCOPED_INFO("failed to load " << exb << ": " << error);
            return false;
        }
        return true;
    }();
    return ok ? &bank : nullptr;
}

/// "Sine A2", id 2523 in Xtreme Lead-1. A pure tone, which is what makes it usable
/// as a pitch and loop-continuity reference: 174 frames at 22,001 Hz with a loop of
/// [69, 169), so the loop is exactly 100 frames and the fundamental is
/// 22001 / 100 = 220.01 Hz. The loop join is exact in the data — frame 168 is
/// followed by frame 69 and the waveform's own next value at 169 is identical, to
/// the LSB.
constexpr std::uint16_t kSineA2Id = 2523;
constexpr double kSineA2Hz = 220.01;
constexpr std::uint8_t kSineA2Root = 69;   // every zone in the bank that uses it

const SampleRef* sineA2() {
    const Bank* bank = xtremeLead();
    return bank != nullptr ? bank->pool().find(kSineA2Id) : nullptr;
}

// ---------------------------------------------------------------------------
// Signal helpers
// ---------------------------------------------------------------------------

/// Fundamental from interpolated rising zero crossings. Exact for a clean tone and
/// immune to the DFT leakage that a non-integer number of periods would cause.
double pitchHz(const std::vector<float>& x, double fs, std::size_t skip) {
    std::vector<double> cross;
    for (std::size_t n = skip + 1; n < x.size(); ++n)
        if (x[n - 1] <= 0.0f && x[n] > 0.0f)
            cross.push_back(static_cast<double>(n - 1)
                            + static_cast<double>(-x[n - 1])
                                  / static_cast<double>(x[n] - x[n - 1]));
    if (cross.size() < 3) return 0.0;
    return fs * static_cast<double>(cross.size() - 1) / (cross.back() - cross.front());
}

double peakOf(const std::vector<float>& x, std::size_t from = 0) {
    double p = 0.0;
    for (std::size_t n = from; n < x.size(); ++n) p = std::max(p, std::fabs(static_cast<double>(x[n])));
    return p;
}

double maxStep(const std::vector<float>& x, std::size_t from = 1) {
    double m = 0.0;
    for (std::size_t n = std::max<std::size_t>(from, 1); n < x.size(); ++n)
        m = std::max(m, std::fabs(static_cast<double>(x[n]) - static_cast<double>(x[n - 1])));
    return m;
}

bool allFinite(const std::vector<float>& x) {
    for (float v : x) if (!std::isfinite(v)) return false;
    return true;
}

/// A synthetic looping sine, so the interpolator and the loop wrapping are tested
/// even when no banks are configured. `periodFrames` frames per cycle, an integer,
/// so the loop is seamless by construction.
struct SyntheticSine {
    std::vector<std::int16_t> pcm;
    SampleRef ref{};

    SyntheticSine(std::uint32_t periodFrames, std::uint32_t preRoll, std::uint32_t cycles,
                  std::uint32_t rate) {
        const std::uint32_t total = preRoll + periodFrames * cycles;
        pcm.resize(total);
        for (std::uint32_t n = 0; n < total; ++n) {
            const double ph = 2.0 * kPiD * static_cast<double>(n)
                              / static_cast<double>(periodFrames);
            pcm[n] = static_cast<std::int16_t>(std::lround(std::sin(ph) * 30000.0));
        }
        ref.data[0] = ref.data[1] = pcm.data();
        ref.frames = total;
        ref.loopStart = preRoll;
        ref.loopEnd = preRoll + periodFrames;
        ref.loopEnabled = true;
        ref.sampleRate = rate;
        ref.channels = 1;
        ref.id = 1;
    }
};

/// Unrolls a looping sample into a long one-shot: the pre-loop region followed by
/// `copies` literal copies of the loop. Playing this and playing the loop must give
/// identical output, which is a direct proof of the loop rather than a statistical
/// one — a wrong wrap, an off-by-one on loopEnd or an interpolator tap that reads
/// the post-loop tail across the join all show up immediately.
struct Unrolled {
    std::vector<std::int16_t> pcm;
    SampleRef ref{};

    Unrolled(const SampleRef& src, int copies) {
        pcm.assign(src.data[0], src.data[0] + src.loopEnd);
        for (int c = 0; c < copies; ++c)
            pcm.insert(pcm.end(), src.data[0] + src.loopStart, src.data[0] + src.loopEnd);
        ref = src;
        ref.data[0] = ref.data[1] = pcm.data();
        ref.frames = static_cast<std::uint32_t>(pcm.size());
        ref.loopEnabled = false;
        ref.loopStart = 0;
        ref.loopEnd = ref.frames;
    }
};

EnvShape sustained() { return EnvShape::ahdsr(0.002f, 0.0f, 0.0f, 1.0f, 0.100f); }

template <int Lanes>
std::vector<float> renderLane(const SampleRef* sample, std::uint8_t root, std::uint8_t note,
                              int lane, int numSamples, double fs) {
    VoiceGroup<Lanes> g;
    g.prepare(fs);
    g.start(lane, sample, root, note, 1.0f, sustained());
    std::vector<float> left(static_cast<std::size_t>(numSamples), 0.0f);
    std::vector<float> right(static_cast<std::size_t>(numSamples), 0.0f);
    g.addToBus(left.data(), right.data(), numSamples);
    return left;
}

// ---------------------------------------------------------------------------
// Allocation probe.
//
// WHAT THIS IS AND WHY IT IS NOT THE GLOBAL operator new COUNTER.
// test_zplane.cpp already *replaces* the global operator new / operator delete
// family to count allocations, and tests/CMakeLists.txt globs every unit/*.cpp into
// one `proteus_tests` executable. Those replacements are strong symbols, so a second
// set in this file is a hard link error — verified, not assumed:
//     duplicate symbol 'operator new(unsigned long)'
// and its counter sits in an anonymous namespace, so it cannot be read from here
// either. The right fix is to lift that counter into a header both files share;
// that is a one-line change to test_zplane.cpp, which this pass is not permitted to
// touch, so it is left as a follow-up.
//
// Meanwhile this counts *live* allocations through the platform allocator, which
// catches every allocation the process path retains. The two things it does not
// catch are stated here rather than glossed: an allocate-then-free pair inside one
// measurement window is invisible (measured: 100 malloc/free pairs move the live
// block count by 0), and the figure is process-wide so another thread allocating
// during the window would show up as a false failure — there is no other thread in
// this suite.
//
// Two things close that gap:
//   * the probe SELF-VALIDATES. Before it is trusted, it is shown a real allocation
//     and must see it. A probe that reports zero because it cannot see anything
//     would otherwise look exactly like a clean result.
//   * the structural static_asserts below. A trivially destructible type cannot own
//     heap memory, so the process path has nothing to free and therefore nothing it
//     could have allocated and kept.
// ---------------------------------------------------------------------------
#if defined(__APPLE__) || defined(__GLIBC__)
constexpr bool kHaveAllocProbe = true;
long long liveAllocations() {
#if defined(__APPLE__)
    malloc_statistics_t s{};
    malloc_zone_statistics(malloc_default_zone(), &s);
    return static_cast<long long>(s.blocks_in_use);
#else
    return static_cast<long long>(mallinfo2().uordblks);
#endif
}
#else
constexpr bool kHaveAllocProbe = false;
long long liveAllocations() { return 0; }
#endif

// The whole audio-thread data path. None of these owns heap memory: everything is a
// fixed-size array inside the object, so starting a voice copies POD and nothing
// else. This is a compile-time guarantee and it cannot regress silently.
static_assert(std::is_trivially_copyable_v<SampleRef>);
static_assert(std::is_trivially_copyable_v<EnvShape>);
static_assert(std::is_trivially_destructible_v<EnvShape>);
static_assert(std::is_trivially_destructible_v<EnvelopeBank<1>>);
static_assert(std::is_trivially_destructible_v<EnvelopeBank<4>>);
static_assert(std::is_trivially_destructible_v<VoiceGroup<1>>);
static_assert(std::is_trivially_destructible_v<VoiceGroup<4>>);
static_assert(std::is_trivially_destructible_v<VoiceEngine>);

}  // namespace

// ===========================================================================
// Envelope — no banks needed
// ===========================================================================

TEST_CASE("the amp envelope hits the right level at the right time", "[voice][envelope]") {
    const double fs = 48000.0;
    Envelope env;
    env.prepare(fs);

    // A 10 ms, H 5 ms, D 20 ms, S 0.4, R 50 ms. The hold occupies the hardware's
    // Attack 2 stage and the sustain is the Decay 2 level — see Envelope.h.
    env.noteOn(0, EnvShape::ahdsr(0.010f, 0.005f, 0.020f, 0.400f, 0.050f));

    std::vector<float> buf(4800, 0.0f);
    float* p = buf.data();
    env.process(&p, 4800);                       // 100 ms of key-down

    const auto at = [&](double ms) {
        return buf[static_cast<std::size_t>(ms * fs / 1000.0)];
    };

    std::printf("\n[envelope] A=10 H=5 D=20 S=0.4 R=50 ms, fs=48k\n");
    for (double ms : {0.0, 2.5, 5.0, 10.0, 12.5, 15.0, 20.0, 25.0, 35.0, 60.0})
        std::printf("           t = %5.1f ms   y = %.6f\n", ms, static_cast<double>(at(ms)));

    // The boundaries are exact: a segment arrives on its target at its programmed
    // time, to the sample. That is the whole reason the curve is normalised.
    CHECK(at(10.0) == Catch::Approx(1.0).margin(1e-6));      // attack done
    CHECK(at(12.5) == Catch::Approx(1.0).margin(1e-6));      // still holding
    CHECK(at(35.0) == Catch::Approx(0.400).margin(1e-6));    // decay done -> sustain
    CHECK(at(60.0) == Catch::Approx(0.400).margin(1e-6));    // sustaining
    CHECK(env.stage(0) == EnvStage::Sustain);

    // And the shape between them is the assumed exponential, not a straight line.
    // Half way through a 10 ms attack a linear ramp would read 0.5.
    //
    // The exact figures: out[n] is the level after n+1 sample periods, because the
    // recurrence steps before it writes — so index 240 is 241/480 of a 480-sample
    // attack, and the normalised curve (1 - e^(-4 t/T)) / (1 - e^-4) gives
    //   t = 241/480 -> 0.881944      t = 121/480 -> 0.647012
    // against 0.881941 and 0.647024 measured. A linear attack would read 0.502 and
    // 0.252 at the same two points.
    CHECK(at(5.0) == Catch::Approx(0.88194).margin(1e-4));
    CHECK(at(2.5) == Catch::Approx(0.64701).margin(1e-4));
    CHECK(at(5.0) > 0.6f);   // unmistakably not linear

    // Decay is the same curve falling: a quarter of the way into a 20 ms decay from
    // 1.0 to 0.4 a line would read 0.85.
    CHECK(static_cast<double>(at(20.0)) < 0.70);

    env.noteOff(0);
    std::vector<float> rel(4800, 0.0f);
    float* q = rel.data();
    env.process(&q, 4800);
    const auto relAt = [&](double ms) {
        return rel[static_cast<std::size_t>(ms * fs / 1000.0)];
    };
    std::printf("           release: 12.5 ms %.6f   25 ms %.6f   49 ms %.6f   50 ms %.6f\n",
                static_cast<double>(relAt(12.5)), static_cast<double>(relAt(25.0)),
                static_cast<double>(relAt(49.0)), static_cast<double>(relAt(50.0)));

    CHECK(relAt(50.0) == Catch::Approx(0.0).margin(1e-6));   // release done, exactly
    CHECK(env.stage(0) == EnvStage::Finished);
    CHECK_FALSE(env.active(0));
    // Falling, and faster than linear at the start.
    CHECK(static_cast<double>(relAt(12.5)) < 0.4 * 0.75);
    CHECK(static_cast<double>(relAt(25.0)) < static_cast<double>(relAt(12.5)));
}

TEST_CASE("key-up jumps to release from wherever the envelope is", "[voice][envelope]") {
    // The manual, p.133: "the envelope jumps to the Release stages (no matter where
    // the envelope is when you release the key)".
    const double fs = 48000.0;
    Envelope env;
    env.prepare(fs);
    env.noteOn(0, EnvShape::ahdsr(1.000f, 0.0f, 0.0f, 1.0f, 0.020f));   // 1 s attack

    std::vector<float> buf(480, 0.0f);
    float* p = buf.data();
    env.process(&p, 480);                        // 10 ms in: 1% of the way up
    const float atRelease = env.level(0);
    REQUIRE(atRelease > 0.0f);
    REQUIRE(atRelease < 0.2f);

    env.noteOff(0);
    CHECK(env.stage(0) == EnvStage::Rls1);
    std::vector<float> rel(1200, 0.0f);
    float* q = rel.data();
    env.process(&q, 1200);                       // 25 ms, release is 20 ms
    std::printf("\n[envelope] released mid-attack at %.6f, silent after 20 ms: %.3e\n",
                static_cast<double>(atRelease), static_cast<double>(rel[1100]));
    CHECK(rel[0] <= atRelease);                  // never jumps up
    CHECK(rel[1100] == Catch::Approx(0.0).margin(1e-7));
    CHECK(env.stage(0) == EnvStage::Finished);
}

TEST_CASE("zero-length segments are skipped without stalling", "[voice][envelope]") {
    Envelope env;
    env.prepare(48000.0);
    // Everything instant: the envelope must land on sustain, not hang or spin.
    env.noteOn(0, EnvShape::ahdsr(0.0f, 0.0f, 0.0f, 0.75f, 0.0f));
    CHECK(env.stage(0) == EnvStage::Sustain);
    CHECK(env.level(0) == Catch::Approx(0.75));
    std::vector<float> buf(64, 0.0f);
    float* p = buf.data();
    env.process(&p, 64);
    CHECK(buf[63] == Catch::Approx(0.75));
    env.noteOff(0);
    CHECK(env.stage(0) == EnvStage::Finished);
    CHECK(env.level(0) == Catch::Approx(0.0));
}

// ===========================================================================
// Interpolation and looping on a synthetic tone — no banks needed
// ===========================================================================

TEST_CASE("a synthetic looping sine plays at pitch and its loop is exact",
          "[voice][pitch][loop]") {
    const double fs = 48000.0;
    const int n = 24000;
    // 100 frames per cycle at 22,050 Hz = 220.5 Hz, with 64 frames of pre-roll so
    // the loop does not start at frame 0 and the -1 tap has somewhere to come from.
    SyntheticSine sine(100, 64, 3, 22050);
    const double expected = 22050.0 / 100.0;

    const std::vector<float> out = renderLane<1>(&sine.ref, 60, 60, 0, n, fs);
    const double measured = pitchHz(out, fs, 2000);
    std::printf("\n[synthetic] 100-frame loop at 22,050 Hz: expected %.4f Hz, measured %.4f Hz\n",
                expected, measured);
    CHECK(measured == Catch::Approx(expected).epsilon(1e-4));

    // Against a literally unrolled copy of the loop: must agree bit for bit.
    Unrolled flat(sine.ref, 400);
    const std::vector<float> ref = renderLane<1>(&flat.ref, 60, 60, 0, n, fs);
    double worst = 0.0;
    for (int i = 0; i < n; ++i)
        worst = std::max(worst, std::fabs(static_cast<double>(out[static_cast<std::size_t>(i)])
                                          - static_cast<double>(ref[static_cast<std::size_t>(i)])));
    std::printf("[synthetic] looped vs unrolled reference: max |diff| = %.3e\n", worst);
    CHECK(worst == 0.0);
}

// ===========================================================================
// The real corpus
// ===========================================================================

TEST_CASE("Sine A2 is the reference tone this suite measures against",
          "[voice][banks]") {
    if (!kHaveBanks) {
        WARN("PROTEUS_TEST_BANKS is not defined: the corpus playback tests are "
             "skipped. Configure with -DPROTEUS_TEST_BANKS=<path to banks> to run them.");
        SUCCEED("skipped, no banks configured");
        return;
    }
    const Bank* bank = xtremeLead();
    if (bank == nullptr) {
        WARN("PROTEUS_TEST_BANKS points at " << kBanksDir
             << ", which has no loadable Xtreme Lead-1: corpus tests are skipped.");
        SUCCEED("skipped, bank missing");
        return;
    }

    const SamplePool::Entry* entry = bank->pool().findEntry(kSineA2Id);
    REQUIRE(entry != nullptr);
    CHECK(entry->name == "Sine A2");
    const SampleRef& s = entry->ref;
    CHECK(s.frames == 174);
    CHECK(s.sampleRate == 22001);
    CHECK(s.loopEnabled);
    CHECK(s.loopStart == 69);
    CHECK(s.loopEnd == 169);
    CHECK(s.loopEnd - s.loopStart == 100);
    CHECK(s.sampleRate / (s.loopEnd - s.loopStart) == 220);   // 220.01 Hz

    // The join is exact in the data: the frame after the last looped frame, had the
    // sample continued, equals the first looped frame.
    CHECK(s.data[0][s.loopEnd] == s.data[0][s.loopStart]);
    std::printf("\n[Sine A2] %u frames @ %u Hz, loop [%u, %u) = %u frames -> %.2f Hz\n",
                s.frames, s.sampleRate, s.loopStart, s.loopEnd, s.loopEnd - s.loopStart,
                static_cast<double>(s.sampleRate) / (s.loopEnd - s.loopStart));
}

TEST_CASE("a known sample renders at its stated pitch", "[voice][pitch][banks]") {
    const SampleRef* s = sineA2();
    if (s == nullptr) { SUCCEED("skipped, no banks"); return; }

    const double fs = 48000.0;
    const int n = 48000;
    const std::vector<float> out = renderLane<1>(s, kSineA2Root, kSineA2Root, 0, n, fs);
    const double measured = pitchHz(out, fs, 2000);
    std::printf("\n[pitch] Sine A2 at its root key %u: %.4f Hz (expected %.4f)\n",
                kSineA2Root, measured, kSineA2Hz);
    CHECK(measured == Catch::Approx(kSineA2Hz).epsilon(1e-4));
    CHECK(peakOf(out, 2000) > 0.9);              // and it is actually audible
    CHECK(allFinite(out));
}

TEST_CASE("transposing an octave gives exactly 2x and 0.5x", "[voice][pitch][banks]") {
    const SampleRef* s = sineA2();
    if (s == nullptr) { SUCCEED("skipped, no banks"); return; }

    const double fs = 48000.0;
    const int n = 48000;
    std::printf("\n[pitch] octave transposition from root key %u\n", kSineA2Root);

    double measured[3] = {0.0, 0.0, 0.0};
    const std::uint8_t notes[3] = {static_cast<std::uint8_t>(kSineA2Root - 12), kSineA2Root,
                                   static_cast<std::uint8_t>(kSineA2Root + 12)};
    for (int i = 0; i < 3; ++i) {
        const std::vector<float> out = renderLane<1>(s, kSineA2Root, notes[i], 0, n, fs);
        measured[i] = pitchHz(out, fs, 2000);
        std::printf("        note %3u -> %9.4f Hz   (%.6f x the root)\n",
                    notes[i], measured[i], measured[i] / kSineA2Hz);
        CHECK(allFinite(out));
    }

    CHECK(measured[0] == Catch::Approx(kSineA2Hz * 0.5).epsilon(1e-4));
    CHECK(measured[1] == Catch::Approx(kSineA2Hz).epsilon(1e-4));
    CHECK(measured[2] == Catch::Approx(kSineA2Hz * 2.0).epsilon(1e-4));
    // Measured 110.0050 / 220.0100 / 440.0200 Hz — the ratios are exact to six
    // decimal places, which is the fixed-point phase accumulator doing its job.
    CHECK(measured[2] / measured[1] == Catch::Approx(2.0).epsilon(1e-5));
    CHECK(measured[0] / measured[1] == Catch::Approx(0.5).epsilon(1e-5));
}

TEST_CASE("the loop join is seamless", "[voice][loop][banks]") {
    const SampleRef* s = sineA2();
    if (s == nullptr) { SUCCEED("skipped, no banks"); return; }

    const double fs = 48000.0;
    const int n = 24000;

    // --- the direct proof: identical to a literally unrolled loop -------------
    Unrolled flat(*s, 400);
    std::printf("\n[loop] Sine A2, 100-frame loop, half a second per transposition\n");
    for (std::uint8_t note : {static_cast<std::uint8_t>(kSineA2Root - 12), kSineA2Root,
                              static_cast<std::uint8_t>(kSineA2Root + 12)}) {
        const std::vector<float> looped = renderLane<1>(s, kSineA2Root, note, 0, n, fs);
        const std::vector<float> ref    = renderLane<1>(&flat.ref, kSineA2Root, note, 0, n, fs);
        double worst = 0.0;
        for (int i = 0; i < n; ++i)
            worst = std::max(worst,
                             std::fabs(static_cast<double>(looped[static_cast<std::size_t>(i)])
                                       - static_cast<double>(ref[static_cast<std::size_t>(i)])));
        std::printf("       note %3u: looped vs unrolled reference, max |diff| = %.3e\n",
                    note, worst);
        // Bit for bit. Not "close": the loop and the unrolled copy are the same
        // arithmetic on the same values, so any difference at all is a bug in the
        // wrap or in a Hermite tap crossing the join.
        CHECK(worst == 0.0);
    }

    // --- and the stated threshold --------------------------------------------
    // A loop click is a step that the waveform itself could not produce. For a sine
    // at amplitude A the largest step between adjacent output samples is
    // A * 2*pi*f/fs; anything larger is interpolation error or a bad join. Measured
    // over 219 loop wraps: 0.028024 against the sine's own 0.028050, a ratio of
    // 0.9991 — the render never steps further than the ideal tone does.
    const std::vector<float> out = renderLane<1>(s, kSineA2Root, kSineA2Root, 0, 48000, fs);
    const double amp = peakOf(out, 3000);
    const double ownSlope = amp * 2.0 * kPiD * kSineA2Hz / fs;
    const double worstStep = maxStep(out, 3000);
    std::printf("       amplitude %.4f, worst step %.6f, the tone's own max slope %.6f"
                "  -> %.4f x\n", amp, worstStep, ownSlope, worstStep / ownSlope);
    CHECK(worstStep < ownSlope * 1.02);
}

TEST_CASE("one lane and four lanes agree sample for sample", "[voice][simd][banks]") {
    // The whole engine is built as batches of four because docs/05 measured ~4.6% of
    // a Pi 4 core batched against ~25% one voice at a time. That only holds if the
    // two widths are the same code, so this is the proof — the same assertion
    // test_zplane.cpp makes for the filter.
    const SampleRef* s = sineA2();
    if (s == nullptr) { SUCCEED("skipped, no banks"); return; }

    const double fs = 48000.0;
    const int n = 24000;
    std::printf("\n[simd] VoiceGroup<1> vs VoiceGroup<4>\n");
    for (int lane = 0; lane < 4; ++lane) {
        const std::vector<float> one  = renderLane<1>(s, kSineA2Root, 72, 0, n, fs);
        const std::vector<float> four = renderLane<4>(s, kSineA2Root, 72, lane, n, fs);
        double worst = 0.0;
        for (int i = 0; i < n; ++i)
            worst = std::max(worst, std::fabs(static_cast<double>(one[static_cast<std::size_t>(i)])
                                              - static_cast<double>(four[static_cast<std::size_t>(i)])));
        std::printf("       lane %d of 4 vs the scalar group: max |diff| = %.3e\n", lane, worst);
        CHECK(worst == 0.0);
    }

    // Four different notes at once, to be sure the lanes do not interfere.
    VoiceGroup<4> g;
    g.prepare(fs);
    const std::uint8_t notes[4] = {57, 64, 69, 76};
    for (int l = 0; l < 4; ++l) g.start(l, s, kSineA2Root, notes[l], 1.0f, sustained());
    std::vector<float> left(static_cast<std::size_t>(n), 0.0f);
    std::vector<float> right(static_cast<std::size_t>(n), 0.0f);
    g.addToBus(left.data(), right.data(), n);

    std::vector<float> sum(static_cast<std::size_t>(n), 0.0f);
    for (int l = 0; l < 4; ++l) {
        const std::vector<float> one = renderLane<1>(s, kSineA2Root, notes[l], 0, n, fs);
        for (int i = 0; i < n; ++i) sum[static_cast<std::size_t>(i)] += one[static_cast<std::size_t>(i)];
    }
    double worst = 0.0;
    for (int i = 0; i < n; ++i)
        worst = std::max(worst, std::fabs(static_cast<double>(left[static_cast<std::size_t>(i)])
                                          - static_cast<double>(sum[static_cast<std::size_t>(i)])));
    std::printf("       four notes batched vs four scalar renders summed: max |diff| = %.3e\n",
                worst);
    // Not bit-exact: the batch accumulates in a different order from four separate
    // sums, so this is float association error, bounded well below the 16-bit LSB.
    CHECK(worst < 1e-6);
    CHECK(allFinite(left));
}

// ===========================================================================
// Robustness — no banks needed
// ===========================================================================

TEST_CASE("a null or malformed sample is silence, not a crash", "[voice][robustness]") {
    // 201 of the sample ids this corpus declares resolve to nothing, and some zones
    // name ids that were never in the table of contents at all. docs/11: "A
    // malformed or missing sample is silence for that zone, never a crash."
    const double fs = 48000.0;
    const int n = 2048;

    struct Case { const char* what; SampleRef ref; bool useNull; };
    SampleRef zeroed{};                                   // valid() == false
    SampleRef noRate{};
    std::int16_t one[4] = {1000, -1000, 1000, -1000};
    noRate.data[0] = noRate.data[1] = one;
    noRate.frames = 4;
    noRate.sampleRate = 0;                                // a zero rate must not divide
    SampleRef badLoop{};
    badLoop.data[0] = badLoop.data[1] = one;
    badLoop.frames = 4;
    badLoop.sampleRate = 44100;
    badLoop.loopEnabled = true;
    badLoop.loopStart = 3;
    badLoop.loopEnd = 2;                                  // inverted

    const Case cases[] = {
        {"null pointer", SampleRef{}, true},
        {"default-constructed SampleRef", zeroed, false},
        {"zero sample rate", noRate, false},
        {"inverted loop points", badLoop, false},
    };

    std::printf("\n[robustness] malformed samples\n");
    for (const Case& c : cases) {
        VoiceGroup<4> g;
        g.prepare(fs);
        g.start(1, c.useNull ? nullptr : &c.ref, 60, 72, 1.0f, sustained());
        std::vector<float> left(static_cast<std::size_t>(n), 0.0f);
        std::vector<float> right(static_cast<std::size_t>(n), 0.0f);
        g.addToBus(left.data(), right.data(), n);
        const double pk = peakOf(left);
        std::printf("             %-32s peak = %.3e, finite = %d\n", c.what, pk,
                    static_cast<int>(allFinite(left)));
        CHECK(allFinite(left));
        if (c.useNull || !c.ref.valid() || c.ref.sampleRate == 0) {
            // A live, silent voice: it still occupies its slot and still runs its
            // envelope, so the matching note-off has something to release. A voice
            // that is simply not started is how a note sticks.
            CHECK(pk == 0.0);
            CHECK(g.active(1));
        }
        // An inverted loop must not crash and must not read out of bounds; it is
        // demoted to a one-shot by the kMinLoopFrames guard.
        g.release(1);
        g.addToBus(left.data(), right.data(), n);
        CHECK(allFinite(left));
    }
}

TEST_CASE("the process path does not allocate, at 1 lane and at 4", "[voice][rt-safety]") {
    if (!kHaveAllocProbe) {
        WARN("no allocation probe on this platform: the real-time allocation check "
             "is skipped. The structural static_asserts in this file still hold.");
        SUCCEED("skipped, no probe");
        return;
    }

    // SELF-VALIDATION FIRST. A probe that cannot see an allocation reports zero for
    // a clean path and for a broken one alike, so prove it sees a real one before
    // any zero from it is believed.
    {
        const long long before = liveAllocations();
        auto* held = new std::vector<double>(4096, 1.0);
        const long long during = liveAllocations();
        const long long seen = during - before;
        delete held;
        std::printf("\n[rt-safety] probe self-check: a live 32 KiB allocation moved the "
                    "counter by %lld\n", seen);
        REQUIRE(seen > 0);      // if this fails the probe is useless, not the engine
    }

    const double fs = 48000.0;
    const int block = 256;

    // Everything that could allocate happens before the measurement: the groups, the
    // engine, the output buffers, the envelope shapes.
    VoiceGroup<1> one;
    VoiceGroup<4> four;
    VoiceEngine engine;
    one.prepare(fs);
    four.prepare(fs);
    engine.prepare(fs);

    SyntheticSine sine(100, 64, 3, 22050);
    std::vector<float> left(static_cast<std::size_t>(block), 0.0f);
    std::vector<float> right(static_cast<std::size_t>(block), 0.0f);
    const EnvShape shape = sustained();

    // Touch every path once so any first-call lazy initialisation inside libm or the
    // standard library has already happened.
    one.start(0, &sine.ref, 60, 72, 1.0f, shape);
    for (int l = 0; l < 4; ++l) four.start(l, &sine.ref, 60, static_cast<std::uint8_t>(60 + l),
                                           1.0f, shape);
    one.addToBus(left.data(), right.data(), block);
    four.addToBus(left.data(), right.data(), block);
    engine.noteOn(69, 100);
    engine.render(left.data(), right.data(), block);
    engine.allNotesOff();
    one.reset();
    four.reset();

    const long long before = liveAllocations();

    for (int i = 0; i < 200; ++i) {
        // note-on, the live axis, release, stealing, panic and render: the whole
        // audio-thread surface, not just the inner loop.
        one.start(0, &sine.ref, 60, static_cast<std::uint8_t>(48 + (i % 40)), 0.8f, shape);
        for (int l = 0; l < 4; ++l)
            four.start(l, (i % 7 == 0) ? nullptr : &sine.ref, 60,
                       static_cast<std::uint8_t>(40 + ((i + l) % 48)), 0.8f, shape);
        one.addToBus(left.data(), right.data(), block);
        four.addToBus(left.data(), right.data(), block);
        if (i % 3 == 0) { one.release(0); four.release(2); }
        if (i % 11 == 0) four.fadeOut(1, VoiceEngine::kStealFadeSeconds);
        one.addToBus(left.data(), right.data(), block);
        four.addToBus(left.data(), right.data(), block);

        engine.noteOn(static_cast<std::uint8_t>(40 + (i % 48)), 100);
        engine.noteOff(static_cast<std::uint8_t>(40 + ((i + 7) % 48)));
        engine.render(left.data(), right.data(), block);
        if (i % 37 == 0) engine.allNotesOff();
    }

    const long long after = liveAllocations();
    std::printf("[rt-safety] live allocations across 200 iterations of note-on, note-off, "
                "stealing, panic and render, 1 lane and 4: %lld\n", after - before);
    CHECK(after == before);
    CHECK(allFinite(left));
    CHECK(allFinite(right));
}

TEST_CASE("a stolen voice fades instead of cutting", "[voice][stealing]") {
    // Isolated, so the fade is the only thing under test. The control is a hard
    // kill() of the same voice at the same moment: if fadeOut() were doing nothing
    // the two would measure the same, and this test could not pass by accident.
    const double fs = 48000.0;
    const int n = 9600;
    const int cut = 480;
    SyntheticSine sine(100, 64, 3, 22050);
    const double toneHz = 220.5;

    double measured[2] = {0.0, 0.0};
    double amplitude = 0.0;
    for (int mode = 0; mode < 2; ++mode) {
        VoiceGroup<1> g;
        g.prepare(fs);
        g.start(0, &sine.ref, 60, 60, 1.0f, sustained());
        std::vector<float> left(static_cast<std::size_t>(n), 0.0f);
        std::vector<float> right(static_cast<std::size_t>(n), 0.0f);
        g.addToBus(left.data(), right.data(), cut);
        if (mode == 0) g.fadeOut(0, VoiceEngine::kStealFadeSeconds);
        else           g.kill(0);
        g.addToBus(left.data() + cut, right.data() + cut, n - cut);

        if (mode == 0) {
            amplitude = peakOf(left, 200);
            CHECK_FALSE(g.active(0));                       // the slot came back
            CHECK(peakOf(left, static_cast<std::size_t>(cut) + 400) == 0.0);
        }
        measured[mode] = maxStep(left, static_cast<std::size_t>(cut));
        CHECK(allFinite(left));
    }

    const double ownSlope = amplitude * 2.0 * kPiD * toneHz / fs;
    std::printf("\n[stealing] amplitude %.4f, the tone's own max slope %.6f\n",
                amplitude, ownSlope);
    std::printf("           fadeOut(%.1f ms): worst step %.6f  (%.3f x the tone's own)\n",
                static_cast<double>(VoiceEngine::kStealFadeSeconds) * 1000.0,
                measured[0], measured[0] / ownSlope);
    std::printf("           hard kill()     : worst step %.6f  (%.2f x the tone's own)\n",
                measured[1], measured[1] / ownSlope);

    // The fade never produces a step the waveform could not have produced itself.
    // The bound is analytic, not a fudge: the exponential's largest per-sample gain
    // change is (1 - e^(-c/N)) / (1 - e^-c) with c = 4 and N = 4 ms * fs = 192
    // samples, which is 0.021 per sample against the tone's own 0.0288 — so the
    // fade cannot be the biggest step in the signal. Measured 0.571 x.
    CHECK(measured[0] < ownSlope);
    // And the control shows the test has teeth: a hard cut measures about 31x.
    CHECK(measured[1] > ownSlope * 10.0);
    CHECK(measured[1] > measured[0] * 10.0);
}

// ===========================================================================
// The engine, end to end
// ===========================================================================

TEST_CASE("a preset loads, resolves and plays", "[voice][engine][banks]") {
    const Bank* bank = xtremeLead();
    if (bank == nullptr) { SUCCEED("skipped, no banks"); return; }

    const double fs = 48000.0;
    VoiceEngine engine;
    engine.prepare(fs);

    CHECK_FALSE(engine.hasPreset());
    engine.noteOn(69, 100);                   // no preset: nothing to play, no crash
    CHECK(engine.activeVoiceCount() == 0);

    // Preset 0 of Xtreme Lead-1 is "syn:ORiON"; its layer 2 zone 0 is Sine A2, root
    // key 69, keys 21..76. Four of its zones match note 69 at velocity 100.
    REQUIRE(engine.publishPreset(bank, 0));
    CHECK(engine.hasPreset());
    CHECK(engine.presetIndex() == 0);
    INFO("preset: " << bank->presets()[0].name);

    engine.noteOn(69, 100);
    const int voices = engine.activeVoiceCount();
    std::printf("\n[engine] preset 0 '%s', note 69 velocity 100 -> %d voices\n",
                bank->presets()[0].name.c_str(), voices);
    CHECK(voices == 4);

    std::vector<float> left(4800, 0.0f);
    std::vector<float> right(4800, 0.0f);
    engine.render(left.data(), right.data(), 4800);          // 100 ms

    double rms = 0.0;
    for (float v : left) rms += static_cast<double>(v) * static_cast<double>(v);
    rms = std::sqrt(rms / static_cast<double>(left.size()));
    std::printf("         100 ms rendered: peak %.4f, rms %.4f (%.1f dBFS)\n",
                peakOf(left), rms, 20.0 * std::log10(rms + 1e-30));
    CHECK(allFinite(left));
    CHECK(allFinite(right));
    CHECK(rms > 0.05);                                        // audibly a note
    CHECK(peakOf(left) < 1.5);                                // and not absurd
    CHECK(peakOf(left) == Catch::Approx(0.9312).epsilon(0.02));

    engine.noteOff(69);
    engine.render(left.data(), right.data(), 4800);
    engine.render(left.data(), right.data(), 4800);            // release is 120 ms
    std::printf("         200 ms after note-off: %d voices still running\n",
                engine.activeVoiceCount());
    CHECK(engine.activeVoiceCount() == 0);
}

TEST_CASE("more note-ons than voices steals without glitching", "[voice][engine][stealing]") {
    const Bank* bank = xtremeLead();
    if (bank == nullptr) { SUCCEED("skipped, no banks"); return; }

    const double fs = 48000.0;
    const int block = 256;
    const int blocks = 400;
    VoiceEngine engine;
    engine.prepare(fs);
    REQUIRE(engine.publishPreset(bank, 0));

    std::vector<float> left(static_cast<std::size_t>(block), 0.0f);
    std::vector<float> right(static_cast<std::size_t>(block), 0.0f);

    const auto run = [&](bool steal) {
        engine.allNotesOff();
        engine.clearCounters();
        std::vector<float> all;
        all.reserve(static_cast<std::size_t>(block) * blocks);
        if (!steal)
            for (int i = 0; i < 16; ++i)                      // 16 x 4 zones = 64 voices
                engine.noteOn(static_cast<std::uint8_t>(40 + i), 100);
        for (int i = 0; i < blocks; ++i) {
            if (steal) engine.noteOn(static_cast<std::uint8_t>(40 + (i % 48)), 100);
            engine.render(left.data(), right.data(), block);
            for (float v : left) all.push_back(v);
        }
        return all;
    };

    // The control plays the pool full and never steals; the storm holds the pool
    // full and steals continuously. Both run 64 voices, so the only difference in
    // the signal is the stealing.
    const std::vector<float> control = run(false);
    const unsigned long long controlSteals = engine.stealCount();
    const std::vector<float> storm = run(true);
    const unsigned long long steals = engine.stealCount();
    const unsigned long long dropped = engine.droppedNoteCount();

    const double cStep = maxStep(control);
    const double sStep = maxStep(storm);
    std::printf("\n[engine] 64-voice control: %llu steals, worst step %.6f, peak %.4f\n",
                controlSteals, cStep, peakOf(control));
    std::printf("         steal storm: %llu steals, %llu dropped, worst step %.6f, peak %.4f"
                "  -> %.3f x the control\n", steals, dropped, sStep, peakOf(storm),
                sStep / cStep);

    CHECK(controlSteals == 0);
    CHECK(steals > 1000);                      // measured 1,536 over 400 blocks
    CHECK(engine.activeVoiceCount() == VoiceEngine::kMaxVoices);   // bounded, and full
    CHECK(allFinite(storm));
    // Measured 1.614x. A hard cut of one voice at this gain would add about 0.39 to
    // the control's 0.225, i.e. 2.76x, so the bound discriminates with margin.
    CHECK(sStep < cStep * 2.5);

    // docs/11: "MIDI panic: all-notes-off clears every voice ... immediately."
    engine.allNotesOff();
    CHECK(engine.activeVoiceCount() == 0);
    CHECK(engine.pendingVoiceCount() == 0);
    engine.render(left.data(), right.data(), block);
    std::printf("         after all-notes-off: %d voices, peak %.3e\n",
                engine.activeVoiceCount(), peakOf(left));
    CHECK(peakOf(left) == 0.0);
}

TEST_CASE("every preset in a bank can be selected and played without crashing",
          "[voice][engine][banks]") {
    // Not a sound test — a survivability test. Every zone of every preset, including
    // the ones whose sample ids dangle, through the real note-on path.
    const Bank* bank = xtremeLead();
    if (bank == nullptr) { SUCCEED("skipped, no banks"); return; }

    const double fs = 48000.0;
    const int block = 64;
    VoiceEngine engine;
    engine.prepare(fs);
    std::vector<float> left(static_cast<std::size_t>(block), 0.0f);
    std::vector<float> right(static_cast<std::size_t>(block), 0.0f);

    std::size_t sounded = 0;
    double worstPeak = 0.0;
    for (std::size_t p = 0; p < bank->presets().size(); ++p) {
        REQUIRE(engine.publishPreset(bank, static_cast<std::uint16_t>(p)));
        engine.allNotesOff();
        for (std::uint8_t note : {36, 48, 60, 72, 96}) {
            engine.noteOn(note, 100);
            engine.render(left.data(), right.data(), block);
            if (!allFinite(left)) FAIL("non-finite output on preset " << p << " note " << int(note));
            worstPeak = std::max(worstPeak, peakOf(left));
            engine.noteOff(note);
        }
        if (engine.activeVoiceCount() > 0) ++sounded;
    }
    engine.allNotesOff();
    engine.render(left.data(), right.data(), block);

    std::printf("\n[engine] all %zu presets of %s swept at 5 keys: %zu produced voices, "
                "worst peak %.4f\n", bank->presets().size(), bank->name().c_str(),
                sounded, worstPeak);
    CHECK(sounded > bank->presets().size() / 2);
    CHECK(peakOf(left) == 0.0);
}

TEST_CASE("publishing a preset is validated off the audio thread", "[voice][engine]") {
    VoiceEngine engine;
    engine.prepare(48000.0);
    CHECK_FALSE(engine.publishPreset(nullptr, 0));
    CHECK_FALSE(engine.hasPreset());

    Bank empty;
    CHECK_FALSE(engine.publishPreset(&empty, 0));        // not loaded
    CHECK_FALSE(engine.hasPreset());

    const Bank* bank = xtremeLead();
    if (bank == nullptr) { SUCCEED("skipped for the rest, no banks"); return; }
    CHECK(engine.publishPreset(bank, 0));
    CHECK_FALSE(engine.publishPreset(bank, 60000));      // out of range: refused,
    CHECK(engine.hasPreset());                           // and the live one stands
    CHECK(engine.presetIndex() == 0);
    engine.clearPreset();
    CHECK_FALSE(engine.hasPreset());
}
