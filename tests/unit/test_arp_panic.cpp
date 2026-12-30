// "MIDI panic: all-notes-off clears every voice AND every sequencer-scheduled note-off,
// immediately." — the sequencer half.
//
// docs/11-live-performance.md §3. "A stuck note is a bug of the same severity as a crash."
//
// WHAT THIS DOES AND DOES NOT PROVE
// ---------------------------------
// `proteus::ArpPlayer` is the thing that schedules note-offs, and this pins its panic path: after
// `allNotesOff`, every note it has sounded has been sent an off, nothing is left sounding, and
// no further event ever comes out — not on the next block, not fifty blocks later when the
// scheduled off would have been due.
//
// It does NOT prove the running plugin is safe, because `src/plugin` does not reference
// `ArpPlayer` anywhere yet: nothing in the wrapper drives the sequencer, so nothing in the
// wrapper schedules a note-off. `scripts/qa/live-bar.sh` therefore still reports that line as
// PENDING with that reason, and this file is what makes it already covered on the day it is
// wired up.
#include <catch2/catch_test_macros.hpp>

#include "proteus/ArpPattern.h"
#include "proteus/ArpPlayer.h"

#include <cstring>
#include <vector>

using namespace proteus;

namespace {

/// Records everything the player emits, so "nothing came out after the panic" is a statement
/// about observed events rather than about internal counters.
struct RecordingSink final : ArpSink {
    struct Event { int offset; int note; int velocity; bool on; ArpDest dest; };
    std::vector<Event> events;

    void arpNoteOn(int offset, int note, int velocity, ArpDest dest) noexcept override
    {
        events.push_back(Event{ offset, note, velocity, true, dest });
    }
    void arpNoteOff(int offset, int note, ArpDest dest) noexcept override
    {
        events.push_back(Event{ offset, note, 0, false, dest });
    }

    [[nodiscard]] int balance() const noexcept
    {
        int n = 0;
        for (const auto& e : events) n += e.on ? 1 : -1;
        return n;
    }
    void clear() noexcept { events.clear(); }
};

/// A pattern that plays a note on every step, so the player always has something sounding and
/// always has an off scheduled for later.
ArpPattern densePattern()
{
    ArpPattern p{};
    std::memset(&p, 0, sizeof(p));
    std::strncpy(p.name, "panic", kArpNameChars);
    for (std::size_t i = 0; i < 16; ++i) p.steps[i] = ArpStep{ 0, 100, 7, 1 };
    for (std::size_t i = 16; i < kArpMaxSteps; ++i)
        p.steps[i] = ArpStep{ kArpKeyEnd, 0, 7, 1 };
    p.length = 16;
    return p;
}

ArpTransport running(double ppq)
{
    ArpTransport t;
    t.valid   = true;
    t.playing = true;
    t.bpm     = 120.0;
    t.ppqPosition = ppq;
    return t;
}

}  // namespace

