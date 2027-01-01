#include "proteus/LayerProgram.h"

#include "proteus/CordMap.h"
#include "proteus/PresetParams.h"

#include <cmath>

namespace proteus {
namespace {

constexpr float clampf(float v, float lo, float hi) noexcept {
    if (!(v >= lo)) return lo;   // also catches NaN
    return v > hi ? hi : v;
}

}  // namespace

namespace {
/// Hundredths of a unit, where a unit is 0.2 s: "(envunits1[val] * 1000 + envunits2[val] * 10) / 5" ms.
constexpr std::uint16_t kGlideUnits[128] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
    12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23,
    25, 26, 28, 29, 32, 34, 36, 38, 41, 43, 46, 49,
    52, 55, 58, 62, 65, 70, 74, 79, 83, 88, 93, 98,
    104, 110, 117, 124, 131, 139, 147, 156, 165, 174, 184, 195,
    206, 218, 231, 244, 259, 273, 289, 306, 323, 342, 362, 382,
    404, 428, 452, 478, 505, 534, 564, 597, 632, 667, 706, 746,
    790, 835, 883, 934, 987, 1045, 1106, 1170, 1238, 1311, 1388, 1470,
    1556, 1649, 1748, 1853, 1965, 2085, 2213, 2350, 2497, 2654, 2824, 3006,
    3202, 3415, 3644, 3893, 4164, 4460, 4784, 5141, 5534, 5970, 6456, 7003,
    7622, 8328, 9140, 10087, 11209, 12565, 14236, 16369
};
}  // namespace

float glideSecondsFromRate(float rate0to127) noexcept {
    const float r = clampf(rate0to127, 0.0f, 127.0f);
    const int   i = static_cast<int>(r);
    const float a = kGlideUnits[i], b = kGlideUnits[i < 127 ? i + 1 : 127];
    return 0.002f * (a + (b - a) * (r - static_cast<float>(i)));
}

float glideRateFromSeconds(float secondsPerOctave) noexcept {
    const float units = secondsPerOctave * 500.0f;
    if (!(units > 0.0f)) return 0.0f;
    for (int i = 1; i < 128; ++i) {
        const float a = kGlideUnits[i - 1], b = kGlideUnits[i];
        if (units <= b) return static_cast<float>(i - 1) + (b > a ? (units - a) / (b - a) : 0.0f);
    }
    return 127.0f;
}

float glideRemaining(float x01, int curve) noexcept {
    const float x = clampf(x01, 0.0f, 1.0f);
    if (curve <= 0) return 1.0f - x;
    const float k   = 0.6f * static_cast<float>(curve < 8 ? curve : 8);
    const float end = std::exp(-k);
    return (std::exp(-k * x) - end) / (1.0f - end);
}

ModCord editedCord(const ModCord& stored, const CordEdit& edit) noexcept {
    ModCord c = stored;
    if (edit.source >= 0 && edit.source < static_cast<int>(ModSource::Count))
        c.source = static_cast<ModSource>(edit.source);
    if (edit.dest >= 0 && edit.dest < static_cast<int>(ModDest::Count))
        c.dest = static_cast<ModDest>(edit.dest);
    c.amount01 = clampf(c.amount01 + edit.amount01, -1.0f, 1.0f);
    return c;
}

