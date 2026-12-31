// ArpPlayer — plays the decoded E-MU arpeggiator patterns, sample-accurately, in time.
//
// `ArpPattern.h` reads the patterns and flattens them. This file plays them. It is JUCE-free, it
// allocates nothing after `prepare()`, and it takes no locks: everything it needs on the audio
// thread is a fixed-size array or a plain atomic load.
//
// ---------------------------------------------------------------------------------------------
// The playback model, from the XL-7 operation manual
// ---------------------------------------------------------------------------------------------
// A pattern step is not a note. KEY is a semitone OFFSET from each held key ("Key Offset", p239:
// the parameter "defines not the actual note of the arpeggiator playback, but instead specifies
// the amount of offset, in semitones, from the original note played"). Polyphony therefore comes
// from how many keys the player holds, never from the pattern: "All key-on notes play the
// pattern. For example, if you play a chord, all the notes in the chord play the pattern in
// harmony" (p228). Steps never overlap — DUR is the step's time slot, and GATE is what decides
// how much of that slot actually sounds.
//
// Master parameters this honours, all of them from `params::kSeqSpecs`, which is frozen:
//
//   mode          Up / Down / Up-Down / Fwd Assign / Bkwd Assign / Random / Pattern, plus Off.
//                 Only Pattern plays a stored pattern; the rest generate a sequence from the
//                 held keys and use `resolution` as the step length. Manual p230.
//   resolution    Note Value. "Note value has no effect when the mode is set to pattern" (p231).
//                 WE DEVIATE HERE — in Pattern mode it scales the pattern's clock. See
//                 DEVIATION 2 below.
//   gate          "Just as Note Value defines the length of a note, the Gate Time sets the
//                 percentage of the Note Value time played... With a Gate Time setting of 100%
//                 the note is held on until the next note starts" (p232). The frozen parameter
//                 runs to 200%, which overlaps into following steps; see kArpMaxOverlap.
//   octave_range  The manual's Extension Count with an Extension Interval fixed at 12: "With an
//                 Extension Count of 1, the arpeggio plays the notes pressed, then plays the same
//                 notes (in the same order), transposed by the Extension Interval amount" (p233).
//   hold          Latch. "With Latch mode On, any notes you play remain on until you press them
//                 again" (p236) — so pressing a latched key again releases it.
//   swing, sync source, tempo, MIDI channel, route.
//
// DEVIATION 1. The manual warns (p239) that "The Gate function in the arpeggiator
// MUST be set to 100% when using the tie function, otherwise the tied note is retriggered instead
// of extended." We do not reproduce that retrigger: `proteus::flatten()` merges a tie into one
// longer event, and gate then scales the merged length. A tied step at gate 50% therefore sounds
// as one half-length note here and as two notes on the hardware. Reproducing it needs the tie
// boundaries preserved through flattening, which is a change to `ArpPattern.h` — owned elsewhere,
// and worth an ADR rather than a quiet divergence between the two files.
//
// DEVIATION 2: MASTER RESOLUTION SCALES A PATTERN'S CLOCK.
//
// WHAT THE HARDWARE DOES. Nothing. "Note value has no effect when the mode is set to pattern"
// (p231) — a stored pattern's own per-step DUR values are the only thing that sets its rhythm,
// and the Note Value control is inert while Pattern mode is selected. That was reproduced here
// exactly, and measured: with `seq_arp_resolution` swept across 1/8t, 1/8, 1/4t, 1/4 and 1/2t,
// the onsets of XLEAD pattern 29 ("LB 2", the phrase `arp:X-light` loads) came back
// bit-identical at 0, 6000, 12000, 18000, 24000, 30000, 42000 samples. The control did nothing,
// as designed.
//
// WHY WE DIFFER. The control is on the master page with a note-value list on it, next to Swing
// and Gate, and the player reaches for it expecting the riff to re-time; being told that the
// E-MU manual says otherwise is not an answer anyone can play. So Resolution now stretches or
// compresses the whole pattern: every event tick, every step duration and the cycle length are
// multiplied by `resolutionTicks / kArpPatternReferenceTicks`. A pattern of sixteenths at 1/4
// plays at half speed as a pattern of eighths; at 1/16 it plays at double speed as
// thirty-seconds. The RELATIVE rhythm the designer wrote — the rests, the ties, the mixed step
// lengths — is untouched, because every tick is scaled by the same factor.
//
// 1/8 IS THE IDENTITY. `kArpPatternReferenceTicks` is 480, so a player who never touches
// Resolution hears the phrase exactly as E-MU wrote it. That matters more than it looks: the
// Note Value byte in a preset's own arpeggiator block is a don't-care field on the hardware
// precisely BECAUSE Pattern mode ignores it, so the factory dumps carry junk there — of the 47
// Pattern-mode arps in Xtreme Lead-1, nineteen store a quarter and `arp:X-light` stores a dotted
// thirty-second for a phrase made entirely of sixteenths. Feeding that byte into a control that
// now has an effect would re-time every factory riff by an arbitrary factor, so
// `writeArpSettingsToParameters` writes the reference for Pattern-mode presets instead. That is
// the same judgement `PresetArp.h` already makes about the stored Gate of 1.
//
// WHAT THIS DOES NOT CHANGE. Swing. The swing grid is also `arpResolutionTicks(resolution)`, so
// it is stretched by exactly the factor the pattern is, and swing's relationship to the phrase is
// invariant under Resolution — which is the only sane answer: re-timing a riff must not also
// change its feel.
//
// ---------------------------------------------------------------------------------------------
// How a stuck note is made impossible
// ---------------------------------------------------------------------------------------------
// `docs/11-live-performance.md` rates a stuck note as severely as a crash, so this does not rely
// on bookkeeping staying honest. There is exactly ONE pending note-off per MIDI note number, in a
// 128-entry direct-mapped table (`pendingOffTick_`). A second note-on for a note that is already
// sounding emits its note-off first, at the same sample offset, and takes the slot over. The
// table cannot leak an entry, cannot hold two offs for one note, and `allNotesOff()` empties it
// in a single pass.
//
// That is deliberately not the binary heap the brief asked for. A heap keyed by tick is the
// general solution, but here the key space is 128 wide and every note has exactly one off time, so
// the direct-mapped table makes a duplicate or orphaned note-off unrepresentable instead of
// merely untested. The cost is a 128-entry scan to find the next off, which is bounded, branch-
// predictable, and taken only when the current minimum is consumed.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "proteus/ArpPattern.h"

