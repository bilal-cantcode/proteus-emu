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
/// E-MU'S ENVELOPE TIMES, in hundredths of a second, by rate 0..127: the SysEx specification prints
/// them as `envunits1` (seconds) and `envunits2` (hundredths). They reach 163.69 s, the manual's
/// "approximately 160 seconds". The specification prints the table because its glide display borrows
/// it, divided by five; the EOS one names its LFO table `lfounits` beside it in the same way.
constexpr std::uint16_t kEnvUnits[128] = {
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
    const float a = kEnvUnits[i], b = kEnvUnits[i < 127 ? i + 1 : 127];
    return 0.002f * (a + (b - a) * (r - static_cast<float>(i)));
}

float glideRateFromSeconds(float secondsPerOctave) noexcept {
    const float units = secondsPerOctave * 500.0f;
    if (!(units > 0.0f)) return 0.0f;
    for (int i = 1; i < 128; ++i) {
        const float a = kEnvUnits[i - 1], b = kEnvUnits[i];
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

float envTimeFromRate01(float rate01) noexcept {
    // Rate 0 is a segment that is skipped. The record is finer than the panel, hence the blend.
    const float r = clampf(rate01, 0.0f, 1.0f) * 127.0f;
    const int   i = static_cast<int>(r);
    const float a = kEnvUnits[i], b = kEnvUnits[i < 127 ? i + 1 : 127];
    return 0.01f * (a + (b - a) * (r - static_cast<float>(i)));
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
            shape.seconds[s] = envTimeFromRate01(e.stage[s].rate01);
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
