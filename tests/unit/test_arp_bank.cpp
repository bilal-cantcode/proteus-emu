// Sixteen independent arpeggiators against one host clock. ADR 0004 decision 3.
//
// What these cases are about is the BANK: that each part's arp is genuinely its own, that the
// combined event list is time-ordered and deterministic, and that a panic on one part leaves the
// others playing. The arpeggiator's own behaviour -- modes, gate, swing, key sync -- belongs to
// test_arp_player.cpp and is not repeated here.
#include "proteus/ArpBank.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <set>
#include <vector>

using namespace proteus;

namespace {

constexpr std::uint8_t kDur8th = 7;   // kArpDurationTicks[7] = 480 = 1/8

ArpPattern makePattern(int steps, std::uint8_t dur)
{
    ArpPattern p{};
    p.name[0] = 'T';
    p.name[1] = '\0';
    int i = 0;
    for (; i < steps && i < static_cast<int>(kArpMaxSteps); ++i)
        p.steps[i] = ArpStep{0, 0, dur, 1};
    for (; i < static_cast<int>(kArpMaxSteps); ++i)
        p.steps[i] = ArpStep{kArpKeyEnd, 0, 1, 1};
    p.length = 0;
    for (std::size_t s = 0; s < kArpMaxSteps; ++s) {
        if (p.steps[s].key == kArpKeyEnd) break;
        ++p.length;
    }
    return p;
}

ArpSettings baseSettings()
{
    ArpSettings s;
    s.mode         = ArpMode::Pattern;
    s.clock        = ArpClock::Host;
    s.keyStart     = ArpKeyStart::Transport;
    s.route        = ArpDest::Both;
    s.gatePercent  = 50.0f;
    s.swingPercent = 50.0f;
    return s;
}

/// Runs the whole bank the way a DAW would, advancing ppq by exactly one block each time.
struct Host {
    ArpBank& bank;
    double   sampleRate = 48000.0;
    double   bpm        = 120.0;
    double   ppq        = 0.0;

    void block(int numSamples)
    {
        ArpTransport t;
        t.valid       = true;
        t.playing     = true;
        t.bpm         = bpm;
        t.ppqPosition = ppq;
        bank.processBlock(t, numSamples);
        ppq += (static_cast<double>(numSamples) / sampleRate) * (bpm / 60.0);
    }
};

}  // namespace

TEST_CASE("the bank is sixteen arpeggiators", "[arpbank]") {
    STATIC_REQUIRE(ArpBank::kNumParts == 16);
}

TEST_CASE("each part's arpeggiator is its own", "[arpbank]") {
    ArpBank bank;
    bank.prepare(48000.0);

    // Different patterns on two parts, and the settings do not leak between them.
    ArpSettings a = baseSettings();
    a.octaveRange = 2;
    bank.player(0).setSettings(a);
    ArpSettings b = baseSettings();
    b.octaveRange = 0;
    b.midiChannel = 7;
    bank.player(5).setSettings(b);

    REQUIRE(bank.player(0).settings().octaveRange == 2);
    REQUIRE(bank.player(5).settings().octaveRange == 0);
    REQUIRE(bank.player(5).settings().midiChannel == 7);
    REQUIRE(bank.player(1).settings().midiChannel == 1);   // untouched default
}

TEST_CASE("only the part that was played emits", "[arpbank]") {
    ArpBank bank;
    bank.prepare(48000.0);
    for (int p = 0; p < ArpBank::kNumParts; ++p) {
        bank.player(p).setSettings(baseSettings());
        REQUIRE(bank.player(p).setPattern(makePattern(4, kDur8th)));
    }

    Host host{bank};
    bank.noteOn(3, 60, 100, 0);

    std::set<int> partsSeen;
    for (int i = 0; i < 40; ++i) {
        host.block(256);
        for (std::size_t e = 0; e < bank.eventCount(); ++e)
            partsSeen.insert(bank.event(e).part);
    }

    INFO("parts that emitted: " << partsSeen.size());
    REQUIRE(partsSeen.size() == 1);
    REQUIRE(*partsSeen.begin() == 3);
}

