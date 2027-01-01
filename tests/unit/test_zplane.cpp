// test_zplane.cpp — the Z-plane filter's acceptance tests.
//
// These matter more than the feature count. Every assertion here is a measurement,
// and every measurement is printed so the numbers end up in the PR rather than an
// adjective. docs/11 is the bar: this plugin is played live.

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "proteus/FilterModel.h"
#include "proteus/SvfSection.h"
#include "proteus/ZPlaneFilter.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <vector>

// ---------------------------------------------------------------------------
// Allocation counter. Global operator new/delete so that ANY allocation on the
// process path is caught, including one hidden inside something we call.
// ---------------------------------------------------------------------------
namespace {
std::atomic<long long> g_allocs{0};
}

void* operator new(std::size_t n) {
    g_allocs.fetch_add(1, std::memory_order_relaxed);
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n) {
    g_allocs.fetch_add(1, std::memory_order_relaxed);
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new(std::size_t n, std::align_val_t a) {
    g_allocs.fetch_add(1, std::memory_order_relaxed);
    void* p = nullptr;
    if (posix_memalign(&p, static_cast<std::size_t>(a) < sizeof(void*)
                              ? sizeof(void*) : static_cast<std::size_t>(a),
                       n ? n : 1) != 0)
        throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n, std::align_val_t a) {
    return ::operator new(n, a);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }

/// The counter, for the other unit tests in this binary.
///
/// There can be only one global `operator new` per link, so a second test file cannot define its
/// own counter — it has to read this one. Exposed as a plain function rather than by making
/// `g_allocs` external so that nothing outside this file can write to it.
long long proteusQaAllocationCount() { return g_allocs.load(std::memory_order_relaxed); }

// ---------------------------------------------------------------------------
namespace {

using namespace proteus;

constexpr double kPiD = 3.14159265358979323846;

// Every type with hand-designed frames in this pass.
const int kImplemented[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50 };
constexpr int kNumImplemented = kNumFilterTypes;

struct Lcg {
    std::uint32_t s = 0x13572468u;
    float next() noexcept {
        s = s * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<std::int32_t>(s)) * (1.0f / 2147483648.0f);
    }
};

// Paul Kellet's economy pink filter. Deterministic, so the level numbers below are
// reproducible run to run.
struct Pink {
    Lcg w;
    float b0 = 0, b1 = 0, b2 = 0;
    float next() noexcept {
        const float x = w.next();
        b0 = 0.99765f * b0 + x * 0.0990460f;
        b1 = 0.96300f * b1 + x * 0.2965164f;
        b2 = 0.57000f * b2 + x * 1.0526913f;
        return (b0 + b1 + b2 + x * 0.1848f) * 0.22f;
    }
};

double magAt(const std::vector<float>& h, double fHz, double fs) {
    double re = 0.0, im = 0.0;
    const double w = 2.0 * kPiD * fHz / fs;
    for (std::size_t n = 0; n < h.size(); ++n) {
        const double a = w * static_cast<double>(n);
        re += static_cast<double>(h[n]) * std::cos(a);
        im -= static_cast<double>(h[n]) * std::sin(a);
    }
    return std::sqrt(re * re + im * im);
}

double db(double x) { return 20.0 * std::log10(x > 1e-300 ? x : 1e-300); }

std::vector<float> impulseResponse(int model, float q01, float freq01, double fs,
                                   int n, MorphInterp mode) {
    ZPlaneFilter f;
    f.prepare(fs);
    f.setInterpMode(mode);
    f.noteOn(0, model, q01, freq01);
    std::vector<float> warm(256, 0.0f);
    f.process(warm.data(), warm.data(), 256);   // settle the coefficient ramp
    std::vector<float> buf(static_cast<std::size_t>(n), 0.0f);
    buf[0] = 1.0f;
    f.process(buf.data(), buf.data(), n);
    return buf;
}

// Bisect for the frequency at which |H| crosses `targetDb` relative to `refMag`,
// searching between lo and hi (monotone region assumed).
double crossing(const std::vector<float>& h, double fs, double lo, double hi,
                double refMag, double targetDb) {
    const double want = refMag * std::pow(10.0, targetDb / 20.0);
    for (int i = 0; i < 60; ++i) {
        const double mid = std::sqrt(lo * hi);
        const double m = magAt(h, mid, fs);
        const bool above = m > want;
        // Decide direction from which end is above.
        if ((magAt(h, lo, fs) > want) == above) lo = mid; else hi = mid;
        if (hi / lo < 1.0000001) break;
    }
    return std::sqrt(lo * hi);
}

double peakMag(const std::vector<float>& h, double fs, double lo, double hi,
               double& peakHzOut) {
    double best = 0.0, bestF = lo;
    const int steps = 2000;
    for (int i = 0; i <= steps; ++i) {
        const double f = lo * std::pow(hi / lo, static_cast<double>(i) / steps);
        const double m = magAt(h, f, fs);
        if (m > best) { best = m; bestF = f; }
    }
    peakHzOut = bestF;
    return best;
}

bool isSubnormal(float v) {
    return v != 0.0f && std::fabs(v) < 1.1754944e-38f;
}

} // namespace

// ===========================================================================
TEST_CASE("fastTanW matches tan() to better than 0.03%", "[zplane][math]") {
    double worst = 0.0, worstW = 0.0;
    for (int i = 1; i <= 20000; ++i) {
        const double w = 0.45 * kPiD * static_cast<double>(i) / 20000.0;
        const double exact = std::tan(w);
        const double got = static_cast<double>(fastTanW(static_cast<float>(w)));
        const double rel = std::fabs(got - exact) / exact;
        if (rel > worst) { worst = rel; worstW = w; }
    }
    std::printf("\n[fastTanW]  worst relative error %.3e at w = %.4f rad "
                "(%.4f * Nyquist)\n", worst, worstW, worstW / kPiD * 2.0);
    REQUIRE(worst < 3.0e-4);
}

// ===========================================================================
TEST_CASE("coefficient code and the pole-coefficient round trip", "[zplane][math]") {
    SECTION("code is monotone in value") {
        std::uint16_t prev = 0;
        double v = 2.0e-5;
        bool monotone = true;
        while (v <= 1.0) {
            const std::uint16_t c = encodeLogCoeff(static_cast<float>(v));
            if (c < prev) monotone = false;
            prev = c;
            v *= 1.0005;
        }
        // Monotonicity is what stops an interpolated code leaving the interval
        // between its two endpoints; without it a morph whose frames differ in
        // exponent would jump an octave mid-sweep.
        REQUIRE(monotone);
    }

    SECTION("encode/decode relative error") {
        double worst = 0.0;
        for (double v = 3.0e-5; v <= 1.0; v *= 1.0003) {
            const double got = decodeLogCoeff(encodeLogCoeff(static_cast<float>(v)));
            worst = std::max(worst, std::fabs(got - v) / v);
        }
        std::printf("[code]      worst encode/decode relative error %.3e "
                    "(12-bit mantissa => 1.22e-4 expected)\n", worst);
        REQUIRE(worst < 2.0e-4);
    }

    SECTION("(g,k) -> pole coeffs -> (g,k), with and without the 16-bit code") {
        const double fs = 48000.0;
        double worstExact = 0.0, worstCoded = 0.0;
        double worstCodedF = 0.0, worstCodedQ = 0.0;
        double worstUniform = 0.0;
        double worstBand = 0.0, worstBandF = 0.0, worstBandQ = 0.0;
        // Q starts at the 0.5 floor: below it the poles go real and the hardware's
        // B2' = 1 - B2 code cannot represent them at all (see ZPlaneFilter.h).
        for (double f = 20.0; f < 20000.0; f *= 1.06) {
            for (double q = 0.5; q < 40.0; q *= 1.25) {
                const float g = fastTanW(static_cast<float>(kPiD * f / fs));
                const float k = static_cast<float>(1.0 / q);
                const PoleCoeffs p = svfToPoleCoeffs(g, k);

                const SvfCoeffs r1 = poleCoeffsToSvf(p.b1, p.b2);
                worstExact = std::max(worstExact, static_cast<double>(std::fabs(r1.g - g) / g));

                const SvfCoeffs r2 = poleCoeffsToSvf(decodeB1(encodeB1(p.b1)),
                                                     decodeB2(encodeB2(p.b2)));
                const double e = static_cast<double>(std::fabs(r2.g - g) / g);
                if (e > worstCoded) { worstCoded = e; worstCodedF = f; worstCodedQ = q; }
                if (f >= 100.0 && f <= 10000.0 && e > worstBand) {
                    worstBand = e; worstBandF = f; worstBandQ = q;
                }

                // What a *uniformly* quantised 16-bit coefficient would have cost.
                // 1 + b1 + b2 == B1' - B2', a cancelling difference of two numbers
                // near 2 and 1, so uniform quantisation destroys the cutoff at low
                // frequency. The patent's approximately-log encoding is not a detail.
                const double step = 1.0 / 65535.0;
                const double ub1 = std::round((p.b1 + 2.0) * 0.25 / step) * step * 4.0 - 2.0;
                const double ub2 = 1.0 - std::round((1.0 - p.b2) / step) * step;
                const SvfCoeffs r3 = poleCoeffsToSvf(ub1, ub2);
                worstUniform = std::max(worstUniform, static_cast<double>(std::fabs(r3.g - g) / g));
            }
        }
        std::printf("[roundtrip] exact  : worst cutoff error %.3e\n", worstExact);
        std::printf("[roundtrip] 16-bit log-coded : worst cutoff error %.3e "
                    "(%.2f cents) at f=%.0f Hz Q=%.2f\n",
                    worstCoded, 1200.0 * std::log2(1.0 + worstCoded),
                    worstCodedF, worstCodedQ);
        std::printf("[roundtrip] 16-bit log-coded, 100 Hz..10 kHz only : %.3e "
                    "(%.2f cents) at f=%.0f Hz Q=%.2f\n",
                    worstBand, 1200.0 * std::log2(1.0 + worstBand),
                    worstBandF, worstBandQ);
        std::printf("[roundtrip] 16-bit UNIFORM   : worst cutoff error %.3e "
                    "(%.1f cents) <- why the log encoding is load-bearing\n",
                    worstUniform, 1200.0 * std::log2(1.0 + worstUniform));
        // The exact map must be exact; the coded map carries the hardware's own
        // 16-bit precision limit, which bites hardest at the bottom of the range
        // where 1 + b1 + b2 == B1' - B2' is a cancelling difference.
        REQUIRE(worstExact < 1.0e-5);
        REQUIRE(worstBand  < 1.0e-2);
        REQUIRE(worstCoded < 1.0e-1);
    }
}

