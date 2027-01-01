#include "proteus/FilterModel.h"

#include <cmath>
#include <initializer_list>

// The 50 Z-plane filter types as data. Names, orders and classes are from docs/07-filter-types.md.
// The cutoff axes are E-MU's published curves. The frames are hand-designed: the conventional types
// are textbook, the vowels come from published formant tables, and the rest are designed to do what
// the owner's manual says each one does. docs/07 lists that as measurable claims and
// tests/unit/test_zplane.cpp ("[brief]") measures them. Replace any model with fitted frames via
// loadFilterModel() and nothing in the DSP changes.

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

inline float dbLin(float db) { return std::pow(10.0f, db * 0.05f); }

// A section whose height at its own frequency is stated in dB and stays there whatever its width:
// positive is a peak, negative a dip, and kNull is a notch that goes all the way down.
constexpr float kNull = -200.0f;
inline SectionFrame bell(float ratio, float q, float db) {
    SectionFrame x{ ratio, q, 1.0f, 0.0f, 1.0f, 1.0f };
    x.peak = db <= kNull ? 0.0f : dbLin(db);
    return x;
}
/// Lifts (or cuts) everything below `ratio` by `db` and leaves everything above alone.
inline SectionFrame lowShelf(float ratio, float q, float db) {
    SectionFrame x{ ratio, q, dbLin(db), 0.0f, 1.0f, 1.0f };
    x.peak = dbLin(db * 0.5f);
    return x;
}
/// A peak at `ratio` and a dip at `zero` from one section. Below both it passes (zero/ratio)^2.
inline SectionFrame peakDip(float ratio, float q, float zero, float dipDb) {
    const float c = zero / ratio;
    SectionFrame x{ ratio, q, c * c, 0.0f, 1.0f, 1.0f };
    x.peak = dipDb <= kNull ? 0.0f : dbLin(dipDb);
    return x;
}
/// Band-pass that peaks at `db` whatever its width. `sign` alternates along a formant bank.
inline SectionFrame band(float ratio, float q, float db, float sign = 1.0f) {
    SectionFrame x{ ratio, q, 0.0f, 0.0f, 0.0f, sign };
    x.peak = dbLin(db);
    return x;
}
/// Stay at `ratio` kHz whatever Freq does, or follow it by `amount` octaves per octave.
inline SectionFrame fixedAt(SectionFrame x) { x.track = 0.0f; return x; }
inline SectionFrame follow(float amount, SectionFrame x) { x.track = amount; return x; }

