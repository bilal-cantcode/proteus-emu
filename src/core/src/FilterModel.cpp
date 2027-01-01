#include "proteus/FilterModel.h"

#include <cmath>
#include <initializer_list>

// The 50 Z-plane filter types as data. Names, orders and classes are from docs/07-filter-types.md.
// The cutoff axes are E-MU's published curves. The frames are hand-designed: the 13 conventional
// types are textbook, the vowels come from formant tables, and the rest are approximations of their
// class. Replace any of them with fitted frames via loadFilterModel() and nothing in the DSP changes.

namespace proteus {
namespace {

// --- section builders ------------------------------------------------------
// SectionFrame is { freqRatio, q, mLP, mBP, mHP, gain }.
constexpr SectionFrame lp(float ratio, float q) {
    return SectionFrame{ ratio, q, 1.0f, 0.0f, 0.0f, 1.0f };
}
constexpr SectionFrame hp(float ratio, float q) {
    return SectionFrame{ ratio, q, 0.0f, 0.0f, 1.0f, 1.0f };
}
// Normalised bandpass: the raw TPT BP peaks at Q, so 1/q makes it peak at `level`.
constexpr SectionFrame bp(float ratio, float q, float level) {
    return SectionFrame{ ratio, q, 0.0f, 1.0f, 0.0f, level / q };
}

// --- Butterworth section Q values, Q_m = 1 / (2 cos((2m-1)pi/2n)) ------------
constexpr float kBw2[1]  = { 0.70710678f };
constexpr float kBw4[2]  = { 0.54119610f, 1.30656296f };
constexpr float kBw6[3]  = { 0.51763809f, 0.70710678f, 1.93185165f };
constexpr float kBw12[6] = { 0.50431448f, 0.54119610f, 0.63023621f,
                             0.82133982f, 1.30656296f, 3.83064446f };

// Cascaded-identical bandpass Q for a 1-octave -3 dB bandwidth over n sections:
// 1 + Q^2 * delta^2 = 2^(1/n) with delta = sqrt(2) - 1/sqrt(2), so delta^2 = 1/2.
constexpr float kBp1 = 1.41421356f;   // n = 1  ->  2-pole
constexpr float kBp2 = 0.91018027f;   // n = 2  ->  4-pole
constexpr float kBp3 = 0.72100096f;   // n = 3  ->  6-pole

inline float dbLin(float db) { return std::pow(10.0f, db * 0.05f); }

// A peaking EQ is the input with its band-pass part scaled: lp + G*k*bp + hp. A notch is the same
// with G = 0. k is 1/q, and because the Q knob multiplies q afterwards it also lifts the peak.
inline SectionFrame bell(float ratio, float q, float db) {
    return SectionFrame{ ratio, q, 1.0f, dbLin(db) / q, 1.0f, 1.0f };
}
constexpr SectionFrame notch(float ratio, float q) {
    return SectionFrame{ ratio, q, 1.0f, 0.0f, 1.0f, 1.0f };
}
inline ModelFrame frame(std::initializer_list<SectionFrame> list) {
    ModelFrame fr{};
    int i = 0;
    for (const auto& x : list) if (i < kMaxSections) fr.s[i++] = x;
    return fr;
}

// --- vowel formant tables ---------------------------------------------------
// Hz, bandwidth Hz, level dB. Male formants; bandwidths give Q = F / BW directly.
// freqRatio is relative to refHz = 1000, so a fitter can emit ratios unchanged.
struct Formant { float hz; float bw; float db; };

constexpr Formant kOoh[6] = {               // /u/
    { 320.0f,  70.0f,   0.0f }, { 800.0f,  90.0f, -12.0f }, { 2500.0f, 160.0f, -22.0f },
    { 3300.0f, 200.0f, -28.0f }, { 3750.0f, 250.0f, -32.0f }, { 4900.0f, 300.0f, -36.0f }
};
constexpr Formant kAah[6] = {               // /a/
    { 730.0f,  90.0f,   0.0f }, { 1090.0f, 110.0f,  -5.0f }, { 2440.0f, 170.0f, -12.0f },
    { 3300.0f, 200.0f, -22.0f }, { 3750.0f, 250.0f, -28.0f }, { 4900.0f, 300.0f, -34.0f }
};
constexpr Formant kEee[6] = {               // /i/
    { 270.0f,  60.0f,   0.0f }, { 2290.0f, 100.0f, -14.0f }, { 3010.0f, 160.0f, -18.0f },
    { 3300.0f, 200.0f, -24.0f }, { 3750.0f, 250.0f, -30.0f }, { 4900.0f, 300.0f, -36.0f }
};

// Alternating signs on adjacent formants: without them the skirts of neighbouring
// formants add in phase between the peaks and fill in the valleys, which is exactly
// the failure parallel formant synthesis is known for (Klatt 1980).
ModelFrame vowelFrame(const Formant* f, int n) {
    ModelFrame fr{};
    for (int i = 0; i < n; ++i) {
        const float sign = (i % 2 == 0) ? 1.0f : -1.0f;
        fr.s[i] = bp(f[i].hz * 0.001f, f[i].hz / f[i].bw, sign * dbLin(f[i].db));
    }
    return fr;
}

ModelFrame lpFrame(const float* qs, int n, const float* ratios = nullptr) {
    ModelFrame fr{};
    for (int i = 0; i < n; ++i) fr.s[i] = lp(ratios ? ratios[i] : 1.0f, qs[i]);
    return fr;
}

ModelFrame hpFrame(const float* qs, int n) {
    ModelFrame fr{};
    for (int i = 0; i < n; ++i) fr.s[i] = hp(1.0f, qs[i]);
    return fr;
}

ModelFrame bpFrame(float q, int n) {
    ModelFrame fr{};
    for (int i = 0; i < n; ++i) fr.s[i] = bp(1.0f, q, 1.0f);
    return fr;
}

// --- the table --------------------------------------------------------------
FilterModel g_models[kNumFilterTypes + 1];

struct Stub { const char* name; std::uint8_t poles; FilterClass cls; };

// Every one of the 50, in docs/07 order, so indices match the manual.
constexpr Stub kStubs[kNumFilterTypes] = {
    { "Smooth",       2,  FilterClass::LPF },  { "Classic",      4,  FilterClass::LPF },
    { "Steeper",      6,  FilterClass::LPF },  { "MegaSweepz",   12, FilterClass::LPF },
    { "EarlyRizer",   12, FilterClass::LPF },  { "Millennium",   12, FilterClass::LPF },
    { "KlubKlassik",  12, FilterClass::LPF },  { "BassBox-303",  12, FilterClass::LPF },
    { "Shallow",      2,  FilterClass::HPF },  { "Deeper",       4,  FilterClass::HPF },
    { "Band-pass1",   2,  FilterClass::BPF },  { "Band-pass2",   4,  FilterClass::BPF },
    { "ContraBand",   6,  FilterClass::BPF },  { "Swept1>1oct",  6,  FilterClass::EQPlus },
    { "Swept2>1oct",  6,  FilterClass::EQPlus }, { "Swept3>1oct", 6,  FilterClass::EQPlus },
    { "DJAlkaline",   12, FilterClass::EQPlus }, { "AceOfBass",   12, FilterClass::EQPlus },
    { "TB-OrNot-TB",  12, FilterClass::EQPlus }, { "BolandBass",  12, FilterClass::EQPlus },
    { "BassTracer",   12, FilterClass::EQPlus }, { "RogueHertz",  12, FilterClass::EQPlus },
    { "RazorBlades",  12, FilterClass::EQMinus }, { "RadioCraze", 12, FilterClass::EQMinus },
    { "AahAyEeh",     6,  FilterClass::VOW },  { "Ooh-To-Aah",   6,  FilterClass::VOW },
    { "MultiQVox",    12, FilterClass::VOW },  { "Ooh-To-Eee",   12, FilterClass::VOW },
    { "TalkingHedz",  12, FilterClass::VOW },  { "Eeh-To-Aah",   12, FilterClass::VOW },
    { "UbuOrator",    12, FilterClass::VOW },  { "DeepBouche",   12, FilterClass::VOW },
    { "PhazeShift1",  6,  FilterClass::PHA },  { "PhazeShift2",  6,  FilterClass::PHA },
    { "FreakShifta",  12, FilterClass::PHA },  { "CruzPusher",   12, FilterClass::PHA },
    { "FlangerLite",  6,  FilterClass::FLG },  { "AngelzHairz",  12, FilterClass::FLG },
    { "DreamWeava",   12, FilterClass::FLG },  { "MeatyGizmo",   12, FilterClass::REZ },
    { "DeadRinger",   12, FilterClass::REZ },  { "ZoomPeaks",    12, FilterClass::REZ },
    { "AcidRavage",   12, FilterClass::REZ },  { "BassOMatic",   12, FilterClass::REZ },
    { "LucifersQ",    12, FilterClass::REZ },  { "ToothComb",    12, FilterClass::REZ },
    { "EarBender",    12, FilterClass::WAH },  { "FuzziFace",    12, FilterClass::DST },
    { "BlissBatz",    6,  FilterClass::SFX },  { "KlangKling",   12, FilterClass::SFX }
};

// THE CUTOFF CURVES ARE E-MU'S. The Proteus Family SysEx specification prints the function the
// front panel uses to turn Freq 0..255 into Hz:
//     fil_freq(input, maxHz, mul):  maxHz * (mul/1024)^(255 - input)
// with (20000, 1002) for the low-passes, (18000, 1003) for the high-passes and (10000, 1006) for
// the band-passes and swept EQs. That is exactly this model's log-frequency axis with the centre at
// the TOP, so the three constants are the published ones and not a fit.
void applyAxis(FilterModel& m, float maxHz, float mul) {
    m.refHz        = maxHz;
    m.freqSpanOct  = 255.0f * std::log2(1024.0f / mul);
    m.freqCenter01 = 1.0f;
}

void applyConventional(FilterModel& m) {
    switch (m.cls) {
        case FilterClass::HPF: applyAxis(m, 18000.0f, 1003.0f); break;
        case FilterClass::BPF:
        case FilterClass::EQPlus:
        case FilterClass::EQMinus:
        case FilterClass::PHA:
        case FilterClass::FLG:
        case FilterClass::REZ:
        case FilterClass::WAH:
        case FilterClass::SFX: applyAxis(m, 10000.0f, 1006.0f); break;
        default:               applyAxis(m, 20000.0f, 1002.0f); break;
    }
    m.morphOffset  = 0.0f;
    m.morphDepth   = 0.0f;      // Freq is a plain cutoff: no morph, by design
    m.topology     = Topology::Series;
    m.provenance   = Provenance::HandDesigned;
    m.fitErrorDb   = -1.0f;
}

void applySweeper(FilterModel& m) {
    applyConventional(m);
    m.morphDepth = 1.0f;        // the 12-pole types: Freq drives cutoff *and* morph
}

void applyVowel(FilterModel& m) {
    m.refHz        = 1000.0f;
    m.freqSpanOct  = 1.0f;      // +/- half an octave of formant transposition
    m.freqCenter01 = 0.5f;
    m.morphOffset  = 0.0f;
    m.morphDepth   = 1.0f;
    m.topology     = Topology::Parallel;
    m.provenance   = Provenance::HandDesigned;
    m.fitErrorDb   = -1.0f;
}

bool buildTable() {
    for (int i = 1; i <= kNumFilterTypes; ++i) {
        const Stub& st = kStubs[i - 1];
        FilterModel& m = g_models[i];
        m = FilterModel{};
        m.name     = st.name;
        m.id       = static_cast<std::uint8_t>(i);
        m.cls      = st.cls;
        m.poles    = st.poles;
        m.sections = static_cast<std::uint8_t>(st.poles / 2);
        // Topology for the not-yet-designed types follows the docs/05 decision, so
        // that fitting one later does not also mean changing its topology.
        m.topology = (st.cls == FilterClass::VOW || st.cls == FilterClass::REZ)
                         ? Topology::Parallel : Topology::Series;
        // FuzziFace and the hot-Q REZ types are the ones that want the saturator
        // inside the loop; flagged here so it costs the other 45 nothing.
        m.inLoopSaturation = (st.cls == FilterClass::DST);
        m.provenance = Provenance::Unimplemented;
        m.fitErrorDb = -1.0f;
    }

    // --- tier A, the 13 conventional types. Textbook, not approximations. -----
    {   // 1 Smooth, 2-pole LPF
        FilterModel& m = g_models[1]; applyConventional(m);
        m.a = lpFrame(kBw2, 1); m.b = m.a;
        m.makeupGainDb = 0.6f;
    }
    {   // 2 Classic, 4-pole LPF
        FilterModel& m = g_models[2]; applyConventional(m);
        m.a = lpFrame(kBw4, 2); m.b = m.a;
        m.makeupGainDb = 0.5f;
    }
    {   // 3 Steeper, 6-pole LPF
        FilterModel& m = g_models[3]; applyConventional(m);
        m.a = lpFrame(kBw6, 3); m.b = m.a;
        m.makeupGainDb = 0.5f;
    }
    {   // 4 MegaSweepz, 12-pole LPF — broad resonant sweep
        FilterModel& m = g_models[4]; applySweeper(m);
        static constexpr float rB[6] = { 0.50f, 0.60f, 0.75f, 0.90f, 1.00f, 1.00f };
        static constexpr float qB[6] = { 0.60f, 0.70f, 0.90f, 1.20f, 2.50f, 8.00f };
        m.a = lpFrame(kBw12, 6); m.b = lpFrame(qB, 6, rB);
        m.makeupGainDb = -0.3f;
    }
    {   // 5 EarlyRizer, 12-pole LPF — opens upward across the morph
        FilterModel& m = g_models[5]; applySweeper(m);
        static constexpr float rB[6] = { 1.00f, 1.10f, 1.25f, 1.50f, 1.80f, 2.20f };
        static constexpr float qB[6] = { 0.55f, 0.60f, 0.70f, 0.90f, 1.50f, 4.50f };
        m.a = lpFrame(kBw12, 6); m.b = lpFrame(qB, 6, rB);
        m.makeupGainDb = 1.4f;
    }
    {   // 6 Millennium, 12-pole LPF — two resonant peaks at frame B
        FilterModel& m = g_models[6]; applySweeper(m);
        static constexpr float rB[6] = { 0.70f, 0.70f, 1.00f, 1.00f, 1.40f, 1.40f };
        static constexpr float qB[6] = { 0.60f, 4.00f, 0.70f, 5.00f, 0.80f, 3.00f };
        m.a = lpFrame(kBw12, 6); m.b = lpFrame(qB, 6, rB);
        m.makeupGainDb = -7.8f;
    }
    {   // 7 KlubKlassik, 12-pole LPF — single hard peak at the cutoff
        FilterModel& m = g_models[7]; applySweeper(m);
        static constexpr float qB[6] = { 0.51f, 0.55f, 0.60f, 0.80f, 1.30f, 6.00f };
        m.a = lpFrame(kBw12, 6); m.b = lpFrame(qB, 6);
        m.makeupGainDb = 0.2f;
    }
    {   // 8 BassBox-303, 12-pole LPF — squelch
        FilterModel& m = g_models[8]; applySweeper(m);
        static constexpr float qA[6] = { 0.51f, 0.52f, 0.56f, 0.70f, 1.00f, 1.60f };
        static constexpr float qB[6] = { 0.51f, 0.51f, 0.55f, 0.70f, 1.20f, 12.00f };
        m.a = lpFrame(qA, 6); m.b = lpFrame(qB, 6);
        m.makeupGainDb = 1.8f;
    }
    {   // 9 Shallow, 2-pole HPF
        FilterModel& m = g_models[9]; applyConventional(m);
        m.a = hpFrame(kBw2, 1); m.b = m.a;
        m.makeupGainDb = 1.6f;
    }
    {   // 10 Deeper, 4-pole HPF
        FilterModel& m = g_models[10]; applyConventional(m);
        m.a = hpFrame(kBw4, 2); m.b = m.a;
        m.makeupGainDb = 1.5f;
    }
    {   // 11 Band-pass1, 2-pole BPF, one octave wide
        FilterModel& m = g_models[11]; applyConventional(m);
        m.a = bpFrame(kBp1, 1); m.b = m.a;
        m.makeupGainDb = 4.7f;
    }
    {   // 12 Band-pass2, 4-pole BPF, one octave wide
        FilterModel& m = g_models[12]; applyConventional(m);
        m.a = bpFrame(kBp2, 2); m.b = m.a;
        m.makeupGainDb = 3.4f;
    }
    {   // 13 ContraBand, 6-pole BPF, one octave wide
        FilterModel& m = g_models[13]; applyConventional(m);
        m.a = bpFrame(kBp3, 3); m.b = m.a;
        m.makeupGainDb = 2.9f;
    }

    // --- tier B, three vowels: the parallel-topology proof --------------------
    {   // 25 AahAyEeh, 6-pole VOW
        FilterModel& m = g_models[25]; applyVowel(m);
        m.a = vowelFrame(kAah, 3); m.b = vowelFrame(kEee, 3);
        m.makeupGainDb = 9.9f;
    }
    {   // 26 Ooh-To-Aah, 6-pole VOW
        FilterModel& m = g_models[26]; applyVowel(m);
        m.a = vowelFrame(kOoh, 3); m.b = vowelFrame(kAah, 3);
        m.makeupGainDb = 10.2f;
    }
    {   // 28 Ooh-To-Eee, 12-pole VOW
        FilterModel& m = g_models[28]; applyVowel(m);
        m.a = vowelFrame(kOoh, 6); m.b = vowelFrame(kEee, 6);
        m.makeupGainDb = 8.9f;
    }

    // --- the other 34. APPROXIMATIONS, and marked as such in docs/07. The name, class, pole
    // count and cutoff axis are E-MU's; the shapes are ours, designed from each class's published
    // description so that a preset naming one gets a filter of the right kind rather than none.
    const auto set = [](int i, ModelFrame a, ModelFrame b) {
        FilterModel& m = g_models[i];
        applySweeper(m);
        m.a = a;
        m.b = b;
    };

    // Swept parametric EQ: Freq sweeps it, Q is its GAIN from -24 to +23.6 dB (Filter Table 4).
    // Three sections share the gain. The names give the width: one octave throughout, or two or
    // three octaves at the bottom of the sweep narrowing to one at the top.
    const auto swept = [&](int i, float qLow) {
        set(i, frame({ bell(1, qLow, 0), bell(1, qLow, 0), bell(1, qLow, 0) }),
               frame({ bell(1, kBp1, 0), bell(1, kBp1, 0), bell(1, kBp1, 0) }));
        g_models[i].qIsGain = true;
    };
    swept(14, kBp1); swept(15, 0.667f); swept(16, 0.404f);

    // EQ+: a low-pass whose body carries boosts. No boost sits more than two octaves under the
    // cutoff: below that the hardware's 16-bit coefficient code steps audibly as Freq sweeps.
    set(17, frame({ lp(1.6f,0.6f), lp(1.6f,1.1f), bell(1,2,9), bell(0.5f,1.5f,4), bell(2,2,3), bell(0.25f,1,2) }),
            frame({ lp(2,0.6f), lp(2,1.3f), bell(1,4,12), bell(0.5f,2,6), bell(1.5f,3,6), bell(0.25f,1,2) }));
    set(18, frame({ lp(3,0.7f), bell(0.25f,0.8f,8), bell(0.4f,0.9f,5), bell(1,1.5f,3), bell(0.5f,1,2), bell(2,1,1) }),
            frame({ lp(3,0.9f), bell(0.25f,0.9f,10), bell(0.35f,0.9f,6), bell(1,2,4), bell(0.5f,1,2), bell(2,1,1) }));
    set(19, frame({ lp(1,0.6f), lp(1,1.3f), bell(0.95f,4,8), bell(0.5f,1,3), bell(0.25f,1,3), bell(2,1,0) }),
            frame({ lp(1,0.6f), lp(1,1.6f), bell(0.95f,7,12), bell(0.5f,1,2), bell(0.1f,1,3), bell(2,1,0) }));
    set(20, frame({ lp(1.5f,0.6f), lp(1.5f,0.9f), bell(0.4f,1,8), bell(0.2f,1,6), bell(1,2,4), bell(0.1f,1,2) }),
            frame({ lp(1.5f,0.6f), lp(1.5f,1.1f), bell(0.3f,1,9), bell(0.25f,1,6), bell(1,3,7), bell(0.1f,1,2) }));
    set(21, frame({ lp(2,0.7f), bell(1,3,9), bell(0.5f,2,6), bell(0.25f,1.2f,4), bell(0.3f,1,3), bell(2,2,2) }),
            frame({ lp(2,0.9f), bell(1,5,12), bell(0.5f,3,6), bell(0.25f,1.2f,5), bell(0.3f,1,4), bell(2,2,2) }));
    set(22, frame({ bell(1,4,9), bell(1.7f,5,7), bell(2.9f,5,6), bell(0.6f,4,5), bell(4.1f,5,4), lp(5,0.7f) }),
            frame({ bell(1,6,12), bell(1.3f,6,8), bell(1.9f,6,7), bell(0.7f,5,6), bell(2.6f,6,5), lp(4,0.7f) }));
    // EQ-: cuts.
    set(23, frame({ notch(0.25f,1.5f), notch(0.5f,1.5f), notch(1,1.5f), notch(2,1.5f), notch(4,1.5f), notch(8,1.5f) }),
            frame({ notch(0.35f,2.5f), notch(0.6f,2.5f), notch(1,2.5f), notch(1.6f,2.5f), notch(2.6f,2.5f), notch(4.2f,2.5f) }));
    set(24, frame({ hp(0.5f,0.8f), lp(3,0.8f), bell(1.2f,2,7), notch(0.7f,2), notch(2,2), bell(1.6f,3,5) }),
            frame({ hp(0.3f,0.8f), lp(1.8f,0.8f), bell(0.9f,3,9), notch(0.6f,2), notch(1.4f,2), bell(1.1f,4,5) }));

    // Phasers and flangers: notches. A phaser's are spaced in octaves, a flanger's harmonically.
    set(33, frame({ notch(0.4f,0.9f), notch(1,0.9f), notch(2.5f,0.9f) }),
            frame({ notch(0.4f,1.4f), notch(1,1.4f), notch(2.5f,1.4f) }));
    set(34, frame({ notch(0.25f,0.7f), notch(1,0.7f), notch(4,0.7f) }),
            frame({ notch(0.5f,1.2f), notch(1,1.2f), notch(2,1.2f) }));
    set(49, frame({ notch(0.5f,1), bell(1,3,8), notch(2,1) }),
            frame({ notch(0.7f,2), bell(1,6,12), notch(1.4f,2) }));
    set(35, frame({ notch(0.2f,1), notch(0.45f,1), notch(1,1), notch(2.2f,1), notch(5,1), bell(1.5f,3,5) }),
            frame({ notch(0.4f,2), notch(0.65f,2), notch(1,2), notch(1.6f,2), notch(2.5f,2), bell(1.25f,5,8) }));
    set(36, frame({ notch(0.3f,1.2f), bell(0.55f,3,5), notch(1,1.2f), bell(1.8f,3,5), notch(3.3f,1.2f), lp(6,0.7f) }),
            frame({ notch(0.5f,2), bell(0.7f,4,8), notch(1,2), bell(1.4f,4,8), notch(2,2), lp(4,0.7f) }));
    set(37, frame({ notch(1,2), notch(3,5), notch(5,8) }), frame({ notch(0.5f,2), notch(1.5f,5), notch(2.5f,8) }));
    set(38, frame({ notch(1,2), notch(2,4), notch(3,6), notch(4,8), notch(5,10), notch(6,12) }),
            frame({ notch(0.4f,2), notch(0.8f,4), notch(1.2f,6), notch(1.6f,8), notch(2,10), notch(2.4f,12) }));
    set(39, frame({ notch(1,2), bell(1.5f,5,6), notch(2,4), bell(2.5f,7,6), notch(3,6), bell(3.5f,9,5) }),
            frame({ notch(0.4f,2), bell(0.6f,5,8), notch(0.8f,4), bell(1,7,8), notch(1.2f,6), bell(1.4f,9,6) }));

    // REZ: high, narrow peaks over a low-pass.
    const auto rez = [&](int i, float cut, std::initializer_list<float> at, float q, float db) {
        ModelFrame a{}, b{};
        a.s[0] = lp(cut, 0.7f); b.s[0] = lp(cut, 1.0f);
        int n = 1;
        for (float r : at) {
            if (n >= kMaxSections) break;
            a.s[n] = bell(r, q * 0.5f, db * 0.6f);
            b.s[n] = bell(r, q, db);
            ++n;
        }
        for (; n < kMaxSections; ++n) { a.s[n] = bell(1, 1, 0); b.s[n] = a.s[n]; }
        set(i, a, b);
    };
    rez(40, 1.5f, { 0.3f, 0.6f, 1.0f, 1.4f },             5, 10);   // MeatyGizmo
    rez(41, 4.0f, { 1.0f, 1.51f, 2.27f, 3.4f },           12, 12);  // DeadRinger
    rez(42, 3.0f, { 0.5f, 1.0f, 2.0f },                   8, 13);   // ZoomPeaks
    rez(43, 1.1f, { 1.0f, 0.97f },                        9, 11);   // AcidRavage
    rez(44, 1.2f, { 0.15f, 0.3f, 1.0f },                  4, 10);   // BassOMatic
    rez(45, 2.0f, { 1.0f, 1.19f, 1.41f },                 14, 12);  // LucifersQ
    rez(46, 6.0f, { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f },       12, 10);  // ToothComb
    set(47, frame({ lp(1.3f,0.8f), bell(1,5,14), hp(0.3f,0.7f), bell(0.5f,2,2), bell(2,2,2), bell(1,1,0) }),
            frame({ lp(1.3f,1.2f), bell(1,8,17), hp(0.3f,0.7f), bell(0.5f,2,2), bell(2,2,2), bell(1,1,0) }));
    set(48, lpFrame(kBw12, 6), frame({ lp(1,0.51f), lp(1,0.55f), lp(1,0.6f), lp(1,0.8f), lp(1,1.3f), lp(1,5) }));
    g_models[48].inputDrive = 4.0f;
    set(50, frame({ bell(1,8,12), bell(1.83f,10,11), bell(2.71f,12,10), bell(3.9f,12,9), bell(5.4f,12,8), lp(8,0.7f) }),
            frame({ bell(1,12,15), bell(1.47f,12,13), bell(2.09f,14,12), bell(2.56f,14,10), bell(3.4f,14,9), lp(6,0.7f) }));

    // The remaining vowels, from the same formant tables as the three above.
    const auto vow = [&](int i, const Formant* from, const Formant* to, float shift) {
        FilterModel& m = g_models[i];
        applyVowel(m);
        m.a = vowelFrame(from, 6);
        m.b = vowelFrame(to, 6);
        for (int k = 0; k < kMaxSections; ++k) { m.a.s[k].freqRatio *= shift; m.b.s[k].freqRatio *= shift; }
    };
    vow(27, kAah, kOoh, 1.0f);    // MultiQVox
    vow(29, kEee, kOoh, 1.1f);    // TalkingHedz
    vow(30, kEee, kAah, 1.0f);    // Eeh-To-Aah
    vow(31, kOoh, kAah, 0.85f);   // UbuOrator
    vow(32, kOoh, kEee, 0.7f);    // DeepBouche

    // Output level of every model, MEASURED by "integrated level across every implemented model"
    // (pink noise, Q 0.5, Freq 0.5) and pasted back, so changing filter does not change loudness.
    static constexpr float kMakeupDb[kNumFilterTypes] = {
        0.5f, 0.4f, 0.3f, -5.3f, 1.5f, -5.0f, 0.2f, 1.6f, 1.8f, 1.6f,
        4.7f, 3.4f, 2.8f, 0.0f, 0.0f, 0.0f, -6.5f, -8.2f, -3.9f, -11.4f,
        -5.4f, -4.0f, 1.8f, 2.2f, 9.9f, 10.2f, 10.2f, 8.9f, 10.1f, 9.9f,
        9.7f, 9.2f, 1.2f, 1.6f, 1.6f, 0.8f, 0.4f, 0.7f, -0.6f, -6.9f,
        -3.8f, -4.9f, -8.8f, -3.9f, -5.3f, -3.4f, -6.1f, 9.3f, -0.7f, -4.0f,
    };
    for (int i = 1; i <= kNumFilterTypes; ++i) g_models[i].makeupGainDb = kMakeupDb[i - 1];
    g_models[32].makeupGainDb -= 1.5f;   // DeepBouche peaks hard at full Q

    // Index 0 is a defined pass-through so a zero index is never a crash.
    g_models[0] = FilterModel{};
    g_models[0].name = "(none)";
    g_models[0].provenance = Provenance::Unimplemented;

    return true;
}

// Dynamic initialisation at load time, deliberately not a function-local static:
// a magic static would put a guard-variable check (and, once, a lock) on the path
// the audio thread takes.
const bool g_tableBuilt = buildTable();

} // namespace

const FilterModel& filterModel(int index) noexcept {
    (void) g_tableBuilt;
    if (index < 0 || index > kNumFilterTypes) index = 0;
    return g_models[index];
}

int numFilterModels() noexcept { return kNumFilterTypes; }

bool filterModelImplemented(int index) noexcept {
    if (index < 1 || index > kNumFilterTypes) return false;
    return g_models[index].provenance != Provenance::Unimplemented;
}

bool loadFilterModel(int index, const FilterModel& model) noexcept {
    if (index < 1 || index > kNumFilterTypes) return false;
    g_models[index] = model;
    g_models[index].id = static_cast<std::uint8_t>(index);
    return true;
}

bool setFilterModelMakeupGainDb(int index, float db) noexcept {
    if (index < 1 || index > kNumFilterTypes) return false;
    g_models[index].makeupGainDb = db;
    return true;
}

bool setFilterModelFitError(int index, float fitErrorDb, Provenance p) noexcept {
    if (index < 1 || index > kNumFilterTypes) return false;
    g_models[index].fitErrorDb = fitErrorDb;
    g_models[index].provenance = p;
    return true;
}

} // namespace proteus