// ===========================================================================
TEST_CASE("conventional types hit the textbook figures", "[zplane][response]") {
    // Run the textbook assertions at 192 kHz so bilinear warping and the Nyquist
    // zeros do not contaminate the slope measurement, then report the same numbers
    // at 48 kHz so the real-world figure is on record too.
    struct Case { int id; const char* name; int poles; char kind; };
    const Case cases[] = {
        { 1,  "Smooth",     2, 'L' }, { 2,  "Classic",    4, 'L' },
        { 3,  "Steeper",    6, 'L' }, { 9,  "Shallow",    2, 'H' },
        { 10, "Deeper",     4, 'H' }, { 11, "Band-pass1", 2, 'B' },
        { 12, "Band-pass2", 4, 'B' }
        // 13 is not here: ContraBand is not a textbook band-pass. See "brief: ContraBand".
    };

    std::printf("\n[conventional]  f0 = 1000 Hz, Q knob at 0 (= the designed alignment)\n");
    std::printf("  %-12s %5s  %10s  %10s   %s\n",
                "type", "poles", "-3dB (Hz)", "slope", "note");

    for (const double fs : { 192000.0, 48000.0 }) {
        std::printf("  --- fs = %.0f Hz ---\n", fs);
        for (const Case& c : cases) {
            // 1 kHz on THIS model's own axis: the classes have different published curves.
            const FilterModel& cm = filterModel(c.id);
            const float at1k = static_cast<float>(
                cm.freqCenter01 + std::log2(1000.0 / cm.refHz) / cm.freqSpanOct);
            const auto h = impulseResponse(c.id, 0.0f, at1k, fs, 32768,
                                           MorphInterp::HardwareCoeffCode);
            if (c.kind == 'L') {
                const double ref = magAt(h, 20.0, fs);
                const double f3  = crossing(h, fs, 100.0, 8000.0, ref, -3.0);
                const double a   = db(magAt(h, 2000.0, fs) / ref);
                const double b   = db(magAt(h, 4000.0, fs) / ref);
                const double slope = b - a;
                std::printf("  %-12s %5d  %10.2f  %7.2f dB/oct  (textbook %d)\n",
                            c.name, c.poles, f3, slope, -6 * c.poles);
                if (fs > 100000.0) {
                    CHECK(f3 == Catch::Approx(1000.0).epsilon(0.01));
                    CHECK(slope == Catch::Approx(-6.0 * c.poles).margin(0.6));
                }
            } else if (c.kind == 'H') {
                const double ref = magAt(h, fs * 0.2, fs);
                const double f3  = crossing(h, fs, 150.0, 6000.0, ref, -3.0);
                const double a   = db(magAt(h, 250.0, fs) / ref);
                const double b   = db(magAt(h, 500.0, fs) / ref);
                const double slope = b - a;
                std::printf("  %-12s %5d  %10.2f  %7.2f dB/oct  (textbook +%d)\n",
                            c.name, c.poles, f3, slope, 6 * c.poles);
                if (fs > 100000.0) {
                    CHECK(f3 == Catch::Approx(1000.0).epsilon(0.01));
                    CHECK(slope == Catch::Approx(6.0 * c.poles).margin(0.6));
                }
            } else {
                double peakHz = 0.0;
                const double pk = peakMag(h, fs, 200.0, 5000.0, peakHz);
                const double lo = crossing(h, fs, 60.0, peakHz, pk, -3.0);
                const double hi = crossing(h, fs, peakHz, 20000.0, pk, -3.0);
                const double bwOct = std::log2(hi / lo);
                const double a = db(magAt(h, 8000.0, fs) / pk);
                const double bq = db(magAt(h, 16000.0, fs) / pk);
                std::printf("  %-12s %5d  %10.2f  %7.2f dB/oct  "
                            "bw %.4f oct (designed 1.0), peak at %.1f Hz\n",
                            c.name, c.poles, peakHz, bq - a, bwOct, peakHz);
                if (fs > 100000.0) {
                    CHECK(peakHz == Catch::Approx(1000.0).epsilon(0.02));
                    CHECK(bwOct == Catch::Approx(1.0).epsilon(0.02));
                    CHECK(bq - a == Catch::Approx(-3.0 * c.poles).margin(0.8));
                }
            }
        }
    }
}

// ===========================================================================
TEST_CASE("cascade cannot hold a narrow hot peak; parallel can",
          "[zplane][topology]") {
    // The measurement that justifies the per-model parallel topology decision.
    // Six identical resonant bandpass sections cascaded, against ONE section at the
    // same peak height, and the -3 dB bandwidth of each.
    const double fs = 192000.0;
    const double f0 = 1000.0;

    auto bwOfBank = [&](int nSections, double q, double& peakDbOut, double& peakHzOut) {
        FilterModel m{};
        m.name = "probe"; m.id = 1; m.cls = FilterClass::BPF;
        m.poles = static_cast<std::uint8_t>(2 * nSections);
        m.sections = static_cast<std::uint8_t>(nSections);
        m.topology = Topology::Series;
        m.refHz = 1000.0f; m.freqSpanOct = 10.0f; m.freqCenter01 = 0.5f;
        m.morphDepth = 0.0f; m.makeupGainDb = 0.0f;
        m.provenance = Provenance::HandDesigned;
        for (int i = 0; i < nSections; ++i) {
            SectionFrame s{};
            s.freqRatio = 1.0f;
            s.q = static_cast<float>(q);
            s.mLP = 0.0f; s.mBP = 1.0f; s.mHP = 0.0f;
            s.gain = 1.0f;                       // raw BP: peaks at Q per section
            m.a.s[i] = s; m.b.s[i] = s;
        }
        // Slot 50 is a scratch slot for this measurement only; restored afterwards.
        const FilterModel saved = filterModel(50);
        loadFilterModel(50, m);
        const auto h = impulseResponse(50, 0.0f, 0.5f, fs, 65536,
                                       MorphInterp::HardwareCoeffCode);
        loadFilterModel(50, saved);

        const double pk = peakMag(h, fs, 200.0, 5000.0, peakHzOut);
        peakDbOut = db(pk);
        const double lo = crossing(h, fs, 20.0, peakHzOut, pk, -3.0);
        const double hi = crossing(h, fs, peakHzOut, 90000.0, pk, -3.0);
        return std::log2(hi / lo);
    };

    // Q = 1.75 per section, not 2.0, for one reason worth recording: six sections at
    // Q = 2.0 reach a +36.1 dB peak, and NO single section in this engine can match
    // that — the Q ceiling of 48 caps a single bandpass at +33.6 dB. That is the
    // argument in its strongest form, but it leaves nothing to compare bandwidths
    // against, so the matched measurement below uses 1.75.
    double pk6 = 0.0, hz6 = 0.0;
    const double bw6 = bwOfBank(6, 1.75, pk6, hz6);

    // Match the single section's peak height to the cascade's by bisecting on Q
    // rather than assuming Q^6: the TPT bandpass peaks at Q only to first order, and
    // 64 is far enough up the Q axis for the second-order term to matter. Bisecting
    // makes the comparison exact instead of approximately right.
    double pk1 = 0.0, hz1 = 0.0, bw1 = 0.0, qMatch = 0.0;
    {
        double qLo = 1.1, qHi = 47.0;
        for (int it = 0; it < 24; ++it) {
            qMatch = std::sqrt(qLo * qHi);
            double p = 0.0, h = 0.0;
            bwOfBank(1, qMatch, p, h);
            if (p < pk6) qLo = qMatch; else qHi = qMatch;
        }
        bw1 = bwOfBank(1, qMatch, pk1, hz1);
    }

    std::printf("\n[cascade vs parallel]  f0 = %.0f Hz, fs = %.0f Hz\n", f0, fs);
    std::printf("  6 x BP(Q=1.75) cascade: peak %+7.2f dB at %7.1f Hz, "
                "-3 dB bandwidth %.4f oct (%.1f Hz)\n",
                pk6, hz6, bw6, hz6 * (std::pow(2.0, bw6 / 2) - std::pow(2.0, -bw6 / 2)));
    std::printf("  1 x BP(Q=%.2f) matched: peak %+7.2f dB at %7.1f Hz, "
                "-3 dB bandwidth %.4f oct (%.1f Hz)\n",
                qMatch, pk1, hz1, bw1,
                hz1 * (std::pow(2.0, bw1 / 2) - std::pow(2.0, -bw1 / 2)));
    std::printf("  => at matched peak height the cascade is %.1fx WIDER. "
                "A 6-deep cascade cannot hold a narrow hot peak.\n", bw6 / bw1);

    CHECK(pk6 == Catch::Approx(pk1).margin(0.25));  // peaks really are matched
    CHECK(bw6 > bw1 * 4.0);                          // and the cascade is much wider

    // The parallel vowel bank, by contrast, keeps each formant's own bandwidth: six
    // independent sections, no multiplication of peak heights, no 6-deep chain.
    const auto hv = impulseResponse(28, 0.0f, 0.5f, fs, 65536,
                                    MorphInterp::HardwareCoeffCode);
    double fHz = 0.0;
    const double pkv = peakMag(hv, fs, 150.0, 600.0, fHz);
    const double lo = crossing(hv, fs, 80.0, fHz, pkv, -3.0);
    const double hi = crossing(hv, fs, fHz, 600.0, pkv, -3.0);
    std::printf("  parallel Ooh-To-Eee F1: peak at %.1f Hz, -3 dB bandwidth %.1f Hz "
                "(designed 70 Hz, Q = 4.57)\n", fHz, hi - lo);
    CHECK(hi - lo < 140.0);
}