/// Sections not given are flat: nothing but the input.
inline ModelFrame frame(std::initializer_list<SectionFrame> list) {
    ModelFrame fr{};
    int i = 0;
    for (const auto& x : list) if (i < kMaxSections) fr.s[i++] = x;
    while (i < kMaxSections) fr.s[i++] = fixedAt(bell(1.0f, 0.7f, 0.0f));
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

// Four more, first three formants from Peterson and Barney's published averages for male speakers.
constexpr Formant kEh[6] = {                // /E/, as in "est"
    { 530.0f,  75.0f,   0.0f }, { 1840.0f, 100.0f,  -9.0f }, { 2480.0f, 160.0f, -14.0f },
    { 3300.0f, 200.0f, -22.0f }, { 3750.0f, 250.0f, -28.0f }, { 4900.0f, 300.0f, -34.0f }
};
constexpr Formant kIh[6] = {                // /I/, as in "it"
    { 390.0f,  65.0f,   0.0f }, { 1990.0f, 100.0f, -12.0f }, { 2550.0f, 160.0f, -16.0f },
    { 3300.0f, 200.0f, -23.0f }, { 3750.0f, 250.0f, -29.0f }, { 4900.0f, 300.0f, -35.0f }
};
constexpr Formant kAw[6] = {                // /O/, as in "awe"
    { 570.0f,  80.0f,   0.0f }, { 840.0f,   90.0f,  -6.0f }, { 2410.0f, 170.0f, -20.0f },
    { 3300.0f, 200.0f, -26.0f }, { 3750.0f, 250.0f, -30.0f }, { 4900.0f, 300.0f, -35.0f }
};
constexpr Formant kUh[6] = {                // /U/, as in "hood"
    { 440.0f,  75.0f,   0.0f }, { 1020.0f,  90.0f, -11.0f }, { 2240.0f, 160.0f, -20.0f },
    { 3300.0f, 200.0f, -26.0f }, { 3750.0f, 250.0f, -30.0f }, { 4900.0f, 300.0f, -35.0f }
};

// Alternating signs on adjacent formants: without them the skirts of neighbouring
// formants add in phase between the peaks and fill in the valleys, which is exactly
// the failure parallel formant synthesis is known for (Klatt 1980).
//
// `size` scales every formant, which is what a smaller or larger mouth does. `ring` multiplies every
// formant's Q and `lift` raises the upper ones, both of which make the vowel peakier.
ModelFrame vowelFrame(const Formant* f, int n, float size = 1.0f, float ring = 1.0f,
                      float lift = 0.0f) {
    ModelFrame fr{};
    for (int i = 0; i < n; ++i)
        fr.s[i] = band(f[i].hz * 0.001f * size, ring * f[i].hz / f[i].bw,
                       f[i].db + (i > 0 ? lift : 0.0f), (i % 2 == 0) ? 1.0f : -1.0f);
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

// E-MU prints no Hz for the phasers, flangers and effects: their Freq is a plain 0..255. These run
// over a stated range instead, chosen so that all of a model's notches and peaks stay audible.
void applyRange(FilterModel& m, float loHz, float hiHz) {
    m.refHz        = hiHz;
    m.freqSpanOct  = std::log2(hiHz / loHz);
    m.freqCenter01 = 1.0f;
}

void applyVowel(FilterModel& m) {
    m.refHz        = 1000.0f;
    m.freqSpanOct  = 0.0f;      // Freq morphs the vowel; each end is the vowel itself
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

    // --- tier A, the conventional types. Textbook, not approximations. ---------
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
    {   // 7 KlubKlassik, 12-pole LPF — single hard peak at the cutoff
        FilterModel& m = g_models[7]; applySweeper(m);
        static constexpr float qB[6] = { 0.51f, 0.55f, 0.60f, 0.80f, 1.30f, 6.00f };
        m.a = lpFrame(kBw12, 6); m.b = lpFrame(qB, 6);
        m.makeupGainDb = 0.2f;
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
    // --- everything that is not a textbook shape. The name, class, pole count and the
    // meaning of Q come from the owner's manual; the numbers are ours. Each line of docs/07's
    // "what each one has to do" table is what the matching entry here is built to meet.
    //
    // `at(q, frame)` is the model at one Q with every section carried along by Freq;
    // `at(q, low, high)` also changes shape between the bottom and the top of Freq.
    const auto at = [](float q01, ModelFrame a, ModelFrame b) {
        QStop s;
        s.q01 = q01;
        s.a = a;
        s.b = b;
        return s;
    };
    const auto still = [&](float q01, ModelFrame a) { return at(q01, a, a); };
    const auto driven = [](float drive, QStop s) { s.drive = drive; return s; };
    const auto design = [](int i, std::initializer_list<QStop> list) {
        FilterModel& m = g_models[i];
        applySweeper(m);
        m.qStops = 0;
        for (const QStop& s : list)
            if (m.qStops < kMaxQStops) m.stop[m.qStops++] = s;
        m.a = m.stop[0].a;
        m.b = m.stop[0].b;
        m.inputDrive = m.stop[0].drive;
    };
    const auto range = [](int i, float loHz, float hiHz) { applyRange(g_models[i], loHz, hiHz); };

    // Swept parametric EQ: Freq sweeps it, Q is its GAIN from -24 to +23.6 dB (Filter Table 4),
    // shared by three sections. The names give the width: one octave throughout, or two or three at
    // the bottom of the sweep narrowing to one at the top.
    const auto swept = [&](int i, float qLow, float spread) {
        FilterModel& m = g_models[i];
        applySweeper(m);
        m.qIsGain = true;
        m.a = frame({ bell(1.0f / spread, qLow, 0), bell(1, qLow, 0), bell(spread, qLow, 0) });
        m.b = frame({ bell(1, kBp1, 0), bell(1, kBp1, 0), bell(1, kBp1, 0) });
    };
    // One section cannot cut more than about two octaves (its poles would have to split and stop ringing), so at
    // the bottom of those sweeps the three stand side by side instead of on top of one another.
    swept(14, kBp1, 1); swept(15, 0.95f, 1.4f); swept(16, 0.9f, 2.0f);

    // 13 ContraBand: a four-pole band-pass with a dip that moves the OPPOSITE way; they cross halfway
    // up Freq, where the dip splits the band in two. THE DIRECTION IS OUR READING of one ambiguous
    // line in the manual. Nearly every layer that uses it stores Q 0, so Q 0 is a plain band with no
    // added ring: the band is the part that is certain.
    design(13, { still(0, frame({ bp(1,0.91f,1), bp(1,0.91f,1), follow(-1, bell(1.07f,1.6f,-30)) })),
                 still(1, frame({ bp(1,1.8f,3),  bp(1,1.8f,3),  follow(-1, bell(1.07f,1.6f,-30)) })) });

    // --- the 12-pole low-passes ------------------------------------------------------------------
    // 4 MegaSweepz: as steep as twelve poles go, level passband, one hard peak.
    const auto mega = [&](float q01, float q) {
        return still(q01, frame({ lp(1,kBw12[0]), lp(1,kBw12[1]), lp(1,kBw12[2]), lp(1,kBw12[3]),
                                  lp(1,kBw12[4]), lp(1,q) }));
    };
    design(4, { mega(0, kBw12[5]), mega(1, 30) });
    // 5 EarlyRizer: an analogue four-pole with a hot peak that puts back the lows a peak costs.
    design(5, { still(0, frame({ lp(1,kBw4[0]), lp(1,kBw4[1]), lp(3,0.7f) })),
                still(1, frame({ lp(1,0.6f), lp(1,16), lp(3,0.7f), fixedAt(lowShelf(0.15f,0.7f,6)) })) });
    // 6 Millennium: Q stands up a row of separate spikes under the cutoff.
    const auto spikes = [&](float q01, float db, float q) {
        return still(q01, frame({ lp(1.1f,kBw6[0]), lp(1.1f,kBw6[1]), lp(1.1f,kBw6[2]),
                                  bell(0.33f,q,db), bell(0.57f,q,db), bell(0.95f,q,db) }));
    };
    design(6, { spikes(0, 0, 6), spikes(0.5f, 11, 9), spikes(1, 20, 14) });
    // 8 BassBox-303: three-pole-ish slope, lows pumped at every Q, and a thin squelchy peak.
    design(8, { still(0, frame({ lp(1,0.6f), lp(1,1.2f), lp(2,0.7f), fixedAt(lowShelf(0.11f,0.7f,6)) })),
                still(1, frame({ lp(1,0.6f), lp(1,20),   lp(2,0.7f), fixedAt(lowShelf(0.11f,0.7f,8)) })) });

    // --- EQ+ -----------------------------------------------------------------------------------
    // 17 DJAlkaline: one band rings; Q moves WHERE it rings, two octaves from end to end.
    design(17, { still(0, frame({ bell(0.5f,6,15), bell(1,1.2f,5), lp(4,0.7f) })),
                 still(1, frame({ bell(2.0f,6,15), bell(1,1.2f,5), lp(4,0.7f) })) });
    // 18 AceOfBass: the bass goes from lifted to cut as Freq rises. Q adds a knock at the corner.
    // The ORDER is assumed from the manual's wording, and most layers that use it are drum kits
    // resting at the top of Freq. So the cut end is kept to about 6 dB: if the order is the other way
    // round, a gentle cut is a small mistake and a deep one takes the kick drum away.
    const auto ace = [&](float q01, float knock) {
        return at(q01, frame({ fixedAt(lowShelf(0.20f,0.7f,10)),  fixedAt(lowShelf(0.10f,0.7f,7)),
                               fixedAt(bell(0.24f,2.5f,knock)) }),
                       frame({ fixedAt(lowShelf(0.20f,0.7f,-4)),  fixedAt(lowShelf(0.10f,0.7f,-2)),
                               fixedAt(bell(0.24f,2.5f,knock)) }));
    };
    design(18, { ace(0, 0), ace(1, 12) });
    // 19 TB-OrNot-TB: a resonant low-pass that does not lose the bass when Q comes up.
    design(19, { still(0, frame({ lp(1,0.6f), lp(1,1.1f),  fixedAt(lowShelf(0.12f,0.7f,5)) })),
                 still(1, frame({ lp(1,0.6f), lp(1,13.0f), fixedAt(lowShelf(0.12f,0.7f,9)) })) });
    // 20 BolandBass: the bass boost never moves; Q is a mid tone control.
    const auto boland = [&](float q01, float mid) {
        return still(q01, frame({ fixedAt(lowShelf(0.13f,0.7f,7)), fixedAt(lowShelf(0.08f,0.7f,4)),
                                  follow(0.5f, bell(1,1.6f,mid)), lp(4,0.7f) }));
    };
    design(20, { boland(0, 0), boland(1, 16) });
    // 21 BassTracer: low Q lifts the bass, high Q trades that for a peak that traces the cutoff.
    design(21, { still(0, frame({ lp(1,0.6f), lp(1,0.9f),  fixedAt(lowShelf(0.14f,0.7f,12)) })),
                 still(1, frame({ lp(1,0.6f), lp(1,16.0f), fixedAt(lowShelf(0.14f,0.7f,0)) })) });
    // 22 RogueHertz: bass and mid range both lifted under a low-pass whose Q is broad.
    design(22, { still(0, frame({ lp(1,0.6f), lp(1,0.9f), fixedAt(lowShelf(0.13f,0.7f,6)),
                                  follow(0.3f, bell(0.8f,1,6)), bell(0.85f,1.3f,0) })),
                 still(1, frame({ lp(1,0.7f), lp(1,2.0f), fixedAt(lowShelf(0.13f,0.7f,6)),
                                  follow(0.3f, bell(0.8f,1,6)), bell(0.85f,1.3f,7) })) });
    // --- EQ- -----------------------------------------------------------------------------------
    // 23 RazorBlades: six bands an octave apart are cut; Q slides the comb onto the bands between.
    const auto razor = [&](float q01, float to) {
        return still(q01, frame({ bell(0.25f*to,3,-40), bell(0.5f*to,3,-40), bell(to,3,-40),
                                  bell(2*to,3,-40), bell(4*to,3,-40), bell(8*to,3,-40) }));
    };
    design(23, { razor(0, 1.0f), razor(1, 1.41421356f) });
    range(23, 320, 2000);
    // 24 RadioCraze: both ends gone and a honk in the middle that Q pushes.
    design(24, { still(0, frame({ hp(0.5f,0.6f), hp(0.5f,1), lp(2.2f,0.6f), lp(2.2f,1), bell(1,2,4) })),
                 still(1, frame({ hp(0.5f,0.6f), hp(0.5f,1), lp(2.2f,0.6f), lp(2.2f,1), bell(1,5,15) })) });
    range(24, 500, 2600);

    // --- vowels ----------------------------------------------------------------------------------
    // Freq goes from the first vowel to the second; a straight morph passes through the one between.
    const auto vowel = [&](int i, std::initializer_list<QStop> list) {
        design(i, list);
        applyVowel(g_models[i]);
    };
    // 25, 26: Q is the size of the mouth, so every formant moves together.
    const auto mouth = [&](float q01, const Formant* from, const Formant* to, float size) {
        return at(q01, vowelFrame(from, 3, size), vowelFrame(to, 3, size));
    };
    vowel(25, { mouth(0, kAah, kEee, 1.12f), mouth(1, kAah, kEee, 0.72f) });
    vowel(26, { mouth(0, kOoh, kAah, 1.12f), mouth(1, kOoh, kAah, 0.72f) });
    // 27 MultiQVox: Q picks the vowel (the manual suggests velocity into Q), Freq opens it.
    vowel(27, { at(0.0f, vowelFrame(kOoh, 6), vowelFrame(kUh, 6)),
                at(0.5f, vowelFrame(kAw, 6),  vowelFrame(kAah, 6)),
                at(1.0f, vowelFrame(kIh, 6),  vowelFrame(kEee, 6)) });
    // 28 Ooh-To-Eee, 29 TalkingHedz ("oui"), 30 Eeh-To-Aah: Q makes the vowel peakier.
    vowel(28, { at(0, vowelFrame(kOoh, 6), vowelFrame(kEee, 6)),
                at(1, vowelFrame(kOoh, 6, 1, 3, 6), vowelFrame(kEee, 6, 1, 3, 6)) });
    vowel(29, { at(0, vowelFrame(kOoh, 6, 0.95f, 0.45f, -4), vowelFrame(kEee, 6, 1.05f, 0.45f, -4)),
                at(1, vowelFrame(kOoh, 6, 0.95f, 3, 14), vowelFrame(kEee, 6, 1.05f, 3, 14)) });
    vowel(30, { at(0, vowelFrame(kEee, 6, 1, 0.5f), vowelFrame(kAah, 6, 1, 0.5f)),
                at(1, vowelFrame(kEee, 6, 1, 4, 8), vowelFrame(kAah, 6, 1, 4, 8)) });
    // 31 UbuOrator: next to no resonance at Q 0, a throat at the top.
    vowel(31, { at(0, vowelFrame(kAah, 6, 1, 0.16f, 2), vowelFrame(kUh, 6, 1, 0.16f, 2)),
                at(1, vowelFrame(kAah, 6, 0.85f, 3, 5), vowelFrame(kUh, 6, 0.85f, 3, 5)) });
    // 32 DeepBouche: "ou" to "est", from a big mouth.
    vowel(32, { at(0, vowelFrame(kOoh, 6, 0.92f), vowelFrame(kEh, 6, 0.92f)),
                at(1, vowelFrame(kOoh, 6, 0.80f, 2.5f, 5), vowelFrame(kEh, 6, 0.80f, 2.5f, 5)) });

    // --- phasers and flangers: notches, and Q is how deep they go. Most presets store Q 0, so the
    // shallow end still has to be heard. A phaser's notches are spaced in octaves, a flanger's are
    // the odd harmonics of its delay, each as wide in Hz as the next.
    const auto phaser = [&](float q01, float low, float high, float db) {
        return still(q01, frame({ bell(low,1,db), bell(1,1,db), bell(high,1,db) }));
    };
    design(33, { phaser(0, 0.38f, 2.6f, -11), phaser(1, 0.38f, 2.6f, -60) });
    range(33, 200, 5000);
    design(34, { phaser(0, 0.50f, 1.9f, -11), phaser(1, 0.50f, 1.9f, -60) });
    range(34, 200, 5000);
    // 35 FreakShifta: five notches that close up as Freq rises, with a ring among them at high Q.
    const auto freak = [&](float q01, float dip, float ring) {
        return at(q01, frame({ bell(0.35f,1.6f,dip), bell(0.65f,1.6f,dip), bell(1.2f,1.6f,dip),
                               bell(2.2f,1.6f,dip), bell(4.2f,1.6f,dip), bell(1.67f,5,ring) }),
                       frame({ bell(0.50f,1.6f,dip), bell(0.80f,1.6f,dip), bell(1.2f,1.6f,dip),
                               bell(1.8f,1.6f,dip), bell(2.8f,1.6f,dip), bell(1.67f,5,ring) }));
    };
    design(35, { freak(0, -9, 3), freak(1, -50, 20) });
    range(35, 250, 3500);
    // 36 CruzPusher: nearly flat at Q 0; high Q stands harmonics 1, 2 and 3 up between notches.
    const auto cruz = [&](float q01, float up, float dip) {
        return still(q01, frame({ bell(1,5,up), bell(1.5f,5,dip), bell(2,10,up),
                                  bell(2.5f,8,dip), bell(3,15,up), bell(3.5f,10,dip) }));
    };
    design(36, { cruz(0, 2, -9), cruz(1, 17, -20) });
    range(36, 150, 3500);
    // 37 FlangerLite: three notches at 1, 3 and 5; Freq moves them and the gap between them.
    const auto flange = [&](float q01, float db) {
        return still(q01, frame({ bell(1,0.9f,db), bell(3,2.7f,db), bell(5,4.5f,db) }));
    };
    design(37, { flange(0, -11), flange(1, -60) });
    range(37, 180, 3600);
    // 38 AngelzHairz: the same comb twice as long and gentler, and nothing ever boosted.
    const auto angel = [&](float q01, float db) {
        return still(q01, frame({ bell(1,0.9f,db), bell(3,2.7f,db), bell(5,4.5f,db),
                                  bell(7,6.3f,db), bell(9,8.1f,db), bell(11,9.9f,db) }));
    };
    design(38, { angel(0, -9), angel(1, -24) });
    range(38, 120, 1900);
    // 39 DreamWeava: as Freq rises the peaks travel DOWN at low Q and UP at high Q.
    const auto weave = [&](float q01, float way) {
        return still(q01, frame({ follow(way, bell(0.7f,4,13)),  follow(way, bell(1.0f,4,-30)),
                                  follow(way, bell(1.4f,5,13)),  follow(way, bell(2.0f,5,-30)),
                                  follow(way, bell(2.8f,6,12)),  follow(way, bell(4.0f,6,-30)) }));
    };
    design(39, { weave(0, -1), weave(0.49f, -0.6f), weave(0.52f, 0.6f), weave(1, 1) });
    range(39, 300, 3333);

    // --- REZ: high, narrow peaks ------------------------------------------------------------------
    // 40 MeatyGizmo: peaks below the middle of Q, the same bands cut above it.
    const auto gizmo = [&](float q01, float db, float q) {
        return still(q01, frame({ bell(0.33f,q,db), bell(0.6f,q,db), bell(1,q,db), lp(2.2f,0.7f),
                                  fixedAt(lowShelf(0.15f,0.7f,4)) }));
    };
    design(40, { gizmo(0, 10, 2.5f), gizmo(0.49f, 15, 4), gizmo(0.52f, -18, 3), gizmo(1, -36, 2) });
    // 41 DeadRinger: rings at every Q; Q changes which pitches ring together.
    design(41, { still(0.0f, frame({ bell(0.5f,14,18), bell(0.755f,14,16), bell(1.135f,16,15), bell(1.7f,16,14), lp(3,0.7f) })),
                 still(0.5f, frame({ bell(0.5f,18,19), bell(0.667f,18,17), bell(1.0f,20,16),  bell(1.33f,20,15), lp(3,0.7f) })),
                 still(1.0f, frame({ bell(0.5f,24,20), bell(1.0f,24,18),   bell(1.5f,26,17),  bell(2.5f,26,16), lp(4,0.7f) })) });
    range(41, 200, 5000);
    // 42 ZoomPeaks: a nose. No bottom, and three narrow peaks across the middle.
    design(42, { still(0, frame({ hp(0.6f,0.8f), bell(0.62f,7,14),  bell(1,9,17),  bell(1.7f,9,15),  lp(2.5f,0.8f) })),
                 still(1, frame({ hp(0.6f,0.8f), bell(0.62f,14,19), bell(1,18,23), bell(1.7f,18,20), lp(2.5f,0.8f) })) });
    range(42, 400, 4000);
    // 43 AcidRavage: an analogue four-pole, from flat to squealing.
    design(43, { still(0, frame({ lp(1,0.55f), lp(1,1.3f),  fixedAt(lowShelf(0.12f,0.7f,2)) })),
                 still(1, frame({ lp(1,0.60f), lp(1,24.0f), fixedAt(lowShelf(0.12f,0.7f,4)) })) });
    // 44 BassOMatic: lifted lows, and the top of Q runs the whole thing into clipping.
    const auto omatic = [&](float q01, float q, float out) {
        const SectionFrame flat = fixedAt(bell(1, 0.7f, 0));
        SectionFrame last = flat;
        last.gain = out;                 // after the last clip, which would otherwise hold it down
        return still(q01, frame({ fixedAt(lowShelf(0.15f,0.7f,7)), fixedAt(lowShelf(0.08f,0.7f,4)),
                                  lp(1,0.6f), lp(1,q), flat, last }));
    };
    design(44, { omatic(0, 1.2f, 1), omatic(0.75f, 4, 1), driven(3, omatic(1, 6, 2.6f)) });
    // 45 LucifersQ: the violence is in the middle of Q; both ends are tamer.
    const auto lucifer = [&](float q01, float db, float q) {
        return still(q01, frame({ lp(1.4f,0.6f), lp(1.4f,1), bell(0.71f,q,db), bell(0.84f,q,db),
                                  bell(1,q,db) }));
    };
    design(45, { lucifer(0, 5, 4), lucifer(0.34f, 16, 14), lucifer(0.68f, 16, 14), lucifer(1, 7, 6) });
    // 46 ToothComb: six harmonics of one pitch, moving as one.
    const auto comb = [&](float q01, float db, float q) {
        return still(q01, frame({ bell(1,q,db), bell(2,1.4f*q,db), bell(3,1.8f*q,db), bell(4,2.2f*q,db),
                                  bell(5,2.6f*q,db), bell(6,3*q,db) }));
    };
    design(46, { comb(0, 12, 8), comb(0.5f, 19, 14), comb(1, 14, 20) });
    range(46, 110, 2200);

    // --- the rest -----------------------------------------------------------------------------------
    // 47 EarBender: a pedal with a second formant. Strong in the middle, harsh at the top of Q.
    design(47, { still(0, frame({ hp(0.4f,0.7f), bell(1,3,14),  bell(2.3f,4,7),  lp(2.8f,0.8f) })),
                 driven(1.5f, still(1, frame({ hp(0.4f,0.7f), bell(1,10,23), bell(2.3f,10,17), lp(2.8f,0.8f) }))) });
    range(47, 300, 2600);
    // 48 FuzziFace: clips everything, then Q is the mid-range tone control after the clipping.
    const auto fuzz = [&](float q01, float mid) {
        return driven(6, still(q01, frame({ lp(1,0.6f), lp(1,1.2f), fixedAt(bell(1,0.9f,mid)) })));
    };
    design(48, { fuzz(0, -12), fuzz(1, 12) });
    // 49 BlissBatz: a phaser with peaks as well as notches. Two of its three sections make one of
    // each, so six poles give three notches with a peak in each gap.
    const auto bat = [&](float q01, float q, float db) {
        return still(q01, frame({ peakDip(0.72f,q,0.5f,db), bell(1,2,db), peakDip(1.39f,q,2.0f,db) }));
    };
    design(49, { bat(0, 2.0f, -12), bat(1, 9.0f, -45) });
    range(49, 200, 5000);
    // 50 KlangKling: a flanger with a bell in it; Q tunes the bell.
    const auto klang = [&](float q01, float ring) {
        return still(q01, frame({ bell(1,1.2f,-20), bell(3,3.6f,-20), bell(5,6,-20), bell(7,8.4f,-20),
                                  bell(ring,14,22), bell(2.02f*ring,16,14) }));
    };
    design(50, { klang(0, 1.3f), klang(1, 5.6f) });
    range(50, 150, 1800);

    // Output level of every model, MEASURED by "integrated level across every implemented model"
    // (pink noise, Q 0.5, Freq 0.5) and pasted back, so changing filter does not change loudness.
    static constexpr float kMakeupDb[kNumFilterTypes] = {
        0.5f, 0.4f, 0.3f, 1.7f, -1.3f, -1.5f, 0.2f, -3.6f, 1.8f, 1.6f,
        4.7f, 3.4f, 4.5f, 0.0f, 0.0f, 0.0f, -5.5f, -5.5f, -3.5f, -7.1f,
        -2.9f, -4.0f, 1.6f, 2.9f, 16.1f, 15.4f, 15.6f, 16.0f, 14.4f, 16.6f,
        13.7f, 17.0f, 1.9f, 1.6f, 1.6f, -1.5f, 1.2f, 1.5f, -5.0f, -1.8f,
        -5.8f, -7.2f, -1.0f, -6.7f, -8.1f, -8.3f, -2.5f, 13.8f, -2.5f, -2.5f,
    };
    for (int i = 1; i <= kNumFilterTypes; ++i) g_models[i].makeupGainDb = kMakeupDb[i - 1];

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

float blendGeo(float x, float y, float t) {
    return x > 0.0f && y > 0.0f ? x * std::pow(y / x, t) : x + t * (y - x);
}
SectionFrame blendSection(const SectionFrame& x, const SectionFrame& y, float t) {
    SectionFrame r;
    r.freqRatio = blendGeo(x.freqRatio, y.freqRatio, t);
    r.q     = blendGeo(x.q, y.q, t);
    r.mLP   = blendGeo(x.mLP, y.mLP, t);
    r.mBP   = x.mBP + t * (y.mBP - x.mBP);
    r.mHP   = blendGeo(x.mHP, y.mHP, t);
    r.gain  = x.gain + t * (y.gain - x.gain);
    r.track = x.track + t * (y.track - x.track);
    // A notch's floor is nothing at all, which has no place on a dB scale; -60 dB stands in for it.
    r.peak  = x.peak < 0.0f ? x.peak
                            : blendGeo(x.peak < 0.001f ? 0.001f : x.peak,
                                       y.peak < 0.001f ? 0.001f : y.peak, t);
    return r;
}

} // namespace

void blendQStops(const FilterModel& m, float q01, ModelFrame& a, ModelFrame& b,
                 float& drive) noexcept {
    const int n = m.qStops > kMaxQStops ? kMaxQStops : m.qStops;
    if (n < 1) { a = m.a; b = m.b; drive = m.inputDrive; return; }
    int hi = 0;
    while (hi < n - 1 && q01 > m.stop[hi].q01) ++hi;
    const QStop& y = m.stop[hi];
    const QStop& x = m.stop[hi > 0 ? hi - 1 : 0];
    const float span = y.q01 - x.q01;
    float t = span > 0.0f ? (q01 - x.q01) / span : 1.0f;
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    if (t >= 1.0f) { a = y.a; b = y.b; drive = y.drive; return; }
    if (t <= 0.0f) { a = x.a; b = x.b; drive = x.drive; return; }
    for (int s = 0; s < kMaxSections; ++s) {
        a.s[s] = blendSection(x.a.s[s], y.a.s[s], t);
        b.s[s] = blendSection(x.b.s[s], y.b.s[s], t);
    }
    drive = x.drive + t * (y.drive - x.drive);
}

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
