// The modulation matrix: summing, polarity, the Q latch, the cord map and the LFOs.
//
// Three of these are not "does the code do what it says" but "does it do what the HARDWARE does",
// and they are the ones worth reading:
//
//   * destinations sum algebraically, so two cords at +100 and -100 cancel (the manual says so in
//     those words);
//   * Filter Q is latched at note-on and nothing can move it afterwards. This is asserted by
//     trying: a live LFO is patched to Filter Res, the block is advanced a hundred times, and the
//     value must not have moved a bit;
//   * a cord's amount is ADDED to by a `Cord N Amount` cord, not multiplied. Factory layers store
//     routings at an amount of exactly 0.00 for a knob to drive, so multiplying would make those
//     patches permanently silent.
#include "proteus/CordMap.h"
#include "proteus/FilterModel.h"
#include "proteus/FilterTypeCode.h"
#include "proteus/LayerProgram.h"
#include "proteus/Lfo.h"
#include "proteus/ModMatrix.h"
#include "proteus/PresetParams.h"
#include "proteus/Voice.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <vector>
#include <set>
#include <string>

using namespace proteus;
using Catch::Approx;

/// The process-wide allocation counter, defined with the global operator new in test_zplane.cpp.
/// There can be only one such definition per binary, so the counter is shared rather than
/// duplicated.
extern long long proteusQaAllocationCount();

namespace {

/// A cord list with one cord in it, for the many small cases below.
LayerCords oneCord(ModSource src, ModDest dst, float amountStored) {
    LayerCords c{};
    c.cord[0] = ModCord{ src, dst, amountStored / kCordAmountFullScale };
    c.count = 1;
    return c;
}

}  // namespace

// =============================================================================================
// Summing
// =============================================================================================

TEST_CASE("a destination sums its cords algebraically", "[modmatrix]")
{
    ModMatrix<4> m;
    m.prepare(48000.0);

    LayerCords cords{};
    cords.cord[0] = ModCord{ ModSource::Lfo1Bipolar, ModDest::FilterFreq, 0.50f };
    cords.cord[1] = ModCord{ ModSource::Lfo2Bipolar, ModDest::FilterFreq, 0.25f };
    cords.cord[2] = ModCord{ ModSource::ModWheel,    ModDest::FilterFreq, -0.75f };
    cords.count = 3;

    m.noteOn(0, cords);
    m.setBipolarGroup(0, ModSource::Lfo1Plus, 1.0f);
    m.setBipolarGroup(0, ModSource::Lfo2Plus, 1.0f);
    m.setSource(0, ModSource::ModWheel, 0.0f);
    m.updateBlock();
    REQUIRE(m.value(0, ModDest::FilterFreq) == Approx(0.75f));

    // The manual, on connecting several sources to one input: "Modulation sources are simply
    // added algebraically -- connecting two knobs, one set to -100 and the other set to +100"
    // cancels. Push the wheel to full and the third cord takes 0.75 back off.
    m.setSource(0, ModSource::ModWheel, 1.0f);
    m.updateBlock();
    REQUIRE(m.value(0, ModDest::FilterFreq) == Approx(0.0f).margin(1.0e-6));
}

TEST_CASE("two cords at opposite full scale cancel exactly", "[modmatrix]")
{
    ModMatrix<1> m;
    m.prepare(48000.0);

    LayerCords cords{};
    cords.cord[0] = ModCord{ ModSource::ModWheel, ModDest::AmpVolume,  1.0f };
    cords.cord[1] = ModCord{ ModSource::ModWheel, ModDest::AmpVolume, -1.0f };
    cords.count = 2;

    m.noteOn(0, cords);
    for (float v : { 0.0f, 0.25f, 0.5f, 1.0f }) {
        m.setSource(0, ModSource::ModWheel, v);
        m.updateBlock();
        INFO("wheel at " << v);
        REQUIRE(m.value(0, ModDest::AmpVolume) == Approx(0.0f).margin(1.0e-7));
    }
}

TEST_CASE("lanes are independent", "[modmatrix]")
{
    ModMatrix<4> m;
    m.prepare(48000.0);

    for (int lane = 0; lane < 4; ++lane)
        m.noteOn(lane, oneCord(ModSource::ModWheel, ModDest::FilterFreq,
                               25.0f * static_cast<float>(lane + 1)));
    for (int lane = 0; lane < 4; ++lane) m.setSource(lane, ModSource::ModWheel, 1.0f);
    m.updateBlock();

    for (int lane = 0; lane < 4; ++lane) {
        INFO("lane " << lane);
        REQUIRE(m.value(lane, ModDest::FilterFreq)
                == Approx(0.25f * static_cast<float>(lane + 1)));
    }
}

// =============================================================================================
// Polarity — the manual's own table
// =============================================================================================

TEST_CASE("the three polarity forms are the manual's", "[modmatrix]")
{
    // From the manual's polarity diagram, for a control value of 0, 63 and 127:
    //   "+"  gives    0,   63,  127      -- adds to the initial value
    //   "+-" gives -127,    0, +127      -- centres around zero
    //   "<"  gives -127,  -63,    0      -- subtracts from the initial value
    // Normalised, that is v, 2v-1 and v-1.
    ModMatrix<1> m;
    m.prepare(48000.0);

    struct Case { float control; float plus; float bipolar; float less; };
    const Case cases[] = {
        { 0.0f,        0.0f,       -1.0f,       -1.0f },
        { 63.0f/127.0f, 63.0f/127.0f, 2.0f*63.0f/127.0f - 1.0f, 63.0f/127.0f - 1.0f },
        { 1.0f,        1.0f,        1.0f,        0.0f },
    };

    for (const Case& c : cases) {
        m.setPolarityGroup(0, ModSource::VelocityPlus, c.control);
        INFO("control " << c.control);
        REQUIRE(m.sourceValue(0, ModSource::VelocityPlus)    == Approx(c.plus));
        REQUIRE(m.sourceValue(0, ModSource::VelocityBipolar) == Approx(c.bipolar));
        REQUIRE(m.sourceValue(0, ModSource::VelocityLess)    == Approx(c.less));
    }
}

TEST_CASE("the canonical velocity-to-volume routing behaves as the manual describes",
          "[modmatrix]")
{
    // "In general, < modulation is the proper choice when modulating Volume." With `Vel <` into
    // `AmpVol` at +100 -- which is the corpus's single commonest routing, at exactly this amount
    // -- full velocity must leave the layer's own volume alone and zero velocity must silence it.
    ModMatrix<1> m;
    m.prepare(48000.0);
    m.noteOn(0, oneCord(ModSource::VelocityLess, ModDest::AmpVolume, 100.0f));

    m.setPolarityGroup(0, ModSource::VelocityPlus, 1.0f);
    m.updateBlock();
    REQUIRE(m.value(0, ModDest::AmpVolume) == Approx(0.0f).margin(1.0e-7));

    m.setPolarityGroup(0, ModSource::VelocityPlus, 0.0f);
    m.updateBlock();
    // -1 of full scale. The engine turns that into a gain of 1 + (-1) = 0, which is silence.
    REQUIRE(m.value(0, ModDest::AmpVolume) == Approx(-1.0f));

    // And in between, the linear law reproduces the ordinary velocity-to-amplitude curve: the
    // gain at velocity v is exactly v/127. This is the whole argument for the linear reading
    // rather than the decibel one, so it is asserted rather than only written down.
    for (int v : { 1, 32, 64, 100, 127 }) {
        const float control = static_cast<float>(v) / 127.0f;
        m.setPolarityGroup(0, ModSource::VelocityPlus, control);
        m.updateBlock();
        const float gain = 1.0f + m.value(0, ModDest::AmpVolume)
                                      * modscale::kAmpVolumeGainOffsetAtFullScale;
        INFO("velocity " << v);
        REQUIRE(gain == Approx(control));
    }
}

