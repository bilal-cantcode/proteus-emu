// ArpPlayer tests.
//
// Two things are being proved here, and they are the two things that decide whether this is any
// use on stage:
//
//   1. TIMING. Notes land on an exact sample, not "about there". Every timing test asserts a
//      sample index computed from the tempo by hand, not one read back from the player.
//   2. NOTHING HANGS. Every scenario that can strand a note — pattern swapped under the player,
//      transport stopped, transport looped back over a pending note-off, every key released
//      mid-pattern, panic — ends with the note-on and note-off counts balanced, per note.
//
// Plus one structural claim about allocation on the audio thread — see the note below on why it
// is exercised here rather than measured here.

#include <memory>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <type_traits>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "proteus/ArpPlayer.h"
#include "proteus/ArpVoiceSink.h"
#include "proteus/Bank.h"
#include "proteus/VoiceEngine.h"

using namespace proteus;

// ---------------------------------------------------------------------------------------------
// Allocation probe.
//
// `test_zplane.cpp` replaces the global `operator new` for this binary and C++ allows one
// replacement per program, so this file cannot arm a counter that way. `test_voice.cpp` hit the
// same wall and solved it by asking the platform allocator how many blocks are live; the same
// technique is used here, deliberately, so both checks say the same kind of thing.
//
// Its limits, stated rather than glossed: an allocate-then-free pair inside one measurement window
// is invisible, and the figure is process-wide, so it is only meaningful single-threaded. It also
// SELF-VALIDATES before it is believed — a probe that cannot see an allocation reports a clean
// zero for a broken path too.
// ---------------------------------------------------------------------------------------------
#if defined(__APPLE__) || defined(__GLIBC__)
  #if defined(__APPLE__)
    #include <malloc/malloc.h>
  #else
    #include <malloc.h>
  #endif
namespace {
constexpr bool kHaveAllocProbe = true;
long long liveAllocations()
{
#if defined(__APPLE__)
    malloc_statistics_t st{};
    malloc_zone_statistics(malloc_default_zone(), &st);
    return static_cast<long long>(st.blocks_in_use);
#else
    return static_cast<long long>(mallinfo2().uordblks);
#endif
}
}  // namespace
#else
namespace {
constexpr bool kHaveAllocProbe = false;
long long liveAllocations() { return 0; }
}  // namespace
#endif

namespace {

// The player's whole state is fixed-size arrays inside the object. A trivially copyable settings
// type and a trivially copyable flattened pattern cannot own heap memory, so the publish path has
// nothing to free and therefore nothing it could have allocated and kept. Compile-time, so it
// cannot regress quietly.
static_assert(std::is_trivially_copyable_v<ArpSettings>);
static_assert(std::is_trivially_copyable_v<ArpTransport>);
static_assert(std::is_trivially_copyable_v<ArpEvent>);
static_assert(std::is_trivially_copyable_v<FlatArp>);
static_assert(std::is_trivially_copyable_v<ArpFlat>);

// ---------------------------------------------------------------------------------------------
// A sink that records everything, with the absolute sample position so block boundaries vanish.
// ---------------------------------------------------------------------------------------------
struct Rec {
    long long sample;
    int       note;
    int       vel;
    bool      on;
    ArpDest   dest;
};

class TestSink final : public ArpSink {
public:
    std::vector<Rec> rec;
    long long        blockStart = 0;
    int              blockSize  = 0;

    void arpNoteOn(int sampleOffset, int note, int velocity, ArpDest dest) noexcept override
    {
        REQUIRE(sampleOffset >= 0);
        REQUIRE(sampleOffset < blockSize);
        rec.push_back({blockStart + sampleOffset, note, velocity, true, dest});
    }

    void arpNoteOff(int sampleOffset, int note, ArpDest dest) noexcept override
    {
        REQUIRE(sampleOffset >= 0);
        REQUIRE(sampleOffset < blockSize);
        rec.push_back({blockStart + sampleOffset, note, 0, false, dest});
    }

    void clear() { rec.clear(); }

    [[nodiscard]] std::vector<Rec> ons() const
    {
        std::vector<Rec> v;
        for (const auto& r : rec)
            if (r.on)
                v.push_back(r);
        return v;
    }

    [[nodiscard]] std::vector<Rec> offs() const
    {
        std::vector<Rec> v;
        for (const auto& r : rec)
            if (!r.on)
                v.push_back(r);
        return v;
    }

    // The invariant that matters: replaying the whole log, a note is never turned on while it is
    // already on, and never turned off while it is already off. Whatever is still sounding at the
    // end of the log is a separate question — that is `stillSounding()`, and a note that is
    // legitimately held at the end of a recording is not a failure.
    [[nodiscard]] int balanceFailures() const
    {
        bool on[128] = {};
        int  fails   = 0;
        for (const auto& r : rec) {
            if (r.on) {
                if (on[r.note])
                    ++fails;
                on[r.note] = true;
            } else {
                if (!on[r.note])
                    ++fails;
                on[r.note] = false;
            }
        }
        return fails;
    }

    [[nodiscard]] int stillSounding() const
    {
        bool on[128] = {};
        for (const auto& r : rec)
            on[r.note] = r.on;
        int n = 0;
        for (bool b : on)
            n += b ? 1 : 0;
        return n;
    }
};

// ---------------------------------------------------------------------------------------------
// Pattern builders
// ---------------------------------------------------------------------------------------------
constexpr std::uint8_t kDur8th     = 7;   // kArpDurationTicks[7]  = 480 = 1/8
constexpr std::uint8_t kDur16th    = 4;   // kArpDurationTicks[4]  = 240 = 1/16
constexpr std::uint8_t kDurQuarter = 10;  // kArpDurationTicks[10] = 960 = 1/4

ArpPattern makePattern(std::initializer_list<ArpStep> steps)
{
    ArpPattern p{};
    p.name[0] = 'T';
    p.name[1] = '\0';
    int i = 0;
    for (const auto& st : steps)
        p.steps[i++] = st;
    for (; i < static_cast<int>(kArpMaxSteps); ++i)
        p.steps[i] = ArpStep{kArpKeyEnd, 0, 1, 1};
    // `length` is the index of the first End, exactly as the parser computes it.
    p.length = 0;
    for (std::size_t s = 0; s < kArpMaxSteps; ++s) {
        if (p.steps[s].key == kArpKeyEnd)
            break;
        ++p.length;
    }
    return p;
}

// Four 1/8 steps, no transposition, played velocity.
ArpPattern fourEighths()
{
    return makePattern({
        {0, 0, kDur8th, 1},
        {0, 0, kDur8th, 1},
        {0, 0, kDur8th, 1},
        {0, 0, kDur8th, 1},
    });
}

// ---------------------------------------------------------------------------------------------
// A host. Advances ppqPosition exactly as a DAW would, and runs the player in fixed blocks.
// ---------------------------------------------------------------------------------------------
struct Host {
    ArpPlayer& player;
    TestSink&  sink;
    double     sampleRate = 48000.0;
    double     bpm        = 120.0;
    double     ppq        = 0.0;
    bool       playing    = true;
    long long  sample     = 0;

    void run(int blocks, int blockSize)
    {
        for (int b = 0; b < blocks; ++b)
            runOne(blockSize);
    }

    void runOne(int blockSize)
    {
        ArpTransport t;
        t.valid       = true;
        t.playing     = playing;
        t.bpm         = bpm;
        t.ppqPosition = ppq;

        sink.blockStart = sample;
        sink.blockSize  = blockSize;
        player.processBlock(t, blockSize, sink);

        sample += blockSize;
        if (playing)
            ppq += static_cast<double>(blockSize) * bpm / 60.0 / sampleRate;
    }

    // Samples per 960-PPQN tick at the current tempo.
    [[nodiscard]] double samplesPerTick() const
    {
        return sampleRate * 60.0 / bpm / static_cast<double>(kArpPPQN);
    }

    [[nodiscard]] long long samplesFor(int ticks) const
    {
        return static_cast<long long>(static_cast<double>(ticks) * samplesPerTick());
    }
};

ArpSettings baseSettings()
{
    ArpSettings s;
    s.mode        = ArpMode::Pattern;
    s.clock       = ArpClock::Host;
    s.keyStart    = ArpKeyStart::Transport;
    s.route       = ArpDest::Both;
    s.gatePercent = 50.0f;
    s.swingPercent = 50.0f;
    return s;
}

}  // namespace

