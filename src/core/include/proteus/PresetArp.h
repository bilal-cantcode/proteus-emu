// PresetArp.h — the arpeggiator block stored INSIDE an E-MU preset dump.
//
// ---------------------------------------------------------------------------------------------
// WHY THIS FILE IS NOT PART OF PresetParams.h
// ---------------------------------------------------------------------------------------------
// `PresetParams.h` reads the `.exb` container, which is what `Bank` loads and what the plugin
// plays. The `.exb` DOES NOT CONTAIN AN ARPEGGIATOR BLOCK. Measured, not assumed: across all 17
// banks in `banks/exb` (7,331 presets), the set of preset-level chunks is exactly
// {Phdr, E5IC, E5CL, E5MP, EXPs, EXEd} plus the four LIST containers, in every single preset.
// There is no chunk of any other tag anywhere under an E5P1. Proteus X Composer, which produced
// these containers, has no hardware arpeggiator, and the conversion dropped the block.
//
// The arpeggiator settings survive only in the `.syx` hardware dumps (`banks/syx/<ROM>/presets/`).
// So this reader takes a `sysex::PresetRecord`, not a `Chunk`, and the plugin bridges the two
// formats by preset NAME — which is safe, because the same preset carries the same 16-character
// name in both (docs/04-sysex-format.md, and verified again here: 5 of the 17 `.exb` banks match
// a `.syx` ROM on 94–100% of their preset names, and the other 12 have no `.syx` counterpart in
// the archive at all, in which case there is simply no arp data to be had and nothing happens).
//
// ---------------------------------------------------------------------------------------------
// WHERE THE FIELDS CAME FROM
// ---------------------------------------------------------------------------------------------
// The preset payload is 1,509 bytes, which `sysex::presetPayloadWord` reads as 754 little-endian
// 14-bit pairs. The arpeggiator block is SIXTEEN CONSECUTIVE WORDS at word index 64.
//
// Word 64 was found, not guessed: it is the ONLY word in all 754 whose modal value differs
// between the 32 `arp:`-category presets of the XL-7 ROM and the other 480 (1 for 32 of 32,
// 0 for 479 of 480). Everything else follows from that anchor.
//
// PROVEN means a measurement over all 11,904 preset dumps that could not come out this way by
// chance. INFERRED means the word's POSITION in the block is proven but its NAME rests on the
// XL-7 manual's parameter list (Arpeggiator/Beats Menu, pp. 229-237), which gives the same
// parameters, in this order, for the preset arpeggiator and the master arpeggiator alike.
//
//   w64  Status             PROVEN.   0..1. The anchor above.
//   w65  Mode               PROVEN.   0..7, and 468 of the 493 enabled arps hold 7. The manual
//                                     lists eight modes ending in Pattern, and of the 25 that
//                                     are not 7, 16 have a pattern index of 0 — i.e. the field
//                                     is only meaningful in mode 7, exactly as documented.
//   w66  Pattern            PROVEN.   0..368. In every one of the 493 presets with the arp
//                                     enabled, this indexes a pattern slot that EXISTS in that
//                                     preset's own ROM (max 368 where the ROM dumps 400, max 98
//                                     where it dumps 100, and so on for all 15 ROMs that carry
//                                     patterns). 8 presets whose name matches a factory pattern
//                                     name in the same ROM point at that exact slot.
//   w67  Note Value         INFERRED. 1..19 and nothing else — the manual's Note Value table has
//                                     exactly 19 entries. 1-based; see noteValue below for the
//                                     cross-check that fixes the direction of the table.
//   w68  Velocity           INFERRED. 0, 1, then 36..127. The manual: 1..127, or "played".
//                                     The range reaching 127 is what separates this from Gate.
//   w69  Gate Time          INFERRED name, MEASURED range: 1..100, never 0 and never 101, and
//                                     densely populated across the whole span in the 11,904
//                                     dumps. A percentage, per the manual. See the long note
//                                     below on what the value 1 means, which is not 1%.
//   w70  Extension Count    PROVEN range. 0..15 — the manual says "0 through 15".
//   w71  Extension Interval PROVEN range. 1..16 — the manual says "1 through 16".
//   w72  Sync               INFERRED. 0..1: key sync / quantized.
//   w73  Pre-Delay          INFERRED. 0..16, a note value with 0 meaning off.
//   w74  Duration           INFERRED. 0 or 4..19, a note value with 0 meaning off. Told apart
//                                     from Pre-Delay by the manual's own rule that Recycle only
//                                     matters when Duration is on: w74 non-zero implies w75
//                                     non-zero in 321 of 340 presets, while w73 is set alone,
//                                     with w74 off, in 48.
//   w75  Recycle            INFERRED. 0..2, and Recycle is the block's only three-way control
//                                     (off / on / on-no-predelay).
//   w76  Keyboard Thru      INFERRED. 0..1.
//   w77  Latch              INFERRED. 0..1. Set in 2 presets of 11,904.
//   w78  Key Range low      INFERRED. 0, 24, 36, 60, 65, 72, 84 — seven values, all of them a C
//                                     or an F, which is what a hand-set split looks like.
//   w79  Key Range high     INFERRED. 36..127, modal 127. Together with w78 this is the
//                                     manual's "C-2->G8" default, which is 0..127.
//
// WHAT IS NOT HERE. The XL-7 manual lists two more parameters that this record does not contain:
// Arpeggiator Pattern Speed (1/4x..4x, five values) and Post-Delay. Searched for: no word in all
// 754 has a dense five-value range, and the Pre-Delay/Duration pair is the only run of
// note-value fields in the block. They are reported as ABSENT, not quietly mapped onto something
// else. The audition-riff index is also not located; the one candidate (word 21, 0..559) is the
// wrong magnitude for a listing the manual describes as roughly 3,000 entries, so it is not
// claimed.
//
// ---------------------------------------------------------------------------------------------
// LIVE-PERFORMANCE CONTRACT (docs/11)
// ---------------------------------------------------------------------------------------------
// Pure value code. No allocation, no locks, no IO, no throw, callable from a loader thread. Every
// field is clamped to the range the hardware can produce before it is stored, so a corrupt dump
// can never hand a downstream arpeggiator an out-of-range pattern index or note value.
#pragma once