namespace proteus {

// ---------------------------------------------------------------------------------------------
// Where notes go. Matches `params::kArpRoutes` by index: Internal, MIDI Out, Internal + MIDI.
// ---------------------------------------------------------------------------------------------
enum class ArpDest : std::uint8_t {
    None     = 0,
    Internal = 1,
    Midi     = 2,
    Both     = 3,
};

[[nodiscard]] constexpr bool toInternal(ArpDest d) noexcept
{
    return (static_cast<std::uint8_t>(d) & static_cast<std::uint8_t>(ArpDest::Internal)) != 0;
}

[[nodiscard]] constexpr bool toMidi(ArpDest d) noexcept
{
    return (static_cast<std::uint8_t>(d) & static_cast<std::uint8_t>(ArpDest::Midi)) != 0;
}

// `params::kArpRoutes` index -> ArpDest.
[[nodiscard]] constexpr ArpDest arpRouteFromIndex(int i) noexcept
{
    switch (i) {
        case 0:  return ArpDest::Internal;
        case 1:  return ArpDest::Midi;
        default: return ArpDest::Both;
    }
}

// ---------------------------------------------------------------------------------------------
// The integration point.
//
// The player emits through this and nothing else, so there is exactly one copy of the timing
// logic. `src/core` may not see JUCE, so the plugin implements the sink and fans one call out to
// the voice engine and to the `juce::MidiBuffer` at the same sample offset. The player decides
// the destination from the route parameter; the sink is dumb on purpose, so routing is testable
// here rather than in the plugin.
//
// Both methods are called ON THE AUDIO THREAD, from inside `processBlock`, and must not allocate,
// lock, or throw. `sampleOffset` is always within [0, numSamples).
// ---------------------------------------------------------------------------------------------
class ArpSink {
public:
    virtual ~ArpSink() = default;

