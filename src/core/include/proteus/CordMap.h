// CordMap.h — from the byte a preset stores to a named modulation source or destination.
//
// =============================================================================================
// THIS FILE IS THE PROVISIONAL ONE. ModMatrix.h IS NOT.
// =============================================================================================
// A stored cord is `{source byte, destination byte, float amount}`. The manual lists roughly 64
// sources and 64 destinations BY NAME WITH NO NUMBERS; `docs/12-preset-parameters.md` §13 ranks
// "patchcord source and destination numbering" as the number one unresolved item in the whole
// format, ahead of the filter-type mapping. 75 source codes and 77 destination codes are in use
// across 1,364,678 patched layer cords and nobody has written down what they mean.
//
// ADR 0003 settled how this project behaves when a mapping cannot be closed, and it settled it
// about the filter types: carry the raw value, resolve the name through a lookup that is allowed
// to answer "unknown", and do not hand-build a table from structural hints, because "a wrong
// table silently selects the wrong filter across 11,904 presets, which is worse than selecting
// none — it would be heard as 'the emulation is off' rather than seen as a bug." A wrong cord
// table is the same failure with a bigger blast radius: it would route a filter envelope to pan.
//
// So every entry below is graded, and only `Proven` and `Measured` entries route. An `Unknown`
// code resolves to `ModSource::Off` / `ModDest::Off`, the cord is dropped, and the drop is
// COUNTED (`LayerCords::unresolved`), so the plugin can tell a player "41 of this preset's 58
// cords are not yet routed" rather than quietly playing something flat and letting them conclude
// the emulation is bad.
//
// =============================================================================================
// WHAT IS ESTABLISHED, AND HOW
// =============================================================================================
// Every figure below was measured over all 17 banks in `banks/exb` — 7,331 presets, 104,329
// layers, 3,755,844 layer cord slots and 108,920 preset cord slots. No bank content is
// reproduced here or in `docs/13-modulation-matrix.md`; the evidence is counts and code numbers.
//
//  * **Destination 168 + k = "Cord (k+1) Amount", k = 0..23.** PROVEN. The manual's destination
//    list ends with "Cord 1-24 Amount", which is 24 entries, and codes 168..191 are exactly 24
//    contiguous codes. The test that makes it proof rather than arithmetic: a cord pointing at
//    code 168+k should only exist in a layer whose cord SLOT k is itself patched, because
//    modulating the amount of an empty cord does nothing. Over the 255,969 cords in the corpus
//    that target this range, slot k is patched in **255,828 — 99.94%**. The 141 exceptions are
//    spread over nine codes, with code 191 (cord 24, the last one) accounting for 105 of them,
//    which is what an off-by-one at the end of an editor's list looks like and not a different
//    meaning. This also settles what the 36 stored slots are: 24 cords, indexed by 24 codes, and
//    twelve slots of spare record space — see `kMaxCords`.
//
//  * **Source 32 + n = real-time controller knob n, n = 0..15 (MIDI A..P).** PROVEN. The XL-7
//    manual says the sixteen knobs are "shown in the PatchCord menu as MIDI A through MIDI P",
//    and a preset carries sixteen controller labels (`E5CL`) and sixteen initial amounts
//    (`E5IC`). The index that ties them together is measurable across a large, independent
//    population: of **5,249 presets** whose controller labels at index 10 and 11 are the two
//    "Aux" labels, **5,245 and 5,244** respectively carry the preset cords `42 -> 69` and
//    `43 -> 70` at +100 — and 42 = 32+10, 43 = 32+11. Two label/code pairs landing on the same
//    offset in 99.9% of 5,249 presets is the mapping.
//
//  * **Source 12 = Velocity, in its "<" form.** MEASURED, from two independent directions.
//    Ubiquity: a cord from source 12 is present in **104,176 of 104,329 layers (99.85%)**, and
//    velocity is the only source every layer of a factory bank would use. Polarity: its commonest
//    routing is `12 -> 64` at exactly +100, and the manual says "in general, < modulation is the
//    proper choice when modulating Volume" and defines "<" as reaching 0 at full control value
//    and -1 at zero — which is the only one of the three polarities that makes a +100 cord mean
//    "full velocity plays at the layer's own volume, zero velocity is silent". Any other polarity
//    at +100 would make a zero-velocity note play at full level, which no sampler does.
//
//  * **Destination 64 = Amp Volume.** MEASURED. It is actively modulated in **99.1% of the
//    51,648 layers whose filter is bypassed** and 60.6% of the 52,681 that have a filter: a
//    destination that is near-universal and demonstrably not filter-related, which on this
//    instrument can only be the amplifier. The preset labels agree — 47 presets label knob 8
//    "Vel>Vol" and point it at the amount of cord `12 -> 64` — but the universality is the load-
//    bearing evidence, because the labels come from a single bank (see below).
//
//  * **Destination 56 = Filter Frequency**, which on this hardware is the morph axis as well as
//    the cutoff. MEASURED, and the weakest of the five that route. For it: it is the single
//    most-targeted destination in the corpus (363,685 cords, ~3.5 per layer); it is actively
//    modulated in 76.7% of filtered layers against 3.3% of bypassed ones, a 23:1 ratio; and knobs
//    labelled "Tone" point at it in 96% of 12,495 direct cords spread over **1,304 presets**,
//    which is the one label result that is not confined to one bank. Against it: a different
//    bank's 45 presets label knob 0 "Filter" and point it at destination **81**, which is also
//    filter-selective (83:1) and which occurs without 56 in only 3 of 104,329 layers. So 56 and
//    81 are both filter destinations and the evidence says 56 is the main one without excluding
//    81 from being, say, a second filter control. Routing 56 is the choice that is wrong in the
//    right family if it is wrong at all; 81 stays `Unknown`.
//
//  * **The two cord tiers do not share a code space, and the layer map must not be used on
//    preset cords.** The manual: "The digital patch bay, with 24 cords per layer, (and 12 more
//    cords per preset)". Both tiers store more slots than the hardware has cords, and the surplus
//    is always empty: a layer stores 36 slots for 24 cords, and a preset stores 12 or 16 for 12.
//    The older preset record stores exactly 12, which is exactly what the manual says the hardware
//    has, and in the newer 16-slot record **slots 9..15 are patched in 0 of 7,331 presets**.
//
//    The destinations are a different space, and the test that shows it is the same one that
//    proved the layer tier's: at layer level a cord targeting 168+k points at a patched slot k in
//    99.94% of cases, and at preset level a cord targeting 128+k points at a patched slot k in
//    **8.36%** — chance. Preset destinations 140..143 pair one-for-one with sources 44..47, which
//    are knobs 12..15, and preset destinations 69 and 70 pair with knobs 10 and 11. Those are
//    preset-level targets (the two effects processors, by the knob labels that reach them), not
//    layer parameters.
//
//    So `cordDestForCode` answers for the LAYER tier only. `compileCords` on a preset's cords
//    resolves nothing, which is the correct answer today and is asserted by a test, so that a
//    future mapping cannot be added to this table without someone noticing the tiers are
//    separate.
//
// THE SINGLE BIGGEST CAVEAT, STATED PLAINLY. The "literal label" evidence that looks strongest —
// knobs labelled `Filt Atk`, `Filt Dcy`, `Amp Atk`, `Amp Dcy`, `Filter`, `Filter Q`, `Vel>Vol`,
// `Vel>Fc`, each pointing at one destination in 100% of thousands of cords — comes from
// **45 to 47 presets of one bank**, counted once per layer. One bank's convention repeated
// across its layers is one observation, not thousands, and the cord counts flatter it badly. So
// the attack/decay destinations (73, 74, 75, 76) are NOT mapped here even though their labels are
// unanimous, and `Filter Q`/`Res` are not mapped at all, because the three banks that have a
// resonance knob point it at three different codes (82 in 45 presets, 48 in 336, 47 in 204).
// Destination 47 is the most filter-selective code in the whole corpus — 13,146 active cords in
// filtered layers against **8** in 51,648 bypassed ones, 1,611:1 — and it is still not mapped,
// because "this is a filter parameter" is not the same as knowing which one.
//
// =============================================================================================
// WHAT IS NOT ESTABLISHED, AND WHY NOT
// =============================================================================================
// Everything else: 70 of the 75 source codes and 73 of the 77 destination codes. In particular
// the three envelopes and the two LFOs — the sources that actually make a Proteus preset move —
// are NOT identified, so a factory preset's own filter-envelope sweep does not yet play. That is
// the honest state of it and it is why `docs/13-modulation-matrix.md` exists.
//
// The big template sources — 17 (101,937 layers), 22 (103,088), 104 (103,156), 96 (90,645),
// 81 (87,260), 20 and 21 (45,8xx each) — are present in almost every layer because the Proteus X
// converter writes a fixed cord template into every layer, often with an amount of exactly 0.00.
// That is what defeats the statistical tests: a code that appears everywhere correlates with
// everything. Several attempts are written up in `docs/13-modulation-matrix.md` with their
// numbers, including one that looked conclusive and was not — source 81 selects layers with a
// programmed filter envelope 96.4% of the time if you count only cords with a non-zero amount,
// and 25.3% if you count all of them, which is the base rate to the decimal. The first number is
// the artefact of "layers somebody edited are edited in more than one place".
//
// Closing it needs a unit or Proteus VX, and it is an afternoon's work there: set one cord at a
// time on one layer, save, diff. `docs/13-modulation-matrix.md` §"How to close this" is the
// procedure, ordered by how many corpus cords each answer unlocks.
//
// Real-time contract (docs/11): the lookups are constexpr-friendly table reads. `compileCords`
// runs at LOAD TIME, off the audio thread, and is the only thing in the modulation path that
// touches a `PresetParams`; the audio thread sees `LayerCords`, which is a POD.
#pragma once