TEST_CASE("the arpeggiator's panic clears every sounding note and every scheduled note-off",
          "[arp][panic][gate]")
{
    ArpPlayer player;
    player.prepare(48000.0);
    REQUIRE(player.setPattern(densePattern()));

    ArpSettings settings;
    settings.enabled = true;
    settings.hold    = false;
    player.setSettings(settings);

    RecordingSink sink;

    // Hold a chord and run the sequencer until it is definitely sounding something.
    player.noteOn(60, 100, 0);
    player.noteOn(64, 100, 0);
    player.noteOn(67, 100, 0);

    double ppq = 0.0;
    for (int block = 0; block < 32; ++block) {
        player.processBlock(running(ppq), 256, sink);
        ppq += (256.0 / 48000.0) * (120.0 / 60.0);
    }

    // The self-check: a panic that clears nothing would pass vacuously if the player had never
    // started, or if the panic happened in a gap between two steps.
    INFO("events before the panic: " << sink.events.size());
    REQUIRE(sink.events.size() > 0);

    // Step in small blocks until something is actually sounding, so the panic lands mid-note
    // rather than in a rest. 400 blocks of 32 samples is a quarter of a second at 48 kHz, far
    // longer than any step gate.
    int waited = 0;
    while (player.soundingNotes() == 0 && waited < 400) {
        player.processBlock(running(ppq), 32, sink);
        ppq += (32.0 / 48000.0) * (120.0 / 60.0);
        ++waited;
    }
    INFO("blocks waited for a sounding note: " << waited);
    REQUIRE(player.soundingNotes() > 0);

    // ---- the panic ---------------------------------------------------------------------
    sink.clear();
    player.allNotesOff(0, sink);

    // Everything that was sounding was sent an off, at offset 0, in the same call.
    REQUIRE(player.soundingNotes() == 0);
    REQUIRE(player.heldKeyCount() == 0);
    REQUIRE(sink.events.size() > 0);
    for (const auto& e : sink.events) {
        REQUIRE_FALSE(e.on);      // nothing may be STARTED by a panic
        REQUIRE(e.offset == 0);   // "immediately", not at the end of the block
    }

    // ---- and nothing comes out afterwards --------------------------------------------------
    //
    // This is the part that is actually about *scheduled* note-offs: a scheduled off that
    // survived the panic would arrive here, several blocks later, for a note the engine has
    // already forgotten.
    sink.clear();
    for (int block = 0; block < 64; ++block) {
        player.processBlock(running(ppq), 256, sink);
        ppq += (256.0 / 48000.0) * (120.0 / 60.0);
    }
    INFO("events in the 64 blocks after the panic: " << sink.events.size());
    CHECK(sink.events.empty());
    CHECK(player.soundingNotes() == 0);
}

TEST_CASE("the arpeggiator's panic leaves no note on without its note off", "[arp][panic]")
{
    ArpPlayer player;
    player.prepare(48000.0);
    REQUIRE(player.setPattern(densePattern()));

    ArpSettings settings;
    settings.enabled = true;
    player.setSettings(settings);

    RecordingSink sink;
    double ppq = 0.0;

    // Panic repeatedly, at every point in the pattern, with keys going down and up around it.
    for (int round = 0; round < 40; ++round) {
        player.noteOn(48 + (round % 24), 100, 0);
        player.noteOn(60 + (round % 12), 100, 0);

        for (int block = 0; block < (round % 7) + 1; ++block) {
            player.processBlock(running(ppq), 128, sink);
            ppq += (128.0 / 48000.0) * (120.0 / 60.0);
        }

        player.allNotesOff(0, sink);
        REQUIRE(player.soundingNotes() == 0);

        // A blank run after each panic: anything that was still scheduled would surface here.
        const auto before = sink.events.size();
        for (int block = 0; block < 8; ++block) {
            player.processBlock(running(ppq), 128, sink);
            ppq += (128.0 / 48000.0) * (120.0 / 60.0);
        }
        REQUIRE(sink.events.size() == before);
    }

    // Every note the player ever started was closed. A non-zero balance IS a stuck note.
    REQUIRE(sink.balance() == 0);
}

TEST_CASE("the arpeggiator's panic holds through a reset and a pattern change", "[arp][panic]")
{
    ArpPlayer player;
    player.prepare(48000.0);
    REQUIRE(player.setPattern(densePattern()));
    ArpSettings settings;
    settings.enabled = true;
    player.setSettings(settings);

    RecordingSink sink;
    player.noteOn(60, 100, 0);
    double ppq = 0.0;
    for (int block = 0; block < 16; ++block) {
        player.processBlock(running(ppq), 256, sink);
        ppq += (256.0 / 48000.0) * (120.0 / 60.0);
    }
    REQUIRE(sink.events.size() > 0);

    player.allNotesOff(0, sink);
    REQUIRE(player.soundingNotes() == 0);

    // A pattern change after a panic must not resurrect anything.
    REQUIRE(player.setPattern(densePattern()));
    player.collectRetired();
    sink.clear();
    for (int block = 0; block < 16; ++block) {
        player.processBlock(running(ppq), 256, sink);
        ppq += (256.0 / 48000.0) * (120.0 / 60.0);
    }
    CHECK(sink.events.empty());

    player.reset();
    CHECK(player.soundingNotes() == 0);
    CHECK(player.heldKeyCount() == 0);
}