// =============================================================================================
// Timing
// =============================================================================================
TEST_CASE("A pattern of four eighths lands on exact samples", "[arp][timing]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    player.setSettings(baseSettings());
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    host.run(64, 64);  // 4096 samples

    // 1/8 at 120 BPM, 48 kHz: 480 ticks = 0.25 s = 12000 samples, so only the downbeat falls
    // inside the first 4096 samples. That it is exactly one, and exactly at sample 0, is the
    // assertion.
    const auto ons = sink.ons();
    REQUIRE(ons.size() == 1);
    REQUIRE(ons[0].sample == 0);
    REQUIRE(ons[0].note == 60);

    sink.clear();
    host.run(300, 64);  // on to 23296 samples
    const auto more = sink.ons();
    REQUIRE(more.size() >= 1);
    // The next eighth is at absolute sample 12000.
    REQUIRE(more[0].sample == 12000);
}

TEST_CASE("Every step of a bar lands on its exact sample, in any block size", "[arp][timing]")
{
    const int blockSizes[] = {1, 16, 64, 127, 256, 512, 1024};

    for (int bs : blockSizes) {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);

        ArpSettings s = baseSettings();
        s.gatePercent = 50.0f;
        player.setSettings(s);
        REQUIRE(player.setPattern(fourEighths()));

        Host host{player, sink};
        player.noteOn(60, 100, 0);

        // Two bars of 4/4 at 120 BPM = 4 s = 192000 samples.
        const long long target = 192000;
        while (host.sample < target)
            host.runOne(bs);

        const auto ons = sink.ons();
        INFO("block size " << bs);
        REQUIRE(ons.size() >= 16);

        // Eighths at 12000-sample spacing, from 0.
        for (std::size_t i = 0; i < 16; ++i) {
            INFO("block size " << bs << " step " << i);
            REQUIRE(ons[i].sample == static_cast<long long>(i) * 12000);
            REQUIRE(ons[i].note == 60);
        }
        REQUIRE(sink.balanceFailures() == 0);
    }
}

TEST_CASE("Sample accuracy holds at odd sample rates and tempos", "[arp][timing]")
{
    struct Case { double sr; double bpm; };
    const Case cases[] = {
        {44100.0, 120.0}, {48000.0, 93.5}, {96000.0, 174.0}, {44100.0, 200.0},
    };

    for (const auto& c : cases) {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(c.sr);
        player.setSettings(baseSettings());
        REQUIRE(player.setPattern(fourEighths()));

        Host host{player, sink, c.sr, c.bpm};
        player.noteOn(60, 100, 0);
        while (host.sample < static_cast<long long>(c.sr * 4.0))
            host.runOne(64);

        const auto ons = sink.ons();
        INFO(c.sr << " Hz, " << c.bpm << " BPM");
        REQUIRE(ons.size() >= 8);

        // Expected spacing: one eighth = 480 ticks.
        const double spacing = static_cast<double>(480) * host.samplesPerTick();
        for (std::size_t i = 0; i < 8; ++i) {
            const long long expected = static_cast<long long>(static_cast<double>(i) * spacing);
            INFO("step " << i << " expected " << expected << " got " << ons[i].sample);
            // Exact, up to the one-sample truncation of a tick that falls between samples.
            REQUIRE(std::llabs(ons[i].sample - expected) <= 1);
        }
    }
}

TEST_CASE("Step durations come from the hardware's note-value table", "[arp][timing]")
{
    // 1/16, 1/8, 1/4 in a row: 240, 480, 960 ticks -> 6000, 12000, 24000 samples at 120/48k.
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    player.setSettings(baseSettings());
    REQUIRE(player.setPattern(makePattern({
        {0, 0, kDur16th, 1},
        {0, 0, kDur8th, 1},
        {0, 0, kDurQuarter, 1},
    })));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    while (host.sample < 48000)
        host.runOne(64);

    const auto ons = sink.ons();
    REQUIRE(ons.size() >= 4);
    REQUIRE(ons[0].sample == 0);
    REQUIRE(ons[1].sample == 6000);   // after a 1/16
    REQUIRE(ons[2].sample == 18000);  // after a 1/8
    REQUIRE(ons[3].sample == 42000);  // after a 1/4, back to step 1
}

// =============================================================================================
// The playback model
// =============================================================================================
TEST_CASE("KEY is an offset from each held key, and polyphony comes from the keys", "[arp]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    player.setSettings(baseSettings());
    REQUIRE(player.setPattern(makePattern({
        {0, 0, kDur8th, 1},
        {3, 0, kDur8th, 1},
        {7, 0, kDur8th, 1},
    })));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    player.noteOn(64, 90, 0);
    while (host.sample < 24000)
        host.runOne(64);

    const auto ons = sink.ons();
    REQUIRE(ons.size() >= 4);

    // Step 1 (+0) sounds both held keys; step 2 (+3) sounds both, transposed.
    std::vector<int> firstStep, secondStep;
    for (const auto& r : ons) {
        if (r.sample == 0)
            firstStep.push_back(r.note);
        if (r.sample == 12000)
            secondStep.push_back(r.note);
    }
    std::sort(firstStep.begin(), firstStep.end());
    std::sort(secondStep.begin(), secondStep.end());
    REQUIRE(firstStep == std::vector<int>{60, 64});
    REQUIRE(secondStep == std::vector<int>{63, 67});
}

TEST_CASE("Velocity 0 means the played velocity, anything else is the step's", "[arp]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    player.setSettings(baseSettings());
    REQUIRE(player.setPattern(makePattern({
        {0, 0, kDur8th, 1},    // ply
        {0, 42, kDur8th, 1},   // fixed 42
    })));

    Host host{player, sink};
    player.noteOn(60, 111, 0);
    while (host.sample < 24000)
        host.runOne(64);

    const auto ons = sink.ons();
    REQUIRE(ons.size() >= 2);
    REQUIRE(ons[0].vel == 111);
    REQUIRE(ons[1].vel == 42);
}

TEST_CASE("Rest advances time, Skip consumes none, Tie extends, RPT repeats", "[arp]")
{
    SECTION("a pattern that is nothing but rests sounds nothing")
    {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        player.setSettings(baseSettings());
        REQUIRE(player.setPattern(makePattern({
            {kArpKeyRest, 0, kDur8th, 1},
            {kArpKeyRest, 0, kDur8th, 1},
            {kArpKeyRest, 0, kDur8th, 1},
        })));

        Host host{player, sink};
        player.noteOn(60, 100, 0);
        while (host.sample < 96000)
            host.runOne(64);

        REQUIRE(sink.ons().empty());
        REQUIRE(sink.offs().empty());
    }

    SECTION("a rest in the middle leaves a hole of exactly its duration")
    {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        player.setSettings(baseSettings());
        REQUIRE(player.setPattern(makePattern({
            {0, 0, kDur8th, 1},
            {kArpKeyRest, 0, kDur8th, 1},
            {0, 0, kDur8th, 1},
        })));

        Host host{player, sink};
        player.noteOn(60, 100, 0);
        while (host.sample < 36000)
            host.runOne(64);

        const auto ons = sink.ons();
        REQUIRE(ons.size() >= 2);
        REQUIRE(ons[0].sample == 0);
        REQUIRE(ons[1].sample == 24000);  // the rest took the 12000..24000 slot
    }

    SECTION("RPT plays the step that many times")
    {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        player.setSettings(baseSettings());
        REQUIRE(player.setPattern(makePattern({{0, 0, kDur8th, 3}})));

        Host host{player, sink};
        player.noteOn(60, 100, 0);
        while (host.sample < 36000)
            host.runOne(64);

        const auto ons = sink.ons();
        REQUIRE(ons.size() >= 3);
        REQUIRE(ons[0].sample == 0);
        REQUIRE(ons[1].sample == 12000);
        REQUIRE(ons[2].sample == 24000);
    }

    SECTION("a tie extends the previous note instead of sounding again")
    {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        ArpSettings s = baseSettings();
        s.gatePercent = 100.0f;
        player.setSettings(s);
        REQUIRE(player.setPattern(makePattern({
            {0, 0, kDur8th, 1},
            {kArpKeyTie, 0, kDur8th, 1},
            {kArpKeyRest, 0, kDurQuarter, 1},
        })));

        Host host{player, sink};
        player.noteOn(60, 100, 0);
        while (host.sample < 48000)
            host.runOne(64);

        const auto ons  = sink.ons();
        const auto offs = sink.offs();
        REQUIRE(ons.size() >= 1);
        REQUIRE(offs.size() >= 1);
        REQUIRE(ons[0].sample == 0);
        // One eighth plus a tied eighth = a quarter = 24000 samples at gate 100%.
        REQUIRE(offs[0].sample == 24000);
    }
}