TEST_CASE("a signed envelope survives the polarity stage", "[modmatrix]")
{
    // The filter and auxiliary envelopes may have negative stage levels -- 3,192 and 6,100 layers
    // in the corpus do -- and that is how a filter envelope sweeps downwards. Clamping a control
    // reading to [0,1] would silently delete every downward sweep in the library.
    ModMatrix<1> m;
    m.prepare(48000.0);
    m.setPolarityGroup(0, ModSource::FilEnvPlus, -0.6f);
    REQUIRE(m.sourceValue(0, ModSource::FilEnvPlus) == Approx(-0.6f));
}

// =============================================================================================
// The latch
// =============================================================================================

TEST_CASE("Filter Q is latched at note-on and nothing moves it afterwards", "[modmatrix][latch]")
{
    REQUIRE(modDestRate(ModDest::FilterRes) == ModRate::NoteOn);
    REQUIRE(modDestRate(ModDest::FilterFreq) == ModRate::Block);

    ModMatrix<1> m;
    m.prepare(48000.0);

    LayerCords cords{};
    cords.cord[0] = ModCord{ ModSource::Lfo1Bipolar, ModDest::FilterRes,  1.0f };
    cords.cord[1] = ModCord{ ModSource::Lfo1Bipolar, ModDest::FilterFreq, 1.0f };
    cords.count = 2;

    // The LFO is at +0.5 when the voice starts, so that is what Q latches.
    m.setBipolarGroup(0, ModSource::Lfo1Plus, 0.5f);
    m.noteOn(0, cords);
    const float latched = m.value(0, ModDest::FilterRes);
    REQUIRE(latched == Approx(0.5f));

    // Now sweep the LFO through its whole range for a hundred blocks. Filter Freq must follow it
    // and Filter Res must not move by a single bit.
    bool freqMoved = false;
    for (int i = 0; i < 100; ++i) {
        const float v = std::sin(static_cast<float>(i) * 0.37f);
        m.setBipolarGroup(0, ModSource::Lfo1Plus, v);
        m.updateBlock();
        if (m.value(0, ModDest::FilterFreq) != Approx(0.5f)) freqMoved = true;
        REQUIRE(m.value(0, ModDest::FilterRes) == latched);   // exact, not approximate
    }
    REQUIRE(freqMoved);
}

TEST_CASE("liveValue and latchedValue refuse to answer for the wrong half", "[modmatrix][latch]")
{
    ModMatrix<1> m;
    m.prepare(48000.0);
    LayerCords cords{};
    cords.cord[0] = ModCord{ ModSource::DC, ModDest::FilterRes,  1.0f };
    cords.cord[1] = ModCord{ ModSource::DC, ModDest::FilterFreq, 1.0f };
    cords.count = 2;
    m.noteOn(0, cords);
    m.updateBlock();

    REQUIRE(m.latchedValue(0, ModDest::FilterRes) == Approx(1.0f));
    REQUIRE(m.liveValue(0, ModDest::FilterRes) == 0.0f);
    REQUIRE(m.liveValue(0, ModDest::FilterFreq) == Approx(1.0f));
    REQUIRE(m.latchedValue(0, ModDest::FilterFreq) == 0.0f);
}

TEST_CASE("every destination the manual marks note-on is latched", "[modmatrix][latch]")
{
    for (ModDest d : { ModDest::FilterRes, ModDest::SampleStart, ModDest::KeySustain,
                       ModDest::SampleRetrigger, ModDest::FilEnvTrigger, ModDest::AuxEnvTrigger,
                       ModDest::Lfo1Trigger, ModDest::Lfo2Trigger }) {
        INFO(modDestName(d));
        REQUIRE(isLatchedDest(d));
    }
    // And the ones it does not mark are live. Filter Freq above all: it is the morph axis and the
    // whole point of the matrix.
    for (ModDest d : { ModDest::FilterFreq, ModDest::Pitch, ModDest::AmpVolume, ModDest::AmpPan,
                       ModDest::Lfo1Rate, ModDest::VolEnvAttack }) {
        INFO(modDestName(d));
        REQUIRE_FALSE(isLatchedDest(d));
    }
}

// =============================================================================================
// Cord-amount modulation
// =============================================================================================

TEST_CASE("a Cord N Amount cord adds to the amount rather than scaling it", "[modmatrix]")
{
    // The corpus is what settles this. Factory layers store a real routing at an amount of
    // exactly 0.00 together with a second cord driving that first cord's `Cord N Amount`: in one
    // measured template, cord 10 is velocity -> amp volume at 0.00 and cord 11 is a knob into
    // Cord 10 Amount at +80. Multiplying would make every one of those patches silent.
    ModMatrix<1> m;
    m.prepare(48000.0);

    LayerCords cords{};
    cords.cord[0] = ModCord{ ModSource::DC,    ModDest::FilterFreq,   0.0f };  // amount 0.00
    cords.cord[1] = ModCord{ ModSource::MidiA, ModDest::Cord1Amount,  0.8f };
    cords.count = 2;
    m.noteOn(0, cords);

    m.setSource(0, ModSource::MidiA, 0.0f);
    m.updateBlock();
    REQUIRE(m.value(0, ModDest::FilterFreq) == Approx(0.0f).margin(1.0e-7));

    m.setSource(0, ModSource::MidiA, 1.0f);
    m.updateBlock();
    REQUIRE(m.effectiveAmount(0, 0) == Approx(0.8f));
    REQUIRE(m.value(0, ModDest::FilterFreq) == Approx(0.8f));
}

TEST_CASE("cord-amount destinations index cord slots, one for one", "[modmatrix]")
{
    REQUIRE(cordAmountDest(1) == ModDest::Cord1Amount);
    REQUIRE(cordAmountDest(24) == ModDest::Cord24Amount);
    REQUIRE(cordAmountDest(0) == ModDest::Off);
    REQUIRE(cordAmountDest(25) == ModDest::Off);
    for (int k = 1; k <= kUserCordCount; ++k) {
        INFO("cord " << k);
        REQUIRE(cordAmountIndex(cordAmountDest(k)) == k);
    }
    REQUIRE(cordAmountIndex(ModDest::FilterFreq) == 0);
}

// =============================================================================================
// All 36 slots
// =============================================================================================

TEST_CASE("all 36 stored cords are applied, not only the 24 the panel edits", "[modmatrix]")
{
    REQUIRE(kMaxCords == 36);
    REQUIRE(kMaxCords == kLayerCordCount);
    REQUIRE(kUserCordCount == 24);

    ModMatrix<1> m;
    m.prepare(48000.0);

    LayerCords cords{};
    for (std::size_t i = 0; i < kMaxCords; ++i)
        cords.cord[i] = ModCord{ ModSource::DC, ModDest::FilterFreq, 1.0f / 36.0f };
    cords.count = kMaxCords;
    m.noteOn(0, cords);
    m.updateBlock();

    // If only 24 were applied this would read 24/36.
    REQUIRE(m.value(0, ModDest::FilterFreq) == Approx(1.0f).epsilon(1.0e-5));
}

// =============================================================================================
// The cord map
// =============================================================================================

