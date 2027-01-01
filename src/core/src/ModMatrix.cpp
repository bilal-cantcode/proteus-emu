#include "proteus/ModMatrix.h"

#include <algorithm>
#include <cmath>

namespace proteus {
namespace {

/// How many polarity forms a source has. The manual gives Velocity and the three envelopes all
/// three ("+, ±, <") and gives Key and the LFOs two ("Key (+, ±)", "LFO 1 & 2 (+, ±)"). Anything
/// else is a single entry.
constexpr int polarityGroupSize(ModSource plus) noexcept {
    switch (plus) {
        case ModSource::VelocityPlus:
        case ModSource::VolEnvPlus:
        case ModSource::FilEnvPlus:
        case ModSource::AuxEnvPlus:
            return 3;
        case ModSource::KeyPlus:
        case ModSource::Lfo1Plus:
        case ModSource::Lfo2Plus:
            return 2;
        default:
            return 1;
    }
}

/// "Cord 01 Amount" .. "Cord 24 Amount", in the PatchCord screen's own two-digit form.
///
/// Namespace scope, NOT a function-local static. A local static array of string literals is
/// constant-initialised on every compiler we ship on, but `src/core/src/Envelope.cpp` already
/// paid for finding out that "should not need a guard" and "does not emit a guard" are different
/// claims on AppleClang, and this function is called from a UI repaint that a diagnostic on a
/// real-time-adjacent thread may also reach. One array at namespace scope costs nothing.
const char* const kCordAmountNames[kUserCordCount] = {
    "Cord 01 Amt", "Cord 02 Amt", "Cord 03 Amt", "Cord 04 Amt", "Cord 05 Amt", "Cord 06 Amt",
    "Cord 07 Amt", "Cord 08 Amt", "Cord 09 Amt", "Cord 10 Amt", "Cord 11 Amt", "Cord 12 Amt",
    "Cord 13 Amt", "Cord 14 Amt", "Cord 15 Amt", "Cord 16 Amt", "Cord 17 Amt", "Cord 18 Amt",
    "Cord 19 Amt", "Cord 20 Amt", "Cord 21 Amt", "Cord 22 Amt", "Cord 23 Amt", "Cord 24 Amt",
};

/// Clamps a control reading into [-1, 1], NOT into [0, 1].
///
/// Every performance controller reads 0..127 and therefore arrives here in [0,1], for which the
/// wider bound changes nothing. An ENVELOPE does not: the record allows stage levels of
/// -100%..+100% and the filter and auxiliary envelopes use them (3,192 and 6,100 layers carry a
/// negative level), which is how a filter envelope sweeps downwards. Clamping those to [0,1]
/// would silently turn every downward sweep in the library into no sweep at all, so the clamp is
/// only here to stop a NaN or a corrupt value reaching the audio path.
constexpr float clampControl(float v) noexcept {
    if (!(v >= -1.0f)) return -1.0f;   // also catches NaN
    return v > 1.0f ? 1.0f : v;
}

}  // namespace

// =============================================================================================
// Names
// =============================================================================================
//
// The manual's own abbreviations where it abbreviates (the PatchCord screen has eight characters
// to work with and the manual prints what it shows: "RlsVel", "ModWhl", "XfdRnd"), the full word
// where it prints the full word. These strings are the hardware's words for its own controls,
// transcribed from the parameter pages, and no bank content is reproduced anywhere in them.
const char* modSourceName(ModSource s) noexcept {
    switch (s) {
        case ModSource::Off:                 return "Off";
        case ModSource::KeyPlus:             return "Key +";
        case ModSource::KeyBipolar:          return "Key \xC2\xB1";
        case ModSource::VelocityPlus:        return "Vel +";
        case ModSource::VelocityBipolar:     return "Vel \xC2\xB1";
        case ModSource::VelocityLess:        return "Vel <";
        case ModSource::ReleaseVelocity:     return "RlsVel";
        case ModSource::Gate:                return "Gate";
        case ModSource::Pressure:            return "Pressure";
        case ModSource::PitchWheel:          return "PitchWhl";
        case ModSource::ModWheel:            return "ModWhl";
        case ModSource::Pedal:               return "Pedal";
        case ModSource::MidiA:               return "MIDI A";
        case ModSource::MidiB:               return "MIDI B";
        case ModSource::MidiC:               return "MIDI C";
        case ModSource::MidiD:               return "MIDI D";
        case ModSource::MidiE:               return "MIDI E";
        case ModSource::MidiF:               return "MIDI F";
        case ModSource::MidiG:               return "MIDI G";
        case ModSource::MidiH:               return "MIDI H";
        case ModSource::MidiI:               return "MIDI I";
        case ModSource::MidiJ:               return "MIDI J";
        case ModSource::MidiK:               return "MIDI K";
        case ModSource::MidiL:               return "MIDI L";
        case ModSource::MidiM:               return "MIDI M";
        case ModSource::MidiN:               return "MIDI N";
        case ModSource::MidiO:               return "MIDI O";
        case ModSource::MidiP:               return "MIDI P";
        case ModSource::PresetLagOut:        return "PLagOut";
        case ModSource::PresetRampOut:       return "PRampOut";
        case ModSource::FootSwitch1:         return "FootSw1";
        case ModSource::FootSwitch2:         return "FootSw2";
        case ModSource::FootSwitch3:         return "FootSw3";
        case ModSource::FootSwitchFlipFlop1: return "FootFF1";
        case ModSource::FootSwitchFlipFlop2: return "FootFF2";
        case ModSource::FootSwitchFlipFlop3: return "FootFF3";
        case ModSource::MidiVolume:          return "MIDI Vol";
        case ModSource::MidiPan:             return "MIDI Pan";
        case ModSource::KeyGlide:            return "KeyGlide";
        case ModSource::VolEnvPlus:          return "VolEnv +";
        case ModSource::VolEnvBipolar:       return "VolEnv \xC2\xB1";
        case ModSource::VolEnvLess:          return "VolEnv <";
        case ModSource::FilEnvPlus:          return "FilEnv +";
        case ModSource::FilEnvBipolar:       return "FilEnv \xC2\xB1";
        case ModSource::FilEnvLess:          return "FilEnv <";
        case ModSource::AuxEnvPlus:          return "AuxEnv +";
        case ModSource::AuxEnvBipolar:       return "AuxEnv \xC2\xB1";
        case ModSource::AuxEnvLess:          return "AuxEnv <";
        case ModSource::Lfo1Plus:            return "LFO 1 +";
        case ModSource::Lfo1Bipolar:         return "LFO 1 \xC2\xB1";
        case ModSource::Lfo2Plus:            return "LFO 2 +";
        case ModSource::Lfo2Bipolar:         return "LFO 2 \xC2\xB1";
        case ModSource::White:               return "White";
        case ModSource::Pink:                return "Pink";
        case ModSource::CrossfadeRandom:     return "XfdRnd";
        case ModSource::KeyRandom1:          return "KeyRand1";
        case ModSource::KeyRandom2:          return "KeyRand2";
        case ModSource::Lag0Sum:             return "Lag0sum";
        case ModSource::Lag1Sum:             return "Lag1sum";
        case ModSource::Lag0:                return "Lag0";
        case ModSource::Lag1:                return "Lag1";
        case ModSource::ClockOctalWhole:     return "Clk Octal";
        case ModSource::ClockQuadWhole:      return "Clk Quad";
        case ModSource::ClockDoubleWhole:    return "Clk Dbl Whole";
        case ModSource::ClockWhole:          return "Clk Whole";
        case ModSource::ClockHalf:           return "Clk Half";
        case ModSource::ClockQuarter:        return "Clk Qtr";
        case ModSource::ClockEighth:         return "Clk 8th";
        case ModSource::ClockSixteenth:      return "Clk 16th";
        case ModSource::DC:                  return "DC";
        case ModSource::SummingAmp:          return "Sum Amp";
        case ModSource::ProcSwitch:          return "Switch";
        case ModSource::ProcAbsoluteValue:   return "Abs";
        case ModSource::ProcDiode:           return "Diode";
        case ModSource::ProcFlipFlop:        return "FlipFlop";
        case ModSource::ProcQuantizer:       return "Quantizer";
        case ModSource::ProcGain4x:          return "Gain 4x";
        case ModSource::Count:               break;
    }
    return "?";
}

const char* modDestName(ModDest d) noexcept {
    switch (d) {
        case ModDest::Off:               return "Off";
        case ModDest::KeySustain:        return "KeySust";
        case ModDest::FinePitch:         return "FinePtch";
        case ModDest::Pitch:             return "Pitch";
        case ModDest::Glide:             return "Glide";
        case ModDest::ChorusAmount:      return "ChrsAmt";
        case ModDest::SampleStart:       return "SStart";
        case ModDest::SampleLoop:        return "SLoop";
        case ModDest::SampleRetrigger:   return "SRetrig";
        case ModDest::FilterFreq:        return "FiltFreq";
        case ModDest::FilterRes:         return "FiltRes";
        case ModDest::AmpVolume:         return "AmpVol";
        case ModDest::AmpPan:            return "AmpPan";
        case ModDest::RealtimeCrossfade: return "RTXfade";
        case ModDest::VolEnvRates:       return "VEnvRts";
        case ModDest::VolEnvAttack:      return "VEnvAtk";
        case ModDest::VolEnvDecay:       return "VEnvDcy";
        case ModDest::VolEnvRelease:     return "VEnvRls";
        case ModDest::FilEnvRates:       return "FEnvRts";
        case ModDest::FilEnvAttack:      return "FEnvAtk";
        case ModDest::FilEnvDecay:       return "FEnvDcy";
        case ModDest::FilEnvRelease:     return "FEnvRls";
        case ModDest::FilEnvTrigger:     return "FEnvTrig";
        case ModDest::AuxEnvRates:       return "AEnvRts";
        case ModDest::AuxEnvAttack:      return "AEnvAtk";
        case ModDest::AuxEnvDecay:       return "AEnvDcy";
        case ModDest::AuxEnvRelease:     return "AEnvRls";
        case ModDest::AuxEnvTrigger:     return "AEnvTrig";
        case ModDest::Lfo1Rate:          return "LFO 1 Rate";
        case ModDest::Lfo2Rate:          return "LFO 2 Rate";
        case ModDest::Lfo1Trigger:       return "LFO 1 Trig";
        case ModDest::Lfo2Trigger:       return "LFO 2 Trig";
        case ModDest::LagIn0:            return "Lag In 0";
        case ModDest::LagIn1:            return "Lag In 1";
        case ModDest::ProcSum:           return "Sum";
        case ModDest::ProcSwitch:        return "Switch";
        case ModDest::ProcAbsoluteValue: return "Abs";
        case ModDest::ProcDiode:         return "Diode";
        case ModDest::ProcQuantize:      return "Quantize";
        case ModDest::ProcFlipFlop:      return "FlipFlop";
        case ModDest::ProcGain4x:        return "Gain 4x";
        default: break;
    }
    if (const int k = cordAmountIndex(d)) return kCordAmountNames[k - 1];
    return "?";
}

bool isNoteOnSource(ModSource s) noexcept {
    switch (s) {
        // "Note-on modulation sources, such as key, velocity and gate output a single value at
        // note-on time."
        case ModSource::KeyPlus:
        case ModSource::KeyBipolar:
        case ModSource::VelocityPlus:
        case ModSource::VelocityBipolar:
        case ModSource::VelocityLess:
        case ModSource::ReleaseVelocity:
        case ModSource::Gate:
        case ModSource::CrossfadeRandom:
        case ModSource::KeyRandom1:
        case ModSource::KeyRandom2:
        case ModSource::DC:
            return true;
        default:
            return false;
    }
}

bool isModSourceLive(ModSource s) noexcept {
    switch (s) {
        case ModSource::ReleaseVelocity:
        case ModSource::Pedal:
        case ModSource::PresetLagOut:
        case ModSource::PresetRampOut:
        case ModSource::FootSwitch1:
        case ModSource::FootSwitch2:
        case ModSource::FootSwitch3:
        case ModSource::FootSwitchFlipFlop1:
        case ModSource::FootSwitchFlipFlop2:
        case ModSource::FootSwitchFlipFlop3:
        case ModSource::MidiVolume:
        case ModSource::MidiPan:
        case ModSource::KeyGlide:
        case ModSource::ClockOctalWhole:
        case ModSource::ClockQuadWhole:
        case ModSource::ClockDoubleWhole:
        case ModSource::ClockWhole:
        case ModSource::ClockHalf:
        case ModSource::ClockQuarter:
        case ModSource::ClockEighth:
        case ModSource::ClockSixteenth:
        case ModSource::ProcFlipFlop:
            return false;
        default:
            return true;
    }
}

bool isModDestLive(ModDest d) noexcept {
    switch (d) {
        case ModDest::KeySustain:
        case ModDest::Glide:
        case ModDest::ChorusAmount:
        case ModDest::SampleLoop:
        case ModDest::SampleRetrigger:
        case ModDest::RealtimeCrossfade:
        case ModDest::FilEnvTrigger:
        case ModDest::AuxEnvTrigger:
        case ModDest::Lfo1Trigger:
        case ModDest::Lfo2Trigger:
        case ModDest::ProcFlipFlop:
            return false;
        default:
            return true;
    }
}

ModRate modDestRate(ModDest d) noexcept {
    switch (d) {
        // The manual marks these note-on, with a leading apostrophe on its own list for the two
        // it calls out by name: "'SStart (Sample Start) -note-on" and "'FiltRes (Filter
        // Resonance -note-on)". Key Sustain and the envelope triggers are events, not values, so
        // they can only happen when the voice starts.
        case ModDest::FilterRes:
        case ModDest::SampleStart:
        case ModDest::KeySustain:
        case ModDest::SampleRetrigger:
        case ModDest::FilEnvTrigger:
        case ModDest::AuxEnvTrigger:
        case ModDest::Lfo1Trigger:
        case ModDest::Lfo2Trigger:
            return ModRate::NoteOn;
        default:
            return ModRate::Block;
    }
}

// =============================================================================================
// ModMatrix
// =============================================================================================

template <int Lanes>
void ModMatrix<Lanes>::prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    reset();
}

