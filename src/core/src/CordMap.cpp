#include "proteus/CordMap.h"

#include "proteus/PresetParams.h"

#include <array>

namespace proteus {
namespace {

// THE NUMBERS ARE E-MU'S OWN. "Proteus Family MIDI SysEx Specification", section "Preset Layer
// PatchCords Edit Parameters", prints every source and destination with its number ("They are
// grouped, and not numbered in a linear fashion"). The EOS 4.0 SysEx specification prints the same
// numbers for the entries the two instruments share. Codes 44..47 are the one extension: the XL-7
// has sixteen knobs where the specification stops at MIDI L, and they follow on.
struct SourceRow { std::uint8_t code; ModSource source; };
struct DestRow   { std::uint8_t code; ModDest dest; };

constexpr SourceRow kSources[] = {
    { 4, ModSource::CrossfadeRandom },
    { 8, ModSource::KeyPlus },        { 9, ModSource::KeyBipolar },
    { 10, ModSource::VelocityPlus },  { 11, ModSource::VelocityBipolar },
    { 12, ModSource::VelocityLess },  { 13, ModSource::ReleaseVelocity }, { 14, ModSource::Gate },
    { 16, ModSource::PitchWheel },    { 17, ModSource::ModWheel },
    { 18, ModSource::Pressure },      { 19, ModSource::Pedal },
    { 20, ModSource::MidiA },         { 21, ModSource::MidiB },
    { 22, ModSource::FootSwitch1 },   { 23, ModSource::FootSwitch2 },
    { 24, ModSource::FootSwitchFlipFlop1 }, { 25, ModSource::FootSwitchFlipFlop2 },
    { 26, ModSource::MidiVolume },    { 27, ModSource::MidiPan },
    { 32, ModSource::MidiC }, { 33, ModSource::MidiD }, { 34, ModSource::MidiE },
    { 35, ModSource::MidiF }, { 36, ModSource::MidiG }, { 37, ModSource::MidiH },
    { 38, ModSource::FootSwitch3 },   { 39, ModSource::FootSwitchFlipFlop3 },
    { 40, ModSource::MidiI }, { 41, ModSource::MidiJ }, { 42, ModSource::MidiK },
    { 43, ModSource::MidiL }, { 44, ModSource::MidiM }, { 45, ModSource::MidiN },
    { 46, ModSource::MidiO }, { 47, ModSource::MidiP },
    { 48, ModSource::KeyGlide },
    { 72, ModSource::VolEnvPlus }, { 73, ModSource::VolEnvBipolar }, { 74, ModSource::VolEnvLess },
    { 80, ModSource::FilEnvPlus }, { 81, ModSource::FilEnvBipolar }, { 82, ModSource::FilEnvLess },
    { 88, ModSource::AuxEnvPlus }, { 89, ModSource::AuxEnvBipolar }, { 90, ModSource::AuxEnvLess },
    // The bipolar form comes FIRST for the LFOs, unlike every other source.
    { 96, ModSource::Lfo1Bipolar },   { 97, ModSource::Lfo1Plus },
    { 98, ModSource::White },         { 99, ModSource::Pink },
    { 100, ModSource::KeyRandom1 },   { 101, ModSource::KeyRandom2 },
    { 104, ModSource::Lfo2Bipolar },  { 105, ModSource::Lfo2Plus },
    { 106, ModSource::Lag0Sum },      { 107, ModSource::Lag0 },
    { 108, ModSource::Lag1Sum },      { 109, ModSource::Lag1 },
    { 128, ModSource::PresetLagOut }, { 129, ModSource::PresetRampOut },
    { 144, ModSource::ClockDoubleWhole }, { 145, ModSource::ClockWhole },
    { 146, ModSource::ClockHalf },    { 147, ModSource::ClockQuarter },
    { 148, ModSource::ClockEighth },  { 149, ModSource::ClockSixteenth },
    { 150, ModSource::ClockOctalWhole }, { 151, ModSource::ClockQuadWhole },
    { 160, ModSource::DC },           { 161, ModSource::SummingAmp },
    { 162, ModSource::ProcSwitch },   { 163, ModSource::ProcAbsoluteValue },
    { 164, ModSource::ProcDiode },    { 165, ModSource::ProcFlipFlop },
    { 166, ModSource::ProcQuantizer },{ 167, ModSource::ProcGain4x },
};

constexpr DestRow kDests[] = {
    { 8, ModDest::KeySustain },
    { 47, ModDest::FinePitch }, { 48, ModDest::Pitch }, { 49, ModDest::Glide },
    { 50, ModDest::ChorusAmount },   // 51, chorus position ITD, has no destination here
    { 52, ModDest::SampleStart }, { 53, ModDest::SampleLoop }, { 54, ModDest::SampleRetrigger },
    { 56, ModDest::FilterFreq },  { 57, ModDest::FilterRes },
    { 64, ModDest::AmpVolume },   { 65, ModDest::AmpPan }, { 66, ModDest::RealtimeCrossfade },
    { 72, ModDest::VolEnvRates }, { 73, ModDest::VolEnvAttack },
    { 74, ModDest::VolEnvDecay }, { 75, ModDest::VolEnvRelease },
    { 80, ModDest::FilEnvRates }, { 81, ModDest::FilEnvAttack },
    { 82, ModDest::FilEnvDecay }, { 83, ModDest::FilEnvRelease }, { 86, ModDest::FilEnvTrigger },
    { 88, ModDest::AuxEnvRates }, { 89, ModDest::AuxEnvAttack },
    { 90, ModDest::AuxEnvDecay }, { 91, ModDest::AuxEnvRelease }, { 94, ModDest::AuxEnvTrigger },
    { 96, ModDest::Lfo1Rate },    { 97, ModDest::Lfo1Trigger },
    { 104, ModDest::Lfo2Rate },   { 105, ModDest::Lfo2Trigger },
    { 106, ModDest::LagIn0 },     { 108, ModDest::LagIn1 },
    { 161, ModDest::ProcSum },    { 162, ModDest::ProcSwitch },
    { 163, ModDest::ProcAbsoluteValue }, { 164, ModDest::ProcDiode },
    { 165, ModDest::ProcFlipFlop }, { 166, ModDest::ProcQuantize }, { 167, ModDest::ProcGain4x },
};

constexpr std::uint8_t kCordAmountCodeBase = 168;  ///< C00Amt, "Cord 1 Amount" on the panel
constexpr std::uint8_t kCordAmountCodeLast = 191;  ///< C23Amt

constexpr std::array<ModSource, 256> makeSources() {
    std::array<ModSource, 256> t{};
    for (const auto& r : kSources) t[r.code] = r.source;
    return t;
}
constexpr std::array<ModDest, 256> makeDests() {
    std::array<ModDest, 256> t{};
    for (const auto& r : kDests) t[r.code] = r.dest;
    return t;
}
constexpr auto kSourceTable = makeSources();
constexpr auto kDestTable   = makeDests();

}  // namespace

ModSource cordSourceForCode(std::uint8_t code) noexcept { return kSourceTable[code]; }

CordEvidence cordSourceEvidence(std::uint8_t code) noexcept {
    return code == 0 || kSourceTable[code] != ModSource::Off ? CordEvidence::Proven
                                                             : CordEvidence::Unknown;
}

ModDest cordDestForCode(std::uint8_t code) noexcept {
    if (code >= kCordAmountCodeBase && code <= kCordAmountCodeLast)
        return cordAmountDest(code - kCordAmountCodeBase + 1);
    return kDestTable[code];
}

CordEvidence cordDestEvidence(std::uint8_t code) noexcept {
    return code == 0 || cordDestForCode(code) != ModDest::Off ? CordEvidence::Proven
                                                              : CordEvidence::Unknown;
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