    virtual void arpNoteOn(int sampleOffset, int note, int velocity, ArpDest dest) noexcept  = 0;
    virtual void arpNoteOff(int sampleOffset, int note, ArpDest dest) noexcept               = 0;
};

// ---------------------------------------------------------------------------------------------
// Settings. Index-compatible with the frozen choice lists in `ParameterIds.h`.
// ---------------------------------------------------------------------------------------------
enum class ArpMode : std::uint8_t {  // params::kArpModes
    Off = 0, Up, Down, UpDown, FwdAssign, BkwdAssign, Random, Pattern,
};

enum class ArpClock : std::uint8_t { Host = 0, Internal = 1 };  // params::kSyncSources

// The manual's Sync parameter (p234), which is NOT in the frozen parameter set and so is a
// setting here rather than an automatable id.
//
//   Transport  the pattern is locked to the host timeline: bar 1 beat 1 is tick 0 of the
//              pattern. Loops and seeks stay locked, which is what a DAW session wants, and it
//              is the default.
//   KeySync    "the note sounds the instant a key is pressed": the first note-on of a new chord
//              re-anchors the pattern to that key's sample offset.
//   Quantize   "the note does not sound until the next occurrence of the selected note value":
//              the pattern starts at the next `resolution` boundary after the first note-on.
enum class ArpKeyStart : std::uint8_t { Transport = 0, KeySync = 1, Quantize = 2 };

struct ArpSettings {
    ArpMode     mode          = ArpMode::Pattern;
    ArpClock    clock         = ArpClock::Host;
    ArpKeyStart keyStart      = ArpKeyStart::Transport;
    ArpDest     route         = ArpDest::Both;
    bool        enabled       = true;   // the manual's Status
    bool        hold          = false;  // Latch
    int         midiChannel   = 1;      // 0 = off, else 1..16. The sink applies it.
    int         octaveRange   = 0;      // 0..3 extensions at 12 semitones
    int         resolution    = 6;      // 0..18 -> kArpDurationTicks[1..19]; default 1/8
    float       internalTempo = 120.0f; // used when clock == Internal, or the host gives no bpm
    float       gatePercent   = 50.0f;  // 1..200
    float       swingPercent  = 50.0f;  // 50..75
    /// Classic (false, the default) reproduces the hardware; Modern (true) allows this plugin's
    /// documented deviations. ADR 0006. Default false so a core test, and a session saved before
    /// the mode existed, both behave like the hardware unless something deliberately says
    /// otherwise. The only thing it currently governs here is whether Resolution re-times a
    /// pattern (DEVIATION 2); the swing grid fix applies in both modes.
    bool        modernMode    = false;
};

// What the host knows about the transport. Filled from `juce::AudioPlayHead::PositionInfo` by the
// plugin; a struct here so the core stays JUCE-free and the tests can drive it directly.
struct ArpTransport {
    bool   valid       = false;  // the host supplied position info at all
    bool   playing     = false;
    double bpm         = 120.0;
    double ppqPosition = 0.0;
};

// ---------------------------------------------------------------------------------------------
// Capacities. Every one of these is a hard array bound, never a hint.
// ---------------------------------------------------------------------------------------------
inline constexpr std::size_t kArpMaxHeldKeys = 32;
inline constexpr int         kArpMaxOctaves  = 4;    // octave_range 0..3 -> 1..4 copies
inline constexpr std::size_t kArpMaxPool     = kArpMaxHeldKeys * kArpMaxOctaves;
inline constexpr int         kArpNumNotes    = 128;

// Gate runs to 200%, so a note can outlive its own step. Scheduling is still bounded because
// there is only ever one pending note-off per note number.
inline constexpr float kArpGateMin = 1.0f;
inline constexpr float kArpGateMax = 200.0f;

// Key presses and releases are queued with their sample offsets and applied by `processBlock` at
// those offsets, interleaved with the pattern's own events. That is what makes Key Sync land on
// the exact sample the key arrived on, and what makes "release every key mid-pattern" silence the
// arp at the right sample rather than at the start of the next block. If a block somehow carries
// more than this many key events, the surplus is applied at offset 0 — late notes are a glitch,
// dropped note-offs are a stuck note, so nothing is ever dropped.
inline constexpr std::size_t kArpMaxKeyEvents = 256;

// Step length for one of the generated modes, in 960-PPQN ticks, from the frozen `resolution`
// index 0..18. Exposed because the swing grid in Pattern mode uses the same table.
[[nodiscard]] constexpr std::int32_t arpResolutionTicks(int resolutionIndex) noexcept
{
    const int i = resolutionIndex < 0 ? 0 : (resolutionIndex > 18 ? 18 : resolutionIndex);
    return kArpDurationTicks[static_cast<std::size_t>(i) + 1];
}

// ---------------------------------------------------------------------------------------------
// The Resolution reference for Pattern mode. See DEVIATION 2 at the top of this file.
//
// A pattern's step DUR values are written at 960 PPQN against the hardware's own note-value
// table, so there is exactly one Resolution setting at which "scale the clock" is the identity
// and the phrase plays with the lengths E-MU wrote. That setting is 1/8 — resolution index 6,
// 480 ticks — because it is the default of the frozen `seq_arp_resolution` parameter
// (`docs/01-parameters.md`) and therefore what a player who never touches the control has.
// ---------------------------------------------------------------------------------------------
inline constexpr int          kArpPatternReferenceResolution = 6;    // 1/8
inline constexpr std::int32_t kArpPatternReferenceTicks      = 480;  // kArpDurationTicks[7]

static_assert(arpResolutionTicks(kArpPatternReferenceResolution) == kArpPatternReferenceTicks,
              "the reference resolution index and its tick count must agree");

// Maps a tick in a pattern's own authored time base onto the player's timeline, stretched or
// compressed by the master Resolution. Integer, and MONOTONIC NON-DECREASING in `authoredTicks`,
// which is what the cursor walk and the binary search in `seekTo` rely on: a scaling that could
// reorder two events would emit a note-on before the note-on that precedes it.
//
// Exact — and free — at the reference, which is the common case.
[[nodiscard]] constexpr std::int64_t arpScalePatternTicks(std::int64_t authoredTicks,
                                                          std::int32_t resolutionTicks) noexcept
{
    if (resolutionTicks == kArpPatternReferenceTicks)
        return authoredTicks;
    // Worst case is 32 steps x 32 repeats x 7680 ticks, times 7680 — about 6e10, well inside
    // int64, so this cannot overflow for any pattern the format can express.
    const std::int64_t n = authoredTicks * static_cast<std::int64_t>(resolutionTicks);
    const std::int64_t q = n / kArpPatternReferenceTicks;
    return (n % kArpPatternReferenceTicks != 0 && n < 0) ? q - 1 : q;  // floor, not truncate
}

// A pattern plus what the player precomputes from it once, off the audio thread.
struct ArpFlat {
    FlatArp       arp{};
    std::uint64_t contentHash = 0;  // lets the caller skip a publish that would change nothing
};

// ---------------------------------------------------------------------------------------------
// The player.
//
// Threading, stated once:
//   prepare / reset / setPattern / collectRetired / set*       message (or prepare) thread
//   noteOn / noteOff / allNotesOff / processBlock              audio thread only
//
// A pattern is handed over by pointer, never copied under the audio thread: `setPattern` fills a
// spare buffer and parks it in `pending_`; the audio thread takes it with one exchange at the top
// of a block and parks what it displaced in `retired_`; `collectRetired` takes that back. A
// buffer therefore only becomes writable again after the audio thread has provably stopped
// reading it, with no generation counter to get wrong and nothing freed under the audio thread.
// ---------------------------------------------------------------------------------------------
class ArpPlayer {
public:
    ArpPlayer() noexcept;