template <int Lanes>
void ModMatrix<Lanes>::reset() noexcept {
    for (int lane = 0; lane < Lanes; ++lane) clear(lane);
    blocks_ = 0;
}

template <int Lanes>
void ModMatrix<Lanes>::clear(int lane) noexcept {
    if (lane < 0 || lane >= Lanes) return;
    count_[lane] = 0;
    for (std::size_t i = 0; i < kMaxCords; ++i) cord_[lane][i] = ModCord{};
    for (int k = 0; k < kUserCordCount; ++k) cordAmountMod_[lane][k] = 0.0f;
    for (std::size_t d = 0; d < kNumModDests; ++d) {
        live_[d][lane]    = 0.0f;
        latched_[d][lane] = 0.0f;
    }
    for (std::size_t s = 0; s < kNumModSources; ++s) src_[s][lane] = 0.0f;
    // DC is a constant source and is +1 whenever a lane exists. The manual lists it as a source
    // precisely so a cord can offset a destination with no performer input at all.
    src_[static_cast<std::size_t>(ModSource::DC)][lane] = 1.0f;
}

template <int Lanes>
void ModMatrix<Lanes>::setSource(int lane, ModSource source, float value) noexcept {
    if (lane < 0 || lane >= Lanes || source == ModSource::Off || source == ModSource::Count)
        return;
    src_[static_cast<std::size_t>(source)][lane] = value;
}