#include <cstddef>
#include <cstdint>

#include "proteus/ArpPlayer.h"
#include "proteus/Sysex.h"

namespace proteus {

/// The hardware's eight arpeggiator modes, in the order the XL-7 manual prints them (p. 230).
/// NOTE that this is NOT `ArpMode`: the hardware has Fwd/Bkwd and no Off, the engine has Off and
/// no Fwd/Bkwd. `arpModeFromPreset` does the translation and says what it cannot represent.
enum class PresetArpMode : std::uint8_t {
    Up = 0, Down, UpDown, FwdAssign, BkwdAssign, FwdBkwd, Random, Pattern,
};

enum class PresetArpSync : std::uint8_t { KeySync = 0, Quantized = 1 };

/// off / on / on-with-no-pre-delay, the manual's three Recycle options.
enum class PresetArpRecycle : std::uint8_t { Off = 0, On = 1, OnNoPreDelay = 2 };

/// Where the block sits in the payload, so a reader or a hex dump can find it again.
inline constexpr std::size_t kPresetArpFirstWord = 64;
inline constexpr std::size_t kPresetArpWordCount = 16;

/// The manual's Note Value table has 19 entries and the stored field is 1-based.
inline constexpr std::uint8_t kPresetArpNoteValueMin = 1;
inline constexpr std::uint8_t kPresetArpNoteValueMax = 19;

// ---------------------------------------------------------------------------------------------
// GATE TIME, AND WHY A STORED 1 IS NOT ONE PERCENT
// ---------------------------------------------------------------------------------------------
// An earlier version of this decode discarded the stored gate whenever the preset was in Pattern
// mode, on the reading that Gate is "a percentage of the Note Value" (XL-7 manual p232) and that
// Note Value "has no effect when the mode is set to pattern" (p231). That reading is wrong, and
// the manual itself says so three pages later. From the Tie command, which exists ONLY inside an
// arpeggiator pattern and therefore ONLY in Pattern mode (p239):
//
//     "IMPORTANT: The Gate function in the arpeggiator MUST be set to 100% when using the tie
//      function, otherwise the tied note is retriggered instead of extended."
//
// A parameter that had no effect in Pattern mode could not retrigger a tie. So Gate DOES act in
// Pattern mode, and what it scales there is the only thing that sets a note's length there: the
// step's own DUR field. The p232 definition generalises to exactly that -- "With a Gate Time
// setting of 100% the note is held on until the next note starts" is a statement about the note's
// time slot, and in Pattern mode the step's DUR is the time slot. `ArpPlayer` already multiplies
// `ArpEvent::durTicks` by the gate, and `params::kSeqSpecs`' own description of seq_feel_gate
// already says "a percentage of the step", so the engine never needed changing. Only this decode
// did.
//
// CORROBORATION IN THE CORPUS. Of the 471 pattern-mode presets whose pattern resolves in this
// archive, 43 point at a pattern containing a Tie. 36 of those 43 carry a gate that differs from
// their ROM's modal value -- i.e. somebody set the field by hand -- against 113 of the other 428.
// People who used ties went and touched Gate, three times as often as everybody else, which is
// what you would expect of a control that affects them and not of one the mode ignores.
//
// SO WHY DID APPLYING IT LITERALLY MAKE THINGS WORSE? Because of the value 1, which 296 of the
// 493 enabled arps store, and which cannot mean one percent:
//
//   * ARITHMETIC. One percent of every entry in `kArpDurationTicks` is a click, at every tempo
//     the hardware supports. At 120 BPM: 0.62 ms for a 1/32 step, 1.25 ms for a 1/16, 2.5 ms for
//     a 1/8, 5 ms for a 1/4, 10 ms for a 1/2. At 200 BPM the shortest is 0.375 ms. Nothing in
//     the table, anywhere, yields an audible note at 1%. A field whose minimum is unusable by
//     construction is not being used as a percentage when it holds its minimum.
//   * WHOLE ROMS AGREE WITH THEMSELVES. Seven ROMs (AORCH, B-3, GRAIL, ORCH1, PROT, TECNO_v1,
//     ZR -- 2,880 presets) store 100 in EVERY preset, with not one exception. Eight more (DRUM,
//     MP-7, MROM, P2500, PROM, XL-7, XLEAD, XROM) store 1 in 95-99% of theirs. The library's
//     default is not one value, it is two, and they are the two ENDS of the range -- the
//     signature of two exporters filling an untouched field with its floor and its ceiling.
//   * THE SAME PRESET DISAGREES WITH ITSELF. `arp:JUNOsis` ships in three ROMs with all sixteen
//     arp words identical EXCEPT this one: XLEAD says 60, XL-7 and XROM say 1. `arp:Pissto Hi`
//     likewise: XLEAD 87, XL-7 and XROM 1. Same preset, same pattern, same note value, same
//     extension -- and the two ROMs whose library-wide default is 1 both lost the designer's
//     value. Those designers chose 60 and 87. Neither chose 1.
//
// THE RULE THIS FILE THEREFORE APPLIES: a stored 1 is reported as NOT WRITTEN, and callers use
// `effectiveGatePercent()`, which substitutes 100 -- the hardware's documented behaviour, the
// value the other half of the library carries for every preset, and the only setting the Tie rule
// above permits. Everything from 2 upward is taken at face value, including the six BEAT presets
// that store 2, 3, 6 and 9 (rhythm-guitar chops and gated stabs, where a 2-5 ms chop is the
// point). `gatePercent` keeps the raw clamped value so nothing is hidden, and `raw[5]` keeps the
// byte.
//
// WHAT THIS MEANS FOR TIE, which must not break. `flatten` in `ArpPattern.h` resolves a Tie by
// merging it into the previous event's `durTicks`, so a gate below 100% here SHORTENS the tied
// note. The hardware, by its own warning, RETRIGGERS it instead. Both lose the tie; ours loses it
// quietly and the hardware loses it audibly, and only 43 of the 471 resolvable pattern-mode
// presets point at a pattern with a tie in it, 36 of which carry a hand-set gate. Reproducing the
// retrigger would mean teaching `flatten` about gate, which would put a master parameter into the
// per-pattern record that `ArpPattern.h` deliberately keeps free of them. Left as it is, and
// written down rather than discovered later.
//
// WHAT REMAINS INFERRED: that word 69 is Gate Time at all (its position is proven, its name comes
// from the manual's parameter list), and that 1 specifically -- rather than some other sentinel --
// is the unwritten marker. The arithmetic and the three-ROM disagreement above are the evidence;
// a real XL-7 would settle it in a minute and nobody here has one.
// ---------------------------------------------------------------------------------------------

/// What word 69 reads as when the dump never wrote a Gate Time. Not a 1% gate: see above.
inline constexpr std::uint8_t kPresetArpGateUnwritten = 1;

/// Used in its place. The manual's own Gate screen shows 100%, and Tie requires it.
inline constexpr std::uint8_t kPresetArpGateDefault = 100;

struct PresetArpSettings {
    /// False when the record was too short to hold the block. Everything else is then default.
    bool valid{false};