TEST_CASE("the five established code mappings are the ones that route", "[cordmap]")
{
    // Source 0 and destination 0 are the all-zero default record.
    REQUIRE(cordSourceForCode(0) == ModSource::Off);
    REQUIRE(cordDestForCode(0) == ModDest::Off);

    // Source 32 + n is real-time controller n: 5,245 of 5,249 presets whose controller labels 10
    // and 11 are the two "Aux" labels carry the preset cords 42->69 and 43->70.
    for (int n = 0; n < kNumRealtimeControllers; ++n) {
        INFO("knob " << n);
        REQUIRE(cordSourceForCode(static_cast<std::uint8_t>(32 + n))
                == realtimeControllerSource(n));
        REQUIRE(cordSourceEvidence(static_cast<std::uint8_t>(32 + n)) == CordEvidence::Proven);
    }
    REQUIRE(cordSourceForCode(31) == ModSource::Off);
    REQUIRE(cordSourceForCode(48) == ModSource::Off);

    // Destination 168 + k is Cord k+1 Amount: 255,828 of 255,969 corpus cords targeting this
    // range point at a slot that is itself patched.
    for (int k = 0; k < kUserCordCount; ++k) {
        INFO("cord amount " << (k + 1));
        REQUIRE(cordDestForCode(static_cast<std::uint8_t>(168 + k)) == cordAmountDest(k + 1));
        REQUIRE(cordDestEvidence(static_cast<std::uint8_t>(168 + k)) == CordEvidence::Proven);
    }
    REQUIRE(cordDestForCode(167) == ModDest::Off);
    REQUIRE(cordDestForCode(192) == ModDest::Off);

    // The three measured ones.
    REQUIRE(cordSourceForCode(12) == ModSource::VelocityLess);
    REQUIRE(cordSourceEvidence(12) == CordEvidence::Measured);
    REQUIRE(cordDestForCode(64) == ModDest::AmpVolume);
    REQUIRE(cordDestEvidence(64) == CordEvidence::Measured);
    REQUIRE(cordDestForCode(56) == ModDest::FilterFreq);
    REQUIRE(cordDestEvidence(56) == CordEvidence::Measured);
}

TEST_CASE("codes with no established meaning answer Off and are never guessed", "[cordmap]")
{
    // The codes that look most promising and are deliberately NOT mapped. 47 is the single most
    // filter-selective destination in the whole corpus (13,146 active cords in filtered layers
    // against 8 in 51,648 bypassed ones) and it is still unmapped, because "this is a filter
    // parameter" is not the same as knowing which one -- and because filter-selectivity turned
    // out not to discriminate at all: SIXTEEN destination codes show ratios between 50:1 and
    // 1,611:1, which cannot all be filter parameters. A layer with a filter is a layer somebody
    // edited, and an edited layer has more cords of every kind.
    //
    // 73..76, 81..83 and 89..91 are the three envelopes' own stage destinations by block
    // position, and they stay unmapped because `ModDest` carries the Proteus 2000's four-stage
    // list (Rates, Attack, Decay, Release) while the corpus needs the XL-7's five: offsets 3 and
    // 4 of the volume block are used TOGETHER in 45 presets, so the block holds at least five
    // entries, and the volume envelope has no Trigger in either manual to be the fifth. Adding
    // Sustain changes the frozen enum, so it is its own change.
    //
    // 8 is the third commonest destination in the corpus and its block position says Key
    // Sustain, which makes no sense of an active cord in 92,222 layers. Unresolved on purpose.
    for (std::uint8_t code : { 8, 47, 48, 49, 73, 74, 75, 76, 81, 82, 104, 144, 151, 161, 167 }) {
        INFO("destination code " << static_cast<int>(code));
        if (code >= 168) continue;
        REQUIRE(cordDestEvidence(code) == CordEvidence::Unknown);
        REQUIRE(cordDestForCode(code) == ModDest::Off);
    }
    // Source codes 20, 21 and 22 sit immediately after Pedal and carry 195,448 cords between
    // them, and they are still NOT mapped: the XL-7 manual prints MIDI Volume, MIDI Pan and MIDI
    // Expression at that position in its source list and the Proteus 2000 manual prints MIDI
    // A-L, the two cannot both be right, and nothing measured in the corpus chooses between them.
    // 96, 104 and 160 are the other big unknowns -- 96 and 104 look like the two LFOs by block
    // position, but each uses six offsets where an LFO needs two, and their "+" form outnumbers
    // their "±" form by better than 100:1, which is backwards for an LFO.
    for (std::uint8_t code : { 20, 21, 22, 96, 104, 144, 160 }) {
        INFO("source code " << static_cast<int>(code));
        REQUIRE(cordSourceEvidence(code) == CordEvidence::Unknown);
        REQUIRE(cordSourceForCode(code) == ModSource::Off);
    }

    // And the tables have not quietly grown. Sources: Key(2) + Velocity(3) + RlsVel + Gate = 7,
    // Pressure/PitchWhl/ModWhl/Pedal = 4, the 16 knobs, and three envelope triples = 9. Off is
    // not counted, because Off is not "resolves to something".
    REQUIRE(knownSourceCodeCount() == 36);
    // Destinations: 24 cord amounts, FiltFreq + FiltRes, AmpVol + AmpPan + RTXfade.
    REQUIRE(knownDestCodeCount() == 29);
}

TEST_CASE("the envelopes and the performance controllers route", "[cordmap]")
{
    // The single biggest routing in the corpus that did not play: the filter envelope's "±" form
    // into filter frequency, 87,047 cords across 5,833 presets. That IS the factory filter sweep.
    REQUIRE(cordSourceForCode(81) == ModSource::FilEnvBipolar);
    REQUIRE(cordDestForCode(56) == ModDest::FilterFreq);

    // Three envelopes, three consecutive blocks, (+, ±, <) in each. Volume first, as the record's
    // own slot order has it.
    REQUIRE(cordSourceForCode(72) == ModSource::VolEnvPlus);
    REQUIRE(cordSourceForCode(73) == ModSource::VolEnvBipolar);
    REQUIRE(cordSourceForCode(74) == ModSource::VolEnvLess);
    REQUIRE(cordSourceForCode(80) == ModSource::FilEnvPlus);
    REQUIRE(cordSourceForCode(82) == ModSource::FilEnvLess);
    REQUIRE(cordSourceForCode(88) == ModSource::AuxEnvPlus);
    REQUIRE(cordSourceForCode(89) == ModSource::AuxEnvBipolar);
    REQUIRE(cordSourceForCode(90) == ModSource::AuxEnvLess);
    // The code after each triple belongs to no envelope and must stay Off.
    REQUIRE(cordSourceForCode(75) == ModSource::Off);
    REQUIRE(cordSourceForCode(83) == ModSource::Off);
    REQUIRE(cordSourceForCode(91) == ModSource::Off);

    // Block 1, anchored on the proven velocity code: Key(+,±), Velocity(+,±,<), RlsVel, Gate.
    // The polarity order is what makes this checkable rather than assumed -- source 11 routes to
    // filter frequency in 89% of its cords and the manual says "± ... Use for LFOs, Filt. Freq.",
    // while the proven 12 routes to amp volume and the manual says "< ... is the proper choice
    // when modulating Volume".
    REQUIRE(cordSourceForCode(8)  == ModSource::KeyPlus);
    REQUIRE(cordSourceForCode(9)  == ModSource::KeyBipolar);
    REQUIRE(cordSourceForCode(10) == ModSource::VelocityPlus);
    REQUIRE(cordSourceForCode(11) == ModSource::VelocityBipolar);
    REQUIRE(cordSourceForCode(12) == ModSource::VelocityLess);
    REQUIRE(cordSourceForCode(13) == ModSource::ReleaseVelocity);
    REQUIRE(cordSourceForCode(14) == ModSource::Gate);
    REQUIRE(cordSourceForCode(15) == ModSource::Off);   // unused in all 104,329 layers

    // Block 2, first four only. Both manuals print these four in this order after Gate; they
    // disagree about what follows, so 20 upwards stays Off (asserted above).
    REQUIRE(cordSourceForCode(16) == ModSource::Pressure);
    REQUIRE(cordSourceForCode(17) == ModSource::PitchWheel);
    REQUIRE(cordSourceForCode(18) == ModSource::ModWheel);
    REQUIRE(cordSourceForCode(19) == ModSource::Pedal);

    // Destination block 8 is three consecutive entries in both manuals, and 64 was already
    // measured, so 65 and 66 follow it.
    REQUIRE(cordDestForCode(57) == ModDest::FilterRes);
    REQUIRE(cordDestForCode(65) == ModDest::AmpPan);
    REQUIRE(cordDestForCode(66) == ModDest::RealtimeCrossfade);
    REQUIRE(cordDestForCode(67) == ModDest::Off);
}