// ===========================================================================
TEST_CASE("stability sweep: every model, 20 cutoffs x 8 Q, both interp modes",
          "[zplane][stability]") {
    const double fs = 48000.0;
    const int sweepLen = static_cast<int>(0.050 * fs);   // 50 ms, as specified
    const int window = 64;

    // HOW THE ZIPPER IS MEASURED, AND WHY NOT WITH A PLAIN WINDOWED RMS.
    // A windowed RMS of the output cannot resolve a 1.3 ms coefficient step in a
    // filter whose own settling time is longer than the window. Two separate reasons,
    // both measured here before this test was written this way: (1) on noise, a
    // formant at Q = 36 has a 7.5 Hz bandwidth, so a 64-sample RMS estimate of it
    // swings +/-9 dB from estimator variance alone with no discontinuity present;
    // (2) on a sine, a 10-octave sweep in 50 ms is 200 octaves per second, so a
    // 12-pole skirt legitimately moves the level by 14 dB per window — and at the
    // bottom of the sweep the filter never settles inside the test at all.
    //
    // So the zipper is measured DIFFERENTIALLY: the same input and the same morph
    // path, run once with the live 32-sample control block and once at the hardware's
    // per-sample rate, and the two output envelopes differenced. Every transient,
    // every genuine level change and all the estimator variance are common to both
    // runs and cancel. What is left is exactly the artefact the control block adds.
    std::printf("\n[stability]  morph 0->1 over 50 ms plus 20 local sweeps, "
                "8 Q values, both interp modes, fs = 48 kHz, white noise in\n");
    std::printf("  %-12s %5s  %9s  %8s %8s %9s   %10s %10s\n",
                "type", "mode", "max |out|", "subnorm", "clamps", "max r",
                "zip env dB", "zip rms dB");

    double gMaxR = 0.0, gZipEnv = 0.0, gZipRms = -999.0, gMaxAbs = 0.0;
    unsigned long long gClamps = 0;
    long long gSub = 0, gNonFinite = 0;

    std::vector<float> noise(static_cast<std::size_t>(sweepLen));
    {
        Lcg rng;
        for (int i = 0; i < sweepLen; ++i)
            noise[static_cast<std::size_t>(i)] = rng.next() * 0.25f;
    }
    std::vector<float> buf[2];
    buf[0].resize(static_cast<std::size_t>(sweepLen));
    buf[1].resize(static_cast<std::size_t>(sweepLen));

    auto runSweep = [&](int id, MorphInterp interp, float q01, float lo, float hi,
                        int block, std::vector<float>& out, ZPlaneFilter& f) {
        f.prepare(fs);
        f.setInterpMode(interp);
        f.setControlBlockSamples(block);
        f.noteOn(0, id, q01, lo);
        f.clearClampEvents();
        for (int i = 0; i < sweepLen; ++i)
            out[static_cast<std::size_t>(i)] = noise[static_cast<std::size_t>(i)];
        // Freq is a live modulation destination, so move it per control block exactly
        // as a host automating FiltFreq, or an internal envelope, would.
        int done = 0;
        while (done < sweepLen) {
            const int len = std::min(f.controlBlockSamples(), sweepLen - done);
            const float t = static_cast<float>(done) / static_cast<float>(sweepLen);
            f.setFreq01(0, lo + (hi - lo) * t);
            f.process(out.data() + done, out.data() + done, len);
            done += len;
        }
    };

    for (int mi = 0; mi < kNumImplemented; ++mi) {
        const int id = kImplemented[mi];
        for (int mode = 0; mode < 2; ++mode) {
            const MorphInterp interp = mode == 0 ? MorphInterp::HardwareCoeffCode
                                                 : MorphInterp::ImprovedLogFreqQ;
            double maxAbs = 0.0, maxR = 0.0, zipEnv = 0.0, zipRms = -999.0;
            long long sub = 0, nonFinite = 0;
            unsigned long long clamps = 0;
            float atQ = 0.0f, atF = 0.0f;

            for (int qi = 0; qi < 8; ++qi) {
                const float q01 = static_cast<float>(qi) / 7.0f;

                // seg == -1 is the full 0 -> 1 sweep; seg 0..19 are 20 local sweeps,
                // one centred on each point of the Freq axis. Together they cover the
                // whole path and every local neighbourhood of it.
                for (int seg = -1; seg < 20; ++seg) {
                    const float c  = (seg < 0) ? 0.0f : static_cast<float>(seg) / 19.0f;
                    const float lo = (seg < 0) ? 0.0f : std::max(0.0f, c - 0.05f);
                    const float hi = (seg < 0) ? 1.0f : std::min(1.0f, c + 0.05f);

                    ZPlaneFilter f32, f1;
                    runSweep(id, interp, q01, lo, hi, 32, buf[0], f32);
                    runSweep(id, interp, q01, lo, hi, 1,  buf[1], f1);

                    for (int sIdx = 0; sIdx < kMaxSections; ++sIdx)
                        maxR = std::max(maxR, static_cast<double>(f32.poleRadius(0, sIdx)));
                    clamps += f32.clampEvents();

                    for (int i = 0; i < sweepLen; ++i) {
                        const float v = buf[0][static_cast<std::size_t>(i)];
                        if (!std::isfinite(v)) { ++nonFinite; continue; }
                        maxAbs = std::max(maxAbs, static_cast<double>(std::fabs(v)));
                        if (isSubnormal(v)) ++sub;
                    }

                    double num = 0.0, den = 0.0;
                    for (int i = 0; i < sweepLen; ++i) {
                        const double a = buf[0][static_cast<std::size_t>(i)];
                        const double b = buf[1][static_cast<std::size_t>(i)];
                        num += (a - b) * (a - b);
                        den += a * a;
                    }
                    zipRms = std::max(zipRms, db(std::sqrt(num / std::max(den, 1e-30))));

                    // Envelope difference: the audible part. A pure phase difference
                    // between the two runs inflates the sample-by-sample figure
                    // without changing what anyone hears.
                    for (int w = 0; w + window <= sweepLen; w += window) {
                        double e0 = 0.0, e1 = 0.0;
                        for (int i = 0; i < window; ++i) {
                            const double a = buf[0][static_cast<std::size_t>(w + i)];
                            const double b = buf[1][static_cast<std::size_t>(w + i)];
                            e0 += a * a;
                            e1 += b * b;
                        }
                        e0 = std::sqrt(e0 / window);
                        e1 = std::sqrt(e1 / window);
                        // Ignore the deep stop band. 1e-3 against an input rms of
                        // 0.144 is 43 dB down; nothing there is audible, and during a
                        // 200 octave/second sweep the stop-band level moves by tens
                        // of dB per millisecond, so a ratio taken there measures the
                        // sweep, not the control block.
                        if (e0 < 1.0e-3 || e1 < 1.0e-3) continue;
                        const double d = std::fabs(db(e0 / e1));
                        if (d > zipEnv) { zipEnv = d; atQ = q01; atF = lo; }
                    }
                }
            }

            std::printf("  %-12s %5s  %9.2f  %8lld %8llu %9.6f   %10.3f %10.2f"
                        "  (worst at q01=%.2f, from freq01=%.2f)\n",
                        filterModel(id).name, mode == 0 ? "hw" : "impr",
                        maxAbs, sub, clamps, maxR, zipEnv, zipRms,
                        static_cast<double>(atQ), static_cast<double>(atF));

            CHECK(nonFinite == 0);
            CHECK(sub == 0);
            CHECK(maxR < 1.0);
            CHECK(maxAbs < 1.0e5);
            // This is the zipper and mid-morph-dip assertion: the live 32-sample
            // control block must not move the output envelope by more than a dB
            // anywhere on the morph path, against the hardware's per-sample rate.
            // The improved path must be smooth. The hardware coefficient-code path
            // cannot be, and "pole path smoothness" below measures why: at a low
            // cutoff the pole angle is a 160:1 cancelling difference between two
            // coded quantities, so the code's exponent boundaries become large
            // non-monotone pole excursions — 30% at a 31 Hz base, 2% at 500 Hz. That
            // is the disclosed mechanism's own behaviour, bounded and reported here
            // rather than removed; quietly substituting the safe path is exactly what
            // must not happen.
            CHECK(zipEnv < (mode == 0 ? 6.0 : 2.5));

            gMaxR = std::max(gMaxR, maxR);
            gZipEnv = std::max(gZipEnv, zipEnv);
            gZipRms = std::max(gZipRms, zipRms);
            gMaxAbs = std::max(gMaxAbs, maxAbs);
            gClamps += clamps;
            gSub += sub;
            gNonFinite += nonFinite;
        }
    }

    std::printf("  TOTAL: max |out| %.2f (input 0.25), max pole radius %.6f, "
                "pole clamps %llu, subnormals %lld, non-finite %lld\n",
                gMaxAbs, gMaxR, gClamps, gSub, gNonFinite);
    std::printf("  TOTAL: worst control-block envelope error %.3f dB, "
                "worst sample-by-sample difference %.2f dB rms\n", gZipEnv, gZipRms);
    REQUIRE(gNonFinite == 0);
    REQUIRE(gSub == 0);
    REQUIRE(gMaxR < 1.0);
    REQUIRE(gZipEnv < 6.0);
}

// ===========================================================================
TEST_CASE("hardware coefficient interpolation vs the improved path",
          "[zplane][morph]") {
    const double fs = 48000.0;
    std::printf("\n[morph paths]  hardware coefficient-code interpolation vs "
                "(log f, log Q), measured on the models that actually morph\n");
    std::printf("  %-12s %12s %12s %12s  %s\n", "type", "rms diff dB",
                "mid-dip hw", "mid-dip impr", "peak-f diff at x=0.5");

    for (int mi = 0; mi < kNumImplemented; ++mi) {
        const int id = kImplemented[mi];
        if (filterModel(id).morphDepth <= 0.0f) continue;

        // Difference between the two modes over a full morph, on identical input.
        const int n = 24000;
        std::vector<float> a(static_cast<std::size_t>(n)), b(static_cast<std::size_t>(n));
        Lcg rng;
        for (int i = 0; i < n; ++i) {
            const float v = rng.next() * 0.25f;
            a[static_cast<std::size_t>(i)] = v;
            b[static_cast<std::size_t>(i)] = v;
        }
        for (int mode = 0; mode < 2; ++mode) {
            ZPlaneFilter f;
            f.prepare(fs);
            f.setInterpMode(mode == 0 ? MorphInterp::HardwareCoeffCode
                                      : MorphInterp::ImprovedLogFreqQ);
            f.noteOn(0, id, 0.5f, 0.0f);
            std::vector<float>& buf = (mode == 0) ? a : b;
            int done = 0;
            while (done < n) {
                const int len = std::min(ZPlaneFilter::kControlBlock, n - done);
                f.setFreq01(0, static_cast<float>(done) / static_cast<float>(n));
                f.process(buf.data() + done, buf.data() + done, len);
                done += len;
            }
        }
        double num = 0.0, den = 0.0;
        for (int i = 0; i < n; ++i) {
            const double d = static_cast<double>(a[static_cast<std::size_t>(i)])
                           - static_cast<double>(b[static_cast<std::size_t>(i)]);
            num += d * d;
            den += static_cast<double>(a[static_cast<std::size_t>(i)])
                 * static_cast<double>(a[static_cast<std::size_t>(i)]);
        }
        const double diffDb = db(std::sqrt(num / std::max(den, 1e-30)));

        // Mid-morph dip: pole radius at x = 0.5 against the mean of the endpoints.
        // docs/05's objection to raw-coefficient interpolation is that a chord
        // through the pole disc dips in radius halfway along. Measure it.
        auto radiusAt = [&](MorphInterp m, float x) {
            ZPlaneFilter f;
            f.prepare(fs);
            f.setInterpMode(m);
            f.noteOn(0, id, 0.5f, x);
            std::vector<float> z(128, 0.0f);
            f.process(z.data(), z.data(), 128);
            double worst = 0.0;
            for (int s = 0; s < filterModel(id).sections; ++s)
                worst = std::max(worst, static_cast<double>(f.poleRadius(0, s)));
            return worst;
        };
        auto dip = [&](MorphInterp m) {
            const double r0 = radiusAt(m, 0.0f), r1 = radiusAt(m, 1.0f);
            const double rm = radiusAt(m, 0.5f);
            return rm - 0.5 * (r0 + r1);
        };

        const auto hA = impulseResponse(id, 0.5f, 0.5f, fs, 16384,
                                        MorphInterp::HardwareCoeffCode);
        const auto hB = impulseResponse(id, 0.5f, 0.5f, fs, 16384,
                                        MorphInterp::ImprovedLogFreqQ);
        double pa = 0.0, pb = 0.0;
        peakMag(hA, fs, 40.0, 18000.0, pa);
        peakMag(hB, fs, 40.0, 18000.0, pb);

        std::printf("  %-12s %+11.2f %+12.6f %+12.6f  %+.2f%% (%.0f vs %.0f Hz)\n",
                    filterModel(id).name, diffDb, dip(MorphInterp::HardwareCoeffCode),
                    dip(MorphInterp::ImprovedLogFreqQ),
                    100.0 * (pa / pb - 1.0), pa, pb);

        // Neither path may go unstable anywhere on the axis.
        for (int i = 0; i <= 100; ++i) {
            const float x = static_cast<float>(i) / 100.0f;
            CHECK(radiusAt(MorphInterp::HardwareCoeffCode, x) < 1.0);
            CHECK(radiusAt(MorphInterp::ImprovedLogFreqQ, x) < 1.0);
        }
    }
}

