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
/// TRANSCRIBED FROM E-MU'S OWN TABLE: "Proteus Family MIDI SysEx Specification", section
/// "Filter Types", parameter LAYER_FILT_TYPE (id 1537). All fifty filters are listed there with
/// their numbers, so nothing below is inferred. An earlier version of this table was derived from
/// the shape of the code groups and was wrong in most rows, including codes 0 and 1.
struct CodeRow {
    std::uint8_t code;
    std::uint8_t model;   // 1..50 as docs/07 numbers them
    const char*  name;    // the hardware's own name
};

constexpr CodeRow kRows[] = {
    {   0,  2, "Classic" },
    {   1,  1, "Smooth" },
    {   2,  3, "Steeper" },
    {   8,  9, "Shallow" },
    {   9, 10, "Deeper" },
    {  16, 11, "Band-pass1" },
    {  17, 12, "Band-pass2" },
    {  18, 13, "ContraBand" },
    {  32, 14, "Swept1oct" },
    {  33, 15, "Swept2>1oct" },
    {  34, 16, "Swept3>1oct" },
    {  64, 33, "PhazeShift1" },
    {  65, 34, "PhazeShift2" },
    {  66, 49, "BlissBatz" },
    {  72, 37, "FlangerLite" },
    {  80, 25, "Aah-Ay-Eeh" },
    {  81, 26, "Ooh-To-Aah" },
    { 131, 18, "AceOfBass" },
    { 132,  4, "MegaSweepz" },
    { 133,  5, "EarlyRizer" },
    { 134,  6, "Millennium" },
    { 135, 40, "MeatyGizmo" },
    { 136,  7, "KlubKlassik" },
    { 137,  8, "BassBox-303" },
    { 138, 48, "FuzziFace" },
    { 139, 41, "DeadRinger" },
    { 140, 19, "TB-OrNot-TB" },
    { 141, 28, "Ooh-To-Eee" },
    { 142, 20, "BolandBass" },
    { 143, 27, "MultiQVox" },
    { 144, 29, "TalkingHedz" },
    { 145, 42, "ZoomPeaks" },
    { 146, 17, "DJAlkaline" },
    { 147, 21, "BassTracer" },
    { 148, 22, "RogueHertz" },
    { 149, 23, "RazorBlades" },
    { 150, 24, "RadioCraze" },
    { 151, 30, "Eeh-To-Aah" },
    { 152, 31, "UbuOrator" },
    { 153, 32, "DeepBouche" },
    { 154, 35, "FreakShifta" },
    { 155, 36, "CruzPusher" },
    { 156, 38, "AngelzHairz" },
    { 157, 39, "DreamWeava" },
    { 158, 43, "AcidRavage" },
    { 159, 44, "BassOMatic" },
    { 160, 45, "LucifersQ" },
    { 161, 46, "ToothComb" },
    { 162, 47, "EarBender" },
    { 163, 50, "KlangKling" },
    // NOT IN THE PROTEUS TABLE. Twelve layers of the corpus use 96, 97 and 104, which the Emulator
    // (EOS) has as its programmable dual-EQ and peak/shelf morphs and the Proteus does not have.
    // Played with the nearest filter we have rather than with none.
    {  96, 15, "Dual EQ (approx)" },
    {  97, 17, "EQ+Lowpass (approx)" },
    { 104, 14, "Peak/Shelf (approx)" },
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
    // A code no document lists still means "there is a filter here": play the plainest one.
    info.modelIndex   = info.known ? kKnownModelIndex[code] : 2;   // Classic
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