TEST_CASE("compiling cords drops the unroutable and counts them", "[cordmap]")
{
    CordParams stored[kLayerCordCount]{};
    // Routable: knob 0 -> Cord 1 Amount.
    stored[0] = CordParams{ 32, 168, 50.0f };
    // Routable: velocity -> amp volume at the corpus's own commonest amount.
    stored[1] = CordParams{ 12, 64, 100.0f };
    // Not routable: a real cord whose source has no established meaning. 20 is one of the three
    // codes the two manuals disagree about, so it stays unmapped however many cords carry it.
    stored[2] = CordParams{ 20, 56, 75.0f };
    // Not routable: a real cord whose destination has no established meaning.
    stored[3] = CordParams{ 12, 47, -30.0f };
    // Empty slots: 32 of them, and they must NOT count as unresolved.

    LayerCords out{};
    compileCords(stored, kLayerCordCount, out);

    REQUIRE(out.unresolved == 2);
    REQUIRE(out.cord[0].source == ModSource::MidiA);
    REQUIRE(out.cord[0].dest == ModDest::Cord1Amount);
    REQUIRE(out.cord[0].amount01 == Approx(0.5f));
    REQUIRE(out.cord[1].source == ModSource::VelocityLess);
    REQUIRE(out.cord[1].dest == ModDest::AmpVolume);
    REQUIRE(out.cord[1].amount01 == Approx(1.0f));
    REQUIRE(out.cord[2].source == ModSource::Off);
    REQUIRE(out.cord[3].source == ModSource::Off);
}

TEST_CASE("compiled cords keep their slot position, so Cord N Amount still points at cord N",
          "[cordmap]")
{
    // `Cord N Amount` indexes SLOTS. If an unresolved cord were removed from the list rather than
    // blanked in place, every cord after it would shift up one and a knob aimed at cord 7 would
    // scale cord 6 instead. The corpus has unresolved cords scattered through the slot order, so
    // this is the normal case and not an edge one.
    CordParams stored[kLayerCordCount]{};
    stored[0] = CordParams{ 20, 56, 50.0f };        // unresolved (source 20, see above)
    stored[1] = CordParams{ 12, 64, 100.0f };       // routable, must stay at index 1
    stored[2] = CordParams{ 32, 169, 80.0f };       // knob -> Cord 2 Amount, i.e. slot 1

    LayerCords out{};
    compileCords(stored, kLayerCordCount, out);
    REQUIRE(out.cord[1].dest == ModDest::AmpVolume);
    REQUIRE(cordAmountIndex(out.cord[2].dest) == 2);

    ModMatrix<1> m;
    m.prepare(48000.0);
    m.noteOn(0, out);
    m.setSource(0, ModSource::MidiA, 1.0f);
    m.setPolarityGroup(0, ModSource::VelocityPlus, 1.0f);   // Vel< reads 0 at full velocity
    m.updateBlock();
    // Cord 2's amount is 1.00 + 0.80 = 1.80, applied to a Vel< source that reads 0, so the sum is
    // zero -- but the amount itself must show the addition landed on slot 1 and not slot 0.
    REQUIRE(m.effectiveAmount(0, 1) == Approx(1.8f));
    // Slot 0 held the unroutable cord, so it is blank and the knob did not land there. If the
    // compile had packed the list instead of blanking in place, this would be 1.80 and the player
    // would be scaling the wrong routing.
    REQUIRE(m.effectiveAmount(0, 0) == Approx(0.0f));
}

TEST_CASE("a corrupt cord amount cannot reach the audio thread", "[cordmap]")
{
    CordParams stored[2]{};
    stored[0] = CordParams{ 12, 64, 1.0e30f };
    stored[1] = CordParams{ 12, 56, -1.0e30f };
    LayerCords out{};
    compileCords(stored, 2, out);
    REQUIRE(out.cord[0].amount01 == Approx(1.0f));
    REQUIRE(out.cord[1].amount01 == Approx(-1.0f));

    const float nan = std::nanf("");
    CordParams bad[1]{ CordParams{ 12, 64, nan } };
    compileCords(bad, 1, out);
    REQUIRE(std::isfinite(out.cord[0].amount01));
}

// =============================================================================================
// Filter type codes — ADR 0003 part 1
// =============================================================================================

TEST_CASE("the filter type code is carried and the name may answer unknown", "[filtercode]")
{
    char buf[kFilterTypeNameBufferSize];

    const FilterTypeInfo bypass = filterTypeForCode(kFilterBypassCode);
    REQUIRE(bypass.known);
    REQUIRE(bypass.bypass);
    REQUIRE(bypass.modelIndex == 0);
    REQUIRE(std::string(describeFilterTypeCode(kFilterBypassCode, buf, sizeof buf)) == "Bypass");
    REQUIRE(bypass.corpusLayers == 51648);

    // The sixteen codes the group structure pins AND whose model has frames now resolve. 131 is
    // the first of the 33 contiguous twelve-pole codes, so it is MegaSweepz, docs/07's first
    // twelve-pole filter.
    const FilterTypeInfo known = filterTypeForCode(131);
    REQUIRE(known.known);
    REQUIRE_FALSE(known.bypass);
    REQUIRE(known.modelIndex == 4);
    REQUIRE(std::string(describeFilterTypeCode(131, buf, sizeof buf)) == "MegaSweepz");
    REQUIRE(filterModelImplemented(known.modelIndex));

    // A code whose group is pinned but whose model has no frames stays out, and says so WITH THE
    // CODE IN IT, so a player reporting "this one sounds wrong" hands back the number that
    // identifies it. 66 is the VOW group's third code, which would have to be 27 MultiQVox.
    const FilterTypeInfo unknown = filterTypeForCode(66);
    REQUIRE_FALSE(unknown.known);
    REQUIRE(unknown.modelIndex == 0);
    REQUIRE(unknown.name == nullptr);
    REQUIRE(std::string(describeFilterTypeCode(66, buf, sizeof buf)) == "Unknown (code 66)");

    // Every resolved code points at a model the voice filter can actually select.
    for (int code = 0; code < 256; ++code) {
        const auto info = filterTypeForCode(static_cast<std::uint8_t>(code));
        if (info.known && !info.bypass) {
            INFO("code " << code);
            REQUIRE(filterModelImplemented(info.modelIndex));
        }
    }

    // Total: all 256 byte values get an answer and none of them throws or reads out of range.
    for (int code = 0; code < 256; ++code) {
        const auto info = filterTypeForCode(static_cast<std::uint8_t>(code));
        REQUIRE(info.modelIndex >= 0);
        REQUIRE(info.modelIndex <= kFilterTypeNameCount);
        REQUIRE(describeFilterTypeCode(static_cast<std::uint8_t>(code), buf, sizeof buf) != nullptr);
    }
}

TEST_CASE("the filter code census matches what ADR 0003 measured", "[filtercode]")
{
    std::size_t n = 0;
    const FilterTypeCodeCount* census = filterTypeCodeCensus(n);
    REQUIRE(n == kFilterTypeCensusCodes);
    REQUIRE(n == 54);

    std::uint32_t total = 0;
    std::set<std::uint8_t> seen;
    for (std::size_t i = 0; i < n; ++i) {
        total += census[i].layers;
        REQUIRE(seen.insert(census[i].code).second);   // no duplicate codes
        if (i > 0) REQUIRE(census[i - 1].layers >= census[i].layers);  // commonest first
    }
    REQUIRE(total == kFilterTypeCensusLayers);
    REQUIRE(total == 104329);
    REQUIRE(census[0].code == kFilterBypassCode);
}