TEST_CASE("The 43 empty patterns play silence and do not crash", "[arp]")
{
    ArpPattern empty{};
    empty.steps[0] = ArpStep{kArpKeyEnd, 0, 1, 1};
    empty.length   = 0;
    REQUIRE(arpIsEmpty(empty));

    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    player.setSettings(baseSettings());
    REQUIRE(player.setPattern(empty));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    player.noteOn(64, 100, 0);
    while (host.sample < 96000)
        host.runOne(64);

    REQUIRE(sink.rec.empty());
    REQUIRE(player.soundingNotes() == 0);
}

// =============================================================================================
// Gate
// =============================================================================================
TEST_CASE("Gate sets how much of the step sounds", "[arp][gate]")
{
    const struct { float gate; long long expectedOff; } cases[] = {
        {50.0f, 6000}, {100.0f, 12000}, {25.0f, 3000},
    };

    for (const auto& c : cases) {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        ArpSettings s = baseSettings();
        s.gatePercent = c.gate;
        player.setSettings(s);
        REQUIRE(player.setPattern(fourEighths()));

        Host host{player, sink};
        player.noteOn(60, 100, 0);
        while (host.sample < 13000)
            host.runOne(64);

        const auto offs = sink.offs();
        INFO("gate " << c.gate);
        REQUIRE(offs.size() >= 1);
        REQUIRE(offs[0].sample == c.expectedOff);
    }
}

TEST_CASE("Gate over 100% retriggers rather than overlapping the same note", "[arp][gate]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 200.0f;  // each note wants to last two steps
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    while (host.sample < 96000)
        host.runOne(64);

    // The same note cannot sound twice: the second note-on must be preceded by a note-off at the
    // same sample. This is the property that makes a stuck note unrepresentable.
    REQUIRE(sink.balanceFailures() == 0);

    const auto& rec = sink.rec;
    REQUIRE(rec.size() >= 4);
    // At sample 12000 there must be an off then an on, in that order.
    bool sawPair = false;
    for (std::size_t i = 1; i < rec.size(); ++i) {
        if (rec[i].sample == 12000 && rec[i].on && !rec[i - 1].on &&
            rec[i - 1].sample == 12000 && rec[i - 1].note == rec[i].note)
            sawPair = true;
    }
    REQUIRE(sawPair);
}

// =============================================================================================
// Swing
// =============================================================================================
TEST_CASE("Swing delays every second grid step and stays live", "[arp][swing]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.resolution   = 6;      // 1/8 grid
    s.swingPercent = 66.0f;  // delay = 2*480*(16/100) = 153.6 -> 153 ticks
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    while (host.sample < 60000)
        host.runOne(64);

    const auto ons = sink.ons();
    REQUIRE(ons.size() >= 4);

    const long long delay = host.samplesFor(153);
    REQUIRE(ons[0].sample == 0);
    REQUIRE(std::llabs(ons[1].sample - (12000 + delay)) <= 1);
    REQUIRE(ons[2].sample == 24000);
    REQUIRE(std::llabs(ons[3].sample - (36000 + delay)) <= 1);

    // Live: turning swing off mid-flight returns the grid to straight time without a re-seek or a
    // hanging note.
    s.swingPercent = 50.0f;
    player.setSettings(s);
    sink.clear();
    while (host.sample < 120000)
        host.runOne(64);
    REQUIRE(sink.balanceFailures() == 0);
}

// =============================================================================================
// Resolution in Pattern mode — DEVIATION 2 in ArpPlayer.h
// =============================================================================================
TEST_CASE("Resolution scales a pattern's clock, with 1/8 as the authored timing",
          "[arp][timing][resolution]")
{
    // The hardware ignores Note Value in Pattern mode (XL-7 p231). In MODERN mode we deliberately
    // do not: the control is on the master page and a player turning it expects the riff to
    // re-time. ADR 0006 gates it; the Classic case is the test below. What is asserted here is
    // the whole contract — proportional, and exact at the reference.
    //
    // `fourEighths()` is four 1/8 steps, so at 120 BPM / 48 kHz its authored step is 480 ticks =
    // 12000 samples. At 1/16 (240 ticks) that must halve, and at 1/4 (960) double.
    struct Case { int resolution; long long step; const char* what; };
    const Case cases[] = {
        { 0,  3000,  "1/32" },
        { 3,  6000,  "1/16" },
        { 6,  12000, "1/8 — the reference, i.e. as authored" },
        { 9,  24000, "1/4" },
    };

    for (const auto& c : cases) {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        ArpSettings s = baseSettings();
        s.modernMode = true;
        s.resolution = c.resolution;
        player.setSettings(s);
        REQUIRE(player.setPattern(fourEighths()));

        Host host{player, sink};
        player.noteOn(60, 100, 0);
        while (host.sample < c.step * 4)
            host.runOne(64);

        // Distinct onset samples, in order.
        std::vector<long long> onsets;
        for (const auto& r : sink.ons())
            if (onsets.empty() || onsets.back() != r.sample)
                onsets.push_back(r.sample);

        INFO("resolution " << c.resolution << " (" << c.what << ")");
        REQUIRE(onsets.size() >= 3);
        for (std::size_t i = 0; i < 3; ++i)
            REQUIRE(onsets[i] == static_cast<long long>(i) * c.step);
        REQUIRE(sink.balanceFailures() == 0);
    }
}

TEST_CASE("Changing Resolution mid-flight re-times the pattern without stranding a note",
          "[arp][timing][resolution][stuck]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.modernMode = true;
    s.resolution = 6;  // 1/8: the pattern as authored
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    while (host.sample < 36000)
        host.runOne(64);

    // Halve the note value under the running pattern. The step must halve with it, and nothing
    // the old grid started may be left sounding — the re-seek releases it, as it does for a
    // pattern swap or a transport loop.
    s.resolution = 3;  // 1/16
    player.setSettings(s);
    const long long from = host.sample;
    while (host.sample < from + 36000)
        host.runOne(64);

    // NOT `sink.clear()`: `balanceFailures()` replays the whole log, so dropping the first half
    // of it would score the next note-off as a double release. Slice by sample instead.
    std::vector<long long> onsets;
    for (const auto& r : sink.ons())
        if (r.sample >= from && (onsets.empty() || onsets.back() != r.sample))
            onsets.push_back(r.sample);
    REQUIRE(onsets.size() >= 4);
    // 1/16 is 240 ticks = 6000 samples. Whatever phase the re-seek lands on, the SPACING is the
    // assertion: the riff now runs at twice the speed it was authored at.
    for (std::size_t i = 1; i < onsets.size(); ++i)
        REQUIRE(onsets[i] - onsets[i - 1] == 6000);
    REQUIRE(sink.balanceFailures() == 0);

    // And the gate still means a percentage of the scaled slot, so nothing hangs past the end.
    player.noteOff(60, 0);
    while (host.sample < from + 120000)
        host.runOne(64);
    REQUIRE(sink.balanceFailures() == 0);
    REQUIRE(player.soundingNotes() == 0);
}