#include <cstddef>
#include <cstdint>

#include "proteus/ModMatrix.h"

namespace proteus {

struct LayerParams;   // PresetParams.h
struct CordParams;    // PresetParams.h

/// The hardware's preset-level cords: "12 more cords per preset", stored in a 12-slot record
/// (2,094 presets) or a 16-slot one (5,237). Slots 9..15 are patched in 0 of 7,331 presets.
///
/// Nothing compiles these yet, and they must NOT be compiled with the layer tier's code map —
/// see the note above. They are here so the count is written down next to the layer one.
inline constexpr std::size_t kPresetCordCount = 12;

/// How well a code's meaning is established. The grades are the project's existing vocabulary
/// from `PresetParams.h` and `docs/12`, with `Unknown` promoted from a comment to a value the
/// engine can branch on.
enum class CordEvidence : std::uint8_t {
    /// No established meaning. Routes nothing and is counted.
    Unknown = 0,
    /// A measured corpus-wide result whose interpretation rests on the manual's own wording or
    /// on a preset's own controller labels. Routes.
    Measured,
    /// A measured corpus-wide result that a falsifiable prediction confirms, with the exception
    /// rate stated. Routes.
    Proven,
};

/// What a stored source byte means.
[[nodiscard]] ModSource    cordSourceForCode(std::uint8_t code) noexcept;
[[nodiscard]] CordEvidence cordSourceEvidence(std::uint8_t code) noexcept;

/// What a stored destination byte means.
[[nodiscard]] ModDest      cordDestForCode(std::uint8_t code) noexcept;
[[nodiscard]] CordEvidence cordDestEvidence(std::uint8_t code) noexcept;

/// True when BOTH ends of a cord resolve, which is what it takes to route one.
[[nodiscard]] bool isRoutableCord(std::uint8_t sourceCode, std::uint8_t destCode) noexcept;

/// How many distinct source and destination codes have a meaning. Exposed so a test can assert
/// the table has not silently grown a guess, and so the UI can report coverage honestly.
[[nodiscard]] std::size_t knownSourceCodeCount() noexcept;
[[nodiscard]] std::size_t knownDestCodeCount() noexcept;

/// Turns a layer's 36 stored cords into a compiled `LayerCords`.
///
/// Runs at load. Cords whose source or destination has no established meaning are dropped and
/// counted in `out.unresolved`; cords with a zero amount are KEPT, because a factory layer
/// routinely stores a real routing at amount 0.00 for a `Cord N Amount` cord to drive (see
/// `ModMatrix::resolveCordAmounts`). The amount is divided by `kCordAmountFullScale` and clamped
/// to ±1, so a corrupt amount cannot reach the audio thread.
void compileCords(const LayerParams& layer, LayerCords& out) noexcept;

/// The same, for an arbitrary array of stored cords.
///
/// LAYER-TIER CODES ONLY. Handed a preset's cords it resolves none of them, because the preset
/// tier numbers its destinations differently (see the note above). That is the right answer while
/// the preset tier is undecoded, and a test pins it so the two tiers cannot be quietly merged.
void compileCords(const CordParams* cords, std::size_t count, LayerCords& out) noexcept;

}  // namespace proteus