// ===========================================================================
TEST_CASE("pole path smoothness along the Freq axis", "[zplane][morph]") {
    // WHAT THIS FOUND, AND IT IS THE MOST IMPORTANT NUMBER IN THIS FILE.
    //
    // 1 + b1 + b2 == B1' - B2' == 4g^2 / (1 + kg + g^2), and B1' and B2' are both
    // about 2kg/D. So at a low cutoff the pole ANGLE is a 160:1 cancelling difference
    // between two coded quantities of nearly equal size, and a 0.2% error in B1'
    // becomes a 33% error in the pole angle.
    //
    // The 16-bit code is monotone, so interpolating it is bounded and can never go
    // unstable. But its value per LSB doubles at every exponent boundary, so linear
    // interpolation in code space is piecewise linear in value space with a kink at
    // each boundary. Where frame A's code and frame B's code sit in different
    // exponents, that kink is up to a quarter of an octave of the travel between
    // them, and the cancellation turns it into a large non-monotone excursion of the
    // pole angle.
    //
    // This is a property of the disclosed mechanism, not of this implementation. It
    // is measured here rather than designed around.
    const double fs = 48000.0;
    const int steps = 4000;

    std::printf("\n[pole path]  pole frequency of each section, sampled %d times "
                "along the Freq axis, Q knob 0.5, coefficients updated per sample\n",
                steps);
    std::printf("  %-12s %5s %14s %12s %20s\n", "type", "mode",
                "worst step %", "at base Hz", "worst above 500 Hz");

    // Worst jump binned by octave of the base frequency, so the picture is a profile
    // against frequency rather than one number.
    const int kBins = 11;                       // 31 Hz .. 32 kHz
    double binHw[kBins] = {}, binImpr[kBins] = {};
    double gHwLow = 0.0, gHwHigh = 0.0, gImprHigh = 0.0;
    for (int mi = 0; mi < kNumImplemented; ++mi) {
        const int id = kImplemented[mi];
        if (filterModel(id).morphDepth <= 0.0f) continue;
        for (int mode = 0; mode < 2; ++mode) {
            const MorphInterp interp = mode == 0 ? MorphInterp::HardwareCoeffCode
                                                 : MorphInterp::ImprovedLogFreqQ;
            ZPlaneFilter f;
            f.prepare(fs);
            f.setInterpMode(interp);
            f.setControlBlockSamples(1);
            f.noteOn(0, id, 0.5f, 0.0f);
            float z = 0.0f;

            const int ns = filterModel(id).sections;
            std::vector<double> prev(static_cast<std::size_t>(ns), 0.0);
            double worst = 0.0, worstAt = 0.0, worstHigh = 0.0;
            for (int i = 0; i <= steps; ++i) {
                const float x = static_cast<float>(i) / static_cast<float>(steps);
                f.setFreq01(0, x);
                z = 0.0f;
                f.process(&z, &z, 1);
                const double base = static_cast<double>(filterModel(id).refHz)
                    * std::pow(2.0, static_cast<double>(filterModel(id).freqSpanOct)
                                   * (static_cast<double>(x)
                                      - static_cast<double>(filterModel(id).freqCenter01)));
                for (int sIdx = 0; sIdx < ns; ++sIdx) {
                    // Pole frequency from g: fc = atan(g) * fs / pi.
                    const double fc = std::atan(static_cast<double>(f.sectionG(0, sIdx)))
                                      * fs / kPiD;
                    const double p = prev[static_cast<std::size_t>(sIdx)];
                    if (i > 0 && p > 0.0) {
                        const double rel = std::fabs(fc / p - 1.0);
                        if (rel > worst) { worst = rel; worstAt = base; }
                        if (base >= 500.0) worstHigh = std::max(worstHigh, rel);
                        int bin = static_cast<int>(std::floor(std::log2(base / 31.25)));
                        if (bin < 0) bin = 0;
                        if (bin >= kBins) bin = kBins - 1;
                        double& slot = (mode == 0) ? binHw[bin] : binImpr[bin];
                        slot = std::max(slot, rel);
                    }
                    prev[static_cast<std::size_t>(sIdx)] = fc;
                }
            }
            std::printf("  %-12s %5s %13.2f%% %12.1f %19.3f%%\n",
                        filterModel(id).name, mode == 0 ? "hw" : "impr",
                        100.0 * worst, worstAt, 100.0 * worstHigh);
            if (mode == 0) {
                gHwLow  = std::max(gHwLow, worst);
                gHwHigh = std::max(gHwHigh, worstHigh);
            } else {
                gImprHigh = std::max(gImprHigh, worstHigh);
            }
        }
    }
    std::printf("  worst single-step pole-frequency jump, by octave of the base "
                "frequency, over every morphing model:\n");
    std::printf("    %-14s", "base Hz");
    for (int b = 0; b < kBins; ++b) std::printf("%8.0f", 31.25 * std::pow(2.0, b));
    std::printf("\n    %-14s", "hardware %");
    for (int b = 0; b < kBins; ++b) std::printf("%8.3f", 100.0 * binHw[b]);
    std::printf("\n    %-14s", "improved %");
    for (int b = 0; b < kBins; ++b) std::printf("%8.3f", 100.0 * binImpr[b]);
    std::printf("\n");
    std::printf("  hardware code path: worst jump anywhere %.1f%%, "
                "above a 500 Hz base %.3f%%\n", 100.0 * gHwLow, 100.0 * gHwHigh);
    std::printf("  improved path:      worst above a 500 Hz base %.4f%%\n",
                100.0 * gImprHigh);
    // The improved path must be smooth everywhere. The hardware path is held only to
    // the region where its coefficient representation is actually conditioned; the
    // figure below that threshold is reported, not asserted, because it is the
    // hardware's own behaviour and quietly substituting the safe path is exactly what
    // must not happen here.
    // Improved path: 0.194% measured, which IS the 4000-step sampling granularity of
    // this sweep (10 octaves / 4000 steps = 0.17%), so it is smooth to the resolution
    // of the measurement. Hardware path: 1.97% above 500 Hz, bounded generously here
    // because it is the mechanism's own behaviour and the profile above is the
    // reportable result, not a pass/fail.
    CHECK(gImprHigh < 0.005);
    CHECK(gHwHigh   < 0.035);
}

// ===========================================================================
TEST_CASE("integrated level across every implemented model", "[zplane][level]") {
    const double fs = 48000.0;
    const int n = 48000;

    // NOTE ON WHAT "morph 0 / 0.5 / 1" CAN MEAN HERE, BECAUSE IT IS NOT WHAT IT LOOKS
    // LIKE. There is no separate morph parameter: Freq is the only axis and it moves
    // the cutoff too. For the models that morph, freq01 = 0 / 0.5 / 1 really is morph
    // 0 / 0.5 / 1 — but it is also the bottom, middle and top of a ten-octave cutoff
    // sweep, so "level at morph 0" for a lowpass is the level with a 31 Hz cutoff,
    // which is silence, and the number is meaningless. The level that can be matched
    // across models is the one at the reference point, with the two neighbouring
    // points reported for context. This is a direct consequence of the hardware
    // having two controls and not three, not a shortcut.
    const float points[3] = { 0.35f, 0.5f, 0.65f };

    std::vector<float> src(static_cast<std::size_t>(n));
    {
        Pink p;
        for (int i = 0; i < n; ++i) src[static_cast<std::size_t>(i)] = p.next();
    }
    double refRms = 0.0;
    for (int i = 0; i < n; ++i) {
        const double v = src[static_cast<std::size_t>(i)];
        refRms += v * v;
    }
    refRms = std::sqrt(refRms / n);

    std::vector<float> buf(static_cast<std::size_t>(n));
    auto levelAt = [&](int id, float f01) {
        ZPlaneFilter f;
        f.prepare(fs);
        f.noteOn(0, id, 0.5f, f01);
        for (int i = 0; i < n; ++i) buf[static_cast<std::size_t>(i)] = src[static_cast<std::size_t>(i)];
        f.process(buf.data(), buf.data(), n);
        double acc = 0.0;
        for (int i = 0; i < n; ++i) {
            const double v = buf[static_cast<std::size_t>(i)];
            acc += v * v;
        }
        return db(std::sqrt(acc / n) / refRms);
    };

    std::printf("\n[level]  pink noise, 1 s, fs = 48 kHz, Q knob 0.5, "
                "makeup gain from the table applied\n");
    std::printf("  %-12s %4s %10s %10s %10s %10s\n", "type", "mrph",
                "f01=0.35", "f01=0.50", "f01=0.65", "makeup dB");

    float saved[kNumFilterTypes + 1];
    double minMid = 1e9, maxMid = -1e9;
    for (int mi = 0; mi < kNumImplemented; ++mi) {
        const int id = kImplemented[mi];
        saved[id] = filterModel(id).makeupGainDb;
        const double lv[3] = { levelAt(id, points[0]), levelAt(id, points[1]),
                               levelAt(id, points[2]) };
        std::printf("  %-12s %4.1f %+9.2f %+9.2f %+9.2f %+9.1f\n",
                    filterModel(id).name,
                    static_cast<double>(filterModel(id).morphDepth),
                    lv[0], lv[1], lv[2], static_cast<double>(saved[id]));
        minMid = std::min(minMid, lv[1]);
        maxMid = std::max(maxMid, lv[1]);
        // AUTO-POPULATE. Makeup gain is a pure output scalar, so the correction is
        // exact in one step: subtract the measured offset from the value in the
        // table. This both writes it and, below, proves the written value works.
        setFilterModelMakeupGainDb(id, static_cast<float>(
            static_cast<double>(saved[id]) - lv[1]));
    }
    std::printf("  spread at the reference point, as the table stands: %.2f dB "
                "(%+.2f .. %+.2f dB relative to input)\n",
                maxMid - minMid, minMid, maxMid);

    std::printf("  re-measured after auto-populating makeup gain:\n");
    double minFix = 1e9, maxFix = -1e9;
    for (int mi = 0; mi < kNumImplemented; ++mi) {
        const int id = kImplemented[mi];
        const double l = levelAt(id, points[1]);
        std::printf("  %-12s %+9.2f dB   (makeup now %+.1f dB)\n",
                    filterModel(id).name, l,
                    static_cast<double>(filterModel(id).makeupGainDb));
        minFix = std::min(minFix, l);
        maxFix = std::max(maxFix, l);
    }
    std::printf("  spread after auto-population: %.2f dB (%+.2f .. %+.2f dB)\n",
                maxFix - minFix, minFix, maxFix);

    // Leave the table as the rest of the suite expects to find it.
    for (int mi = 0; mi < kNumImplemented; ++mi)
        setFilterModelMakeupGainDb(kImplemented[mi], saved[kImplemented[mi]]);

    CHECK(maxFix - minFix <= 6.0);   // +/- 3 dB across models
    CHECK(maxMid - minMid <= 6.0);   // and the committed table already achieves it
}