// =============================================================================================
// LFOs
// =============================================================================================

TEST_CASE("the LFO rate curve reproduces the measured endpoints", "[lfo]")
{
    // docs/12 section 5: rateHz(index) = 1.589135 * 2^(index/35) - 1.507666, fitted to all 72
    // measured index/Hz pairs with a maximum absolute error of 0.00063 Hz, index 0 -> 0.081 Hz
    // and index 127 -> 18.147 Hz.
    REQUIRE(lfoRateFromIndex(0.0f) == Approx(0.081469f).margin(0.001f));
    REQUIRE(lfoRateFromIndex(127.0f) == Approx(18.147f).margin(0.01f));

    // And the inverse round-trips, which is what a `LFO n Rate` cord needs.
    for (float i : { 0.0f, 10.0f, 42.0f, 64.0f, 100.0f, 127.0f }) {
        INFO("index " << i);
        REQUIRE(lfoIndexFromRate(lfoRateFromIndex(i)) == Approx(i).margin(0.02f));
    }
}

TEST_CASE("every LFO shape stays inside [-1, 1] over a whole cycle", "[lfo]")
{
    std::uint32_t rng = 1;
    for (std::uint8_t shape = 0; shape < kLfoShapeCountEngine; ++shape) {
        for (int i = 0; i <= 512; ++i) {
            const float p = static_cast<float>(i) / 512.0f;
            const float v = LfoBank<1>::shapeValue(shape, p, rng);
            INFO("shape " << static_cast<int>(shape) << " phase " << p << " value " << v);
            REQUIRE(std::isfinite(v));
            REQUIRE(v >= -1.0001f);
            REQUIRE(v <= 1.0001f);
        }
    }
}

TEST_CASE("an LFO runs at the rate it was given and is clamped to the hardware's span", "[lfo]")
{
    LfoBank<1> lfo;
    lfo.prepare(48000.0);

    LfoSettings s{};
    s.rateHz = 1.0f;
    s.shapeIndex = static_cast<std::uint8_t>(LfoShape::Sawtooth);
    s.keySync = true;
    lfo.noteOn(0, s);

    // A sawtooth at 1 Hz, advanced by half a second, is half way through its cycle.
    lfo.advance(24000);
    REQUIRE(lfo.phase(0) == Approx(0.5f).margin(1.0e-4));

    s.rateHz = 1000.0f;   // absurd
    lfo.noteOn(0, s);
    REQUIRE(lfo.rateHz(0) == Approx(kLfoMaxHz));
    s.rateHz = 0.0f;
    lfo.noteOn(0, s);
    REQUIRE(lfo.rateHz(0) == Approx(kLfoMinHz));
}

TEST_CASE("a delayed LFO holds at zero until its delay has elapsed", "[lfo]")
{
    LfoBank<1> lfo;
    lfo.prepare(48000.0);
    LfoSettings s{};
    s.rateHz = 4.0f;
    s.shapeIndex = static_cast<std::uint8_t>(LfoShape::Square);
    s.delaySeconds = 0.1f;
    lfo.noteOn(0, s);

    REQUIRE_FALSE(lfo.running(0));
    for (int i = 0; i < 100; ++i) {   // 100 * 32 = 3,200 samples, under 4,800
        lfo.advance(32);
        REQUIRE(lfo.value(0) == 0.0f);
    }
    for (int i = 0; i < 100; ++i) lfo.advance(32);
    REQUIRE(lfo.running(0));
}

// =============================================================================================
// Layer programs
// =============================================================================================

TEST_CASE("a layer with no envelope record falls back rather than playing silence",
          "[layerprogram]")
{
    // `EnvelopeParams` default-constructs with every stage level at zero, which is correct for a
    // parser and silent for a player. 0 of the corpus's 104,329 layers have an all-zero-level
    // volume envelope, so this can only mean the record did not read.
    LayerParams layer{};
    LayerProgram prog{};
    compileLayerProgram(layer, prog);
    REQUIRE(prog.valid);
    REQUIRE_FALSE(prog.hasVolumeEnvelope);
}

TEST_CASE("a volume envelope that never reaches zero is forced to, and counted",
          "[layerprogram][stuck]")
{
    // 20 of the corpus's 104,329 layers store a non-zero Release 2 level on the volume envelope,
    // fourteen of them at a full 100%. A voice whose amplitude envelope never reaches zero never
    // retires, and docs/11 grades a stuck note with a crash.
    LayerParams layer{};
    auto& env = layer.envelope[static_cast<std::size_t>(EnvelopeSlot::Volume)];
    env.stage[0].levelPct = 100.0f;
    env.stage[4].levelPct = 100.0f;
    env.stage[4].rate01 = 0.3f;
    env.stage[5].levelPct = 100.0f;   // the offender

    LayerProgram prog{};
    compileLayerProgram(layer, prog);
    REQUIRE(prog.clampedVolumeRelease);
    REQUIRE(prog.hasVolumeEnvelope);
    const EnvShape& shape = prog.env[static_cast<int>(ProgramEnv::Volume)];
    REQUIRE(shape.level[kEnvSegments - 1] == 0.0f);
    // And it still has a release length, or the note would cut off instead of releasing.
    REQUIRE(shape.seconds[kEnvSegments - 1] > 0.0f);
}

TEST_CASE("envelope rate 0 is an instant segment, not a 1 ms one", "[layerprogram]")
{
    // `EnvShape::seconds == 0` means "skipped, level reached immediately", and the overwhelming
    // majority of factory attack stages store exactly 0. A 1 ms ramp on every note in the library
    // is audible as a soft edge on percussive material.
    REQUIRE(envTimeFromRate01(0.0f) == 0.0f);
    REQUIRE(envTimeFromRate01(1.0f) == Approx(160.0f));
    // Monotonic, and matching the integer version at the panel's own steps.
    REQUIRE(envTimeFromRate01(0.5f) > envTimeFromRate01(0.25f));
    REQUIRE(envTimeFromRate01(64.0f / 127.0f) == Approx(envTimeFromRate(64)).epsilon(0.01));
}

