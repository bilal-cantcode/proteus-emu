// ArpVoiceSink — connects the arpeggiator's sample-accurate output to the real voice engine, and
// to MIDI out, from one emit.
//
// ---------------------------------------------------------------------------------------------
// Why this file exists at all
// ---------------------------------------------------------------------------------------------
// `ArpPlayer` schedules every note at an exact sample offset within the block. `VoiceEngine` does
// not take one:
//
//     void noteOn(std::uint8_t note, std::uint8_t velocity) noexcept;
//     void noteOff(std::uint8_t note) noexcept;
//     void render(float* left, float* right, int numSamples) noexcept;
//
// A note handed to the engine starts at the beginning of whatever `render()` call comes next, so
// sample accuracy inside a block is the CALLER's job: render the block in segments, split at each
// event's offset, applying the events that fall on each boundary. This class is that caller. Hand
// it to `ArpPlayer::processBlock` as the sink, then call `render()` instead of calling the
// engine's `render()` yourself.
//
// Without this, an arp driving the internal engine would quantise to the buffer size — 64 samples
// of jitter at best, 512 at worst — while the same notes went out of the MIDI port on the right
// sample. The two destinations would audibly disagree, which is precisely what one `emitNote()`
// feeding both was supposed to prevent.
//
// `VoiceEngine::render` clears the span it is given and accepts any length (it chunks internally
// at `kRenderChunk`, last chunk short), so rendering `[0,a) [a,b) [b,n)` into successive slices of
// the same buffers is exactly equivalent to one `[0,n)` call, plus the events applied in between.
//
// ---------------------------------------------------------------------------------------------
// Why it is a template
// ---------------------------------------------------------------------------------------------
// The production path is `ArpVoiceSink`, which is this template bound to the real `VoiceEngine` —
// no indirection, no virtual call into the engine, nothing to rewire later. The parameter exists
// so the tests can bind a recording stand-in and assert the exact segmentation: where the splits
// fell, in what order the engine was driven, and that the samples rendered add up to the block.
// A real engine with no preset loaded starts no voices, so segmentation is not observable through
// it; a real engine with a bank loaded proves the audio, and does, in the corpus test.
#pragma once

#include <cstdint>

#include "proteus/ArpPlayer.h"
#include "proteus/VoiceEngine.h"

namespace proteus {

// The MIDI half. Implemented by the plugin, because a `juce::MidiBuffer` may not appear in
// `src/core` (ADR 0001). One call per note, already carrying the sample offset the player chose;
// the implementation adds the channel, which the internal engine does not have.
class ArpMidiOut {
public:
    virtual ~ArpMidiOut() = default;

    virtual void arpMidiNoteOn(int sampleOffset, int note, int velocity) noexcept = 0;
    virtual void arpMidiNoteOff(int sampleOffset, int note) noexcept              = 0;
};

template <class Engine>
class ArpVoiceSinkT final : public ArpSink {
public:
    // At most this many internal note events per block. 64 voices cannot be started and stopped
    // more often than this in one buffer by anything musical; the overflow policy below means
    // exceeding it costs timing, never a note.
    static constexpr int kMaxEvents = 512;

    explicit ArpVoiceSinkT(Engine& engine) noexcept : engine_(&engine) {}

    void setMidiOut(ArpMidiOut* out) noexcept { midi_ = out; }

    // --- called by ArpPlayer, on the audio thread ---------------------------------------------

    void arpNoteOn(int sampleOffset, int note, int velocity, ArpDest dest) noexcept override
    {
        if (toMidi(dest) && midi_ != nullptr)
            midi_->arpMidiNoteOn(sampleOffset, note, velocity);
        if (toInternal(dest))
            push(sampleOffset, note, velocity, true);
    }

    void arpNoteOff(int sampleOffset, int note, ArpDest dest) noexcept override
    {
        if (toMidi(dest) && midi_ != nullptr)
            midi_->arpMidiNoteOff(sampleOffset, note);
        if (toInternal(dest))
            push(sampleOffset, note, 0, false);
    }

    // --- called after ArpPlayer::processBlock, on the audio thread -----------------------------

    // Renders the block, split at every event offset so each note starts on its own sample.
    // Equivalent to the engine's own `render()` when there are no events.
    void render(float* left, float* right, int numSamples) noexcept
    {
        int done = 0;
        for (int i = 0; i < count_; ++i) {
            const int at = events_[i].offset < done ? done
                         : (events_[i].offset > numSamples ? numSamples : events_[i].offset);

            if (at > done) {
                engine_->render(left + done, right + done, at - done);
                done = at;
            }
            apply(events_[i]);
        }
        if (done < numSamples)
            engine_->render(left + done, right + done, numSamples - done);

        count_     = 0;
        overflow_  = false;
    }

    // Drops anything queued but not yet rendered. For the case where the processor abandons a
    // block after the player has already emitted into it; an ordinary panic needs nothing here,
    // because the player emits a real note-off for every sounding note and those are queued like
    // any other event.
    void discardQueued() noexcept
    {
        count_    = 0;
        overflow_ = false;
    }

    [[nodiscard]] int  queued() const noexcept     { return count_; }
    [[nodiscard]] bool overflowed() const noexcept { return overflow_; }

private:
    struct Ev {
        int          offset;
        std::uint8_t note;
        std::uint8_t vel;
        bool         on;
    };

    void apply(const Ev& e) noexcept
    {
        if (e.on)
            engine_->noteOn(e.note, e.vel);
        else
            engine_->noteOff(e.note);
    }

    void push(int sampleOffset, int note, int velocity, bool on) noexcept
    {
        if (note < 0 || note > 127)
            return;

        if (count_ >= kMaxEvents) {
            // Full. Apply it now rather than drop it: a note-on that is early by a fraction of a
            // buffer is a timing glitch, and a note-off that never arrives is a stuck note. The
            // flag is for diagnostics, not for recovery.
            overflow_ = true;
            apply(Ev{0, static_cast<std::uint8_t>(note),
                     static_cast<std::uint8_t>(velocity < 0 ? 0 : (velocity > 127 ? 127 : velocity)),
                     on});
            return;
        }

        Ev& e    = events_[count_++];
        e.offset = sampleOffset < 0 ? 0 : sampleOffset;
        e.note   = static_cast<std::uint8_t>(note);
        e.vel    = static_cast<std::uint8_t>(velocity < 0 ? 0 : (velocity > 127 ? 127 : velocity));
        e.on     = on;
    }

    Engine*     engine_ = nullptr;
    ArpMidiOut* midi_   = nullptr;

    Ev   events_[kMaxEvents]{};
    int  count_    = 0;
    bool overflow_ = false;
};

// The production binding. `ArpPlayer` emits into this, and this drives the real engine.
using ArpVoiceSink = ArpVoiceSinkT<VoiceEngine>;

}  // namespace proteus