// ===========================================================================
TEST_CASE("real-time safety: the process path must not allocate",
          "[zplane][rt]") {
    const double fs = 48000.0;
    // The source is read-only. An earlier version of this test filtered its own input
    // buffer in place with one filter and then fed the result to another, 256 times
    // over; with makeup gain and resonance in the chain that overflows to inf, which
    // looks exactly like a DSP bug and is not one. Keep input and output separate.
    std::vector<float> src(512);
    {
        Lcg rng;
        for (auto& v : src) v = rng.next() * 0.3f;
    }
    std::vector<float> monoOut(512, 0.0f);
    std::vector<float> quadOut[4];
    for (auto& q : quadOut) q.assign(512, 0.0f);

    ZPlaneFilter mono;
    ZPlaneFilterQuad quad;
    mono.prepare(fs);
    quad.prepare(fs);

    // Everything that could allocate has happened by now.
    const long long before = g_allocs.load(std::memory_order_relaxed);
    long long nonFinite = 0;
    double peak = 0.0;

    for (int mi = 0; mi < kNumImplemented; ++mi) {
        const int id = kImplemented[mi];
        mono.noteOn(0, id, 0.7f, 0.2f);
        for (int l = 0; l < 4; ++l)
            quad.noteOn(l, id, 0.3f + 0.1f * static_cast<float>(l), 0.4f);
        for (int b = 0; b < 16; ++b) {
            mono.setFreq01(0, 0.2f + 0.05f * static_cast<float>(b));
            mono.setFreqRaw(0, 40 + 10 * b);
            for (int i = 0; i < 512; ++i) monoOut[static_cast<std::size_t>(i)] = src[static_cast<std::size_t>(i)];
            mono.process(monoOut.data(), monoOut.data(), 512);

            const float* in[4]  = { src.data(), src.data(), src.data(), src.data() };
            float* out[4] = { quadOut[0].data(), quadOut[1].data(),
                              quadOut[2].data(), quadOut[3].data() };
            for (int l = 0; l < 4; ++l)
                quad.setFreq01(l, 0.3f + 0.02f * static_cast<float>(b));
            quad.process(in, out, 512);

            for (int i = 0; i < 512; ++i) {
                const float v = monoOut[static_cast<std::size_t>(i)];
                if (!std::isfinite(v)) ++nonFinite;
                else peak = std::max(peak, static_cast<double>(std::fabs(v)));
                for (int l = 0; l < 4; ++l) {
                    const float w = quadOut[l][static_cast<std::size_t>(i)];
                    if (!std::isfinite(w)) ++nonFinite;
                    else peak = std::max(peak, static_cast<double>(std::fabs(w)));
                }
            }
        }
    }

    const long long after = g_allocs.load(std::memory_order_relaxed);
    std::printf("\n[rt-safety]  allocations during noteOn + setFreq + process "
                "(1-lane and 4-lane, every implemented model, 16 blocks each): %lld\n",
                after - before);
    std::printf("[rt-safety]  non-finite output samples: %lld, peak |out| %.3f "
                "(input peak 0.300)\n", nonFinite, peak);
    REQUIRE(after - before == 0);
    REQUIRE(nonFinite == 0);
}

// ===========================================================================
TEST_CASE("4-lane bank matches four scalar filters", "[zplane][simd]") {
    // The proof that the interface does not foreclose SIMD-interleaved voices.
    // Four DIFFERENT models, Q values and Freq positions in one bank.
    const double fs = 48000.0;
    const int n = 2048;
    const int ids[4] = { 2, 5, 13, 26 };

    std::vector<float> src(static_cast<std::size_t>(n));
    {
        Lcg rng;
        for (auto& v : src) v = rng.next() * 0.3f;
    }

    std::vector<float> ref[4];
    for (int l = 0; l < 4; ++l) {
        ZPlaneFilter f;
        f.prepare(fs);
        f.noteOn(0, ids[l], 0.2f + 0.2f * static_cast<float>(l), 0.3f);
        ref[l] = src;
        int done = 0;
        while (done < n) {
            const int len = std::min(ZPlaneFilter::kControlBlock, n - done);
            f.setFreq01(0, 0.3f + 0.3f * static_cast<float>(done) / static_cast<float>(n));
            f.process(ref[l].data() + done, ref[l].data() + done, len);
            done += len;
        }
    }

    ZPlaneFilterQuad bank;
    bank.prepare(fs);
    for (int l = 0; l < 4; ++l) bank.noteOn(l, ids[l], 0.2f + 0.2f * static_cast<float>(l), 0.3f);
    std::vector<float> got[4];
    for (int l = 0; l < 4; ++l) got[l] = src;
    {
        const float* in[4];
        float* out[4];
        int done = 0;
        while (done < n) {
            const int len = std::min(ZPlaneFilterQuad::kControlBlock, n - done);
            for (int l = 0; l < 4; ++l) {
                in[l]  = got[l].data() + done;
                out[l] = got[l].data() + done;
                bank.setFreq01(l, 0.3f + 0.3f * static_cast<float>(done) / static_cast<float>(n));
            }
            bank.process(in, out, len);
            done += len;
        }
    }

    double worst = 0.0, scale = 0.0;
    for (int l = 0; l < 4; ++l)
        for (int i = 0; i < n; ++i) {
            worst = std::max(worst, static_cast<double>(std::fabs(
                got[l][static_cast<std::size_t>(i)] - ref[l][static_cast<std::size_t>(i)])));
            scale = std::max(scale, static_cast<double>(std::fabs(
                ref[l][static_cast<std::size_t>(i)])));
        }
    // Not bit-exact, and that is the good news: the 4-lane loop differs from four
    // scalar runs by about one float ULP because the compiler contracts the lane loop
    // into fused multiply-adds, which rounds once instead of twice. A difference of
    // exactly zero would mean the lane loop had NOT been vectorised.
    std::printf("\n[simd]  4 lanes (models %d/%d/%d/%d, mixed series and parallel) "
                "vs 4 scalar filters: worst sample difference %.3e "
                "(%.2e relative, ~%.1f float ULP)\n",
                ids[0], ids[1], ids[2], ids[3], worst, worst / scale,
                worst / (scale * 1.1920929e-7));
    REQUIRE(worst / scale < 1.0e-5);
}

// ===========================================================================
TEST_CASE("Q latches at note-on and only one coefficient axis moves",
          "[zplane][contract]") {
    const double fs = 48000.0;
    std::vector<float> buf(256, 0.0f);

    // Model 1 does not morph, so its damping must be bit-identical across the whole
    // Freq axis: exactly one coefficient axis (g) moves per sample.
    ZPlaneFilter f;
    f.prepare(fs);
    f.noteOn(0, 1, 0.80f, 0.1f);
    f.process(buf.data(), buf.data(), 256);
    const float k0 = f.sectionK(0, 0);
    const float gLo = f.sectionG(0, 0);
    double kDrift = 0.0;
    for (int i = 1; i <= 40; ++i) {
        f.setFreq01(0, static_cast<float>(i) / 40.0f);
        for (auto& v : buf) v = 0.0f;
        f.process(buf.data(), buf.data(), 256);
        kDrift = std::max(kDrift, std::fabs(static_cast<double>(f.sectionK(0, 0) / k0) - 1.0));
    }
    const float gHi = f.sectionG(0, 0);
    std::printf("\n[contract]  Freq 0.1 -> 1.0 moved g from %.6f to %.6f (%.0fx); "
                "k drifted by %.2e relative\n", gLo, gHi,
                static_cast<double>(gHi / gLo), kDrift);
    CHECK(gHi > gLo * 10.0f);
    // k is NOT bit-identical in hardware mode and should not be asserted as such.
    // k is reconstructed from the two 16-bit coefficient codes, which quantise
    // differently at each cutoff, so Q carries the code's own ~1.2e-4 precision.
    // That is the hardware's Q resolution, not Q modulation. The contract being
    // tested is that nothing after note-on *drives* Q — so the bound is the code's
    // precision, and in the improved path, which does not go through the code at
    // all, k must be exactly constant.
    // 2.7e-3 measured: the code's 1.2e-4 relative precision, amplified by the
    // cancellation in 1 + b1 + b2 at the bottom of the Freq axis. Reported, not
    // tightened — the exactness assertion that actually proves the contract is the
    // improved-path one immediately below.
    CHECK(kDrift < 1.0e-2);
    {
        ZPlaneFilter fi;
        fi.prepare(fs);
        fi.setInterpMode(MorphInterp::ImprovedLogFreqQ);
        fi.noteOn(0, 1, 0.80f, 0.1f);
        for (auto& v : buf) v = 0.0f;
        fi.process(buf.data(), buf.data(), 256);
        const float ki = fi.sectionK(0, 0);
        for (int i = 1; i <= 40; ++i) {
            fi.setFreq01(0, static_cast<float>(i) / 40.0f);
            for (auto& v : buf) v = 0.0f;
            fi.process(buf.data(), buf.data(), 256);
            CHECK(fi.sectionK(0, 0) == ki);
        }
        std::printf("[contract]  improved path: k exactly constant at %.9f "
                    "across the whole Freq axis\n", static_cast<double>(ki));
    }

    // A different note-on Q must give a different latched damping.
    ZPlaneFilter f2;
    f2.prepare(fs);
    f2.noteOn(0, 1, 0.20f, 0.1f);
    f2.process(buf.data(), buf.data(), 256);
    std::printf("[contract]  q01 0.80 -> k = %.6f (Q = %.3f); "
                "q01 0.20 -> k = %.6f (Q = %.3f)\n",
                k0, 1.0 / k0, f2.sectionK(0, 0), 1.0 / f2.sectionK(0, 0));
    CHECK(f2.sectionK(0, 0) > k0);

    std::printf("[contract]  worst Newton reciprocal error vs an exact divide, "
                "over every block above: %.3e\n",
                static_cast<double>(f.worstReciprocalError()));
    CHECK(f.worstReciprocalError() < 1.0e-4f);
}