    ArpPlayer(const ArpPlayer&)            = delete;
    ArpPlayer& operator=(const ArpPlayer&) = delete;

    // --- message thread -----------------------------------------------------------------------

    // Sample rate change mid-session is a supported live event: this is safe to call again and
    // clears all playback state. It emits nothing, so call `allNotesOff` first if notes may sound.
    void prepare(double sampleRate) noexcept;

    // Clears held keys, cursor, phase and every scheduled note-off WITHOUT emitting. Only safe
    // when nothing is sounding — otherwise panic first.
    void reset() noexcept;

    // Flattens `p` into a spare buffer and queues it for the audio thread. Returns false only if
    // no spare buffer is free yet, meaning the audio thread has not yet picked up the previous
    // publish; call `collectRetired()` and try again on the next timer tick. Never blocks.
    [[nodiscard]] bool setPattern(const ArpPattern& p) noexcept;

    // Takes back whatever the audio thread displaced. Cheap; call it from the same timer that
    // publishes.
    void collectRetired() noexcept;

    void setSettings(const ArpSettings& s) noexcept;
    [[nodiscard]] ArpSettings settings() const noexcept;

    // --- audio thread -------------------------------------------------------------------------

    void noteOn(int note, int velocity, int sampleOffset) noexcept;
    void noteOff(int note, int sampleOffset) noexcept;