float envTimeFromRate01(float rate01, EnvRateLadder ladder) noexcept {
    if (!(rate01 > 0.0f)) return 0.0f;
    const float r = rate01 > 1.0f ? 1.0f : rate01;
    const float panel = r * 127.0f;

    // E-MU PUBLISHED THESE LADDERS. Proteus/1 operation manual, p.116, "LFO, DELAY and ENVELOPE
    // TIMES" -- printed knob-to-seconds tables, FOUR of them, on a 0..99 knob axis. They differ
    // in shape and in ceiling, which is the whole reason this takes a ladder argument: at knob 99
    // Hold reaches 6.5 s where Decay reaches 40 s and Release 60 s. One ladder for every stage
    // makes every hold far too long and every decay too short.
    //
    // Attack and Release share a table because the page says they do -- "the alternate and
    // auxiliary envelope parameters are identical except for the attack times" -- and the two
    // columns are identical to the digit. That agreement between a printed note and printed
    // numbers is also the best evidence the extraction is faithful.
    //
    // THE 0..99 TO 0..127 EXTENSION. Knob and panel are read as the same axis, with the Proteus
    // 2000's extra 28 steps as travel added on top, which leaves every printed Proteus/1 time in
    // place. The one anchor for what those 28 steps do is the Proteus 2000 manual's own figure:
    // its volume-envelope rates reach "approximately 160 seconds", against the Proteus/1
    // release's printed 60 s -- a factor of 8/3. ASSUMED, and it is the only assumption here:
    // each ladder is extended from its own printed knob-99 value by that same factor, so Decay
    // ends at 107 s and Hold at 17 s rather than all four being forced to 160. Forcing them all
    // to one ceiling would flatten exactly the difference these four tables exist to express.
    //
    // The bottom of every ladder runs from the Proteus 2000 manual's "approximately 1 ms" just
    // above zero up to the printed 0.125 s at knob 5. Rate 0 is a SKIPPED segment, not a 1 ms
    // one, and is handled above.
    struct Table { const float* knob; const float* sec; int n; };

    static constexpr float kAtkRelKnob[] = { 0, 5, 10, 15, 20, 30, 40, 50, 60, 75, 80, 99, 127 };
    static constexpr float kAtkRelSec[]  = { 0.001f, 0.125f, 0.25f, 0.4f, 0.6f, 1.2f, 2.2f,
                                             4.0f, 9.0f, 15.0f, 20.0f, 60.0f, 160.0f };

    static constexpr float kHoldKnob[]   = { 0, 5, 10, 20, 30, 40, 50, 60, 70, 75, 80, 99, 127 };
    static constexpr float kHoldSec[]    = { 0.001f, 0.125f, 0.25f, 0.4f, 0.8f, 1.3f, 1.75f,
                                             2.3f, 3.2f, 3.5f, 4.2f, 6.5f, 17.33f };

    static constexpr float kDecayKnob[]  = { 0, 5, 10, 20, 30, 40, 50, 60, 70, 75, 80, 99, 127 };
    static constexpr float kDecaySec[]   = { 0.001f, 0.125f, 0.25f, 0.4f, 0.75f, 1.5f, 3.0f,
                                             5.0f, 9.0f, 12.0f, 18.0f, 40.0f, 106.67f };

    // 88 -> 99 s and 99 -> 136 s are both printed. The row at knob 88 is the only place the four
    // tables carry a value that is not a round number of the same family, and it is kept as
    // printed rather than smoothed.
    static constexpr float kAuxAtkKnob[] = { 0, 5, 10, 15, 20, 30, 40, 50, 60, 75, 88, 99, 127 };
    static constexpr float kAuxAtkSec[]  = { 0.001f, 0.125f, 0.25f, 0.5f, 0.8f, 1.5f, 2.75f,
                                             5.25f, 9.0f, 23.0f, 99.0f, 136.0f, 362.67f };

    Table t{ kAtkRelKnob, kAtkRelSec, 13 };
    switch (ladder) {
        case EnvRateLadder::Hold:      t = Table{ kHoldKnob,   kHoldSec,   13 }; break;
        case EnvRateLadder::Decay:     t = Table{ kDecayKnob,  kDecaySec,  13 }; break;
        case EnvRateLadder::AuxAttack: t = Table{ kAuxAtkKnob, kAuxAtkSec, 13 }; break;
        case EnvRateLadder::AttackRelease: break;
    }

    int i = 0;
    while (i + 2 < t.n && panel > t.knob[i + 1]) ++i;
    const float span = t.knob[i + 1] - t.knob[i];
    const float frac = span > 0.0f ? (panel - t.knob[i]) / span : 0.0f;
    return t.sec[i] * std::pow(t.sec[i + 1] / t.sec[i], frac);
}

/// Which ladder a stage of a given envelope uses. Stage order is A1, A2, D1, D2, R1, R2, PROVEN
/// in `docs/12` §4; only the auxiliary envelope's attack has its own printed table.
EnvRateLadder ladderForStage(int slot, int stage) noexcept {
    if (stage <= 1)
        return slot == static_cast<int>(ProgramEnv::Auxiliary) ? EnvRateLadder::AuxAttack
                                                               : EnvRateLadder::AttackRelease;
    if (stage <= 3) return EnvRateLadder::Decay;
    return EnvRateLadder::AttackRelease;
}

