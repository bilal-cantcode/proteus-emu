#include "proteus/FilterTypeCode.h"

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

/// Names, indexed by stored code. EVERY ENTRY IS nullptr, AND THAT IS THE POINT.
///
/// This is the table a unit fills in: 256 slots so that resolving one code is a one-line edit at
/// the index that equals the code, with no risk of shifting a neighbour — the exact failure ADR
/// 0003 refused to risk. Bypass is handled separately below rather than written in here, so that
/// "this table is still empty" stays literally true and greppable.
///
/// Do not populate a row from the structural argument in ADR 0003 §1. It matches docs/07 on two
/// of its three groups and does not close on the third, and a filter that is one row out is heard
/// as "the emulation is off", not seen as a bug.
constexpr const char* kKnownNames[256] = {};

/// The one name that is not a guess. See `kFilterBypassCode`.
constexpr const char* kBypassName = "Bypass";

/// Model index per code: which of the voice filter's 1..50 models a code selects. 0 everywhere,
/// because 0 is the filter's own "no filter" and no code's model is established. A row here is
/// only ever filled in together with the matching row of `kKnownNames`, and bypass stays 0 —
/// that one is not a gap, it is the answer.
constexpr int kKnownModelIndex[256] = {};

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