TEST_CASE("Swing displaces alternate steps of the pattern's own grid, not alternate pairs",
          "[arp][timing][swing]")
{
    // THE DEFECT THIS FIXES, as reported: "swing doesn't affect it". It did affect it — against
    // the master Resolution grid instead of the pattern's own. On a sixteenth-note riff with
    // Resolution at 1/8, that put two sixteenths in each swing cell, so it delayed alternate
    // PAIRS of notes. Audible, but nothing a musician would call swing, which is why it read as
    // "does nothing". See `FlatArp::gridTicks`.
    //
    // Eight sixteenths. Resolution stays at the default 1/8 — deliberately COARSER than the
    // pattern's own step, because that is the case that was broken.
    const ArpPattern sixteenths = makePattern({
        {0, 0, kDur16th, 1}, {0, 0, kDur16th, 1}, {0, 0, kDur16th, 1}, {0, 0, kDur16th, 1},
        {0, 0, kDur16th, 1}, {0, 0, kDur16th, 1}, {0, 0, kDur16th, 1}, {0, 0, kDur16th, 1},
    });

    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.resolution   = 6;      // 1/8, coarser than the riff
    s.swingPercent = 66.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(sixteenths));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    while (host.sample < 48000)
        host.runOne(64);

    std::vector<long long> onsets;
    for (const auto& r : sink.ons())
        if (onsets.empty() || onsets.back() != r.sample)
            onsets.push_back(r.sample);
    REQUIRE(onsets.size() >= 6);

    // A sixteenth at 120 BPM / 48 kHz is 240 ticks = 6000 samples: the grid the riff is on.
    constexpr long long step = 6000;

    // EVERY OTHER STEP is late, and the ones between are exactly on the grid. Keyed to the
    // master Resolution instead, steps 0 and 1 would BOTH be on the grid and steps 2 and 3 would
    // BOTH be late, so this assertion is what tells the fix from the bug.
    for (std::size_t i = 0; i < 6; ++i) {
        const long long onGrid = static_cast<long long>(i) * step;
        INFO("step " << i << " at " << onsets[i] << ", grid " << onGrid);
        if (i % 2 == 0) {
            REQUIRE(onsets[i] == onGrid);
        } else {
            REQUIRE(onsets[i] > onGrid);
            REQUIRE(onsets[i] < onGrid + step);   // never far enough to reach the next step
        }
    }

    // And the order still holds — which is now true by construction, not by luck: every event
    // tick is a multiple of the grid, so consecutive events are at least a whole step apart
    // while the largest nudge swing can apply is half a step.
    for (std::size_t i = 1; i < onsets.size(); ++i)
        REQUIRE(onsets[i] > onsets[i - 1]);

    REQUIRE(sink.balanceFailures() == 0);
}

TEST_CASE("In Classic mode Resolution does not touch a pattern at all", "[arp][timing][mode]")
{
    // The other side of ADR 0006. The hardware's answer is that Note Value "has no effect when
    // the mode is set to pattern" (XL-7 p231), and Classic has to reproduce that EXACTLY: not
    // approximately, not only at the reference, but bit-identically at every setting. A default
    // instance is Classic, so this is also what a player who never opens the mode control gets.
    std::vector<long long> reference;

    for (int resolution : { 0, 3, 6, 9, 12 }) {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        ArpSettings s = baseSettings();           // modernMode defaults to false
        REQUIRE_FALSE(s.modernMode);
        s.resolution = resolution;
        player.setSettings(s);
        REQUIRE(player.setPattern(fourEighths()));

        Host host{player, sink};
        player.noteOn(60, 100, 0);
        while (host.sample < 48000)
            host.runOne(64);

        std::vector<long long> onsets;
        for (const auto& r : sink.ons())
            if (onsets.empty() || onsets.back() != r.sample)
                onsets.push_back(r.sample);

        INFO("resolution " << resolution);
        REQUIRE(onsets.size() >= 3);
        if (reference.empty())
            reference = onsets;
        else
            REQUIRE(onsets == reference);         // identical, not merely proportional
        REQUIRE(sink.balanceFailures() == 0);
    }

    // And it is the AUTHORED timing that every setting agrees on: 1/8 at 120 BPM / 48 kHz.
    REQUIRE(reference[1] - reference[0] == 12000);
}

// =============================================================================================
// Octave range (the manual's Extension Count at an interval of 12)
// =============================================================================================
TEST_CASE("Octave range adds transposed copies of the held notes", "[arp]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.octaveRange = 2;
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    while (host.sample < 6000)
        host.runOne(64);

    std::vector<int> notes;
    for (const auto& r : sink.ons())
        if (r.sample == 0)
            notes.push_back(r.note);
    std::sort(notes.begin(), notes.end());
    REQUIRE(notes == std::vector<int>{60, 72, 84});
}

TEST_CASE("A transposition off the top of the keyboard is dropped, never wrapped", "[arp]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    player.setSettings(baseSettings());
    REQUIRE(player.setPattern(makePattern({{48, 0, kDur8th, 1}})));  // +48 semitones

    Host host{player, sink};
    player.noteOn(120, 100, 0);  // 120 + 48 = 168, off the end
    while (host.sample < 24000)
        host.runOne(64);

    REQUIRE(sink.rec.empty());
    REQUIRE(player.soundingNotes() == 0);
}

// =============================================================================================
// Nothing hangs
// =============================================================================================
TEST_CASE("A pattern swapped mid-bar releases everything the old one started", "[arp][stuck]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 100.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(makePattern({{0, 0, kDurQuarter, 1}})));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    player.noteOn(67, 100, 0);
    while (host.sample < 6000)
        host.runOne(64);
    REQUIRE(sink.stillSounding() == 2);

    // Swap while both notes are sounding, mid-step.
    REQUIRE(player.setPattern(makePattern({{5, 0, kDur16th, 1}})));
    while (host.sample < 48000)
        host.runOne(64);

    REQUIRE(sink.balanceFailures() == 0);
    // And the new pattern is what is playing: +5 semitones.
    bool sawNew = false;
    for (const auto& r : sink.ons())
        if (r.note == 65 || r.note == 72)
            sawNew = true;
    REQUIRE(sawNew);
}

TEST_CASE("Stopping the transport leaves nothing sounding", "[arp][stuck]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 100.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    while (host.sample < 6000)
        host.runOne(64);
    REQUIRE(sink.stillSounding() == 1);

    host.playing = false;
    host.runOne(64);

    REQUIRE(sink.stillSounding() == 0);
    REQUIRE(player.soundingNotes() == 0);

    // And it stays quiet while stopped.
    sink.clear();
    host.run(100, 64);
    REQUIRE(sink.rec.empty());
}

TEST_CASE("A transport loop back over a pending note-off does not strand it", "[arp][stuck]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 100.0f;  // the note-off sits at the next step
    player.setSettings(s);
    REQUIRE(player.setPattern(makePattern({{0, 0, kDurQuarter, 1}})));

    Host host{player, sink};
    player.noteOn(60, 100, 0);

    for (int loop = 0; loop < 8; ++loop) {
        // Play a little way into the quarter note, then jump the transport back to the top —
        // exactly what a DAW loop does, and the classic way a note-off is never reached.
        while (host.sample < static_cast<long long>(loop) * 100000 + 6000)
            host.runOne(64);
        host.ppq = 0.0;
        host.runOne(64);
        host.sample = static_cast<long long>(loop + 1) * 100000;
    }

    // Through eight loops the log must never show a second note-on for a note that is already on,
    // nor a note-off for one that is not: every rewind releases what the old position started.
    REQUIRE(sink.balanceFailures() == 0);

    // One note is legitimately sounding — the key is still down — and releasing it ends it.
    REQUIRE(sink.stillSounding() == 1);
    sink.blockStart = host.sample;
    sink.blockSize  = 64;
    player.allNotesOff(0, sink);
    REQUIRE(sink.stillSounding() == 0);
    REQUIRE(player.soundingNotes() == 0);
}

TEST_CASE("Releasing every key silences the arp at the release sample", "[arp][stuck]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 100.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    player.noteOn(64, 100, 0);
    while (host.sample < 3000)
        host.runOne(64);
    REQUIRE(sink.stillSounding() == 2);

    // Release both keys 17 samples into the next block.
    sink.clear();
    player.noteOff(60, 17);
    player.noteOff(64, 17);
    host.runOne(64);

    const auto offs = sink.offs();
    REQUIRE(offs.size() == 2);
    REQUIRE(offs[0].sample == host.sample - 64 + 17);
    REQUIRE(offs[1].sample == host.sample - 64 + 17);

    sink.clear();
    host.run(200, 64);
    REQUIRE(sink.rec.empty());
}

TEST_CASE("Panic clears every voice and every scheduled note-off", "[arp][stuck]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 200.0f;
    s.octaveRange = 3;
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    for (int n = 60; n < 72; ++n)
        player.noteOn(n, 100, 0);
    while (host.sample < 20000)
        host.runOne(64);
    REQUIRE(sink.stillSounding() > 0);

    sink.blockStart = host.sample;
    sink.blockSize  = 64;
    player.allNotesOff(5, sink);

    REQUIRE(sink.stillSounding() == 0);
    REQUIRE(player.soundingNotes() == 0);
    REQUIRE(player.heldKeyCount() == 0);

    // Nothing is owed afterwards: no late note-offs, no notes from dropped keys.
    sink.clear();
    host.run(500, 64);
    REQUIRE(sink.rec.empty());
}

