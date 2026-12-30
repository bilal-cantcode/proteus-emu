// ArpBank.h — sixteen independent arpeggiators, one per part, against one host clock.
//
// ADR 0004 decision 3: "Sixteen patterns playing at once is the XL-7 groovebox rather than a
// multitimbral rack, and the arps are the reason this project exists."
//
// ---------------------------------------------------------------------------------------------
// Why this exists rather than sixteen ArpPlayers in the plugin
// ---------------------------------------------------------------------------------------------
// `ArpPlayer` already holds everything one arpeggiator needs — its own pattern, clock phase, held
// keys, settings and MIDI channel — so sixteen instances really are sixteen independent arps and
// nothing inside the player had to change. What does NOT compose is the output.
//
// `ArpPlayer::processBlock` emits into a sink as it walks the block, and the production sink
// (`ArpVoiceSink`) renders the engine in segments split at each event, which is what buys sample
// accuracy inside a block. Sixteen of those would each render the whole block, sixteen times
// over. So the players here emit into a RECORDING sink instead, and this class hands back one
// time-ordered event list for the whole instrument. The caller renders the block once, splitting
// at each event, exactly as the single-arp path does.
//
// The ordering is a total order on (sample offset, part, arrival), so it is deterministic: two
// parts firing on the same sample always resolve the same way, run to run and machine to
// machine. That matters because a test that compares renders byte for byte is worthless if the
// order is a tie-break away from changing.
//
// Real-time: no allocation, no locks. `std::sort` is introsort — O(log n) stack, no heap — and
// the event array is fixed. Overflow is COUNTED, never silently dropped; see `kMaxEvents`.
#pragma once

#include <array>
#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "proteus/ArpPlayer.h"

namespace proteus {

/// One arpeggiator event, tagged with the part that produced it.
struct ArpPartEvent {
    int          sampleOffset{0};
    std::uint8_t part{0};
    std::uint8_t note{0};
    std::uint8_t velocity{0};
    ArpDest      dest{ArpDest::None};
    bool         noteOn{false};
};

class ArpBank {
public:
    static constexpr int kNumParts = 16;

    /// Fixed capacity for one block's events across every part. A 1/32-note arp at 300 bpm emits
    /// about 40 notes a second, so a 512-sample block at 48 kHz holds well under one note per
    /// part; 512 slots is roughly thirty times the realistic worst case. If it is ever exceeded
    /// the surplus is COUNTED in `droppedEventCount()` rather than quietly lost, because a
    /// dropped note-off is a stuck note and docs/11 grades that with a crash.
    static constexpr std::size_t kMaxEvents = 512;

    void prepare(double sampleRate) noexcept {
        for (auto& p : players_) p.prepare(sampleRate);
        count_ = 0;
        dropped_ = 0;
    }

    void reset() noexcept {
        for (auto& p : players_) p.reset();
        count_ = 0;
    }

    /// The arpeggiator for one part, for settings and for the UI. Part is 0-based.
    [[nodiscard]] ArpPlayer& player(int part) noexcept {
        return players_[static_cast<std::size_t>(clampPart(part))];
    }
    [[nodiscard]] const ArpPlayer& player(int part) const noexcept {
        return players_[static_cast<std::size_t>(clampPart(part))];
    }

    void noteOn(int part, int note, int velocity, int sampleOffset) noexcept {
        if (!validPart(part)) return;
        players_[static_cast<std::size_t>(part)].noteOn(note, velocity, sampleOffset);
    }
    void noteOff(int part, int note, int sampleOffset) noexcept {
        if (!validPart(part)) return;
        players_[static_cast<std::size_t>(part)].noteOff(note, sampleOffset);
    }

    /// Runs every part's arpeggiator over this block and collects their events, time-ordered.
    /// Call once per block, then walk `events()`.
    void processBlock(const ArpTransport& transport, int numSamples) noexcept {
        count_ = 0;
        for (int part = 0; part < kNumParts; ++part) {
            Collector sink{*this, static_cast<std::uint8_t>(part)};
            players_[static_cast<std::size_t>(part)].processBlock(transport, numSamples, sink);
        }
        // Total order: sample, then part, then arrival. Deterministic by construction rather
        // than by relying on a stable sort, which would want a heap allocation.
        std::sort(events_.begin(), events_.begin() + static_cast<std::ptrdiff_t>(count_),
                  [](const Entry& a, const Entry& b) {
                      if (a.ev.sampleOffset != b.ev.sampleOffset)
                          return a.ev.sampleOffset < b.ev.sampleOffset;
                      if (a.ev.part != b.ev.part) return a.ev.part < b.ev.part;
                      return a.seq < b.seq;
                  });
    }

    /// Panic for one part: every held key released and the part's pattern stopped. Other parts
    /// keep playing. The caller still has to silence that part's voices.
    void allNotesOff(int part, int sampleOffset) noexcept {
        if (!validPart(part)) return;
        Collector sink{*this, static_cast<std::uint8_t>(part)};
        players_[static_cast<std::size_t>(part)].allNotesOff(sampleOffset, sink);
    }

    [[nodiscard]] std::size_t eventCount() const noexcept { return count_; }
    [[nodiscard]] const ArpPartEvent& event(std::size_t i) const noexcept {
        return events_[i].ev;
    }
    /// Events that did not fit. Expected to be zero forever; it exists so "never" is a number
    /// somebody can read rather than a claim.
    [[nodiscard]] unsigned long long droppedEventCount() const noexcept { return dropped_; }
    void clearDroppedCount() noexcept { dropped_ = 0; }

private:
    struct Entry {
        ArpPartEvent  ev{};
        std::uint32_t seq{0};   ///< arrival order, so the sort is a total order
    };

    static constexpr bool validPart(int part) noexcept {
        return part >= 0 && part < kNumParts;
    }
    static constexpr int clampPart(int part) noexcept {
        return part < 0 ? 0 : (part >= kNumParts ? kNumParts - 1 : part);
    }

    void push(std::uint8_t part, int sampleOffset, int note, int velocity, ArpDest dest,
              bool on) noexcept {
        if (count_ >= kMaxEvents) { ++dropped_; return; }
        Entry& e = events_[count_];
        e.ev.sampleOffset = sampleOffset;
        e.ev.part         = part;
        e.ev.note         = static_cast<std::uint8_t>(note < 0 ? 0 : (note > 127 ? 127 : note));
        e.ev.velocity     = static_cast<std::uint8_t>(velocity < 0 ? 0
                                                                   : (velocity > 127 ? 127 : velocity));
        e.ev.dest         = dest;
        e.ev.noteOn       = on;
        e.seq             = static_cast<std::uint32_t>(count_);
        ++count_;
    }

    /// Records instead of rendering. The reason this class exists; see the header note.
    class Collector final : public ArpSink {
    public:
        Collector(ArpBank& bank, std::uint8_t part) noexcept : bank_(bank), part_(part) {}
        void arpNoteOn(int off, int note, int vel, ArpDest dest) noexcept override {
            bank_.push(part_, off, note, vel, dest, true);
        }
        void arpNoteOff(int off, int note, ArpDest dest) noexcept override {
            bank_.push(part_, off, note, 0, dest, false);
        }
    private:
        ArpBank&     bank_;
        std::uint8_t part_;
    };

    std::array<ArpPlayer, kNumParts>   players_{};
    std::array<Entry, kMaxEvents>      events_{};
    std::size_t                        count_{0};
    unsigned long long                 dropped_{0};
};

}  // namespace proteus