TEST_CASE("the rate ladder reproduces E-MU's printed envelope times", "[layerprogram][envelope]")
{
    // Proteus/1 operation manual p.116, "LFO, DELAY and ENVELOPE TIMES" -- the Release column,
    // which the page's own note makes identical to Alternate Attack. These twelve pairs are the
    // ONLY published rate-to-seconds data for this family; the Proteus 2000 manual and the
    // Proteus Family SysEx specification both give the rate as a bare 0..127 with no unit.
    //
    // This test exists because the assertion it replaced pinned the WRONG thing. The previous
    // ladder was a geometric interpolation between the two documented endpoints, and the test
    // for it asserted that very identity -- f(2r) == f(r)^2 / 0.001 -- so it could only ever
    // confirm the guess. Pin the published data instead, and a future change to the shape
    // between the points stays free while the points themselves cannot drift.
    struct Point { float knob; float seconds; };
    struct Column { const char* name; EnvRateLadder ladder; std::vector<Point> printed; };

    // ALL FOUR printed columns. They are different curves with different ceilings, which is why
    // `envTimeFromRate01` takes a ladder at all: at knob 99 Hold reaches 6.5 s where Decay
    // reaches 40 s and Release 60 s. One ladder for every stage stretched every hold by roughly
    // nine times at the top of the panel.
    const std::vector<Column> columns = {
        { "Alternate Attack / Release", EnvRateLadder::AttackRelease,
          { {5,0.125f},{10,0.25f},{15,0.4f},{20,0.6f},{30,1.2f},{40,2.2f},{50,4.0f},{60,9.0f},
            {75,15.0f},{80,20.0f},{99,60.0f} } },
        { "Hold", EnvRateLadder::Hold,
          { {5,0.125f},{10,0.25f},{20,0.4f},{30,0.8f},{40,1.3f},{50,1.75f},{60,2.3f},{70,3.2f},
            {75,3.5f},{80,4.2f},{99,6.5f} } },
        { "Decay", EnvRateLadder::Decay,
          { {5,0.125f},{10,0.25f},{20,0.4f},{30,0.75f},{40,1.5f},{50,3.0f},{60,5.0f},{70,9.0f},
            {75,12.0f},{80,18.0f},{99,40.0f} } },
        { "Auxiliary Attack", EnvRateLadder::AuxAttack,
          { {5,0.125f},{10,0.25f},{15,0.5f},{20,0.8f},{30,1.5f},{40,2.75f},{50,5.25f},{60,9.0f},
            {75,23.0f},{88,99.0f},{99,136.0f} } },
    };

    for (const Column& c : columns) {
        for (const Point& pt : c.printed) {
            INFO(c.name << ": knob " << pt.knob << " should be " << pt.seconds << " s");
            REQUIRE(envTimeFromRate01(pt.knob / 127.0f, c.ladder)
                    == Approx(pt.seconds).epsilon(0.005));
        }
        float previous = 0.0f;
        for (int panel = 1; panel <= 127; ++panel) {
            const float t = envTimeFromRate01(static_cast<float>(panel) / 127.0f, c.ladder);
            INFO(c.name << ": panel " << panel << " gave " << t << ", previous " << previous);
            REQUIRE(t > previous);
            previous = t;
        }
    }

    // THE POINT OF HAVING FOUR: at the top of the panel they must NOT agree. This is what stops
    // one ladder for every stage coming back.
    REQUIRE(envTimeFromRate01(0.78f, EnvRateLadder::Hold)
            < envTimeFromRate01(0.78f, EnvRateLadder::Decay));
    REQUIRE(envTimeFromRate01(0.78f, EnvRateLadder::Decay)
            < envTimeFromRate01(0.78f, EnvRateLadder::AttackRelease));
    REQUIRE(envTimeFromRate01(0.78f, EnvRateLadder::AttackRelease)
            < envTimeFromRate01(0.78f, EnvRateLadder::AuxAttack));
    // ...and at the bottom they must agree, because every column prints 0.125 s at knob 5.
    REQUIRE(envTimeFromRate01(5.0f / 127.0f, EnvRateLadder::Hold)
            == Approx(envTimeFromRate01(5.0f / 127.0f, EnvRateLadder::Decay)));

    // The two endpoints the Proteus 2000 manual states, which bracket the printed table.
    REQUIRE(envTimeFromRate01(1.0f) == Approx(160.0f));
    REQUIRE(envTimeFromRate01(0.5f / 127.0f) < 0.01f);   // "approximately 1 ms" just above zero

    // Monotonic across the whole range: every step must be slower than the one before, or a
    // player sweeping the panel would hear the envelope speed up somewhere in the middle.
    float previous = 0.0f;
    for (int panel = 1; panel <= 127; ++panel) {
        const float t = envTimeFromRate01(static_cast<float>(panel) / 127.0f);
        INFO("panel " << panel << " gave " << t << " s, previous was " << previous);
        REQUIRE(t > previous);
        previous = t;
    }

    // And the headline consequence: the band the factory library actually uses is musical.
    // Releases across the corpus concentrate at panel 8-47; under the geometric guess that was
    // 2-44 ms, which is a click on note-off rather than a release.
    REQUIRE(envTimeFromRate01(8.0f / 127.0f) > 0.15f);
    REQUIRE(envTimeFromRate01(47.0f / 127.0f) > 3.0f);
    REQUIRE(envTimeFromRate01(47.0f / 127.0f) < 4.0f);
}

TEST_CASE("the manual's skip rule is applied where the data has adjacent equal levels",
          "[layerprogram]")
{
    // "If two adjacent segments have the same level ... the segment will be skipped." The Decay 2
    // stage of almost every factory envelope equals Decay 1, which is how the hardware expresses
    // "hold here".
    LayerParams layer{};
    auto& env = layer.envelope[static_cast<std::size_t>(EnvelopeSlot::Filter)];
    for (int s = 0; s < 6; ++s) { env.stage[s].levelPct = 50.0f; env.stage[s].rate01 = 0.5f; }
    env.stage[0].levelPct = 10.0f;

    LayerProgram prog{};
    compileLayerProgram(layer, prog);
    const EnvShape& shape = prog.env[static_cast<int>(ProgramEnv::Filter)];
    REQUIRE(shape.seconds[0] > 0.0f);       // 0.10 -> different from the default start
    REQUIRE(shape.seconds[1] > 0.0f);       // 0.10 -> 0.50, a real segment
    for (int s = 2; s < kEnvSegments; ++s) {
        INFO("segment " << s);
        REQUIRE(shape.seconds[s] == 0.0f);  // all at 0.50, so all skipped
    }
}

// =============================================================================================
// The real-time contract
// =============================================================================================

TEST_CASE("the modulation path allocates nothing", "[modmatrix][rt]")
{
    // The armed detector in tests/rt is the gate; this is the same assertion inside the unit
    // binary, so a change that starts allocating fails in the test somebody is already running.
    VoiceGroup<4> group;
    group.prepare(48000.0);

    LayerParams layer{};
    auto& env = layer.envelope[static_cast<std::size_t>(EnvelopeSlot::Volume)];
    for (int s = 0; s < 4; ++s) env.stage[s].levelPct = 100.0f;
    env.stage[4].rate01 = 0.3f;
    layer.cord[0] = CordParams{ 12, 64, 100.0f };
    layer.cord[1] = CordParams{ 32, 56, 60.0f };
    layer.cord[2] = CordParams{ 33, 168, 40.0f };

    LayerProgram prog{};
    compileLayerProgram(layer, prog);
    REQUIRE(prog.cords.count > 0);

    std::vector<float> left(512, 0.0f), right(512, 0.0f);

    // Warm everything up outside the measurement: the first call through any of this may touch
    // one-time initialisation that a player pays once and never again.
    for (int lane = 0; lane < 4; ++lane)
        group.startModulated(lane, nullptr, 60, static_cast<std::uint8_t>(60 + lane), 100, 0.5f,
                             &prog, EnvShape::ahdsr(0.01f, 0.0f, 0.1f, 0.8f, 0.2f));
    group.addToBus(left.data(), right.data(), 512);

    const long long before = proteusQaAllocationCount();
    for (int block = 0; block < 64; ++block) {
        for (int lane = 0; lane < 4; ++lane)
            group.startModulated(lane, nullptr, 60, static_cast<std::uint8_t>(60 + lane), 100,
                                 0.5f, &prog,
                                 EnvShape::ahdsr(0.01f, 0.0f, 0.1f, 0.8f, 0.2f));
        group.addToBus(left.data(), right.data(), 512);
        for (int lane = 0; lane < 4; ++lane) group.release(lane);
        group.addToBus(left.data(), right.data(), 512);
    }
    const long long after = proteusQaAllocationCount();

    INFO("allocations across 64 note-on/render/release cycles: " << (after - before));
    REQUIRE(after == before);
}

TEST_CASE("a voice with no program renders exactly as it did before the matrix existed",
          "[modmatrix]")
{
    // The regression guard for everything that already worked: a group whose lanes were started
    // through `start()` must do no matrix work and produce the same samples.
    const EnvShape shape = EnvShape::ahdsr(0.0f, 0.0f, 0.0f, 1.0f, 0.5f);

    VoiceGroup<1> plain, modulated;
    plain.prepare(48000.0);
    modulated.prepare(48000.0);

    plain.start(0, nullptr, 60, 60, 0.5f, shape);
    modulated.startModulated(0, nullptr, 60, 60, 100, 0.5f, nullptr, shape);

    std::vector<float> a(256, 0.0f), b(256, 0.0f), c(256, 0.0f), d(256, 0.0f);
    plain.addToBus(a.data(), b.data(), 256);
    modulated.addToBus(c.data(), d.data(), 256);

    REQUIRE(modulated.program(0) == nullptr);
    for (int i = 0; i < 256; ++i) {
        INFO("sample " << i);
        REQUIRE(a[i] == c[i]);
        REQUIRE(b[i] == d[i]);
    }
}