TEST_CASE("Changing held keys mid-pattern never strands a note", "[arp][stuck]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 150.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(makePattern({
        {0, 0, kDur16th, 1},
        {4, 0, kDur16th, 1},
        {7, 0, kDur16th, 2},
        {kArpKeyRest, 0, kDur16th, 1},
    })));

    Host host{player, sink};
    int note = 48;
    for (int b = 0; b < 2000; ++b) {
        if (b % 7 == 0)
            player.noteOn(note, 90, b % 64);
        if (b % 11 == 0)
            player.noteOff(note, b % 64);
        if (b % 13 == 0) {
            note = 48 + (note - 48 + 5) % 24;
            player.noteOn(note, 90, b % 64);
        }
        if (b % 17 == 0)
            player.noteOff(note, b % 64);
        host.runOne(64);
    }

    sink.blockStart = host.sample;
    sink.blockSize  = 64;
    player.allNotesOff(0, sink);

    REQUIRE(sink.balanceFailures() == 0);
    REQUIRE(sink.stillSounding() == 0);
}

TEST_CASE("Sample-rate and buffer-size changes mid-session stay clean", "[arp][stuck]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 100.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    while (host.sample < 20000)
        host.runOne(64);

    // The host is obliged to stop the audio thread before reconfiguring, so panic, then prepare.
    sink.blockStart = host.sample;
    sink.blockSize  = 64;
    player.allNotesOff(0, sink);
    REQUIRE(sink.stillSounding() == 0);

    player.prepare(96000.0);
    Host host2{player, sink, 96000.0, 140.0};
    host2.sample = host.sample;
    player.noteOn(72, 100, 0);
    for (int b = 0; b < 500; ++b)
        host2.runOne(b % 2 == 0 ? 1024 : 97);  // and a changing buffer size

    sink.blockStart = host2.sample;
    sink.blockSize  = 64;
    player.allNotesOff(0, sink);
    REQUIRE(sink.balanceFailures() == 0);
}

// =============================================================================================
// Latch, routing, and the generated modes
// =============================================================================================
TEST_CASE("Latch holds the keys, and pressing a latched key again releases it", "[arp][latch]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.hold = true;
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    player.noteOff(60, 10);  // released, but latched
    while (host.sample < 36000)
        host.runOne(64);
    REQUIRE(sink.ons().size() >= 3);
    REQUIRE(player.heldKeyCount() == 1);

    // Pressing it again un-latches it.
    sink.clear();
    player.noteOn(60, 100, 0);
    host.runOne(64);
    REQUIRE(player.heldKeyCount() == 0);
    sink.clear();
    host.run(200, 64);
    REQUIRE(sink.rec.empty());
}

TEST_CASE("The route decides where a note goes, one emit for both", "[arp][midi]")
{
    const struct { ArpDest route; bool internal; bool midi; } cases[] = {
        {ArpDest::Internal, true, false},
        {ArpDest::Midi, false, true},
        {ArpDest::Both, true, true},
    };

    for (const auto& c : cases) {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        ArpSettings s = baseSettings();
        s.route = c.route;
        player.setSettings(s);
        REQUIRE(player.setPattern(fourEighths()));

        Host host{player, sink};
        player.noteOn(60, 100, 0);
        while (host.sample < 24000)
            host.runOne(64);

        REQUIRE(!sink.rec.empty());
        for (const auto& r : sink.rec) {
            REQUIRE(toInternal(r.dest) == c.internal);
            REQUIRE(toMidi(r.dest) == c.midi);
        }
    }

    // And the index mapping the UI uses lines up with the frozen kArpRoutes order.
    REQUIRE(arpRouteFromIndex(0) == ArpDest::Internal);
    REQUIRE(arpRouteFromIndex(1) == ArpDest::Midi);
    REQUIRE(arpRouteFromIndex(2) == ArpDest::Both);
}

TEST_CASE("The generated modes walk the held notes in the documented order", "[arp][modes]")
{
    auto notesFor = [](ArpMode mode) {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        ArpSettings s = baseSettings();
        s.mode       = mode;
        s.resolution = 6;  // 1/8 steps
        player.setSettings(s);

        Host host{player, sink};
        // All three down before the downbeat, in this order: 64 pressed first, though it is not
        // the lowest. Up and Down must ignore that order, the Assign modes must honour it.
        player.noteOn(64, 100, 0);
        player.noteOn(60, 100, 0);
        player.noteOn(67, 100, 0);
        while (host.sample < 96000)
            host.runOne(64);

        std::vector<int> v;
        for (const auto& r : sink.ons())
            v.push_back(r.note);
        return v;
    };

    SECTION("Up is lowest to highest")
    {
        const auto v = notesFor(ArpMode::Up);
        REQUIRE(v.size() >= 6);
        REQUIRE(std::vector<int>(v.begin(), v.begin() + 6) ==
                std::vector<int>{60, 64, 67, 60, 64, 67});
    }

    SECTION("Down is highest to lowest")
    {
        const auto v = notesFor(ArpMode::Down);
        REQUIRE(v.size() >= 6);
        REQUIRE(std::vector<int>(v.begin(), v.begin() + 6) ==
                std::vector<int>{67, 64, 60, 67, 64, 60});
    }

    SECTION("Forward Assign is the order the keys were pressed")
    {
        const auto v = notesFor(ArpMode::FwdAssign);
        REQUIRE(v.size() >= 6);
        REQUIRE(std::vector<int>(v.begin(), v.begin() + 6) ==
                std::vector<int>{64, 60, 67, 64, 60, 67});
    }

    SECTION("Up/Down turns around at both ends")
    {
        const auto v = notesFor(ArpMode::UpDown);
        REQUIRE(v.size() >= 6);
        REQUIRE(std::vector<int>(v.begin(), v.begin() + 6) ==
                std::vector<int>{60, 64, 67, 67, 64, 60});
    }
}

TEST_CASE("Random mode repeats exactly when the host loops over the same bar", "[arp][modes]")
{
    auto pass = [] {
        ArpPlayer player;
        TestSink  sink;
        player.prepare(48000.0);
        ArpSettings s = baseSettings();
        s.mode = ArpMode::Random;
        player.setSettings(s);

        Host host{player, sink};
        player.noteOn(60, 100, 0);
        player.noteOn(64, 100, 0);
        player.noteOn(67, 100, 0);
        while (host.sample < 96000)
            host.runOne(64);

        std::vector<int> v;
        for (const auto& r : sink.ons())
            v.push_back(r.note);
        return v;
    };

    const auto a = pass();
    const auto b = pass();
    REQUIRE(!a.empty());
    REQUIRE(a == b);  // same position on the timeline, same notes. No drift between takes.
}

TEST_CASE("Mode Off and Status off sound nothing and release what was sounding", "[arp][modes]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 100.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    player.noteOn(60, 100, 0);
    while (host.sample < 6000)
        host.runOne(64);
    REQUIRE(sink.stillSounding() == 1);

    s.enabled = false;
    player.setSettings(s);
    host.runOne(64);
    REQUIRE(sink.stillSounding() == 0);

    sink.clear();
    host.run(200, 64);
    REQUIRE(sink.rec.empty());
}

// =============================================================================================
// Sync: Key Sync and Quantize
// =============================================================================================
TEST_CASE("Key Sync starts the pattern on the sample the key arrived", "[arp][sync]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.keyStart = ArpKeyStart::KeySync;
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    host.run(3, 64);           // 192 samples of nothing
    player.noteOn(60, 100, 29);  // key arrives 29 samples into block 4
    host.runOne(64);

    const auto ons = sink.ons();
    REQUIRE(ons.size() == 1);
    REQUIRE(ons[0].sample == 192 + 29);
}

TEST_CASE("Quantize defers the start to the next resolution boundary", "[arp][sync]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.keyStart   = ArpKeyStart::Quantize;
    s.resolution = 6;  // 1/8 = 12000 samples at 120/48k
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};
    // Press a third of the way through the first eighth.
    while (host.sample < 4000)
        host.runOne(64);
    player.noteOn(60, 100, 0);
    while (host.sample < 30000)
        host.runOne(64);

    const auto ons = sink.ons();
    REQUIRE(!ons.empty());
    // Nothing before the boundary, and the first note on it.
    REQUIRE(ons[0].sample == 12000);
}

