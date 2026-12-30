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

float envTimeFromRate01(float rate01) noexcept {
    // Same curve as `envTimeFromRate`. THE SHAPE OF THAT CURVE IS A PLACEHOLDER, NOT A FACT.
    // The two endpoints are documented — "0 to 127 (approximately 1 ms to 160 seconds)" — and
    // nothing else is: no rate table exists in either operation manual or in the Proteus Family
    // SysEx specification, which lists these parameters as a bare `min = 0; max = 127` with no
    // unit, in tables that give units freely elsewhere. The geometric interpolation below is this
    // engine's own invention, and it is measurably wrong: across Xtreme Lead-1, Planet Earth and
    // Vintage Pro it maps 81-96% of every non-zero volume-envelope RELEASE stage in the factory
    // library to under 44 ms, which is a click, not a release. Vintage Pro — pianos, strings and
    // organs — comes out with 100% of its releases under 93 ms. Replacing this with a measured
    // curve is the highest-value fix outstanding; `docs/12-preset-parameters.md` §4 has the
    // evidence and the two leads.
    //
    // The only difference from `envTimeFromRate` is that this one is not quantised to the panel's
    // 127 steps, because the record is not either — 36.8% of factory stage rates sit between even
    // the 254 steps the record's own resolution suggests (ADR 0003 part 2).
    //
    // Rate 0 is an INSTANTANEOUS segment, not a 1 ms one: `EnvShape::seconds == 0` means "skipped,
    // level reached immediately", and the overwhelming majority of factory attack stages store
    // exactly 0. Returning 1 ms for them would put a millisecond ramp on every note in the
    // library, which is audible as a soft edge on percussive material.
    if (!(rate01 > 0.0f)) return 0.0f;
    const float r = rate01 > 1.0f ? 1.0f : rate01;
    const float panel = r * 127.0f;

    // E-MU PUBLISHED THIS LADDER. Proteus/1 operation manual, p.116, "LFO, DELAY and ENVELOPE
    // TIMES" -- a printed knob-to-seconds table for every envelope stage. The Alternate Attack
    // and Release columns are identical to the digit, which the page's own note explains ("the
    // alternate and auxiliary envelope parameters are identical except for the attack times"),
    // so one ladder covers both. Knob and panel are treated as the same axis: the Proteus/1
    // range is 0..99 and the Proteus 2000's is 0..127, and reading the extra 28 steps as travel
    // ADDED ON TOP is what reconciles the two manuals -- it leaves every printed Proteus/1 time
    // in place and still arrives at the Proteus 2000's documented 160 s at 127. The alternative,
    // rescaling the axis by 127/99, would move all twelve published points and honour neither.
    //
    // The two endpoints come from the Proteus 2000 manual: ~1 ms just above zero, 160 s at 127.
    // Everything between is E-MU's own printed data, log-interpolated -- which reproduces all
    // twelve printed values exactly and assumes only the shape between them.
    //
    // STATUS: published manufacturer data for the previous generation of the same family, not a
    // measurement of a Proteus 2000. That is weaker than a reference render and far stronger than
    // the geometric guess it replaces, which put 81-96% of the factory library's releases under
    // 44 ms. See `docs/12-preset-parameters.md` §4. Decay and Hold have their OWN published
    // ladders on the same page (Decay reaches 40 s at knob 99, Hold only 6.5 s); wiring a
    // per-stage curve needs the stage index here and is a follow-up, not this function.
    static constexpr int   kPoints   = 13;
    static constexpr float kKnob[kPoints] = { 0.0f,  5.0f, 10.0f, 15.0f, 20.0f, 30.0f, 40.0f,
                                             50.0f, 60.0f, 75.0f, 80.0f, 99.0f, 127.0f };
    static constexpr float kSec[kPoints]  = { 0.001f, 0.125f, 0.25f, 0.4f,  0.6f,  1.2f,  2.2f,
                                              4.0f,   9.0f,  15.0f, 20.0f, 60.0f, 160.0f };

    int i = 0;
    while (i + 2 < kPoints && panel > kKnob[i + 1]) ++i;
    const float span = kKnob[i + 1] - kKnob[i];
    const float frac = span > 0.0f ? (panel - kKnob[i]) / span : 0.0f;
    return kSec[i] * std::pow(kSec[i + 1] / kSec[i], frac);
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
        // records, so there is no rate table to apply. A tempo-based rate is the master tempo
        // divided by `rateTempoDivision`, which only the host knows; until the tempo reaches the
        // engine, a tempo-based LFO runs at its stored Hz, which the record also carries.
        s.rateHz       = l.rateHz;
        s.shapeIndex   = l.shapeIndex;
        s.delaySeconds = l.delaySeconds;
        s.keySync      = l.keySync;
        // Variation is deliberately left at zero: the field that would hold it is not decoded
        // (docs/12 §5 — `E5LF+4` is rate-like, not percentage-like, and "is not named Variation").
        s.variation    = 0.0f;
    }

    // ---- filter, amplifier, pitch ------------------------------------------------------------
    out.filterTypeCode = in.filter.typeCode;
    out.filterFreq01   = clampf(in.filter.frequency01, 0.0f, 1.0f);
    out.filterQ01      = clampf(in.filter.q01, 0.0f, 1.0f);

    out.volumeDb = clampf(in.amp.volumeDb, -96.0f, 10.0f);
    out.pan      = in.amp.pan;

    out.transposeSemis  = in.oscillator.transposeSemis;
    out.coarseTuneSemis = in.oscillator.coarseTuneSemis;
    out.fineTuneCents   = clampf(in.oscillator.fineTuneCents, -100.0f, 100.0f);
    out.pitchBendSemis  = in.pitchBendUpSemis;

    // ---- modulation ---------------------------------------------------------------------------
    compileCords(in, out.cords);
    for (std::size_t i = 0; i < out.cords.count; ++i)
        if (out.cords.cord[i].source != ModSource::Off
            && out.cords.cord[i].dest == ModDest::AmpVolume)
            out.modulatesAmpVolume = true;

    out.valid = true;
}

}  // namespace proteus