template <int Lanes>
void ModMatrix<Lanes>::setPolarityGroup(int lane, ModSource plus, float unipolar01) noexcept {
    if (lane < 0 || lane >= Lanes) return;
    const int n = polarityGroupSize(plus);
    const float v = clampControl(unipolar01);
    const std::size_t base = static_cast<std::size_t>(plus);
    // "+" adds from the current value; "±" centres on zero; "<" subtracts from the current
    // value. The manual's own diagram: control 0/63/127 gives + 0/63/127, ± -127/0/+127 (as
    // -1/0/+1 here) and < -127/-63/0.
    src_[base][lane] = v;                                    // +
    if (n >= 2) src_[base + 1][lane] = 2.0f * v - 1.0f;      // ±
    if (n >= 3) src_[base + 2][lane] = v - 1.0f;             // <
}

template <int Lanes>
void ModMatrix<Lanes>::setBipolarGroup(int lane, ModSource plus, float bipolar) noexcept {
    const float b = bipolar < -1.0f ? -1.0f : (bipolar > 1.0f ? 1.0f : bipolar);
    setPolarityGroup(lane, plus, (b + 1.0f) * 0.5f);
}

template <int Lanes>
void ModMatrix<Lanes>::resolveCordAmounts() noexcept {
    for (int lane = 0; lane < Lanes; ++lane) {
        for (int k = 0; k < kUserCordCount; ++k) cordAmountMod_[lane][k] = 0.0f;

        const std::size_t n = count_[lane];
        for (std::size_t i = 0; i < n; ++i) {
            const ModCord& c = cord_[lane][i];
            const int k = cordAmountIndex(c.dest);
            if (k == 0 || c.source == ModSource::Off || c.amount01 == 0.0f) continue;
            cordAmountMod_[lane][k - 1] +=
                src_[static_cast<std::size_t>(c.source)][lane] * c.amount01;
        }
    }
}