void compileLayerProgram(const LayerParams& in, LayerProgram& out) noexcept {
    out = LayerProgram{};

    // ---- envelopes -------------------------------------------------------------------------
    for (int slot = 0; slot < static_cast<int>(ProgramEnv::Count); ++slot) {
        const EnvelopeParams& e = in.envelope[slot];
        EnvShape& shape = out.env[slot];
        out.envRepeat[slot] = e.repeat;

        for (int s = 0; s < kEnvSegments; ++s) {
            const float pct = e.stage[s].levelPct;
            if (pct < -100.0f || pct > 100.0f) ++out.clampedLevels;
            shape.level[s]   = clampf(pct, -100.0f, 100.0f) * 0.01f;
            shape.seconds[s] = envTimeFromRate01(e.stage[s].rate01,
                                                ladderForStage(slot, s));
            // Kept unmodified: the skip rule below rewrites `seconds`, and the editor must show
            // what the preset says rather than what playback does with it.
            out.envRate01[slot][s] = e.stage[s].rate01;
        }

        // THE MANUAL'S SKIP RULE, applied here and nowhere else. "If two adjacent segments have
        // the same level ... the segment will be skipped." `Envelope.h` deliberately does not
        // apply it in the DSP, because there it would silently delete a segment a caller asked
        // for; here the data genuinely has adjacent equal levels (the Decay 2 stage of almost
        // every factory envelope equals Decay 1, which is exactly how the hardware expresses
        // "hold here"), so applying it is reading the record correctly rather than editing it.
        for (int s = 1; s < kEnvSegments; ++s)
            if (shape.level[s] == shape.level[s - 1]) shape.seconds[s] = 0.0f;

        if (slot == static_cast<int>(ProgramEnv::Volume)) {
            // Does this envelope ever leave zero? See LayerProgram.h: a volume envelope that
            // does not is missing data, not a silent preset.
            for (int s = 0; s < kEnvSegments; ++s)
                if (shape.level[s] != 0.0f) out.hasVolumeEnvelope = true;

            // AND THE SAME THING ONE STEP LATER. An envelope reading 1, 1, 1, 0 with every rate
            // at zero does leave zero -- so the test above passes it -- but it reaches 0 before
            // the first sample and waits there for as long as the key is held, so the voice is
            // silent from its first sample to its last. `level[3]` is where the envelope waits
            // while the key is down (`Envelope.h`), and rate 0 is a SKIPPED segment, so an
            // envelope with no time in ANY of its six segments and nothing to wait at is not a
            // programmed envelope: it is an E5Am record whose rate bytes were never written. The
            // test is deliberately "no time anywhere" and not "no time while the key is down", so
            // an envelope that programs a release -- which is a written record, whatever else it
            // says -- is left exactly as the preset has it.
            //
            // 54 presets of the corpus's 7,331 play nothing on any key, and this is why -- among
            // them `prc:Finger snap`, `sfx:GardenChimes`, `syn:Ting Shells` and `Doppler FX 1`-`4`,
            // which are plainly meant to make a sound. Handed back to the default envelope, which
            // is already what a layer whose parameters did not read is played with. The test can
            // only be true of a layer that is contributing silence, so nothing that is audible
            // today can change.
            bool anyTimeAnywhere = false;
            for (int s = 0; s < kEnvSegments; ++s)
                if (shape.seconds[s] > 0.0f) anyTimeAnywhere = true;
            if (out.hasVolumeEnvelope && !anyTimeAnywhere && !(shape.level[3] > 0.0f))
                out.hasVolumeEnvelope = false;

            // Volume envelope levels are never negative in the corpus and the manual says they
            // cannot be; clamped anyway, because a negative amplitude envelope inverts the voice.
            for (int s = 0; s < kEnvSegments; ++s)
                if (shape.level[s] < 0.0f) shape.level[s] = 0.0f;

            // THE STUCK-NOTE GUARD. See LayerProgram.h: 20 layers in the corpus end their volume
            // envelope above zero, and a voice whose amplitude envelope never reaches zero never
            // retires. Forced, counted, and the preceding release stage is left alone so the
            // shape of the release is still the preset's.
            if (shape.level[kEnvSegments - 1] != 0.0f) {
                shape.level[kEnvSegments - 1] = 0.0f;
                out.clampedVolumeRelease = true;
                // The final segment also needs a length, or the envelope jumps to silence on
                // key-up and the release the preset programmed is not heard at all. If the record
                // gave it none, inherit the previous release stage's time.
                if (shape.seconds[kEnvSegments - 1] == 0.0f)
                    shape.seconds[kEnvSegments - 1] = shape.seconds[kEnvSegments - 2];
            }
        }
    }

    // ---- LFOs ------------------------------------------------------------------------------
    for (int i = 0; i < 2; ++i) {
        const LfoParams& l = in.lfo[i];
        LfoSettings& s = out.lfo[i];
        // The record stores Hz directly and it is never zero in any of the corpus's 208,658 LFO
        // records, so there is no rate table to apply. 29,373 of them follow the tempo instead.
        s.rateHz       = l.rateHz;
        // A caller that hands over the stored byte as it is means random by 255.
        s.shapeIndex   = l.shapeIndex == kLfoShapeStoredRandom
                             ? static_cast<std::uint8_t>(LfoShape::Random) : l.shapeIndex;
        s.delaySeconds = l.delaySeconds;
        s.rateDivision  = l.rateIsTempoBased ? l.rateTempoDivision : std::uint8_t{0};
        s.delayDivision = l.delayTempoDivision;
        s.keySync      = l.keySync;
        s.variation    = clampf(l.variation01, 0.0f, 1.0f);
    }

    // ---- filter, amplifier, pitch ------------------------------------------------------------
    out.filterTypeCode = in.filter.typeCode;
    out.filterFreq01   = clampf(in.filter.frequency01, 0.0f, 1.0f);
    out.filterQ01      = clampf(in.filter.q01, 0.0f, 1.0f);

    out.keyLow  = in.keyWindow.low;
    out.keyHigh = in.keyWindow.high;
    out.velLow  = in.velocityWindow.low;
    out.velHigh = in.velocityWindow.high;
    // A window read as low > high would silence the layer for ever; treat it as wide open, since
    // "this layer never sounds" is the one answer that cannot be recovered from by ear.
    if (out.keyLow > out.keyHigh) { out.keyLow = 0; out.keyHigh = 127; }
    if (out.velLow > out.velHigh) { out.velLow = 0; out.velHigh = 127; }

    // A KEY WINDOW OF 0..0 IS AN UNWRITTEN FIELD, NOT A SILENT LAYER.
    //
    // 1,666 of the corpus's 104,329 layers read 0..0, and every single one of them has zones
    // spanning real keys -- measured across all seventeen banks. A layer that genuinely sounded
    // only on key 0 would have its zones there too, and none does. So the record was never
    // written and the hardware's own default, the whole keyboard, is what it means.
    //
    // Same shape as the arpeggiator's gate, where a stored 1 means "nobody wrote this" rather
    // than "1 percent" (PresetArp.h). Reading it literally would silence 1,666 audible layers
    // the moment `VoiceEngine::noteOn` started honouring the window.
    if (out.keyLow == 0 && out.keyHigh == 0) { out.keyLow = 0; out.keyHigh = 127; }

    out.volumeDb = clampf(in.amp.volumeDb, -96.0f, 10.0f);
    out.pan      = in.amp.pan;

    out.transposeSemis  = in.oscillator.transposeSemis;
    out.coarseTuneSemis = in.oscillator.coarseTuneSemis;
    out.fineTuneCents   = clampf(in.oscillator.fineTuneCents, -100.0f, 100.0f);
    out.nonTranspose    = in.oscillator.nonTranspose;
    out.glideSecondsPerOctave = clampf(in.oscillator.glideSecondsPerOctave, 0.0f, 32.738f);
    out.glideCurve = in.oscillator.unknownEnum8a <= 8 ? in.oscillator.unknownEnum8a : std::uint8_t{0};
    out.soloMode   = in.oscillator.unknownEnum8b <= 8 ? static_cast<SoloMode>(in.oscillator.unknownEnum8b)
                                                      : SoloMode::Off;
    out.pitchBendSemis  = in.pitchBendUpSemis;
    out.pitchBendDownSemis = in.pitchBendDownSemis;

    out.startOffset01 = clampf(in.oscillator.startOffset01, 0.0f, 1.0f);
    if (in.oscillator.startDelayIsTempoBased)
        out.startDelayDivision = static_cast<std::uint8_t>(in.oscillator.startDelay <= kLfoTempoDivisionCount
                                                               ? in.oscillator.startDelay : 0);
    else
        out.startDelaySeconds = static_cast<float>(in.oscillator.startDelay) * 0.001f;

    // ---- modulation ---------------------------------------------------------------------------
    compileCords(in, out.cords);
    for (std::size_t i = 0; i < out.cords.count; ++i)
        if (out.cords.cord[i].source != ModSource::Off
            && out.cords.cord[i].dest == ModDest::AmpVolume)
            out.modulatesAmpVolume = true;
    if (out.volumeDb <= -96.0f)
        for (std::size_t i = 0; i < out.cords.count; ++i) {
            const ModCord& c = out.cords.cord[i];
            // The "<" forms only ever subtract, so they cannot raise anything.
            const bool subtractive = c.source == ModSource::VelocityLess
                                  || c.source == ModSource::VolEnvLess
                                  || c.source == ModSource::FilEnvLess
                                  || c.source == ModSource::AuxEnvLess;
            if (c.dest == ModDest::AmpVolume && c.amount01 > 0.0f && !subtractive)
                out.risesFromSilence = true;
        }

    out.valid = true;
}

void applyInitialControllers(const std::uint8_t (&stored)[16], LayerProgram& out) noexcept {
    for (int k = 0; k < 16; ++k)
        out.controller01[k] = stored[k] > 127 ? 0.0f : static_cast<float>(stored[k]) / 127.0f;

    out.controllerFreq01 = 0.0f;
    for (std::size_t i = 0; i < out.cords.count; ++i) {
        const ModCord& c = out.cords.cord[i];
        const int knob = static_cast<int>(c.source) - static_cast<int>(ModSource::MidiA);
        if (c.dest == ModDest::FilterFreq && knob >= 0 && knob < 16)
            out.controllerFreq01 += out.controller01[knob] * c.amount01;
    }
}

}  // namespace proteus