// =============================================================================================
// End to end: can you actually hear it?
// =============================================================================================
//
// Everything above asserts that the matrix computes the right numbers. These two assert that the
// numbers reach the audio, which is the only claim a player cares about.

namespace {

/// A looping sine, so there is something to modulate without needing a bank. Integer frames per
/// cycle, so the loop is seamless by construction.
struct TestTone {
    std::vector<std::int16_t> pcm;
    SampleRef ref{};

    explicit TestTone(std::uint32_t periodFrames = 100, std::uint32_t cycles = 400) {
        const std::uint32_t total = periodFrames * cycles;
        pcm.resize(total);
        for (std::uint32_t n = 0; n < total; ++n) {
            const double ph = 6.283185307179586 * static_cast<double>(n)
                            / static_cast<double>(periodFrames);
            pcm[n] = static_cast<std::int16_t>(std::lround(std::sin(ph) * 30000.0));
        }
        ref.data[0] = ref.data[1] = pcm.data();
        ref.frames      = total;
        ref.loopStart   = 0;
        ref.loopEnd     = periodFrames;
        ref.loopEnabled = true;
        ref.sampleRate  = 48000;
        ref.channels    = 1;
        ref.id          = 1;
    }
};

/// A layer that holds at full level for the whole test, so the only thing moving the amplitude is
/// the cord under test and not the envelope.
LayerParams sustainingLayer() {
    LayerParams layer{};
    auto& env = layer.envelope[static_cast<std::size_t>(EnvelopeSlot::Volume)];
    for (int s = 0; s < 4; ++s) env.stage[s].levelPct = 100.0f;
    env.stage[4].levelPct = 0.0f;
    env.stage[4].rate01   = 0.5f;
    return layer;
}

/// Peak of |x| over a window.
float peakOver(const std::vector<float>& v, std::size_t from, std::size_t to) {
    float p = 0.0f;
    for (std::size_t i = from; i < to && i < v.size(); ++i)
        p = std::max(p, std::abs(v[i]));
    return p;
}

}  // namespace

TEST_CASE("an LFO patched to amp volume is audible in the rendered output", "[modmatrix][audio]")
{
    TestTone tone;

    LayerParams layer = sustainingLayer();
    // LFO 1 at 4 Hz, triangle, key-synced so the phase is deterministic.
    layer.lfo[0].rateHz     = 4.0f;
    layer.lfo[0].shapeIndex = static_cast<std::uint8_t>(LfoShape::Triangle);
    layer.lfo[0].keySync    = true;

    LayerProgram prog{};
    compileLayerProgram(layer, prog);
    // Patched by hand, because the code for "LFO 1" is not established and a factory preset's own
    // LFO routing therefore does not play yet. A player patching this on the cord page does.
    prog.cords.cord[0] = ModCord{ ModSource::Lfo1Bipolar, ModDest::AmpVolume, 1.0f };
    prog.cords.count = 1;
    prog.modulatesAmpVolume = true;

    VoiceGroup<1> group;
    group.prepare(48000.0);
    group.startModulated(0, &tone.ref, 60, 60, 127, 1.0f, &prog,
                         EnvShape::ahdsr(0.0f, 0.0f, 0.0f, 1.0f, 0.1f));

    // 0.5 s at 48 kHz: two full LFO cycles.
    std::vector<float> left(24000, 0.0f), right(24000, 0.0f);
    group.addToBus(left.data(), right.data(), 24000);

    // A triangle starts at -1, so the first eighth of a cycle is near-silent and the middle of the
    // cycle is at full level. Both windows are a whole number of tone periods, so the peak inside
    // each is a fair reading of the envelope of the signal rather than of its phase.
    const float atTrough = peakOver(left, 0, 600);        // LFO near -1 -> gain near 0
    const float atCrest  = peakOver(left, 5400, 6600);    // LFO near +1 -> gain near 2, clamped

    INFO("trough " << atTrough << "  crest " << atCrest);
    REQUIRE(atCrest > 0.2f);
    REQUIRE(atTrough < atCrest * 0.25f);

    // And the whole render is finite and bounded: a modulated gain must not run away.
    for (float v : left) REQUIRE(std::isfinite(v));
    REQUIRE(peakOver(left, 0, left.size()) <= modscale::kAmpVolumeGainCeiling);
}

TEST_CASE("an envelope patched to filter frequency moves the filter", "[modmatrix][audio]")
{
    // The routing this instrument is built on: an envelope sweeping the morph axis. The cord is
    // patched by hand for the same reason as above.
    TestTone tone;

    LayerParams layer = sustainingLayer();
    // A filter envelope that rises over 100 ms and stays up. The rate is whatever the rate ladder
    // maps to 100 ms, and the ladder moved: it used to be a geometric guess, under which 0.35 was
    // 66 ms, and it is now E-MU's printed table (Proteus/1 manual p.116), under which 0.35 is
    // 2.8 seconds. This test renders half a second, so the old value left the envelope half-risen
    // and the assertion below failed -- correctly. What the test is about is that the cord moves
    // the filter at all, not how fast, so the rate tracks the ladder rather than the ladder being
    // bent to suit the test. 0.0376 * 127 = panel 4.8, which the ladder puts at 0.1 s.
    auto& fenv = layer.envelope[static_cast<std::size_t>(EnvelopeSlot::Filter)];
    fenv.stage[0].levelPct = 100.0f;
    fenv.stage[0].rate01   = 0.0376f;
    for (int s = 1; s < 6; ++s) fenv.stage[s].levelPct = 100.0f;
    layer.filter.typeCode    = 1;      // not bypass, and not a resolvable model either
    layer.filter.frequency01 = 0.05f;  // and therefore NOT the Freq this lane plays: see below

    LayerProgram prog{};
    compileLayerProgram(layer, prog);
    prog.cords.cord[0] = ModCord{ ModSource::FilEnvPlus, ModDest::FilterFreq, 0.9f };
    prog.cords.count = 1;

    VoiceGroup<1> group;
    group.prepare(48000.0);
    // The player's own filter page stands for an unresolved code -- BOTH the model and the Freq.
    // The stored 0.05 above belongs to a filter we declined to identify, so it is not applied; the
    // nearly-closed start the sweep needs comes from the player's own Freq instead. This is the
    // whole of the level fix: 1,133 of Xtreme Lead-1's 1,146 layers carry an unresolved code and
    // 741 of those store Freq 0, and handing that 0 to a live model near-muted them.
    group.setFilterType(2);
    group.setFilterFreq01(0.05f);
    group.startModulated(0, &tone.ref, 60, 60, 127, 1.0f, &prog,
                         EnvShape::ahdsr(0.0f, 0.0f, 0.0f, 1.0f, 0.1f));

    REQUIRE(group.laneFreq01(0) == Approx(0.05f));

    std::vector<float> left(24000, 0.0f), right(24000, 0.0f);
    group.addToBus(left.data(), right.data(), 24000);

    // The filter envelope has risen, so the frequency the filter is tracking has risen with it.
    INFO("filter env level " << group.filterEnvLevel(0) << ", lane freq " << group.laneFreq01(0));
    REQUIRE(group.filterEnvLevel(0) > 0.9f);
    REQUIRE(group.laneFreq01(0) > 0.9f);
    for (float v : left) REQUIRE(std::isfinite(v));
}

// =============================================================================================
// The two cord tiers
// =============================================================================================

