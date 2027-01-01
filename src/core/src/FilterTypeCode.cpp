#include "proteus/FilterTypeCode.h"

#include <array>
#include <cstdio>
#include <cstring>

namespace proteus {
namespace {

/// The census from `docs/12-preset-parameters.md` §6, sorted by layer count descending so that
/// whoever closes the mapping against a unit works the codes in the order that buys the most
/// presets per lookup. The first five codes alone cover 96,236 of 104,329 layers.
constexpr FilterTypeCodeCount kCensus[] = {
    { 127, 51648 }, {   0, 23160 }, {   1, 18658 }, {  18,  1371 }, {   2,  1122 },
    {   9,   717 }, {   8,   694 }, {  33,   685 }, {  66,   557 }, { 133,   527 },
    {  65,   469 }, {  17,   423 }, { 131,   410 }, {  72,   361 }, {  32,   339 },
    {  64,   333 }, {  34,   311 }, {  16,   298 }, { 148,   295 }, { 134,   242 },
    { 132,   209 }, { 137,   195 }, { 151,   165 }, {  81,   163 }, {  80,   136 },
    { 146,   115 }, { 135,    89 }, { 142,    74 }, { 152,    67 }, { 136,    49 },
    { 161,    46 }, { 162,    46 }, { 143,    38 }, { 160,    38 }, { 158,    31 },
    { 144,    30 }, { 159,    28 }, { 139,    25 }, { 156,    25 }, { 153,    20 },
    { 150,    15 }, { 140,    13 }, { 154,    13 }, { 138,    11 }, { 149,    11 },
    { 157,    10 }, { 163,     9 }, { 147,     8 }, { 145,     7 }, { 104,     6 },
    { 155,     6 }, { 141,     5 }, {  97,     4 }, {  96,     2 },
};

static_assert(sizeof(kCensus) / sizeof(kCensus[0]) == kFilterTypeCensusCodes,
              "census table must hold every code ADR 0003 measured");

/// Names and model indices, indexed by stored code.
///
/// THE GROUP STRUCTURE IS MEASURED. THE ROWS BELOW ARE ONLY THE ONES IT PINS.
///
/// The stored byte decomposes as `(class << 3) | index`, and unlike ADR 0003 §1's split this one
/// predicts which codes are ABSENT. Five predictions, all confirmed over all 104,329 layers:
/// no codes 3..7 (LPF has exactly three non-12-pole members), no code 10 (HPF has two; docs/07
/// lists no 6-pole HPF), no codes 19..23 (BPF has three), no codes 35..39 (EQ+ has three), and
/// NO CLASS AT ALL in 40..47, because EQ- has ZERO non-12-pole members so the whole group should
/// be missing rather than short. Separately, codes 131..163 are exactly 33 contiguous codes and
/// docs/07 independently counts exactly 33 twelve-pole filters, so that block maps to them in
/// docs/07 order.
///
/// A ROW EXISTS HERE ONLY WHERE BOTH HALVES HOLD: the group structure pins the class, AND the
/// model it lands on has designed frames. Sixteen codes clear both. They carry 48,729 layers,
/// which with bypass's 51,648 is 96.2% of the corpus. The other 53 codes stay out: a code whose
/// class is pinned but whose model is still `Unimplemented` would select a filter with no frames,
/// and a code in an unpinned group would be a guess. Both are worse than playing unfiltered.
///
/// WHY THIS IS SAFE TO SWITCH ON NOW, HAVING BEEN REVERTED ONCE. The revert happened because
/// routing these codes made one factory preset 26x quieter: the median stored `frequency01` for
/// code 0 is 0.000 and a live filter at 0 is shut. That is not a mapping error and it is not a
/// Freq-axis error either -- `reference/manuals/xl7.txt:19094` says plainly that winding Freq
/// down means "the sound completely disappears". Freq 0 IS shut on the hardware. Those layers
/// sound because the FILTER ENVELOPE opens them: per the manual at 13684 the filter envelope
/// "must be patched to the Filter Frequency using a PatchCord", and that cord is preset data.
/// `Voice::start` installs the preset's cords (`mod_.noteOn(lane, program.cords)`) and
/// `updateModulation` adds `modv(l, ModDest::FilterFreq)` to the lane's base Freq. That path was
/// not carrying the preset's own Freq when the 26x measurement was taken, because this table was
/// empty and so the `type.known` latch below never fired. The two land together or not at all.
struct CodeRow {
    std::uint8_t code;
    std::uint8_t model;   // 1..50 as docs/07 numbers them; every one here has designed frames
    const char*  name;    // the hardware's own name, never a guess
};

constexpr CodeRow kRows[] = {
    // class 0 -- LPF, non-12-pole. Group size 3, codes 3..7 absent as predicted.
    {   0,  1, "Smooth"      },  // 2-pole LPF   23,160 layers
    {   1,  2, "Classic"     },  // 4-pole LPF   18,658
    {   2,  3, "Steeper"     },  // 6-pole LPF    1,122
    // class 1 -- HPF, non-12-pole. Group size 2, code 10 absent as predicted.
    {   8,  9, "Shallow"     },  // 2-pole HPF      694
    {   9, 10, "Deeper"      },  // 4-pole HPF      717
    // class 2 -- BPF, non-12-pole. Group size 3, codes 19..23 absent as predicted.
    {  16, 11, "Band-pass1"  },  // 2-pole BPF      298
    {  17, 12, "Band-pass2"  },  // 4-pole BPF      423
    {  18, 13, "ContraBand"  },  // 6-pole BPF    1,371
    // class 8 -- VOW, non-12-pole. Two members in docs/07; the group's third code (66) is left
    // out because it would have to be 27 MultiQVox, which has no frames.
    {  64, 25, "AahAyEeh"    },  // 6-pole VOW      333
    {  65, 26, "Ooh-To-Aah"  },  // 6-pole VOW      469
    // 131..163 -- the 33 twelve-pole filters in docs/07 order. Only those with frames appear.
    { 131,  4, "MegaSweepz"  },  // 12-pole LPF     410
    { 132,  5, "EarlyRizer"  },  // 12-pole LPF     209
    { 133,  6, "Millennium"  },  // 12-pole LPF     527
    { 134,  7, "KlubKlassik" },  // 12-pole LPF     242
    { 135,  8, "BassBox-303" },  // 12-pole LPF      89
    { 145, 28, "Ooh-To-Eee"  },  // 12-pole VOW       7   (15th of the 33)
};

/// 256 slots, built from `kRows` at compile time, so resolving one code stays a single indexed
/// read on the audio thread and adding a row cannot shift a neighbour.
constexpr std::array<const char*, 256> makeNames() {
    std::array<const char*, 256> a{};
    for (const auto& r : kRows) a[r.code] = r.name;
    return a;
}
constexpr std::array<int, 256> makeModels() {
    std::array<int, 256> a{};
    for (const auto& r : kRows) a[r.code] = r.model;
    return a;
}

constexpr auto kKnownNames      = makeNames();
constexpr auto kKnownModelIndex = makeModels();

/// The one name that is not derived from the group structure at all. See `kFilterBypassCode`.
constexpr const char* kBypassName = "Bypass";


std::uint32_t censusLayersFor(std::uint8_t code) noexcept {
    for (const auto& row : kCensus)
        if (row.code == code) return row.layers;
    return 0;
}

}  // namespace

FilterTypeInfo filterTypeForCode(std::uint8_t code) noexcept {
    FilterTypeInfo info{};
    info.bypass       = isFilterBypassCode(code);
    info.name         = info.bypass ? kBypassName : kKnownNames[code];
    info.known        = info.name != nullptr;
    info.modelIndex   = info.known ? kKnownModelIndex[code] : 0;
    info.corpusLayers = censusLayersFor(code);
    return info;
}

bool isKnownFilterTypeCode(std::uint8_t code) noexcept {
    return isFilterBypassCode(code) || kKnownNames[code] != nullptr;
}

const char* describeFilterTypeCode(std::uint8_t code, char* buf, std::size_t size) noexcept {
    if (buf == nullptr || size == 0) return "";
    const char* known = isFilterBypassCode(code) ? kBypassName : kKnownNames[code];
    if (known != nullptr) {
        // std::strncpy would not terminate on a truncating copy; this always does.
        std::size_t i = 0;
        for (; i + 1 < size && known[i] != '\0'; ++i) buf[i] = known[i];
        buf[i] = '\0';
        return buf;
    }
    // snprintf always terminates and never writes past `size`. No allocation on any platform we
    // ship: the format has one integer conversion and no floating point.
    std::snprintf(buf, size, "Unknown (code %u)", static_cast<unsigned>(code));
    return buf;
}

const FilterTypeCodeCount* filterTypeCodeCensus(std::size_t& count) noexcept {
    count = kFilterTypeCensusCodes;
    return kCensus;
}

}  // namespace proteus