// =============================================================================================
// Real-time safety
// =============================================================================================
TEST_CASE("The audio path does not allocate", "[arp][rt]")
{
    if (!kHaveAllocProbe) {
        WARN("no allocation probe on this platform: the real-time allocation check is skipped. "
             "The structural static_asserts in this file still hold.");
        SUCCEED("skipped, no probe");
        return;
    }

    // SELF-VALIDATION FIRST. A probe that cannot see an allocation reports zero for a clean path
    // and a broken one alike, so prove it sees a real one before believing any zero from it.
    {
        const long long before = liveAllocations();
        auto* held = new std::vector<double>(4096, 1.0);
        const long long seen = liveAllocations() - before;
        delete held;
        std::printf("\n[arp rt] probe self-check: a live 32 KiB allocation moved the counter "
                    "by %lld\n", seen);
        REQUIRE(seen > 0);  // if this fails the probe is useless, not the player
    }

    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);

    // Every expensive feature at once: 24 held keys, 4 octaves, a gate over 100%, swing, ties,
    // rests, skips and repeats.
    ArpSettings s = baseSettings();
    s.octaveRange  = 3;
    s.gatePercent  = 175.0f;
    s.swingPercent = 61.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(makePattern({
        {0, 0, kDur16th, 2},
        {kArpKeyTie, 0, kDur16th, 1},
        {7, 100, kDur16th, 3},
        {kArpKeyRest, 0, kDur16th, 1},
        {kArpKeySkip, 0, kDur16th, 1},
        {12, 0, kDur8th, 1},
    })));

    Host host{player, sink};

    // Everything the TEST allocates happens before the window: the recording vector must not be
    // what trips the probe.
    sink.rec.reserve(1u << 18);
    for (int n = 48; n < 72; ++n)
        player.noteOn(n, 100, 0);
    host.runOne(64);

    const long long before = liveAllocations();

    for (int b = 0; b < 500; ++b) {
        if (b % 5 == 0)
            player.noteOn(48 + b % 24, 90, b % 64);
        if (b % 7 == 0)
            player.noteOff(48 + b % 24, b % 64);
        if (b % 23 == 0)
            player.allNotesOff(0, sink);
        host.runOne(64);
    }

    const long long leaked = liveAllocations() - before;
    std::printf("[arp rt] live allocations across 500 blocks of note-on, note-off, panic and "
                "scheduling: %lld\n", leaked);
    REQUIRE(leaked == 0);
    REQUIRE(sink.rec.capacity() == (1u << 18));  // the sink never grew, so the zero is the player's

    sink.blockStart = host.sample;
    sink.blockSize  = 64;
    player.allNotesOff(0, sink);
    REQUIRE(sink.balanceFailures() == 0);
}

TEST_CASE("The render split does not allocate either", "[arp][rt][voice]")
{
    if (!kHaveAllocProbe) {
        SUCCEED("skipped, no probe");
        return;
    }

    VoiceEngine  engine;
    ArpPlayer    player;
    ArpVoiceSink sink(engine);
    engine.prepare(48000.0);
    player.prepare(48000.0);

    ArpSettings s = baseSettings();
    s.octaveRange = 3;
    s.gatePercent = 175.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(makePattern({
        {0, 0, kDur16th, 2},
        {7, 0, kDur16th, 1},
        {12, 0, kDur16th, 1},
    })));

    std::vector<float> l(512, 0.0f), r(512, 0.0f);
    double ppq = 0.0;

    const auto runBlock = [&] {
        ArpTransport t;
        t.valid       = true;
        t.playing     = true;
        t.bpm         = 120.0;
        t.ppqPosition = ppq;
        player.processBlock(t, 512, sink);
        sink.render(l.data(), r.data(), 512);
        ppq += 512.0 * 120.0 / 60.0 / 48000.0;
    };

    for (int n = 48; n < 72; ++n)
        player.noteOn(n, 100, 0);
    runBlock();

    const long long before = liveAllocations();
    for (int b = 0; b < 500; ++b) {
        if (b % 5 == 0)
            player.noteOn(48 + b % 24, 90, b % 512);
        if (b % 7 == 0)
            player.noteOff(48 + b % 24, b % 512);
        runBlock();
    }
    const long long leaked = liveAllocations() - before;
    std::printf("[arp rt] live allocations across 500 blocks of player + split render: %lld\n",
                leaked);
    REQUIRE(leaked == 0);
}

TEST_CASE("Publishing a pattern never blocks and never leaks a buffer", "[arp][rt]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    player.setSettings(baseSettings());

    Host host{player, sink};
    player.noteOn(60, 100, 0);

    // Hammer the publish path the way a user dragging the pattern list would, with the audio
    // thread running between publishes.
    for (int i = 0; i < 400; ++i) {
        player.collectRetired();
        const bool ok = player.setPattern(makePattern({{static_cast<std::int8_t>(i % 12), 0,
                                                        kDur16th, 1}}));
        REQUIRE(ok);  // three buffers are enough when the audio thread is being serviced
        host.runOne(64);
    }

    sink.blockStart = host.sample;
    sink.blockSize  = 64;
    player.allNotesOff(0, sink);
    REQUIRE(sink.balanceFailures() == 0);
}

// =============================================================================================
// Soak
// =============================================================================================
TEST_CASE("A long randomised session leaves nothing sounding", "[arp][soak]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    sink.rec.reserve(1u << 20);

    ArpSettings s = baseSettings();
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    Host host{player, sink};

    std::uint32_t rng = 12345;
    auto next = [&rng](std::uint32_t n) {
        rng = rng * 1664525u + 1013904223u;
        return (rng >> 16) % n;
    };

    for (int b = 0; b < 20000; ++b) {
        const int bs = static_cast<int>(16 + next(500));

        switch (next(12)) {
            case 0: player.noteOn(static_cast<int>(36 + next(60)), 1 + static_cast<int>(next(127)),
                                  static_cast<int>(next(static_cast<std::uint32_t>(bs)))); break;
            case 1: player.noteOff(static_cast<int>(36 + next(60)),
                                   static_cast<int>(next(static_cast<std::uint32_t>(bs)))); break;
            case 2: player.allNotesOff(0, sink); break;
            case 3: host.playing = !host.playing; break;
            case 4: host.ppq = static_cast<double>(next(64)); break;  // a seek
            case 5: {
                s.gatePercent  = 1.0f + static_cast<float>(next(200));
                s.swingPercent = 50.0f + static_cast<float>(next(26));
                s.octaveRange  = static_cast<int>(next(4));
                s.mode         = static_cast<ArpMode>(next(8));
                s.resolution   = static_cast<int>(next(19));
                s.hold         = next(2) != 0;
                s.route        = arpRouteFromIndex(static_cast<int>(next(3)));
                player.setSettings(s);
                break;
            }
            case 6: {
                player.collectRetired();
                (void) player.setPattern(makePattern({
                    {static_cast<std::int8_t>(static_cast<int>(next(97)) - 48), 0,
                     static_cast<std::uint8_t>(1 + next(19)),
                     static_cast<std::uint8_t>(1 + next(32))},
                    {static_cast<std::int8_t>(kArpKeyRest), 0, kDur16th, 1},
                }));
                break;
            }
            default: break;
        }

        sink.blockStart = host.sample;
        sink.blockSize  = bs;
        host.runOne(bs);

        // Keep the log bounded without losing the balance state.
        if (sink.rec.size() > (1u << 19)) {
            REQUIRE(sink.balanceFailures() == sink.stillSounding());
            const int sounding = sink.stillSounding();
            bool on[128] = {};
            for (const auto& r : sink.rec)
                on[r.note] = r.on;
            sink.rec.clear();
            for (int n = 0; n < 128; ++n)
                if (on[n])
                    sink.rec.push_back({host.sample, n, 100, true, ArpDest::Both});
            REQUIRE(sink.stillSounding() == sounding);
        }
    }

    sink.blockStart = host.sample;
    sink.blockSize  = 64;
    player.allNotesOff(0, sink);

    REQUIRE(sink.balanceFailures() == 0);
    REQUIRE(sink.stillSounding() == 0);
    REQUIRE(player.soundingNotes() == 0);
}