    /// The manual's Status. This is what makes an `arp:` preset play its own phrase.
    bool enabled{false};

    PresetArpMode mode{PresetArpMode::Pattern};

    /// 0..399, the arpeggiator pattern slot inside the preset's own ROM. Only meaningful when
    /// `mode == Pattern`.
    std::uint16_t pattern{0};

    /// 1..19, indexing the manual's Note Value table from its LONGEST entry (1 = double whole)
    /// to its shortest (19 = 32nd). `kArpDurationTicks` in ArpPattern.h runs the other way, from
    /// 1 = 1/32 up to 19 = 2/1, so the two are mirror images: see `arpResolutionFromNoteValue`.
    std::uint8_t noteValue{10};

    /// 0 means the manual's "played" — use the velocity of the key that triggered the step.
    std::uint8_t velocity{0};

    /// 1..100 percent of the note's own time slot that is actually sounded -- the Note Value in
    /// the chord modes, the step's own DUR in Pattern mode. Raw and clamped; read it through
    /// `effectiveGatePercent()` unless you specifically want the byte.
    std::uint8_t gatePercent{100};

    /// False when `gatePercent` came back as `kPresetArpGateUnwritten`, which the long note above
    /// shows is a dump artefact and not a 1% gate. 296 of the 493 enabled factory arps are this.
    bool gateWritten{true};