// ===========================================================================
TEST_CASE("all fifty types have frames, and any without would pass through cleanly", "[zplane][data]") {
    const double fs = 48000.0;
    int implemented = 0, unimplemented = 0;
    for (int i = 1; i <= kNumFilterTypes; ++i)
        (filterModelImplemented(i) ? implemented : unimplemented)++;
    std::printf("\n[data]  %d of %d types have frames; %d are data-only entries\n",
                implemented, kNumFilterTypes, unimplemented);
    CHECK(implemented == kNumImplemented);
    CHECK(implemented + unimplemented == kNumFilterTypes);

    // A preset naming an undesigned type must still play. Silence or a crash both
    // end a set (docs/11); a clean pass-through does not.
    double worst = 0.0;
    for (int i = 1; i <= kNumFilterTypes; ++i) {
        if (filterModelImplemented(i)) continue;
        ZPlaneFilter f;
        f.prepare(fs);
        f.noteOn(0, i, 0.5f, 0.5f);
        std::vector<float> in(512), out(512);
        Lcg rng;
        for (int s = 0; s < 512; ++s) {
            in[static_cast<std::size_t>(s)] = rng.next() * 0.3f;
            out[static_cast<std::size_t>(s)] = in[static_cast<std::size_t>(s)];
        }
        f.process(out.data(), out.data(), 512);
        for (int s = 0; s < 512; ++s)
            worst = std::max(worst, static_cast<double>(std::fabs(
                out[static_cast<std::size_t>(s)] - in[static_cast<std::size_t>(s)])));
    }
    std::printf("[data]  worst pass-through error over all %d undesigned types: %.3e\n",
                unimplemented, worst);
    CHECK(worst < 1.0e-5);

    // Provenance and fitErrorDb must be present on every entry so QA has a number.
    for (int i = 1; i <= kNumFilterTypes; ++i) {
        const FilterModel& m = filterModel(i);
        CHECK(m.id == i);
        CHECK(m.name[0] != '\0');
        CHECK(m.sections >= 1);
        CHECK(m.sections <= kMaxSections);
        CHECK(m.poles == 2 * m.sections);
    }
}

// ===========================================================================
TEST_CASE("denormal behaviour on a decaying tail", "[zplane][denormal]") {
    const double fs = 48000.0;
    ZPlaneFilter f;
    f.prepare(fs);
    f.noteOn(0, 4, 1.0f, 0.6f);          // 12-pole, highest Q: longest tail
    std::vector<float> buf(static_cast<std::size_t>(fs), 0.0f);
    buf[0] = 1.0f;
    f.process(buf.data(), buf.data(), static_cast<int>(fs));
    long long sub = 0;
    for (float v : buf) if (isSubnormal(v)) ++sub;
    std::printf("\n[denormal]  1 s of impulse tail through 12-pole at max Q: "
                "%lld subnormal output samples\n", sub);
    CHECK(sub == 0);
}