TEST_CASE("the preset cord tier is not the layer tier, and nothing merges them", "[cordmap]")
{
    // The manual: "24 cords per layer, (and 12 more cords per preset)". Both tiers store more
    // slots than the hardware has cords and the surplus is always empty -- 36 slots for 24 at
    // layer level, 12 or 16 for 12 at preset level, with preset slots 9..15 patched in 0 of 7,331
    // presets.
    REQUIRE(kPresetCordCount == 12);
    REQUIRE(kUserCordCount == 24);
    REQUIRE(kPresetCordCountMax == 16);     // PresetParams: the newer record's slot count
    REQUIRE(kMaxCords == 36);               // the layer record's slot count

    // The destinations are a DIFFERENT space. At layer level a cord targeting 168+k points at a
    // patched slot k in 99.94% of cases; at preset level a cord targeting 128+k does so in 8.36%,
    // which is chance. So the layer map must resolve nothing for a preset's codes, and this is
    // what stops a future mapping being added to the shared table without noticing the split.
    for (int code = 128; code <= 143; ++code) {
        INFO("preset destination code " << code);
        REQUIRE(cordDestForCode(static_cast<std::uint8_t>(code)) == ModDest::Off);
        REQUIRE(cordDestEvidence(static_cast<std::uint8_t>(code)) == CordEvidence::Unknown);
    }
    // 69 and 70 are the preset destinations that knobs 10 and 11 reach in 100% of the direct
    // cords that get there, and knowing "it is one of the two" is not knowing which.
    for (int code : { 69, 70, 156, 157, 158, 159 }) {
        INFO("preset destination code " << code);
        REQUIRE(cordDestForCode(static_cast<std::uint8_t>(code)) == ModDest::Off);
    }

    // A preset's cords therefore compile to nothing routed, and every patched one is counted
    // rather than silently discarded.
    CordParams preset[kPresetCordCountMax]{};
    preset[0] = CordParams{ 42, 69, 100.0f };    // knob 10 -> preset aux 1, in 5,245 presets
    preset[1] = CordParams{ 43, 70, 100.0f };    // knob 11 -> preset aux 2, in 5,244
    preset[2] = CordParams{ 44, 140, 100.0f };   // knob 12 -> an effects destination
    LayerCords out{};
    compileCords(preset, kPresetCordCountMax, out);
    REQUIRE(out.unresolved == 3);
    for (std::size_t i = 0; i < out.count; ++i) REQUIRE(out.cord[i].source == ModSource::Off);
}

TEST_CASE("the source and destination lists account for the manual's count of 64", "[modmatrix]")
{
    // The manual's product description says "The 64 modulation sources include three multistage
    // envelopes and two LFOs per layer" and "connect modulation sources to 64 destinations".
    // These enums hold 76 and 64 non-Off entries, and the difference is accounted for exactly
    // rather than being a sign that something is missing:
    //
    //   DESTINATIONS: 64 is exact. The manual's list expands to 40 named destinations plus
    //   "Cord 1-24 Amount", which is 24. 40 + 24 = 64.
    //
    //   SOURCES: the manual's list through the eight clock divisors expands to exactly 64 with
    //   the Proteus 2000's twelve controllers (MIDI A-L). The extras are the XL-7's four further
    //   knobs (MIDI M-P, which the preset record's sixteen controller labels confirm) and the
    //   eight arithmetic modifiers, which the same sentence counts separately: "The patch bay
    //   also contains a set of arithmetic modifiers". 64 + 4 + 8 = 76.
    REQUIRE(kNumModSources == 77);   // 76 + Off
    REQUIRE(kNumModDests == 65);     // 64 + Off

    // The 24 cord-amount destinations are the tail of the destination list, so the named ones
    // come to 40.
    REQUIRE(static_cast<int>(ModDest::Count) - static_cast<int>(ModDest::Cord1Amount) == 24);
    REQUIRE(static_cast<int>(ModDest::Cord1Amount) - 1 == 40);

    // The four extra controllers, and the eight modifiers after the clock divisors.
    REQUIRE(kNumRealtimeControllers == 16);
    REQUIRE(static_cast<int>(ModSource::Count) - static_cast<int>(ModSource::DC) == 8);
}

// =============================================================================================
// The layer's own key window
// =============================================================================================

TEST_CASE("a key window of 0..0 is an unwritten field, not a silent layer",
          "[layerprogram][keywindow]")
{
    // 1,666 of the corpus's 104,329 layers store 0..0, and every one of them has sample zones on
    // real keys -- measured across all seventeen banks. A layer that genuinely sounded only on
    // key 0 would have its zones there too, and none does. So the record was never written, and
    // the hardware's own default is the whole keyboard. Reading it literally silences 1,666
    // audible layers the moment `VoiceEngine::noteOn` honours the window, which it now does.
    LayerParams layer{};
    layer.keyWindow.low  = 0;
    layer.keyWindow.high = 0;

    LayerProgram prog{};
    compileLayerProgram(layer, prog);
    REQUIRE(prog.keyLow == 0);
    REQUIRE(prog.keyHigh == 127);
}

TEST_CASE("a narrowed key window survives compilation exactly", "[layerprogram][keywindow]")
{
    // The window IS the key mapping for 95.4% of the corpus: a drum layer's zone spans the whole
    // keyboard and the window is what pins it to one key. Nothing here may widen, round or clamp
    // it -- a one-key window has to come out a one-key window.
    LayerParams layer{};
    layer.keyWindow.low  = 43;
    layer.keyWindow.high = 47;
    LayerProgram prog{};
    compileLayerProgram(layer, prog);
    REQUIRE(prog.keyLow == 43);
    REQUIRE(prog.keyHigh == 47);

    LayerParams oneKey{};
    oneKey.keyWindow.low  = 59;
    oneKey.keyWindow.high = 59;
    LayerProgram oneKeyProg{};
    compileLayerProgram(oneKey, oneKeyProg);
    REQUIRE(oneKeyProg.keyLow == 59);
    REQUIRE(oneKeyProg.keyHigh == 59);

    // 0..127 is a layer that really does span the keyboard and must not be touched either.
    LayerParams wide{};
    LayerProgram wideProg{};
    compileLayerProgram(wide, wideProg);
    REQUIRE(wideProg.keyLow == 0);
    REQUIRE(wideProg.keyHigh == 127);
}

TEST_CASE("the velocity window is read but NOT acted on", "[layerprogram][keywindow]")
{
    // It parses, cleanly -- zero degenerate values across the corpus -- and `VoiceEngine::noteOn`
    // deliberately does not gate on it. `epo:Wurly` in Vintage Pro is a three-way velocity split
    // whose two upper layers are both stored at -96 dB, which the engine treats as "turned off":
    // gate on velocity and a hard keystroke finds only those two and the patch goes silent. Six
    // real Vintage Pro patches do this. Either -96 dB is not really off on them or the velocity
    // decode is wrong, and until one measurement settles it the velocity half stays out. This
    // test records that the DATA is there and correct, so whoever ships the gate has it ready.
    LayerParams layer{};
    layer.velocityWindow.low  = 81;
    layer.velocityWindow.high = 119;
    LayerProgram prog{};
    compileLayerProgram(layer, prog);
    REQUIRE(prog.velLow == 81);
    REQUIRE(prog.velHigh == 119);

    // And unlike the key window, 0..0 on velocity is left exactly as it reads: no measurement
    // says it is an unwritten field, and inventing a second rule from the first one's evidence is
    // how a guess becomes a fact.
    LayerParams zero{};
    zero.velocityWindow.low  = 0;
    zero.velocityWindow.high = 0;
    LayerProgram zeroProg{};
    compileLayerProgram(zero, zeroProg);
    REQUIRE(zeroProg.velLow == 0);
    REQUIRE(zeroProg.velHigh == 0);
}