TEST_CASE("sixteen parts can arpeggiate at once", "[arpbank]") {
    ArpBank bank;
    bank.prepare(48000.0);
    for (int p = 0; p < ArpBank::kNumParts; ++p) {
        bank.player(p).setSettings(baseSettings());
        REQUIRE(bank.player(p).setPattern(makePattern(4, kDur8th)));
        bank.noteOn(p, static_cast<int>(48 + p), 100, 0);
    }

    Host host{bank};
    std::set<int> partsSeen;
    long long events = 0;
    for (int i = 0; i < 40; ++i) {
        host.block(256);
        events += static_cast<long long>(bank.eventCount());
        for (std::size_t e = 0; e < bank.eventCount(); ++e)
            partsSeen.insert(bank.event(e).part);
    }

    INFO(events << " events across " << partsSeen.size() << " parts");
    REQUIRE(partsSeen.size() == static_cast<std::size_t>(ArpBank::kNumParts));
    REQUIRE(events > 0);
    REQUIRE(bank.droppedEventCount() == 0);   // nothing lost, which a stuck note would mean
}

TEST_CASE("the combined event list is in sample order, and deterministically so",
          "[arpbank]") {
    ArpBank bank;
    bank.prepare(48000.0);
    for (int p = 0; p < ArpBank::kNumParts; ++p) {
        bank.player(p).setSettings(baseSettings());
        REQUIRE(bank.player(p).setPattern(makePattern(4, kDur8th)));
        bank.noteOn(p, static_cast<int>(48 + p), 100, 0);
    }

    Host host{bank};
    bool sawATie = false;
    for (int i = 0; i < 40; ++i) {
        host.block(512);
        int lastOffset = -1;
        int lastPart = -1;
        for (std::size_t e = 0; e < bank.eventCount(); ++e) {
            const ArpPartEvent& ev = bank.event(e);
            REQUIRE(ev.sampleOffset >= 0);
            REQUIRE(ev.sampleOffset < 512);
            REQUIRE(ev.sampleOffset >= lastOffset);           // sample order
            if (ev.sampleOffset == lastOffset) {
                sawATie = true;
                REQUIRE(ev.part >= lastPart);                 // ties resolve by part, always
            }
            lastOffset = ev.sampleOffset;
            lastPart   = ev.part;
        }
    }
    // Sixteen parts started on the same sample, so the tie-break has to have been exercised --
    // otherwise this case proves nothing about determinism.
    INFO("a same-sample tie was observed: " << sawATie);
    REQUIRE(sawATie);
}

TEST_CASE("a panic on one part leaves the others playing", "[arpbank]") {
    ArpBank bank;
    bank.prepare(48000.0);
    for (int p = 0; p < 4; ++p) {
        bank.player(p).setSettings(baseSettings());
        REQUIRE(bank.player(p).setPattern(makePattern(4, kDur8th)));
        bank.noteOn(p, static_cast<int>(48 + p), 100, 0);
    }

    Host host{bank};
    host.block(512);

    bank.allNotesOff(2, 0);

    std::set<int> partsAfter;
    for (int i = 0; i < 30; ++i) {
        host.block(512);
        for (std::size_t e = 0; e < bank.eventCount(); ++e)
            partsAfter.insert(bank.event(e).part);
    }

    INFO("parts still emitting after part 2's panic: " << partsAfter.size());
    REQUIRE(partsAfter.count(2) == 0);     // silenced
    REQUIRE(partsAfter.count(0) == 1);     // and the neighbours carried on
    REQUIRE(partsAfter.count(1) == 1);
    REQUIRE(partsAfter.count(3) == 1);
}

TEST_CASE("an out-of-range part is ignored rather than clamped", "[arpbank]") {
    ArpBank bank;
    bank.prepare(48000.0);
    for (int p = 0; p < ArpBank::kNumParts; ++p) {
        bank.player(p).setSettings(baseSettings());
        REQUIRE(bank.player(p).setPattern(makePattern(4, kDur8th)));
    }

    // A note for a part that does not exist must not land on part 0.
    bank.noteOn(-1, 60, 100, 0);
    bank.noteOn(ArpBank::kNumParts, 60, 100, 0);

    Host host{bank};
    for (int i = 0; i < 20; ++i) {
        host.block(256);
        REQUIRE(bank.eventCount() == 0);
    }
}