template <int Lanes>
float ModMatrix<Lanes>::effectiveAmount(int lane, std::size_t cordIndex) const noexcept {
    if (lane < 0 || lane >= Lanes || cordIndex >= count_[lane]) return 0.0f;
    const float base = cord_[lane][cordIndex].amount01;
    if (cordIndex >= static_cast<std::size_t>(kUserCordCount)) return base;
    return base + cordAmountMod_[lane][cordIndex];
}

template <int Lanes>
void ModMatrix<Lanes>::noteOn(int lane, const LayerCords& cords) noexcept {
    if (lane < 0 || lane >= Lanes) return;

    const std::size_t n = cords.count < kMaxCords ? cords.count : kMaxCords;
    for (std::size_t i = 0; i < n; ++i) cord_[lane][i] = cords.cord[i];
    for (std::size_t i = n; i < kMaxCords; ++i) cord_[lane][i] = ModCord{};
    count_[lane] = n;

    for (std::size_t d = 0; d < kNumModDests; ++d) {
        latched_[d][lane] = 0.0f;
        live_[d][lane]    = 0.0f;
    }

    resolveCordAmounts();

    // The note-on destinations are summed ONCE, here, and never touched again for this voice.
    // `updateBlock` writes `live_` only, so nothing downstream can move them.
    for (std::size_t i = 0; i < n; ++i) {
        const ModCord& c = cord_[lane][i];
        if (c.source == ModSource::Off || c.dest == ModDest::Off) continue;
        const ModDest d = c.dest;
        if (!isLatchedDest(d)) continue;
        latched_[static_cast<std::size_t>(d)][lane] +=
            src_[static_cast<std::size_t>(c.source)][lane] * effectiveAmount(lane, i);
    }
}

