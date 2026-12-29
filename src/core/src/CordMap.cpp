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

// ---------------------------------------------------------------------------------------------
// The 8-aligned block structure
// ---------------------------------------------------------------------------------------------
// Both code spaces are laid out as 8-aligned blocks, one per MODULE, in the manual's printed
// order, with the surplus codes in each block unused. That is not fitted to the data: counting
// the destination list's groups puts "Cord 1-24 Amount" at block 21, and 8 * 21 == 168, which
// is where §1.1 independently PROVED it is. The same arithmetic lands Filter on 56 and Amp on
// 64, which is where the two measured destinations already were.
//
// Everything added below is a code whose block position the manual's own list predicts AND
// whose behaviour in the corpus agrees. Where the two manuals disagree about the list's order,
// the codes are deliberately left unmapped -- see CordMap.h for that list.

/// Source block 1: Key(+,±), Velocity(+,±,<), Release Velocity, Gate. Seven entries, seven
/// consecutive codes, and code 15 is unused in all 104,329 layers. BOTH manuals print these
/// seven in this order, so the mapping does not depend on choosing between them. The proven
/// velocity code 12 is the third of the velocity triple, which is what fixes the block's origin.
constexpr std::uint8_t kKeyCodeBase = 8;   ///< Key +, Key ±

/// Source block 2: Pressure, Pitch Wheel, Mod Wheel, Pedal. Only these FOUR are mapped. Codes
/// 20, 21 and 22 follow them and are heavily used, but the XL-7 manual prints MIDI Volume, MIDI
/// Pan and MIDI Expression there while the Proteus 2000 manual prints MIDI A-L, and nothing in
/// the corpus chooses between the two. Guessing would mis-route 195,448 cords.
constexpr std::uint8_t kPerfCodeBase = 16;  ///< Pressure

/// Source blocks 9, 10 and 11: the three envelopes as sources, each as a (+, ±, <) triple, in
/// the slot order PresetParams proves -- Volume, Filter, Auxiliary. Three consecutive blocks,
/// each using exactly offsets 0, 1 and 2 and nothing else.
constexpr std::uint8_t kVolEnvSourceBase = 72;
constexpr std::uint8_t kFilEnvSourceBase = 80;
constexpr std::uint8_t kAuxEnvSourceBase = 88;

/// Destination block 7, second entry. Both manuals print Filter Resonance immediately after
/// Filter Frequency, and 56 is measured.
constexpr std::uint8_t kFilterResCode = 57;

/// Destination block 8: Amp Volume, Amp Pan, Real-time Crossfade -- three entries in this order
/// in both manuals, three consecutive codes, with 64 already measured.
constexpr std::uint8_t kAmpPanCode   = 65;
constexpr std::uint8_t kAmpXfadeCode = 66;

}  // namespace

/// Offset within an envelope's source block: 0 is "+", 1 is "±", 2 is "<". `ModSource` holds the
/// three contiguously and in that order, so one helper serves all three envelopes.
ModSource envelopeSource(ModSource plusForm, std::uint8_t offset) noexcept {
    if (offset > 2) return ModSource::Off;
    return static_cast<ModSource>(static_cast<int>(plusForm) + offset);
}

ModSource cordSourceForCode(std::uint8_t code) noexcept {
    if (code == 0) return ModSource::Off;

    // Block 1: Key, Velocity, Release Velocity, Gate.
    if (code >= kKeyCodeBase && code < kKeyCodeBase + 7) {
        switch (code - kKeyCodeBase) {
            case 0: return ModSource::KeyPlus;
            case 1: return ModSource::KeyBipolar;
            case 2: return ModSource::VelocityPlus;
            case 3: return ModSource::VelocityBipolar;
            case 4: return ModSource::VelocityLess;   // == kVelocityCode, measured
            case 5: return ModSource::ReleaseVelocity;
            default: return ModSource::Gate;
        }
    }

    // Block 2, first four only. 20, 21 and 22 are deliberately NOT mapped.
    if (code >= kPerfCodeBase && code < kPerfCodeBase + 4) {
        switch (code - kPerfCodeBase) {
            case 0: return ModSource::Pressure;
            case 1: return ModSource::PitchWheel;
            case 2: return ModSource::ModWheel;
            default: return ModSource::Pedal;
        }
    }

    if (code >= kControllerCodeBase && code <= kControllerCodeLast)
        return realtimeControllerSource(code - kControllerCodeBase);

    // Blocks 9, 10, 11: the three envelopes, each a (+, ±, <) triple.
    if (code >= kVolEnvSourceBase && code < kVolEnvSourceBase + 3)
        return envelopeSource(ModSource::VolEnvPlus, code - kVolEnvSourceBase);
    if (code >= kFilEnvSourceBase && code < kFilEnvSourceBase + 3)
        return envelopeSource(ModSource::FilEnvPlus, code - kFilEnvSourceBase);
    if (code >= kAuxEnvSourceBase && code < kAuxEnvSourceBase + 3)
        return envelopeSource(ModSource::AuxEnvPlus, code - kAuxEnvSourceBase);

    return ModSource::Off;
}

CordEvidence cordSourceEvidence(std::uint8_t code) noexcept {
    if (code == 0) return CordEvidence::Proven;  // the all-zero default record
    if (code >= kControllerCodeBase && code <= kControllerCodeLast) return CordEvidence::Proven;
    if (code == kVelocityCode) return CordEvidence::Measured;
    if (cordSourceForCode(code) != ModSource::Off) return CordEvidence::Measured;
    return CordEvidence::Unknown;
}

ModDest cordDestForCode(std::uint8_t code) noexcept {
    if (code == 0) return ModDest::Off;
    if (code == kAmpVolumeCode) return ModDest::AmpVolume;
    if (code == kFilterFreqCode) return ModDest::FilterFreq;
    if (code == kFilterResCode) return ModDest::FilterRes;
    if (code == kAmpPanCode) return ModDest::AmpPan;
    if (code == kAmpXfadeCode) return ModDest::RealtimeCrossfade;
    if (code >= kCordAmountCodeBase && code <= kCordAmountCodeLast)
        return cordAmountDest(code - kCordAmountCodeBase + 1);
    return ModDest::Off;
}

CordEvidence cordDestEvidence(std::uint8_t code) noexcept {
    if (code == 0) return CordEvidence::Proven;
    if (code >= kCordAmountCodeBase && code <= kCordAmountCodeLast) return CordEvidence::Proven;
    if (code == kAmpVolumeCode || code == kFilterFreqCode) return CordEvidence::Measured;
    if (cordDestForCode(code) != ModDest::Off) return CordEvidence::Measured;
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