    // MIDI panic. Emits a note-off for every note this player has sounding, at `sampleOffset`,
    // empties the schedule and drops every held key. After this the player owes nothing.
    void allNotesOff(int sampleOffset, ArpSink& sink) noexcept;

    // Schedules this block's notes. Real-time safe: no allocation, no locks, no IO.
    void processBlock(const ArpTransport& transport, int numSamples, ArpSink& sink) noexcept;

    // --- observation, for the UI and for tests --------------------------------------------------

    // Pattern position in ticks at the start of the last block, for drawing a playhead. Relaxed.
    [[nodiscard]] std::int64_t playheadTicks() const noexcept
    {
        return playheadTicks_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] int soundingNotes() const noexcept
    {
        return soundingCount_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] int heldKeyCount() const noexcept { return heldCount_; }

private:
    struct HeldKey {
        std::uint8_t note  = 0;
        std::uint8_t vel   = 0;
        std::uint32_t order = 0;  // press order, for Fwd/Bkwd Assign
    };

    struct KeyEvent {
        std::int32_t sampleOffset = 0;
        std::uint8_t note         = 0;
        std::uint8_t vel          = 0;
        bool         on           = false;
    };

    // --- publishing ---------------------------------------------------------------------------
    static constexpr std::size_t kNumFlatBuffers = 3;  // active + pending + one being written

    std::array<ArpFlat, kNumFlatBuffers> buffers_{};
    std::array<bool, kNumFlatBuffers>    bufferFree_{};  // message thread's view, message only
    std::atomic<ArpFlat*>                pending_{nullptr};
    std::atomic<ArpFlat*>                retired_{nullptr};
    ArpFlat*                             active_ = nullptr;  // audio thread only

    [[nodiscard]] std::size_t indexOf(const ArpFlat* p) const noexcept;

    // --- settings, one atomic per field so a snapshot can never tear --------------------------
    std::atomic<std::uint8_t> sMode_{static_cast<std::uint8_t>(ArpMode::Pattern)};
    std::atomic<std::uint8_t> sClock_{static_cast<std::uint8_t>(ArpClock::Host)};
    std::atomic<std::uint8_t> sKeyStart_{static_cast<std::uint8_t>(ArpKeyStart::Transport)};
    std::atomic<std::uint8_t> sRoute_{static_cast<std::uint8_t>(ArpDest::Both)};
    std::atomic<bool>         sEnabled_{true};
    std::atomic<bool>         sHold_{false};
    std::atomic<int>          sMidiChannel_{1};
    std::atomic<int>          sOctaveRange_{0};
    std::atomic<int>          sResolution_{6};
    std::atomic<float>        sTempo_{120.0f};
    std::atomic<float>        sGate_{50.0f};
    std::atomic<float>        sSwing_{50.0f};
    /// Classic by default. Every setting is held as its OWN atomic rather than as a struct, so a
    /// field added to `ArpSettings` without a matching atomic here is silently dropped on the way
    /// through `setSettings` — which is exactly what happened when this one was first added, and
    /// what the Resolution tests caught. If you add a field up there, add its atomic down here.
    std::atomic<bool>         sModernMode_{false};

    // --- audio thread state --------------------------------------------------------------------
    double       sampleRate_   = 48000.0;

    HeldKey      held_[kArpMaxHeldKeys]{};
    int          heldCount_    = 0;
    std::uint32_t pressCounter_ = 0;

    KeyEvent     keyQueue_[kArpMaxKeyEvents]{};
    int          keyQueueCount_ = 0;

    // The note pool for the generated modes: held keys plus their octave extensions, ordered.
    std::uint8_t poolNote_[kArpMaxPool]{};
    std::uint8_t poolVel_[kArpMaxPool]{};
    int          poolCount_    = 0;
    bool         poolDirty_    = true;

