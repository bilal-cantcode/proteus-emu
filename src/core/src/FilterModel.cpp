#include "proteus/FilterModel.h"

#include <cmath>

// The 50 Z-plane filter types as data. Names, orders and classes are from
// docs/07-filter-types.md; the frames for the 16 implemented types are hand-designed
// from documentation and are marked as such. The other 34 are real entries with the
// right name, order, class and topology, marked Unimplemented — a preset naming one
// of them plays through clean rather than silent or crashing.
//
// Replace any of these with fitted frames via loadFilterModel() and nothing in the
// DSP changes.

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

void applyConventional(FilterModel& m) {
    m.refHz        = 1000.0f;
    m.freqSpanOct  = 10.0f;     // ~31 Hz .. 32 kHz, clamped to 0.45*fs
    // 0.5 KEEPS THE RANGE OVER THE AUDIO BAND, AND THAT IS WHY IT STAYS. Fitting this against
    // the two XL-1 renders in `reference/audio/ours` wants it at 0.0 -- `syn:Super Saw` stores
    // Freq 0.380, which at 0.5 is a 435 Hz cutoff against that render's 4,265 Hz centroid, and
    // at 0.0 it comes out at 1,919 Hz, far closer. The `[freqfit]` test in test_voice.cpp prints
    // the sweep. IT IS STILL WRONG TO MOVE IT, because with the centre at 0 the axis spans
    // refHz .. refHz*2^10, so the filter cannot be asked for any cutoff below 1 kHz at all --
    // `freq01ForHz` has no answer for 300 Hz, and three DSP tests fail on exactly that. A synth
    // filter that cannot go below 1 kHz is broken in a way no preset mapping makes up for.
    //
    // So the fit is evidence that something in the Freq path is an octave or two out, and NOT
    // evidence that this is the constant to move. The honest reading is that `refHz`,
    // `freqSpanOct` and `freqCenter01` have never been measured as a set, and one of them cannot
    // be fitted alone. Closing it needs a cutoff sweep rendered off the hardware at known Freq
    // values -- docs/WORKING-LOG.md O.12.
    m.freqCenter01 = 0.5f;
    m.morphOffset  = 0.0f;
    m.morphDepth   = 0.0f;      // Freq is a plain cutoff: no morph, by design
    m.topology     = Topology::Series;
    m.provenance   = Provenance::HandDesigned;
    m.fitErrorDb   = -1.0f;
}

void applySweeper(FilterModel& m) {
    applyConventional(m);
    m.morphDepth = 1.0f;        // Freq drives cutoff *and* morph, per docs/05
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