// =============================================================================================
// Corpus — every real factory pattern, played.
//
// Skipped when PROTEUS_TEST_BANKS is not configured, exactly as the parser's corpus tests are.
// Nothing from `banks/` is ever committed: this reads the user's own data at run time and asserts
// only counts and invariants, never a name or a step.
// =============================================================================================
namespace {

namespace fs = std::filesystem;

bool readFile(const fs::path& p, std::vector<std::uint8_t>& out)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        return false;
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    if (size < 0)
        return false;
    in.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(size));
    if (!out.empty())
        in.read(reinterpret_cast<char*>(out.data()), size);
    return in.good() || in.eof();
}

fs::path banksRoot()
{
#ifdef PROTEUS_TEST_BANKS
    std::error_code ec;
    const fs::path given{PROTEUS_TEST_BANKS};
    for (const fs::path& candidate : {given, given.parent_path()}) {
        if (!candidate.empty() && fs::is_directory(candidate / "syx", ec))
            return candidate;
    }
#endif
    return {};
}

std::vector<fs::path> collectArps(const fs::path& root)
{
    std::vector<fs::path> out;
    if (root.empty())
        return out;
    std::error_code ec;
    for (const auto& bank : fs::directory_iterator(root / "syx", ec)) {
        if (!bank.is_directory())
            continue;
        const fs::path dir = bank.path() / "arps";
        if (!fs::is_directory(dir, ec))
            continue;
        for (const auto& f : fs::directory_iterator(dir, ec))
            if (f.is_regular_file() && f.path().extension() == ".syx")
                out.push_back(f.path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace

TEST_CASE("every factory pattern plays without stranding a note", "[arp][corpus]")
{
    const fs::path root = banksRoot();
    if (root.empty()) {
        WARN("PROTEUS_TEST_BANKS not set or banks/syx missing - corpus test skipped");
        return;
    }

    const auto files = collectArps(root);
    if (files.empty()) {
        WARN("no arp files found under banks/syx/*/arps - corpus test skipped");
        return;
    }

    std::size_t played = 0, silent = 0, empty = 0, truncated = 0;
    std::size_t orderingFailures = 0, strandedAfterPanic = 0, timingMismatches = 0;

    std::vector<std::uint8_t> bytes;
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    sink.rec.reserve(1u << 16);

    ArpSettings s = baseSettings();
    s.gatePercent = 100.0f;  // the worst case for overlap: every note ends where the next begins
    player.setSettings(s);

    for (const auto& f : files) {
        if (!readFile(f, bytes))
            continue;

        ArpPattern p{};
        if (parseArp(bytes, p) != sysex::Status::Ok)
            continue;

        FlatArp flat{};
        flatten(p, flat);
        if (flat.truncated)
            ++truncated;
        if (arpIsEmpty(p))
            ++empty;

        player.reset();
        player.collectRetired();
        REQUIRE(player.setPattern(p));

        sink.clear();
        Host host{player, sink};
        player.noteOn(60, 100, 0);
        player.noteOn(64, 100, 0);
        player.noteOn(67, 100, 0);

        // One bar at 120 BPM, plus a little, in 512-sample blocks.
        while (host.sample < 100000)
            host.runOne(512);

        if (sink.balanceFailures() != 0)
            ++orderingFailures;

        // Every note-on must sit on one of the flattened pattern's event ticks. This is the
        // timing check against real data rather than a hand-written fixture.
        if (flat.count > 0 && flat.totalTicks > 0) {
            for (const auto& r : sink.ons()) {
                const long long tick =
                    static_cast<long long>(static_cast<double>(r.sample) / host.samplesPerTick()
                                           + 0.5);
                const long long within = tick % flat.totalTicks;
                bool matched = false;
                for (std::uint16_t i = 0; i < flat.count; ++i)
                    if (std::llabs(static_cast<long long>(flat.events[i].tick) - within) <= 1)
                        matched = true;
                if (!matched) {
                    ++timingMismatches;
                    break;
                }
            }
        }

        if (sink.ons().empty())
            ++silent;

        sink.blockStart = host.sample;
        sink.blockSize  = 512;
        player.allNotesOff(0, sink);
        if (sink.stillSounding() != 0 || player.soundingNotes() != 0)
            ++strandedAfterPanic;

        ++played;
    }

    INFO("played " << played << ", silent " << silent << ", empty " << empty
                   << ", truncated " << truncated);
    REQUIRE(played == 4200);
    REQUIRE(orderingFailures == 0);
    REQUIRE(strandedAfterPanic == 0);
    REQUIRE(timingMismatches == 0);

    // The 43 "--empty--" patterns are the only silent ones: a pattern whose steps are all rests
    // would also be silent, and the corpus is asserted to contain none.
    REQUIRE(empty == 43);
    REQUIRE(silent == 43);
    REQUIRE(truncated == 0);
}

// =============================================================================================
// ArpVoiceSink — the real integration path.
//
// `VoiceEngine::noteOn` carries no sample offset, so `ArpVoiceSink` splits the render at each
// event. These tests prove the split is exact, and the corpus test at the end proves it through
// the real engine with a real bank: the same note rendered at offset 0 and at offset K produces
// byte-identical audio, shifted by exactly K samples.
// =============================================================================================
namespace {

// A stand-in with VoiceEngine's shape, which records what it was asked to do and when. The real
// engine starts no voices without a preset, so segmentation is not observable through it; this is
// how the splitting itself is checked.
class FakeEngine {
public:
    struct Call {
        enum class Kind { Render, On, Off } kind;
        int length = 0;  // Render
        int note   = 0;
        int vel    = 0;
    };

    std::vector<Call> calls;
    int               rendered = 0;

    void noteOn(std::uint8_t note, std::uint8_t vel) noexcept
    {
        calls.push_back({Call::Kind::On, 0, note, vel});
    }

    void noteOff(std::uint8_t note) noexcept
    {
        calls.push_back({Call::Kind::Off, 0, note, 0});
    }

    void render(float* left, float* right, int numSamples) noexcept
    {
        for (int i = 0; i < numSamples; ++i) {
            left[i]  = 0.0f;
            right[i] = 0.0f;
        }
        calls.push_back({Call::Kind::Render, numSamples, 0, 0});
        rendered += numSamples;
    }

    // The sample offset at which the engine was told about the i'th note event, derived from how
    // much had been rendered before it.
    [[nodiscard]] std::vector<std::pair<int, int>> noteOffsets() const
    {
        std::vector<std::pair<int, int>> out;  // (offset, note)
        int at = 0;
        for (const auto& c : calls) {
            if (c.kind == Call::Kind::Render)
                at += c.length;
            else
                out.emplace_back(at, c.note);
        }
        return out;
    }
};

class RecordingMidiOut final : public ArpMidiOut {
public:
    std::vector<Rec> rec;

    void arpMidiNoteOn(int sampleOffset, int note, int velocity) noexcept override
    {
        rec.push_back({sampleOffset, note, velocity, true, ArpDest::Midi});
    }

    void arpMidiNoteOff(int sampleOffset, int note) noexcept override
    {
        rec.push_back({sampleOffset, note, 0, false, ArpDest::Midi});
    }
};

}  // namespace

TEST_CASE("ArpVoiceSink splits the render at every event offset", "[arp][voice]")
{
    FakeEngine                 engine;
    ArpVoiceSinkT<FakeEngine>  sink(engine);

    sink.arpNoteOn(0, 60, 100, ArpDest::Internal);
    sink.arpNoteOn(37, 64, 100, ArpDest::Internal);
    sink.arpNoteOff(37, 60, ArpDest::Internal);
    sink.arpNoteOn(200, 67, 90, ArpDest::Internal);

    std::vector<float> l(256), r(256);
    sink.render(l.data(), r.data(), 256);

    // The whole block is rendered exactly once over, in segments.
    REQUIRE(engine.rendered == 256);

    // And each note reached the engine at its own sample, not at the top of the block.
    const auto at = engine.noteOffsets();
    REQUIRE(at.size() == 4);
    REQUIRE(at[0] == std::pair<int, int>{0, 60});
    REQUIRE(at[1] == std::pair<int, int>{37, 64});
    REQUIRE(at[2] == std::pair<int, int>{37, 60});   // two events on one sample: one split
    REQUIRE(at[3] == std::pair<int, int>{200, 67});

    // Three segments — [0,37), [37,200), [200,256) — and no zero-length render before sample 0,
    // nor a second one for the second event that shares sample 37.
    int renders = 0;
    for (const auto& c : engine.calls)
        if (c.kind == FakeEngine::Call::Kind::Render)
            ++renders;
    REQUIRE(renders == 3);
}

TEST_CASE("With no events the sink renders the block in one call", "[arp][voice]")
{
    FakeEngine                engine;
    ArpVoiceSinkT<FakeEngine> sink(engine);

    std::vector<float> l(512), r(512);
    sink.render(l.data(), r.data(), 512);

    REQUIRE(engine.calls.size() == 1);
    REQUIRE(engine.calls[0].kind == FakeEngine::Call::Kind::Render);
    REQUIRE(engine.calls[0].length == 512);
}

TEST_CASE("The sink routes each destination and only that destination", "[arp][voice]")
{
    FakeEngine                engine;
    RecordingMidiOut          midi;
    ArpVoiceSinkT<FakeEngine> sink(engine);
    sink.setMidiOut(&midi);

    sink.arpNoteOn(10, 60, 100, ArpDest::Internal);
    sink.arpNoteOn(20, 62, 100, ArpDest::Midi);
    sink.arpNoteOn(30, 64, 100, ArpDest::Both);

    REQUIRE(sink.queued() == 2);  // the internal one and the both one
    REQUIRE(midi.rec.size() == 2);
    REQUIRE(midi.rec[0].note == 62);
    REQUIRE(midi.rec[1].note == 64);

    std::vector<float> l(64), r(64);
    sink.render(l.data(), r.data(), 64);

    const auto at = engine.noteOffsets();
    REQUIRE(at.size() == 2);
    REQUIRE(at[0] == std::pair<int, int>{10, 60});
    REQUIRE(at[1] == std::pair<int, int>{30, 64});
}

TEST_CASE("Overflowing the sink costs timing, never a note", "[arp][voice][stuck]")
{
    FakeEngine                engine;
    ArpVoiceSinkT<FakeEngine> sink(engine);

    constexpr int n = ArpVoiceSinkT<FakeEngine>::kMaxEvents;
    for (int i = 0; i < n; ++i)
        sink.arpNoteOn(i % 64, 40 + i % 60, 100, ArpDest::Internal);

    REQUIRE(!sink.overflowed());

    // One more than the queue holds. It must still reach the engine.
    sink.arpNoteOff(63, 99, ArpDest::Internal);
    REQUIRE(sink.overflowed());

    bool sawIt = false;
    for (const auto& c : engine.calls)
        if (c.kind == FakeEngine::Call::Kind::Off && c.note == 99)
            sawIt = true;
    REQUIRE(sawIt);
}

TEST_CASE("The player drives a real VoiceEngine through the real sink", "[arp][voice]")
{
    // No preset: the engine starts no voices, so this proves the wiring compiles against the real
    // interface and runs clean, not that it sounds. The corpus test below proves the sound.
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);

    ArpPlayer    player;
    ArpVoiceSink sink(engine);
    RecordingMidiOut midi;
    sink.setMidiOut(&midi);

    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.gatePercent = 100.0f;
    player.setSettings(s);
    REQUIRE(player.setPattern(fourEighths()));

    std::vector<float> l(512), r(512);
    double ppq = 0.0;

    player.noteOn(60, 100, 0);
    for (int b = 0; b < 400; ++b) {
        ArpTransport t;
        t.valid       = true;
        t.playing     = true;
        t.bpm         = 120.0;
        t.ppqPosition = ppq;

        player.processBlock(t, 512, sink);
        sink.render(l.data(), r.data(), 512);

        for (int i = 0; i < 512; ++i) {
            REQUIRE(l[i] == 0.0f);  // no preset, so silence — but rendered, not skipped
            REQUIRE(r[i] == 0.0f);
        }
        ppq += 512.0 * 120.0 / 60.0 / 48000.0;
    }

    REQUIRE(!sink.overflowed());
    REQUIRE(engine.activeVoiceCount() == 0);
    REQUIRE(!midi.rec.empty());  // the MIDI half ran the whole time

    player.allNotesOff(0, sink);
    sink.render(l.data(), r.data(), 512);
    REQUIRE(player.soundingNotes() == 0);
}

TEST_CASE("Arp notes reach the real engine on the exact sample", "[arp][voice][corpus]")
{
    const fs::path root = banksRoot();
    if (root.empty()) {
        WARN("PROTEUS_TEST_BANKS not set - end-to-end audio test skipped");
        return;
    }

    // Xtreme Lead-1, the same bank test_voice.cpp uses.
    std::error_code ec;
    fs::path dir;
    for (const fs::path& c : {root, root / "exb", root.parent_path() / "exb"})
        if (!c.empty() && fs::is_directory(c / "Xtreme Lead-1", ec))
            dir = c / "Xtreme Lead-1";
    if (dir.empty()) {
        WARN("Xtreme Lead-1 not found - end-to-end audio test skipped");
        return;
    }

    std::string exb;
    for (const auto& item : fs::directory_iterator(dir, ec))
        if (!ec && item.path().extension() == ".exb")
            exb = item.path().string();
    if (exb.empty()) {
        WARN("no .exb in Xtreme Lead-1 - end-to-end audio test skipped");
        return;
    }

    Bank bank;
    std::string error;
    REQUIRE(bank.load(exb, error));

    // Find a preset that actually sounds for middle C. Most do; which one is not the point.
    std::uint16_t preset = 0;
    bool found = false;
    for (std::uint16_t i = 0; i < 512 && !found; ++i) {
        auto probeOwned = std::make_unique<VoiceEngine>();
        VoiceEngine& probe = *probeOwned;
        probe.prepare(48000.0);
        if (!probe.publishPreset(&bank, i))
            continue;
        probe.noteOn(60, 100);
        if (probe.activeVoiceCount() > 0) {
            preset = i;
            found  = true;
        }
    }
    REQUIRE(found);

    constexpr int kBlock  = 2048;
    constexpr int kOffset = 777;  // an arbitrary, awkward sample inside the block

    // Renders one block in which the arp's first note starts at `keyOffset`, with Key Sync so the
    // pattern anchors to the key rather than to the transport.
    const auto renderWithKeyAt = [&](int keyOffset, std::vector<float>& outL) {
        VoiceEngine  engine;
        ArpPlayer    player;
        ArpVoiceSink sink(engine);

        engine.prepare(48000.0);
        REQUIRE(engine.publishPreset(&bank, preset));
        player.prepare(48000.0);

        ArpSettings s = baseSettings();
        s.keyStart    = ArpKeyStart::KeySync;
        s.route       = ArpDest::Internal;
        s.gatePercent = 100.0f;
        player.setSettings(s);
        REQUIRE(player.setPattern(fourEighths()));

        outL.assign(kBlock, 0.0f);
        std::vector<float> outR(kBlock, 0.0f);

        ArpTransport t;
        t.valid       = true;
        t.playing     = true;
        t.bpm         = 120.0;
        t.ppqPosition = 0.0;

        player.noteOn(60, 100, keyOffset);
        player.processBlock(t, kBlock, sink);
        sink.render(outL.data(), outR.data(), kBlock);
        REQUIRE(engine.activeVoiceCount() > 0);
    };

    std::vector<float> atZero, atOffset;
    renderWithKeyAt(0, atZero);
    renderWithKeyAt(kOffset, atOffset);

    // The note must sound: a test that compares two silent buffers proves nothing.
    bool sounded = false;
    for (float v : atZero)
        if (v != 0.0f)
            sounded = true;
    REQUIRE(sounded);

    // Absolute silence before the key's sample. Not "quiet" — zero. Anything earlier means the
    // note leaked into a render segment it does not belong to.
    for (int i = 0; i < kOffset; ++i) {
        INFO("sample " << i);
        REQUIRE(atOffset[i] == 0.0f);
    }

    // And from that sample on, bit-identical to the same note started at zero. This is what
    // sample-accurate means through the real engine: the audio is the same audio, moved by
    // exactly 777 samples, with no resampling, no rounding and no quantisation to the buffer.
    for (int i = 0; i < kBlock - kOffset; ++i) {
        INFO("sample " << i << " of the shifted comparison");
        REQUIRE(atOffset[kOffset + i] == atZero[i]);
    }
}