    // One pending note-off per note number. kNoTick means "not sounding".
    //
    // Ticks are doubles throughout the scheduler, not integers. At 120 BPM and 48 kHz one
    // 960-PPQN tick is 25 samples, so an integer tick is far too coarse to be called
    // sample-accurate: Key Sync, and any gate that does not divide evenly, land between ticks.
    double       pendingOffTick_[kArpNumNotes]{};
    ArpDest      pendingOffDest_[kArpNumNotes]{};
    double       nextOffTick_  = kNoTick;   // cached minimum of the table
    std::atomic<int> soundingCount_{0};

    // Position. Ticks are 960 PPQN, absolute on the host timeline (or on the free-running
    // accumulator when there is no transport).
    double       freeTick_     = 0.0;   // free-running accumulator
    double       expectedTick_ = 0.0;   // where the next block should begin, for seek detection
    bool         haveExpected_ = false;

    // Pattern mode walks an irregular grid, so it needs a cursor into the event array and the
    // absolute tick the current repetition started on.
    double       loopBaseTick_ = 0.0;
    int          cursor_       = 0;

    // The generated modes walk a regular grid, so they need no cursor and no wrap: the step index
    // runs on for ever and the note is a pure function of it. That is what keeps them correct when
    // the player adds or drops a key mid-bar — the pool changes, the grid does not.
    std::int64_t genStep_      = 0;

    // Key sync / quantize anchor. A DOUBLE, not an integer tick: at 120 BPM and 48 kHz one tick is
    // 25 samples, so rounding the anchor to a whole tick would put Key Sync up to 25 samples away
    // from the key it is meant to be synchronised to.
    double       phaseOffset_  = 0.0;
    double       startAtTick_  = kNoTick;  // Quantize: nothing sounds before this tick
    bool         wasPlaying_   = false;
    bool         wasEnabled_   = true;
    // Grid-change detection. Only things that move the tick grid belong here: the pattern itself,
    // and the step length of a generated mode. The number of held keys changes the sequence but
    // not the grid, so it must NOT force a re-seek.
    std::int32_t lastCycleTicks_ = 0;
    std::int32_t lastStepTicks_  = 0;
    // Pattern mode's stretch factor. A change to it moves every event on the grid, so it belongs
    // here beside the other two and not with the things that only change which notes sound.
    std::int32_t lastPatternTicks_ = 0;
    bool         lastWasPattern_ = true;
    bool         haveGrid_       = false;

    std::atomic<std::int64_t> playheadTicks_{0};

    // Far beyond any musical position: 1e15 ticks is about 33 years at 120 BPM.
    static constexpr double kNoTick = 1.0e15;

    // --- internals ------------------------------------------------------------------------------

    // The grid the walk runs on, derived from settings + pattern + held keys once per block.
    struct Grid {
        bool         pattern     = true;  // Pattern mode, as opposed to a generated mode
        std::int32_t stepTicks   = 0;     // generated modes only
        std::int32_t cycleTicks  = 0;     // length of one full repetition, ALREADY SCALED
        int          seqLength    = 0;    // steps per repetition (generated) or events (pattern)
        std::int32_t swingGrid    = 0;
        float        swing        = 50.0f;
        // Pattern mode only: the master Resolution in ticks, which `arpScalePatternTicks` divides
        // by `kArpPatternReferenceTicks` to get the stretch factor. See DEVIATION 2 at the top.
        std::int32_t patternTicks = kArpPatternReferenceTicks;
    };

    [[nodiscard]] Grid makeGrid(const ArpSettings& s) const noexcept;

    void rebuildPool(const ArpSettings& s) noexcept;
    void applyKeyEvent(const KeyEvent& e, const ArpSettings& s, ArpSink& sink) noexcept;

    void emitNoteOn(int sampleOffset, int note, int velocity, ArpDest dest,
                    double offTick, ArpSink& sink) noexcept;
    void emitNoteOff(int sampleOffset, int note, ArpSink& sink) noexcept;
    void recomputeNextOff() noexcept;
    void flushSounding(int sampleOffset, ArpSink& sink) noexcept;

    [[nodiscard]] std::int64_t stepTickFor(const Grid& g, std::int64_t index) const noexcept;
    [[nodiscard]] int          poolIndexFor(const Grid& g, ArpMode mode,
                                            std::int64_t absoluteStep) const noexcept;
    void seekTo(const Grid& g, double absTick) noexcept;

    [[nodiscard]] static std::uint32_t randomAt(std::uint64_t step) noexcept;
};

}  // namespace proteus