template <int Lanes>
void ModMatrix<Lanes>::updateBlock() noexcept {
    resolveCordAmounts();

    for (int lane = 0; lane < Lanes; ++lane) {
        const std::size_t n = count_[lane];
        if (n == 0) continue;

        // Only the live half is cleared. A latched destination keeps the value `noteOn` put
        // there for the whole life of the voice; that is the Q latch, and it is enforced by this
        // loop never naming `latched_` rather than by a rule somebody has to remember.
        for (std::size_t d = 0; d < kNumModDests; ++d)
            if (modDestRate(static_cast<ModDest>(d)) == ModRate::Block) live_[d][lane] = 0.0f;

        for (std::size_t i = 0; i < n; ++i) {
            const ModCord& c = cord_[lane][i];
            if (c.source == ModSource::Off || c.dest == ModDest::Off) continue;
            if (isLatchedDest(c.dest)) continue;
            live_[static_cast<std::size_t>(c.dest)][lane] +=
                src_[static_cast<std::size_t>(c.source)][lane] * effectiveAmount(lane, i);
        }

        // The modulation processors: what was summed into each one's input becomes its output for
        // the NEXT block, 0.67 ms later, so a chain or even a loop of them stays bounded.
        const auto in  = [&](ModDest d) { return live_[static_cast<std::size_t>(d)][lane]; };
        const auto out = [&](ModSource o, float v) {
            src_[static_cast<std::size_t>(o)][lane] = clampControl(v);
        };
        out(ModSource::SummingAmp,        in(ModDest::ProcSum));
        out(ModSource::ProcSwitch,        in(ModDest::ProcSwitch) > 0.0f ? 1.0f : 0.0f);
        out(ModSource::ProcAbsoluteValue, std::fabs(in(ModDest::ProcAbsoluteValue)));
        out(ModSource::ProcDiode,         std::max(0.0f, in(ModDest::ProcDiode)));
        out(ModSource::ProcQuantizer,     std::floor(in(ModDest::ProcQuantize) * 16.0f) / 16.0f);
        out(ModSource::ProcGain4x,        4.0f * in(ModDest::ProcGain4x));
        out(ModSource::Lag0Sum,           in(ModDest::LagIn0));
        out(ModSource::Lag1Sum,           in(ModDest::LagIn1));
        // The manual calls Lag 0 the shorter of the two and gives no times. ASSUMED: 50 and 250 ms.
        const float l0 = src_[static_cast<std::size_t>(ModSource::Lag0)][lane];
        const float l1 = src_[static_cast<std::size_t>(ModSource::Lag1)][lane];
        out(ModSource::Lag0, l0 + 0.0133f * (in(ModDest::LagIn0) - l0));
        out(ModSource::Lag1, l1 + 0.0027f * (in(ModDest::LagIn1) - l1));
    }
    ++blocks_;
}

template <int Lanes>
float ModMatrix<Lanes>::value(int lane, ModDest dest) const noexcept {
    if (lane < 0 || lane >= Lanes || dest == ModDest::Off || dest == ModDest::Count) return 0.0f;
    const std::size_t d = static_cast<std::size_t>(dest);
    return isLatchedDest(dest) ? latched_[d][lane] : live_[d][lane];
}

template <int Lanes>
float ModMatrix<Lanes>::liveValue(int lane, ModDest dest) const noexcept {
    if (lane < 0 || lane >= Lanes || dest == ModDest::Off || dest == ModDest::Count) return 0.0f;
    if (isLatchedDest(dest)) return 0.0f;
    return live_[static_cast<std::size_t>(dest)][lane];
}

template <int Lanes>
float ModMatrix<Lanes>::latchedValue(int lane, ModDest dest) const noexcept {
    if (lane < 0 || lane >= Lanes || dest == ModDest::Off || dest == ModDest::Count) return 0.0f;
    if (!isLatchedDest(dest)) return 0.0f;
    return latched_[static_cast<std::size_t>(dest)][lane];
}

template class ModMatrix<1>;
template class ModMatrix<4>;

}  // namespace proteus
