#include "proteus/CordMap.h"

#include "proteus/PresetParams.h"

namespace proteus {
namespace {

/// Five mappings route. Every other code answers `Off` and is counted. See CordMap.h for the
/// measurement behind each one and for the much longer list of codes that are deliberately NOT
/// here despite looking promising.
///
/// The tables are 256 entries so that adding a mapping is a one-line edit at the index that
/// equals the code — the same shape, and for the same reason, as `FilterTypeCode.cpp`.

constexpr std::uint8_t kControllerCodeBase = 32;   ///< MIDI A
constexpr std::uint8_t kControllerCodeLast = 47;   ///< MIDI P
constexpr std::uint8_t kCordAmountCodeBase = 168;  ///< Cord 1 Amount
constexpr std::uint8_t kCordAmountCodeLast = 191;  ///< Cord 24 Amount
constexpr std::uint8_t kVelocityCode       = 12;
constexpr std::uint8_t kAmpVolumeCode      = 64;
constexpr std::uint8_t kFilterFreqCode     = 56;

}  // namespace

ModSource cordSourceForCode(std::uint8_t code) noexcept {
    if (code == 0) return ModSource::Off;
    if (code == kVelocityCode) return ModSource::VelocityLess;
    if (code >= kControllerCodeBase && code <= kControllerCodeLast)
        return realtimeControllerSource(code - kControllerCodeBase);
    return ModSource::Off;
}

CordEvidence cordSourceEvidence(std::uint8_t code) noexcept {
    if (code == 0) return CordEvidence::Proven;  // the all-zero default record
    if (code >= kControllerCodeBase && code <= kControllerCodeLast) return CordEvidence::Proven;
    if (code == kVelocityCode) return CordEvidence::Measured;
    return CordEvidence::Unknown;
}

ModDest cordDestForCode(std::uint8_t code) noexcept {
    if (code == 0) return ModDest::Off;
    if (code == kAmpVolumeCode) return ModDest::AmpVolume;
    if (code == kFilterFreqCode) return ModDest::FilterFreq;
    if (code >= kCordAmountCodeBase && code <= kCordAmountCodeLast)
        return cordAmountDest(code - kCordAmountCodeBase + 1);
    return ModDest::Off;
}

CordEvidence cordDestEvidence(std::uint8_t code) noexcept {
    if (code == 0) return CordEvidence::Proven;
    if (code >= kCordAmountCodeBase && code <= kCordAmountCodeLast) return CordEvidence::Proven;
    if (code == kAmpVolumeCode || code == kFilterFreqCode) return CordEvidence::Measured;
    return CordEvidence::Unknown;
}

bool isRoutableCord(std::uint8_t sourceCode, std::uint8_t destCode) noexcept {
    return cordSourceForCode(sourceCode) != ModSource::Off
        && cordDestForCode(destCode) != ModDest::Off;
}

std::size_t knownSourceCodeCount() noexcept {
    std::size_t n = 0;
    for (int code = 0; code < 256; ++code)
        if (cordSourceForCode(static_cast<std::uint8_t>(code)) != ModSource::Off) ++n;
    return n;
}

std::size_t knownDestCodeCount() noexcept {
    std::size_t n = 0;
    for (int code = 0; code < 256; ++code)
        if (cordDestForCode(static_cast<std::uint8_t>(code)) != ModDest::Off) ++n;
    return n;
}

void compileCords(const CordParams* cords, std::size_t count, LayerCords& out) noexcept {
    out = LayerCords{};
    if (cords == nullptr) return;

    const std::size_t n = count < kMaxCords ? count : kMaxCords;
    for (std::size_t i = 0; i < n; ++i) {
        const CordParams& in = cords[i];

        // An all-zero slot is "no cord", not an unresolved one. 36 slots are stored per layer and
        // at least twelve of them are empty in every layer, so counting those as unresolved would
        // make every preset look two-thirds broken.
        if (in.source == 0 && in.destination == 0 && in.amount == 0.0f) {
            // Still occupies slot i: `Cord N Amount` indexes SLOTS, so the list must stay dense
            // in slot order or cord 7's amount cord would point at cord 6.
            out.cord[i] = ModCord{};
            if (i + 1 > out.count) out.count = i + 1;
            continue;
        }

        const ModSource src = cordSourceForCode(in.source);
        const ModDest   dst = cordDestForCode(in.destination);
        if (src == ModSource::Off || dst == ModDest::Off) {
            ++out.unresolved;
            out.cord[i] = ModCord{};
            if (i + 1 > out.count) out.count = i + 1;
            continue;
        }

        // Amount is kept even when it is zero: a factory layer routinely stores a real routing at
        // 0.00 for a `Cord N Amount` cord to drive. Clamped so a corrupt float cannot reach the
        // audio thread; the parser already clamps to +-100, this is the second line.
        float amount01 = in.amount / kCordAmountFullScale;
        if (!(amount01 >= -1.0f)) amount01 = -1.0f;   // also catches NaN
        if (amount01 > 1.0f) amount01 = 1.0f;

        out.cord[i].source   = src;
        out.cord[i].dest     = dst;
        out.cord[i].amount01 = amount01;
        if (i + 1 > out.count) out.count = i + 1;
    }
}

void compileCords(const LayerParams& layer, LayerCords& out) noexcept {
    compileCords(layer.cord, kLayerCordCount, out);
}

}  // namespace proteus