    std::uint8_t extensionCount{0};     ///< 0..15
    std::uint8_t extensionInterval{1};  ///< 1..16 semitones

    PresetArpSync    sync{PresetArpSync::KeySync};
    std::uint8_t     preDelay{0};   ///< note value, 0 = off
    std::uint8_t     duration{0};   ///< note value, 0 = off (infinite)
    PresetArpRecycle recycle{PresetArpRecycle::Off};
    bool             keyboardThru{false};
    bool             latch{false};
    std::uint8_t     keyRangeLow{0};
    std::uint8_t     keyRangeHigh{127};

    /// The sixteen words exactly as they were read, before clamping. Kept because five of the
    /// sixteen names above are INFERRED, and whoever checks them against a real XL-7 should be
    /// able to see the bytes rather than re-derive them.
    std::uint16_t raw[kPresetArpWordCount]{};

    /// The gate a player should actually hear: the preset's own value, or 100% where the dump
    /// never wrote one. Applies in every mode, Pattern included -- see the long note above.
    [[nodiscard]] std::uint8_t effectiveGatePercent() const noexcept
    {
        return gateWritten ? gatePercent : kPresetArpGateDefault;
    }

    /// True when this preset would play a stored pattern rather than a generated chord arpeggio.
    [[nodiscard]] bool playsStoredPattern() const noexcept
    {
        return enabled && mode == PresetArpMode::Pattern;
    }
};

/// Reads the block out of an already-parsed preset dump. Never fails destructively: a record
/// whose payload is short yields `valid == false` and hardware defaults.
void readPresetArp(const sysex::PresetRecord& record, PresetArpSettings& out) noexcept;

/// Convenience for a caller holding raw file bytes: parses the dump and then the block.
/// Returns whatever `sysex::parsePreset` returned; `out` is only populated on Ok.
[[nodiscard]] sysex::Status parsePresetArp(std::span<const std::uint8_t> file,
                                           sysex::PresetRecord& record,
                                           PresetArpSettings& out) noexcept;

// ---------------------------------------------------------------------------------------------
// Translation to the engine's own settings.
//
// These exist because the frozen parameter set (`params::kSeqSpecs`, CLAUDE.md rule 4) is not the
// hardware's parameter set, and pretending otherwise is how a decode turns into a lie. Each one
// says exactly what it drops.
// ---------------------------------------------------------------------------------------------

/// Hardware Note Value -> `ArpSettings::resolution` (0..18, indexing `kArpDurationTicks[1..19]`).
///
/// The two tables are mirror images and this is the cross-check that proves it: the stored note
/// value 10 is the manual's Quarter Note, and 19 - 10 = 9 indexes `kArpDurationTicks[10]` = 960
/// ticks = a quarter at 960 PPQN. Stored 13 (8th note) gives 6, which is the engine's own
/// default resolution and `kArpDurationTicks[7]` = 480 = an eighth. Two independent hits.
[[nodiscard]] constexpr int arpResolutionFromNoteValue(int noteValue) noexcept
{
    const int r = 19 - noteValue;
    return r < 0 ? 0 : (r > 18 ? 18 : r);
}

/// Hardware mode -> `ArpMode`.
///
/// DROPS ONE MODE. The hardware's Fwd/Bkwd Assign (press order forwards, then backwards) has no
/// equivalent in the frozen `params::kArpModes` list, which offers Up-Down but no assign-order
/// round trip. It maps to Up-Down here, which keeps the there-and-back shape and loses the
/// press-order part. Adding it would mean a new entry in a frozen choice list.
[[nodiscard]] constexpr ArpMode arpModeFromPreset(PresetArpMode m) noexcept
{
    switch (m) {
        case PresetArpMode::Up:         return ArpMode::Up;
        case PresetArpMode::Down:       return ArpMode::Down;
        case PresetArpMode::UpDown:     return ArpMode::UpDown;
        case PresetArpMode::FwdAssign:  return ArpMode::FwdAssign;
        case PresetArpMode::BkwdAssign: return ArpMode::BkwdAssign;
        case PresetArpMode::FwdBkwd:    return ArpMode::UpDown;   // see note above
        case PresetArpMode::Random:     return ArpMode::Random;
        case PresetArpMode::Pattern:    return ArpMode::Pattern;
    }
    return ArpMode::Pattern;
}

/// True when the mode round-trips exactly. The one false case is Fwd/Bkwd.
[[nodiscard]] constexpr bool arpModeIsRepresentable(PresetArpMode m) noexcept
{
    return m != PresetArpMode::FwdBkwd;
}

/// Extension Count + Extension Interval -> `ArpSettings::octaveRange` (0..3).
///
/// DROPS THE INTERVAL. The engine's octave range is the manual's Extension Count with the
/// Extension Interval nailed to 12 semitones (ArpPlayer.h says so in as many words). A preset
/// that extends by a fifth cannot be expressed, so it extends by nothing rather than by the
/// wrong interval: a wrong interval is an audibly different phrase, and silence on that axis is
/// the honest failure. 471 of the 493 enabled presets use interval 1 with count 0, i.e. no
/// extension at all, so this is rarely load-bearing — but when it is, it is wrong to guess.
[[nodiscard]] constexpr int arpOctaveRangeFromPreset(int extensionCount,
                                                      int extensionInterval) noexcept
{
    if (extensionInterval != 12 || extensionCount <= 0) return 0;
    return extensionCount > 3 ? 3 : extensionCount;
}

/// Hardware Sync -> `ArpKeyStart`. The hardware has no Transport option; it is a DAW concept.
[[nodiscard]] constexpr ArpKeyStart arpKeyStartFromPreset(PresetArpSync s) noexcept
{
    return s == PresetArpSync::Quantized ? ArpKeyStart::Quantize : ArpKeyStart::KeySync;
}

}  // namespace proteus
