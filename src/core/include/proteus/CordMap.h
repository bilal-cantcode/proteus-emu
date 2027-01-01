// CordMap.h — from the byte a preset stores to a named modulation source or destination.
//
// THE NUMBERS COME FROM E-MU'S PUBLISHED SPECIFICATION, "Proteus Family MIDI SysEx Specification",
// section "Preset Layer PatchCords Edit Parameters". This file used to carry a long statistical
// argument for a partial table; that argument is in git history and docs/13. It got the envelopes,
// velocity and the amplifier right, had Pitch Wheel, Mod Wheel and Pressure in the wrong order, had
// the knobs off by two, and dropped about half of every preset's cords, among them MIDI A into
// Filter Frequency, which is what opens the filter on tens of thousands of layers.
//
// A code that is in neither table answers `Off`, and `LayerCords::unresolved` counts it.
//
// THE PRESET TIER IS A DIFFERENT CODE SPACE. These tables are for the 24 layer cords only.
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
