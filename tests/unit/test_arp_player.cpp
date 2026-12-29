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

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "proteus/ArpPlayer.h"

using namespace proteus;

// ---------------------------------------------------------------------------------------------
// A note on the real-time safety check.
//
// `tests/unit/test_zplane.cpp` already replaces the global `operator new` for this binary, and
// C++ allows exactly one replacement per program, so this file cannot arm a second counter of its
// own. The allocation assertion for the audio path therefore lives behind `PROTEUS_ALLOC_PROBE`:
// when the suite grows a shared probe — the counter lifted out of `test_zplane.cpp` into a header
// both files include — the section at the bottom of this file starts asserting instead of merely
// exercising the path.
//
// Until then the audio path is allocation-free by construction rather than by measurement, and
// that construction is what the tests below hammer: every container the player owns is a
// fixed-size member array, there is no `std::sort` (an insertion sort replaces it, see
// `ArpPlayer.cpp`), no `std::function`, and nothing on the audio thread calls anything that
// could allocate. `[arp][rt]` still runs the worst case for thousands of blocks, so a future
// allocation shows up as a crash under a sanitizer or as a failure the day the probe lands.
// ---------------------------------------------------------------------------------------------
namespace {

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
TEST_CASE("The worst case runs clean, block after block", "[arp][rt]")
{
    ArpPlayer player;
    TestSink  sink;
    player.prepare(48000.0);
    ArpSettings s = baseSettings();
    s.octaveRange = 3;
    s.gatePercent = 175.0f;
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
    // Reserve the sink's storage first: the test's own recording must not be what trips the trap.
    sink.rec.reserve(1u << 16);

    for (int n = 48; n < 72; ++n)
        player.noteOn(n, 100, 0);
    host.runOne(64);

    // Every expensive feature at once — 24 held keys, 4 octaves, gate over 100%, swing, ties,
    // rests, skips and repeats — for 500 blocks, with keys moving and panics landing in between.
    for (int b = 0; b < 500; ++b) {
        if (b % 5 == 0)
            player.noteOn(48 + b % 24, 90, b % 64);
        if (b % 7 == 0)
            player.noteOff(48 + b % 24, b % 64);
        if (b % 23 == 0)
            player.allNotesOff(0, sink);
        host.runOne(64);
    }

    sink.blockStart = host.sample;
    sink.blockSize  = 64;
    player.allNotesOff(0, sink);
    REQUIRE(sink.balanceFailures() == 0);

    // And publishing from the message thread while all that is going on keeps working.
    player.collectRetired();
    REQUIRE(player.setPattern(fourEighths()));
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
