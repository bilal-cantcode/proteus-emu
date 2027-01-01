// E-MU arpeggiator pattern: the on-disk record, and the flattened form the audio thread plays.
//
// A pattern is a list of up to 32 steps. A step is NOT a note. Per the XL-7 operation manual
// (Arpeggiator/Beats Menu, "Key Offset"): the Key parameter "defines not the actual note of the
// arpeggiator playback, but instead specifies the amount of offset, in semitones, from the
// original note played". Every held key is transposed by the step's offset, so polyphony comes
// from how many keys are held; the pattern itself is strictly monophonic and sequential, and
// steps never overlap because DUR is the step's time slot.
//
// DUR is step LENGTH, not gate. Gate, Mode, Resolution, Octave, Sync and Pre-Delay are master
// arpeggiator parameters and are deliberately absent from this record. Do not add them here.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

#include "proteus/Sysex.h"

namespace proteus {

// ---------------------------------------------------------------------------------------------
// On-disk layout — CONFIRMED byte-for-byte against all 4,200 arp dumps in banks/syx/*/arps/.
//
//   0x00        F0
//   0x01-0x02   18 0F        E-MU, Proteus product family
//   0x03        device id    (0 in every file)
//   0x04-0x05   55 18        command group, arpeggiator pattern dump
//   0x06-0x07   pattern slot 0..399, equal to the filename's slot field in all 4,200
//   0x08-0x09   32           step-array size
//   0x0A-0x0B   4            fields per step
//   0x0C-0x0D   declared step count — DO NOT TRUST. See kArpDeclaredCountIsUnreliable below.
//   0x0E-0x19   name, 12 ASCII bytes, space padded (all 4,200 are printable)
//   0x1A-0x119  32 x 8-byte step records: KEY, VEL, DUR, RPT-1, each a 14-bit 7-bit pair
//   0x11A-0x11B bank id, equal to the filename prefix in all 4,200
//   0x11C       F7
//
// There is NO checksum: 0x06..0x11B is 278 bytes, an exact number of 7-bit pairs, with nothing
// left over.
//
// CORRECTION to docs/04-sysex-format.md: that document describes "a run of small values at
// 0x1A-0x5F" and "6-byte step records from 0x60". Both are wrong — 0x1A is already step data,
// and the records are 8 bytes. The "pattern 4C 7F 00 00 01 00" it noticed is simply the first
// six bytes of an End step (0x7F4C reads as -52) in the trailing padding.
// ---------------------------------------------------------------------------------------------
inline constexpr std::size_t kArpFileSize      = 285;
inline constexpr std::size_t kArpMaxSteps      = 32;
inline constexpr std::size_t kArpNameChars     = 12;
inline constexpr std::size_t kArpStepBytes     = 8;
inline constexpr std::size_t kArpStepsOffset   = 0x1A;
inline constexpr std::size_t kArpBankIdOffset  = 0x11A;
inline constexpr std::uint16_t kArpMaxSlot     = 399;

// The declared step count at 0x0C agrees with reality in only 2,352 of 4,200 files. In the
// other 1,848 it is one more than the true length (or 31 where the true length is 32), and in
// the 100 files of bank 65 it is 0 for every pattern.
//
// THE ONLY RELIABLE RULE, and the one the hardware itself uses — XL-7 manual, "End": "This
// command signals the end of the pattern. Any steps programmed after the step containing the
// End command are ignored." So: length = index of the first step whose KEY is End, else 32.
inline constexpr bool kArpDeclaredCountIsUnreliable = true;

// ---------------------------------------------------------------------------------------------
// Key offsets and the four special commands.
//
// The manual names five Key operations: Key Offset (-48..+48), Tie, Rest, Skip and End, in that
// order. That four distinct values below -48 exist is PROVEN by the data (-49 appears 530
// times, -50 6,760, -51 513, -52 66,182). The mapping below follows the manual's listing order
// continuing downward past -48, and is consistent with behaviour: -52 always terminates a
// pattern and never appears mid-pattern, and -50 is by far the most common non-terminator,
// which fits Rest. It remains an INFERENCE, not a documented encoding.
// ---------------------------------------------------------------------------------------------
inline constexpr std::int8_t kArpKeyMin  = -48;
inline constexpr std::int8_t kArpKeyMax  =  48;
inline constexpr std::int8_t kArpKeyTie  = -49;  // extends the previous step
inline constexpr std::int8_t kArpKeyRest = -50;  // advances time, sounds nothing
inline constexpr std::int8_t kArpKeySkip = -51;  // removed from the pattern, consumes no time
inline constexpr std::int8_t kArpKeyEnd  = -52;  // terminates the pattern

[[nodiscard]] constexpr bool arpKeyIsNote(std::int8_t k) noexcept
{
    return k >= kArpKeyMin && k <= kArpKeyMax;
}

// ---------------------------------------------------------------------------------------------
// Duration table.
//
// 19 entries, indexed 1..19; index 0 is invalid and present only so the table can be indexed
// directly. The order is PROVEN by the data: the factory pattern `COIN` walks it from 13 down
// to 1 in consecutive steps, giving 1/2, 1/4d, 1/2t, 1/4, 1/8d, 1/4t, 1/8, 1/16d, 1/8t, 1/16,
// 1/32d, 1/16t, 1/32 — a monotonically shortening sequence. The Proteus 2000 manual's
// tempo-based LFO rate table lists the same symbols in the same monotonic order and extends it
// to 4/1, which fixes indices 14..19.
//
// CAVEAT on index 14. The XL-7 manual's own arpeggiator duration table, page 240, prints
// 1/1d (dotted whole) at position 14 and 1/1t at 15, which would make the table non-monotonic
// (48, 144, 64, 72, ...). That reads as a single transposition error in a hand-laid two-column
// table — moving 1/1d from its sorted position 18 up to 14 reproduces the printed list exactly,
// and the Proteus 2000 table disagrees with it. We use the monotonic order. The data cannot
// settle it: index 14 occurs in only one factory pattern family (`Shazammm`, as a rest length)
// and indices 15..18 never occur at all. If a hardware comparison ever shows otherwise, this
// table is the single place to change.
//
// Expressed at 960 PPQN, not 24. At 24 PPQN a dotted 32nd note is 4.5 clocks, which is not an
// integer; 960 makes every duration exact and leaves room for swing.
inline constexpr std::int32_t kArpPPQN       = 960;
inline constexpr std::size_t  kArpDurMin     = 1;
inline constexpr std::size_t  kArpDurMax     = 19;
inline constexpr std::size_t  kArpDurTableSize = kArpDurMax + 1;

inline constexpr std::int32_t kArpDurationTicks[kArpDurTableSize] = {
    0,     //  0  invalid
    120,   //  1  1/32    32nd note
    160,   //  2  1/16t   16th-note triplet
    180,   //  3  1/32d   dotted 32nd
    240,   //  4  1/16    16th
    320,   //  5  1/8t    8th-note triplet
    360,   //  6  1/16d   dotted 16th
    480,   //  7  1/8     8th
    640,   //  8  1/4t    quarter-note triplet
    720,   //  9  1/8d    dotted 8th
    960,   // 10  1/4     quarter
    1280,  // 11  1/2t    half-note triplet
    1440,  // 12  1/4d    dotted quarter
    1920,  // 13  1/2     half
    2560,  // 14  1/1t    whole-note triplet   <-- see CAVEAT above
    2880,  // 15  1/2d    dotted half
    3840,  // 16  1/1     whole
    5120,  // 17  2/1t    double-whole triplet
    5760,  // 18  1/1d    dotted whole
    7680,  // 19  2/1     double whole
};

inline constexpr const char* kArpDurationNames[kArpDurTableSize] = {
    "?", "1/32", "1/16t", "1/32d", "1/16", "1/8t", "1/16d", "1/8", "1/4t", "1/8d", "1/4",
    "1/2t", "1/4d", "1/2", "1/1t", "1/2d", "1/1", "2/1t", "1/1d", "2/1",
};

// ---------------------------------------------------------------------------------------------
// The record. POD and trivially copyable so a loader thread can publish it by value and the
// audio thread can read it without ceremony.
// ---------------------------------------------------------------------------------------------
struct ArpStep {
    std::int8_t  key;  // -48..+48, or one of the four specials above
    std::uint8_t vel;  // 0 means "use the played velocity" (the manual's "ply"); else 1..127
    std::uint8_t dur;  // 1..19, index into kArpDurationTicks
    std::uint8_t rpt;  // number of plays, 1..32. Stored on disk as rpt-1.
};
static_assert(sizeof(ArpStep) == 4);

struct ArpPattern {
    char          name[kArpNameChars + 1];  // NUL-terminated copy of the 12 on-disk bytes
    std::uint16_t slot;                     // 0..399
    std::uint16_t bankId;                   // ROM id; differs per ROM for identical patterns
    std::uint16_t declaredLength;           // raw value at 0x0C. Kept for round-trip only.
    std::uint8_t  length;                   // authoritative: index of first End, else 32
    std::uint8_t  deviceId;
    ArpStep       steps[kArpMaxSteps];      // all 32, including the padding after End
};
static_assert(std::is_trivially_copyable_v<ArpPattern>);
static_assert(std::is_standard_layout_v<ArpPattern>);

// A pattern whose very first step is End. 43 of the 4,200 files are these, all named
// "--empty--". They are valid, and must play silence rather than be rejected.
[[nodiscard]] constexpr bool arpIsEmpty(const ArpPattern& p) noexcept { return p.length == 0; }

[[nodiscard]] sysex::Status parseArp(std::span<const std::uint8_t> file, ArpPattern& out) noexcept;

// Re-encodes to the original 285 bytes. Round-trips byte-for-byte for all 4,200 factory files,
// which is the proof that the layout above is complete.
[[nodiscard]] sysex::Status encodeArp(const ArpPattern& in, std::span<std::uint8_t> out) noexcept;

// Content key for de-duplication. The same factory pattern appears under several ROM ids; the
// step array is what identifies it (the slot number, the bank id and the unreliable declared
// count all vary between ROM copies of an identical pattern, so none of them belong in the key).
// 64-bit FNV-1a over the 256 step bytes. 4,200 files reduce to 604 distinct patterns.
[[nodiscard]] std::uint64_t arpContentHash(const ArpPattern& p) noexcept;

// ---------------------------------------------------------------------------------------------
// Flattened playback form.
//
// Produced once, when a pattern is selected, off the audio thread. The audio thread then only
// walks a const array: no branching on Tie/Rest/Skip, no repeat counters, no table lookups.
// ---------------------------------------------------------------------------------------------
struct ArpEvent {
    std::int32_t tick;       // start, in 960-PPQN ticks from the top of the pattern
    std::int8_t  keyOffset;  // semitones to add to each held key
    std::uint8_t vel;        // 0 means use the played velocity
    std::int32_t durTicks;   // length, already including any ties
};

// Worst case is 32 steps each repeated 32 times.
inline constexpr std::size_t kArpMaxEvents = kArpMaxSteps * 32;

struct FlatArp {
    std::int32_t  totalTicks;  // length of the whole pattern, including trailing rests
    std::uint16_t count;
    std::uint8_t  truncated;   // 1 if events were dropped because capacity was exhausted
    std::uint8_t  reserved;
    /// THE PATTERN'S OWN GRID: the greatest common divisor of every event tick and of
    /// `totalTicks`, i.e. the coarsest step on which every event in this pattern lands. A riff
    /// written entirely in sixteenths gives 240; one with a thirty-second flam among eighths
    /// gives 120. Computed once here, in `flatten`, because the audio thread asks for it every
    /// block and a gcd over up to 1024 events is not something to pay for per block.
    ///
    /// Swing needs this and cannot use the master Resolution instead. Swing delays the odd
    /// cells of a grid, so the grid has to be the one the pattern's own steps alternate on: key
    /// it to Resolution and a sixteenth-note riff on an eighth-note grid has alternate PAIRS of
    /// sixteenths delayed, which is audible but is not what swing sounds like. That was a real
    /// defect, reported as "swing does nothing" because what it did was unrecognisable.
    ///
    /// It also makes `ArpPlayer::stepTickFor`'s monotonicity claim true BY CONSTRUCTION rather
    /// than by luck: every event tick is a multiple of this, so consecutive distinct events are
    /// at least one grid step apart, while the largest swing nudge is half a grid step.
    std::int32_t  gridTicks;
    ArpEvent      events[kArpMaxEvents];
};
static_assert(std::is_trivially_copyable_v<FlatArp>);

// Resolves Skip (consumes no time, emits nothing), Rest (advances time, emits nothing),
// Tie (extends the previous step — a note's duration, or a rest's silence, per the manual's
// "Rests can be tied together to form longer rests") and RPT (emits N separate instances).
//
// Never allocates, never throws, and cannot overrun: capacity is fixed and exhaustion is
// reported in FlatArp::truncated rather than being allowed to corrupt memory.
void flatten(const ArpPattern& in, FlatArp& out) noexcept;

}  // namespace proteus