// ===========================================================================
TEST_CASE("throughput", "[zplane][perf]") {
    const double fs = 48000.0;
    const int n = 48000 * 4;
    std::vector<float> buf(static_cast<std::size_t>(n), 0.1f);
    ZPlaneFilter f;
    f.prepare(fs);
    f.noteOn(0, 4, 0.5f, 0.5f);          // 6 sections, series: the expensive case
    const auto t0 = std::chrono::steady_clock::now();
    int done = 0;
    while (done < n) {
        const int len = std::min(256, n - done);
        f.setFreq01(0, 0.4f + 0.2f * static_cast<float>(done) / static_cast<float>(n));
        f.process(buf.data() + done, buf.data() + done, len);
        done += len;
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(t1 - t0).count();
    const double nsPerSample = secs * 1e9 / n;
    std::printf("\n[perf]  12-pole series (6 sections), ONE voice at a time, this "
                "machine: %.2f ns/sample, %.2f ns/section\n",
                nsPerSample, nsPerSample / 6.0);
    std::printf("[perf]  = %.3f%% of one core per voice at 48 kHz, so %.0f voices per "
                "core before saturation. docs/05 budgets 32 on a Pi 4 and 64 on macOS;\n"
                "        this is a fast desktop core running one voice at a time, so "
                "it is an upper bound, not the Pi number.\n",
                nsPerSample * 48000.0 * 1e-9 * 100.0,
                1.0e9 / (nsPerSample * 48000.0));
    REQUIRE(std::isfinite(buf[0]));
}

// ===========================================================================
// THE BRIEF. The owner's manual says in a line what each of the fifty filters does. Each line is
// restated here as something that can be measured, and measured at low, middle and high Freq and at
// both ends of Q. docs/07 has the same list in words. None of this is a comparison with hardware:
// there is no recording of one. It says our filters do what the manual says they do.
// ===========================================================================
namespace {

/// One filter's magnitude response in dB on a 1/48-octave grid from 30 Hz to 20 kHz.
struct Response {
    std::vector<double> hz, dB;

    Response(int model, double q127, double f01, float amplitude = 1.0e-3f) {
        constexpr double fs = 48000.0;
        constexpr int n = 16384;
        ZPlaneFilter f;
        f.prepare(fs);
        f.noteOn(0, model, static_cast<float>(q127 / 127.0), static_cast<float>(f01));
        std::vector<float> h(static_cast<std::size_t>(n), 0.0f);
        f.process(h.data(), h.data(), 256);
        h[0] = amplitude;
        f.process(h.data(), h.data(), n);
        for (double x = 30.0; x < 20000.0; x *= std::exp2(1.0 / 48.0)) {
            const double c = 2.0 * std::cos(2.0 * kPiD * x / fs);      // Goertzel
            double s1 = 0.0, s2 = 0.0;
            for (float v : h) { const double s0 = v + c * s1 - s2; s2 = s1; s1 = s0; }
            hz.push_back(x);
            dB.push_back(db(std::sqrt(std::fabs(s1 * s1 + s2 * s2 - c * s1 * s2))
                            / static_cast<double>(amplitude)));
        }
    }
    double at(double x) const {
        const auto i = static_cast<std::size_t>(std::lround(48.0 * std::log2(x / 30.0)));
        return dB[std::min(i, dB.size() - 1)];
    }
    double top(double lo = 30.0, double hi = 20000.0) const {
        double best = -1e9;
        for (std::size_t i = 0; i < hz.size(); ++i)
            if (hz[i] >= lo && hz[i] <= hi) best = std::max(best, dB[i]);
        return best;
    }
    double bottom(double lo = 30.0, double hi = 20000.0) const {
        double best = 1e9;
        for (std::size_t i = 0; i < hz.size(); ++i)
            if (hz[i] >= lo && hz[i] <= hi) best = std::min(best, dB[i]);
        return best;
    }
    /// Frequencies of the peaks (sign +1) or dips (sign -1) that stand at least `by` dB clear of the
    /// ground on both sides, and no lower than 60 dB under the top.
    std::vector<double> turns(double sign, double by) const {
        std::vector<double> out;
        const double floor = top() - 60.0;
        const auto v = [&](std::size_t i) { return sign * std::max(dB[i], floor); };
        for (std::size_t i = 1; i + 1 < dB.size(); ++i) {
            if (!(v(i) > v(i - 1) && v(i) >= v(i + 1))) continue;
            double left = 0.0, right = 0.0;
            for (std::size_t j = i; j-- > 0 && v(j) <= v(i);) left = std::max(left, v(i) - v(j));
            for (std::size_t j = i + 1; j < dB.size() && v(j) <= v(i); ++j)
                right = std::max(right, v(i) - v(j));
            if (left >= by && right >= by) out.push_back(hz[i]);
        }
        return out;
    }
    std::vector<double> peaks(double by = 3.0) const { return turns(1.0, by); }
    std::vector<double> dips(double by = 3.0) const { return turns(-1.0, by); }
    double topHz() const {
        return hz[static_cast<std::size_t>(std::max_element(dB.begin(), dB.end()) - dB.begin())];
    }
    /// Octaves between the two points where the response is half of its extreme, in dB.
    double halfWidthOct() const {
        double ext = 0.0;
        std::size_t at = 0;
        for (std::size_t i = 0; i < dB.size(); ++i)
            if (std::fabs(dB[i]) > std::fabs(ext)) { ext = dB[i]; at = i; }
        std::size_t a = at, b = at;
        while (a > 0 && dB[a] / ext > 0.5) --a;
        while (b + 1 < dB.size() && dB[b] / ext > 0.5) ++b;
        return static_cast<double>(b - a) / 48.0;
    }
};

constexpr double kLowMidHigh[] = { 0.3, 0.5, 0.75 };

/// Total harmonic distortion of a 110 Hz tone at the level one full-scale sample plays at.
double distortion(int model, double q127, double f01) {
    constexpr double fs = 48000.0;
    constexpr int n = 48000;
    ZPlaneFilter f;
    f.prepare(fs);
    f.noteOn(0, model, static_cast<float>(q127 / 127.0), static_cast<float>(f01));
    std::vector<float> x(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i)
        x[static_cast<std::size_t>(i)] = static_cast<float>(0.7 * std::sin(2.0 * kPiD * 110.0 * i / fs));
    f.process(x.data(), x.data(), n);
    std::vector<float> tail(x.begin() + n / 2, x.end());     // whole cycles, settled
    const double one = magAt(tail, 110.0, fs);
    double rest = 0.0;
    for (int h = 2; h <= 9; ++h) rest += std::pow(magAt(tail, 110.0 * h, fs), 2.0);
    return std::sqrt(rest) / one;
}

bool near(double a, double b, double octaves) { return std::fabs(std::log2(a / b)) <= octaves; }

}  // namespace

TEST_CASE("brief: the 12-pole low-passes", "[zplane][brief]") {
    for (double f : kLowMidHigh) {
        for (int id : { 4, 5, 6, 7, 8 }) {
            const Response dull(id, 0, f), hot(id, 127, f);
            const double cut = 20000.0 * std::exp2(255.0 * std::log2(1024.0 / 1002.0) * (f - 1.0));
            INFO(filterModel(id).name << " at Freq " << f << ", cutoff " << cut);
            CHECK(dull.at(std::min(cut * 4.0, 19000.0)) < dull.at(40) - 30.0);   // a low-pass
            CHECK(hot.topHz() < cut * 1.5);
            CHECK(hot.top() > hot.at(60) + 12.0);                     // that rings when asked
            CHECK(dull.top() < dull.at(40) + 7.0);                    // and not before
        }
        // MegaSweepz keeps its level with Q up; twelve poles of slope.
        const Response mega(4, 0, f);
        CHECK(std::fabs(Response(4, 127, f).at(50) - mega.at(50)) < 1.5);
        // EarlyRizer's lows come up with Q, and BassBox's are up at every Q.
        CHECK(Response(5, 127, f).at(50) > Response(5, 0, f).at(50) + 4.0);
        CHECK(Response(6, 0, f).peaks().empty());
        CHECK(Response(6, 127, f).peaks(6).size() == 3);              // Millennium: spikes, plural
    }
    for (double q : { 0.0, 127.0 }) {
        const Response box(8, q, 0.75);
        CHECK(box.at(50) > box.at(600) + 5.0);
    }
    // KlubKlassik: a wide spread of Q.
    CHECK(Response(7, 127, 0.5).top() - Response(7, 0, 0.5).top() > 15.0);
}

TEST_CASE("brief: ContraBand's dip runs against its peak", "[zplane][brief]") {
    for (double q : { 0.0, 64.0, 127.0 }) {
        double lastPeak = 0.0, lastDip = 1e9;
        for (double f : { 0.25, 0.4, 0.6, 0.75 }) {
            const Response r(13, q, f);
            // At full Q and either end of Freq the dip sits far down the skirt and only bends it.
            if (q == 127.0 && (f < 0.3 || f > 0.7)) continue;
            const auto d = r.dips(3);
            INFO("Freq " << f << " Q " << q);
            REQUIRE(d.size() == 1);
            CHECK(r.topHz() > lastPeak * 1.2);
            CHECK(d[0] < lastDip / 1.2);
            CHECK((f < 0.5) == (d[0] > r.topHz()));          // they have passed each other by 0.6
            CHECK(r.at(35) < r.top() - 15.0);                // still a band-pass
            CHECK(r.at(19000) < r.top() - 15.0);
            lastPeak = r.topHz();
            lastDip = d[0];
        }
        const auto split = Response(13, q, 0.5);
        CHECK(split.peaks(6).size() == 2);                   // and where they meet, a hole
        if (q == 0.0) {
            CHECK(Response(13, q, 0.75).top() < 6.0);        // no ring until Q asks for one
            CHECK(Response(13, q, 0.75).at(100) < Response(13, q, 0.75).top() - 40.0);
        }
        CHECK(near(split.dips(6).at(0), 1040, 0.15));
    }
}

TEST_CASE("brief: swept EQs boost and cut 24 dB at the widths in their names", "[zplane][brief]") {
    std::printf("\n[swept EQ]  width between half-gain points, octaves\n");
    const double low = 0.2, high = 1.0 - 0.02;
    const double named[3] = { 1.0, 2.0, 3.0 };
    for (int i = 0; i < 3; ++i) {
        const int id = 14 + i;
        for (double q : { 0.0, 32.0, 96.0, 127.0 }) {
            const Response lo(id, q, low), hi(id, q, high);
            const double want = -24.0 + q * 12.0 / 32.0;
            const double got = want > 0 ? lo.top() : lo.bottom();
            std::printf("  %-12s %+6.1f dB: %+6.1f measured, %.2f at the bottom of Freq, %.2f at the top\n",
                        filterModel(id).name, want, got, lo.halfWidthOct(), hi.halfWidthOct());
            INFO(filterModel(id).name << " asked for " << want << " dB");
            CHECK(got == Catch::Approx(want).margin(2.5));
            CHECK(near(lo.halfWidthOct(), named[i], 0.35));
            if (q > 64) CHECK(near(hi.halfWidthOct(), 1.0, 0.45));
        }
    }
}

TEST_CASE("brief: EQ boosts and cuts", "[zplane][brief]") {
    // DJAlkaline: one ringing band whose pitch, not height, is what Q moves.
    for (double f : kLowMidHigh) {
        const Response lo(17, 0, f), mid(17, 64, f), hi(17, 127, f);
        INFO("DJAlkaline at Freq " << f);
        CHECK(near(hi.topHz() / lo.topHz(), 4.0, 0.3));
        CHECK(near(mid.topHz() / lo.topHz(), 2.0, 0.3));
        CHECK(std::fabs(hi.top() - lo.top()) < 5.0);
        CHECK(lo.top() > lo.at(40) + 12.0);
    }
    CHECK(Response(17, 0, 0.75).topHz() > 4.0 * Response(17, 0, 0.3).topHz());

    // AceOfBass: bass against treble falls steadily from a boost to a cut as Freq rises, at any Q.
    for (double q : { 0.0, 127.0 }) {
        double last = 1e9;
        for (double f : { 0.0, 0.25, 0.5, 0.75, 1.0 }) {
            const Response r(18, q, f);
            const double bass = r.at(50) - r.at(4000);
            CHECK(bass < last);
            last = bass;
            if (f == 0.0) CHECK(bass > 12.0);
            if (f == 1.0) { CHECK(bass < -3.0); CHECK(bass > -8.0); }   // gentle: the order is assumed
        }
    }
    // TB-OrNot-TB: a resonant low-pass that still has its bass when Q is up.
    for (double f : kLowMidHigh) {
        const Response lo(19, 0, f), hi(19, 127, f);
        const double cut = 10000.0 * std::exp2(255.0 * std::log2(1024.0 / 1006.0) * (f - 1.0));
        CHECK(hi.at(50) > lo.at(50) + 2.0);
        CHECK(hi.at(cut) > lo.at(cut) + 15.0);
        CHECK(lo.at(std::min(19000.0, cut * 4)) < lo.at(50) - 35.0);
    }
    // BolandBass: the bass sits in one place whatever Freq and Q do; Q is the mid range.
    {
        const double rest = Response(20, 0, 0.5).at(45);
        for (double f : { 0.4, 0.6, 1.0 })
            for (double q : { 0.0, 64.0, 127.0 }) {
                INFO("BolandBass at Freq " << f << " Q " << q);
                CHECK(Response(20, q, f).at(45) == Catch::Approx(rest).margin(2.0));
            }
        const Response lo(20, 0, 0.6), hi(20, 127, 0.6);
        CHECK(lo.at(45) > lo.at(700) + 7.0);
        CHECK(hi.top(400, 4000) > lo.top(400, 4000) + 9.0);
    }
    for (double f : kLowMidHigh) {
        // BassTracer: bass at low Q; at 115, the setting the manual suggests, a peak instead.
        const Response lo(21, 0, f), at115(21, 115, f);
        CHECK(lo.at(50) > at115.at(50) + 8.0);
        CHECK(at115.top(150) > at115.at(60) + 12.0);
        CHECK(lo.peaks().empty());
        // RogueHertz: bass up, and with Q full a hump over half an octave wide, not a spike.
        const Response r0(22, 0, f), r1(22, 127, f);
        const double top = r1.top(150);
        double a = r1.topHz(), b = a;
        while (a > 31 && r1.at(a) > top - 3) a /= 1.01;
        while (b < 19000 && r1.at(b) > top - 3) b *= 1.01;
        INFO("RogueHertz at Freq " << f);
        CHECK(std::log2(b / a) > 0.5);
        CHECK(top > r0.top(150) + 5.0);
    }
    {
        const Response open(22, 0, 1.0);                     // how nearly every preset stores it
        CHECK(open.at(50) > open.at(300) + 3.0);             // bass up
        CHECK(open.at(1500) > open.at(300) + 2.0);           // mid range up
    }
    // RazorBlades: a row of cuts; the bands cut at one end of Q are let through at the other.
    for (double f : kLowMidHigh) {
        const Response lo(23, 0, f), hi(23, 127, f);
        INFO("RazorBlades at Freq " << f);
        REQUIRE(lo.dips(10).size() >= 5);
        REQUIRE(hi.dips(10).size() >= 5);
        for (double x : lo.dips(10)) CHECK(hi.at(x) > lo.at(x) + 12.0);
        CHECK(lo.top() < lo.at(30) + 1.0);                   // it only ever cuts
    }
    // RadioCraze: no bottom, no top.
    for (double q : { 0.0, 127.0 })
        for (double f : kLowMidHigh) {
            const Response r(24, q, f);
            CHECK(r.at(80) < r.top() - 25.0);
            CHECK(r.at(15000) < r.top() - 25.0);
            CHECK(r.topHz() > 400.0);
            CHECK(r.topHz() < 3000.0);
        }
}

TEST_CASE("brief: the vowels sit on their formants", "[zplane][brief]") {
    struct Vowel { double f1, f2; };
    const Vowel ooh{ 320, 800 }, aah{ 730, 1090 }, eee{ 270, 2290 }, uh{ 440, 1020 }, eh{ 530, 1840 };
    const auto sits = [](const Response& r, Vowel v, double size) {
        const auto p = r.peaks(1.5);
        bool one = false, two = false;
        for (double x : p) {
            one = one || near(x, v.f1 * size, 0.12);
            two = two || near(x, v.f2 * size, 0.12);
        }
        return one && two;
    };
    // Each starts on its first vowel and ends on its second.
    CHECK(sits(Response(25, 0, 0), aah, 1.12)); CHECK(sits(Response(25, 0, 1), eee, 1.12));
    CHECK(sits(Response(26, 0, 0), ooh, 1.12)); CHECK(sits(Response(26, 0, 1), aah, 1.12));
    CHECK(sits(Response(28, 0, 0), ooh, 1));    CHECK(sits(Response(28, 0, 1), eee, 1));
    CHECK(sits(Response(29, 127, 0), ooh, 0.95)); CHECK(sits(Response(29, 127, 1), eee, 1.05));
    CHECK(sits(Response(30, 127, 0), eee, 1));  CHECK(sits(Response(30, 127, 1), aah, 1));
    CHECK(sits(Response(31, 127, 0), aah, 0.85)); CHECK(sits(Response(31, 127, 1), uh, 0.85));
    CHECK(sits(Response(32, 0, 0), ooh, 0.92)); CHECK(sits(Response(32, 0, 1), eh, 0.92));
    // 25 passes through "ay" on the way: first formant between the two, second above aah's.
    {
        const auto p = Response(25, 0, 0.5).peaks(1.5);
        REQUIRE(p.size() >= 2);
        CHECK(p[0] > 350); CHECK(p[0] < 620);
        CHECK(p[1] > 1500); CHECK(p[1] < 2200);
    }
    // 25, 26: Q makes the mouth bigger, so the first formant drops and the shape stays.
    for (int id : { 25, 26 })
        for (double f : { 0.0, 1.0 })
            CHECK(Response(id, 127, f).topHz() < 0.72 * Response(id, 0, f).topHz());
    // 27: Q alone moves the vowel, a long way.
    for (double f : { 0.0, 1.0 }) {
        const auto strong = [&](double q) { return Response(27, q, f).peaks(1.5).at(0); };
        CHECK(strong(64) > 1.3 * strong(0));
        CHECK(strong(127) < 0.8 * strong(64));
    }
    // 28 to 32: Q makes the vowel peakier. 31 has almost no peaks without it, 29 gains some.
    const auto peaky = [](const Response& r) {       // how fast the response falls away from its peaks
        const auto p = r.peaks(0.5);
        double sum = 0.0;
        for (double x : p) sum += r.at(x) - 0.5 * (r.at(x * 0.93) + r.at(x / 0.93));
        return p.empty() ? 0.0 : sum / static_cast<double>(p.size());
    };
    for (int id : { 28, 29, 30, 31, 32 })
        for (double f : { 0.0, 1.0 }) {
            INFO(filterModel(id).name << " at Freq " << f << ": " << peaky(Response(id, 0, f)) << " -> "
                                      << peaky(Response(id, 127, f)));
            CHECK(peaky(Response(id, 127, f)) > peaky(Response(id, 0, f)) + 3.0);
        }
    for (double f : { 0.0, 1.0 }) {
        CHECK(Response(29, 127, f).peaks(4).size() > Response(29, 0, f).peaks(4).size());
        const Response soft(31, 0, f);
        CHECK(peaky(soft) < 2.0);
    }
}

TEST_CASE("brief: phasers and flangers", "[zplane][brief]") {
    for (int id : { 33, 34, 37, 38 }) {
        const std::size_t notches = id == 38 ? 6 : 3;
        double lastFirst = 0.0;
        for (double f : kLowMidHigh) {
            const Response lo(id, 0, f), hi(id, 127, f);
            const auto d = hi.dips(3);
            INFO(filterModel(id).name << " at Freq " << f);
            REQUIRE(d.size() == notches);
            CHECK(lo.dips(3).size() == notches);             // heard at Q 0, which most presets store
            CHECK(d[0] > lastFirst * 1.5);                   // Freq moves them up
            lastFirst = d[0];
            for (double x : d) CHECK(hi.at(x) < lo.at(x) - (id == 38 ? 5.0 : 15.0));   // Q is depth
            CHECK(hi.top() < hi.at(30) + 1.5);               // and nothing is boosted
            if (id >= 37)                                    // a flanger's are the odd harmonics
                for (std::size_t k = 0; k < notches; ++k)
                    CHECK(near(d[k] / d[0], 2.0 * static_cast<double>(k) + 1.0, 0.08));
        }
    }
    // The second phaser's notches are somewhere else, but not far.
    {
        const auto a = Response(33, 127, 0.5).dips(), b = Response(34, 127, 0.5).dips();
        CHECK_FALSE(near(a[0], b[0], 0.2)); CHECK(near(a[0], b[0], 0.7));
        CHECK_FALSE(near(a[2], b[2], 0.2)); CHECK(near(a[2], b[2], 0.7));
    }
    // FlangerLite: the gap between notches, in Hz, opens with Freq.
    {
        const auto a = Response(37, 127, 0.3).dips(), b = Response(37, 127, 0.75).dips();
        CHECK(b[1] - b[0] > 2.0 * (a[1] - a[0]));
    }
    // FreakShifta: a dozen poles of movement, most of it at full Q; spacing changes as it goes.
    {
        const auto a = Response(35, 127, 0.2).dips(6), b = Response(35, 127, 0.9).dips(6);
        REQUIRE(a.size() == 5); REQUIRE(b.size() == 5);
        CHECK(b[4] / b[0] < 0.7 * a[4] / a[0]);
        CHECK(Response(35, 127, 0.5).top() > Response(35, 0, 0.5).top() + 5.0);
    }
    // CruzPusher: harmonics 1, 2 and 3 stand up at high Q and hardly at all at low.
    for (double f : kLowMidHigh) {
        const Response lo(36, 0, f), hi(36, 127, f);
        const auto p = hi.peaks(6);
        REQUIRE(p.size() == 3);
        CHECK(near(p[1] / p[0], 2.0, 0.08));
        CHECK(near(p[2] / p[0], 3.0, 0.08));
        CHECK(hi.top() > hi.at(30) + 12.0);
        CHECK(lo.top() < lo.at(30) + 3.0);
    }
    // DreamWeava: the same Freq movement sends it down at low Q and up at high.
    for (double q : { 0.0, 40.0 })
        CHECK(Response(39, q, 0.75).dips(6).at(0) < 0.8 * Response(39, q, 0.3).dips(6).at(0));
    for (double q : { 88.0, 127.0 })
        CHECK(Response(39, q, 0.75).dips(6).at(0) > 1.25 * Response(39, q, 0.3).dips(6).at(0));
    for (double f : kLowMidHigh) {
        // BlissBatz: peaks as well as notches, both stronger with Q.
        const Response lo(49, 0, f), hi(49, 127, f);
        CHECK(lo.dips(3).size() == 3);
        CHECK(hi.dips(6).size() == 3);
        CHECK(hi.peaks(6).size() == 2);
        CHECK(hi.top() > lo.top() + 6.0);
        CHECK(lo.top() > lo.at(30) + 3.0);
        // KlangKling: a flanger with a ring; Q alone tunes the ring, over two octaves.
        const Response k0(50, 0, f), k1(50, 127, f);
        CHECK(k0.dips(6).size() >= 4);
        CHECK(k0.top() > k0.at(30) + 12.0);
        CHECK(k1.topHz() > 3.5 * k0.topHz());
    }
}

TEST_CASE("brief: resonators, wah and distortion", "[zplane][brief]") {
    for (double f : kLowMidHigh) {
        INFO("at Freq " << f);
        // MeatyGizmo: the bands that are peaks under the middle of Q are cuts above it.
        {
            const Response lo(40, 55, f), hi(40, 72, f), full(40, 127, f);
            const auto cuts = full.dips(8);
            REQUIRE(cuts.size() == 3);
            for (double x : cuts) { CHECK(lo.at(x) > hi.at(x) + 20.0); CHECK(full.at(x) < hi.at(x)); }
        }
        // DeadRinger: rings with Q at zero. Its pitches, not its strength, depend on Q.
        {
            const Response a(41, 0, f), b(41, 64, f), c(41, 127, f);
            for (const Response* r : { &a, &b, &c }) {
                CHECK(r->top() > r->at(35) + 15.0);
                CHECK(r->peaks(6).size() == 4);
            }
            CHECK_FALSE(near(a.peaks(6)[1] / a.peaks(6)[0], c.peaks(6)[1] / c.peaks(6)[0], 0.2));
        }
        // ZoomPeaks: nasal. Nothing at the bottom, tall narrow peaks across the middle.
        for (double q : { 0.0, 127.0 }) {
            const Response r(42, q, f);
            CHECK(r.at(80) < r.top() - 30.0);
            CHECK(r.peaks(4).size() == 3);
            CHECK(r.topHz() > 500); CHECK(r.topHz() < 4000);
        }
        // AcidRavage: flat to squealing on one knob.
        CHECK(Response(43, 127, f).top() - Response(43, 0, f).top() > 18.0);
        CHECK(Response(43, 0, f).peaks().empty());
        // BassOMatic: lows up at every Q.
        for (double q : { 0.0, 90.0 }) {
            const Response r(44, q, f);
            CHECK(r.at(45) > r.at(400 * (f > 0.4 ? 1 : 2)) + 6.0);
        }
        // LucifersQ: worst in the middle of Q.
        {
            const double mid = std::min(Response(45, 44, f).top(), Response(45, 86, f).top());
            CHECK(mid > Response(45, 0, f).top() + 10.0);
            CHECK(mid > Response(45, 127, f).top() + 8.0);
        }
        // ToothComb: six harmonics of one pitch, strongest in the middle of Q.
        {
            const Response r(46, 64, f);
            const auto p = r.peaks(6);
            REQUIRE(p.size() == 6);
            for (std::size_t k = 0; k < 6; ++k) CHECK(near(p[k] / p[0], static_cast<double>(k + 1), 0.06));
            CHECK(r.top() > Response(46, 0, f).top() + 4.0);
            CHECK(r.top() > Response(46, 127, f).top() + 3.0);
        }
        // EarBender: the middle, and not the ends; a second formant; harsher with Q.
        {
            const Response lo(47, 0, f), hi(47, 127, f);
            CHECK(lo.top() > lo.at(60) + 20.0);
            CHECK(lo.top() > lo.at(16000) + 20.0);
            CHECK(lo.peaks(1.5).size() == 2);
            CHECK(hi.top() > lo.top() + 7.0);
        }
    }
    // Which ones distort, and when. Everything else must be clean at any Q.
    std::printf("\n[distortion]  110 Hz at 0.7, harmonics 2 to 9\n");
    for (int id = 1; id <= kNumFilterTypes; ++id)
        for (double q : { 0.0, 64.0, 127.0 }) {
            const double d = distortion(id, q, 0.7);
            const bool dirty = id == 48 || (id == 44 && q == 127.0) || (id == 47 && q > 0.0);
            if (dirty) std::printf("  %-12s Q %3.0f: %5.1f %%\n", filterModel(id).name, q, 100.0 * d);
            INFO(filterModel(id).name << " at Q " << q << " distorts " << 100.0 * d << " %");
            if (id == 48 || (id == 44 && q == 127.0)) CHECK(d > 0.10);
            else if (!dirty) CHECK(d < 0.005);
        }
    // FuzziFace: Q is the mid-range tone control and leaves the bass alone.
    {
        const Response lo(48, 0, 0.75), hi(48, 127, 0.75);
        CHECK(hi.at(1000) > lo.at(1000) + 18.0);
        CHECK(std::fabs(hi.at(60) - lo.at(60)) < 2.0);
    }
}
