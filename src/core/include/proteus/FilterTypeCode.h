// FilterTypeCode.h — the filter type code a preset stores, and the honest half of what it means.
//
// ---------------------------------------------------------------------------------------------
// WHAT THIS FILE IS FOR
// ---------------------------------------------------------------------------------------------
// `E5Fl+4` holds one byte per layer. `docs/07-filter-types.md` names 50 filters. The byte is NOT
// an index into that list: ADR 0003 measured **54 distinct codes running to 163** across all
// 104,329 layers, with code 127 alone accounting for half the corpus. So there are two separate
// jobs, and this file does one of them and refuses to fake the other:
//
//   1. CARRY THE CODE. A preset's filter selection must survive load, playback and save without
//      being reinterpreted. That needs no ground truth and is done here.
//
//   2. NAME THE CODE. Turning a code into "MegaSweepz" needs a unit. ADR 0003: "a wrong table
//      silently selects the wrong filter across 11,904 presets, which is worse than selecting
//      none — it would be heard as 'the emulation is off' rather than seen as a bug." So the
//      lookup below is ALLOWED TO ANSWER "UNKNOWN", and for 53 of the 54 codes it does.
//
// The one code whose meaning is settled is 127: 51,648 of 104,329 layers, the single isolated
// code in its group, and the engine's own bypass is bit-exact (Voice.h). `isBypassCode` is
// therefore a real answer and `modelIndex` is 0 for it, which is the voice filter's "no filter".
//
// ---------------------------------------------------------------------------------------------
// WHAT WOULD CLOSE IT
// ---------------------------------------------------------------------------------------------
// Proteus VX loads these same banks and prints the filter name per preset. Read the name for one
// preset per distinct code — 54 presets, picked from `kFilterTypeCodeCensus` below, which is
// ordered so the commonest codes come first — and fill in `kKnownNames`. Nothing else in the
// engine changes: `filterTypeForCode` starts answering `known == true` and the UI stops printing
// "Unknown". Until then the structure noted in ADR 0003 (groups of 11, 9 and 33 under the top two
// bits, matching docs/07's 11 six-pole and 33 twelve-pole counts) is written down and NOT acted
// on, because it does not close and a near-miss is indistinguishable from a hit by ear.
//
// Real-time contract (docs/11): everything here is constexpr or a bounded scan over 54 entries,
// nothing allocates, nothing throws. `describeFilterTypeCode` writes into the caller's buffer
// precisely so that naming a code never needs a std::string on a thread that cannot have one.
#pragma once

#include <cstddef>
#include <cstdint>

namespace proteus {

/// The hardware's "no filter". PROVEN to be the most common code in the corpus (51,648 of
/// 104,329 layers) and the only code in its group's position; INFERRED that the hardware calls
/// it bypass rather than a 51st filter type. Mirrors `FilterParams::kFilterBypassCode`.
inline constexpr std::uint8_t kFilterBypassCode = 127;

/// Number of filter types `docs/07-filter-types.md` names. The voice filter numbers its models
/// 1..50 in that order, with 0 meaning no filter.
inline constexpr int kFilterTypeNameCount = 50;

/// What a stored code resolves to.
///
/// `known == false` is a legitimate, expected answer and callers must handle it: it means "this
/// is a real filter in the hardware and we do not yet know which one". It is NOT an error and not
/// a corrupt preset. A voice handed an unknown code plays unfiltered, which is the conservative
/// failure — audibly wrong in a way a player can describe ("this preset has no filter") rather
/// than subtly wrong in a way nobody can diagnose.
struct FilterTypeInfo {
    /// True when `modelIndex` and `name` mean something. False for the 53 unresolved codes.
    bool        known{false};
    /// True only for `kFilterBypassCode`. `known` is also true in that case.
    bool        bypass{false};
    /// 1..50 as docs/07 and the voice filter number the types; 0 for bypass and for unknown.
    int         modelIndex{0};
    /// The hardware's own name, or nullptr when unknown. Never a guess.
    const char* name{nullptr};
    /// How many of the corpus's 104,329 layers store this code; 0 for a code that never occurs.
    std::uint32_t corpusLayers{0};
};

/// Resolves one stored code. Total: every one of the 256 byte values gets an answer.
[[nodiscard]] FilterTypeInfo filterTypeForCode(std::uint8_t code) noexcept;

/// Shorthand for the one code whose meaning is settled.
[[nodiscard]] inline constexpr bool isFilterBypassCode(std::uint8_t code) noexcept {
    return code == kFilterBypassCode;
}

/// True when `filterTypeForCode(code).known`. A code the corpus never contains is also unknown.
[[nodiscard]] bool isKnownFilterTypeCode(std::uint8_t code) noexcept;

/// Writes a human-readable name for any code into `buf` and returns `buf`, never nullptr and
/// always NUL-terminated. "Bypass" for 127, the hardware name once one is known, and
/// "Unknown (code 131)" otherwise — the code is in the text on purpose, so a player reporting
/// "this one sounds wrong" hands back the number that identifies it.
///
/// Takes a buffer rather than returning a std::string so that a UI repaint, an inspector dump
/// and a diagnostic on a real-time-adjacent thread can all use the same function. 32 bytes is
/// always enough.
const char* describeFilterTypeCode(std::uint8_t code, char* buf, std::size_t size) noexcept;

inline constexpr std::size_t kFilterTypeNameBufferSize = 32;

/// One row of the corpus census: a code and the number of layers that store it.
struct FilterTypeCodeCount {
    std::uint8_t  code{0};
    std::uint32_t layers{0};
};

/// Every distinct code the corpus contains, commonest first. 54 entries, 104,329 layers in total.
/// Measured over all 17 banks in `banks/exb` and recorded in `docs/12-preset-parameters.md` §6;
/// it is here as well so a test can assert the reader and the document still agree, and so the
/// session that gets a unit has the work list in commonness order.
[[nodiscard]] const FilterTypeCodeCount* filterTypeCodeCensus(std::size_t& count) noexcept;

/// Layers in the corpus the census accounts for. A reader that disagrees with this has found
/// either a new bank or a bug.
inline constexpr std::uint32_t kFilterTypeCensusLayers = 104329;
inline constexpr std::size_t   kFilterTypeCensusCodes  = 54;

}  // namespace proteus
