#include <catch2/catch_test_macros.hpp>

#include "proteus/OutputLimiter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using proteus::OutputLimiter;

long long proteusQaAllocationCount();      // test_zplane.cpp

namespace {

constexpr double kFs = 48000.0;
constexpr double kTau = 6.283185307179586;

std::vector<float> tone(double hz, double level, int n) {
    std::vector<float> x(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i)
        x[static_cast<std::size_t>(i)] = static_cast<float>(level * std::sin(kTau * hz * i / kFs));
    return x;
}
float topOf(const std::vector<float>& x) {
    float m = 0.0f;
    for (float v : x) m = std::max(m, std::fabs(v));
    return m;
}
double magnitude(const std::vector<float>& x, std::size_t from, double hz) {
    double re = 0, im = 0;
    for (std::size_t i = from; i < x.size(); ++i) {
        re += static_cast<double>(x[i]) * std::cos(kTau * hz * static_cast<double>(i) / kFs);
        im += static_cast<double>(x[i]) * std::sin(kTau * hz * static_cast<double>(i) / kFs);
    }
    return std::sqrt(re * re + im * im);
}

}  // namespace

TEST_CASE("limiter: under the threshold nothing is touched", "[limiter]") {
    OutputLimiter lim;
    lim.prepare(kFs);
    auto l = tone(173, 0.9, 48000), r = tone(311, 0.7, 48000);
    const auto l0 = l, r0 = r;
    for (int i = 0; i < 48000; i += 256)
        lim.process(l.data() + i, r.data() + i, std::min(256, 48000 - i));
    CHECK(l == l0);                 // bit for bit
    CHECK(r == r0);
    CHECK(lim.currentGain() == 1.0f);
}

TEST_CASE("limiter: nothing gets past the ceiling, and it lets go completely", "[limiter]") {
    OutputLimiter lim;
    lim.prepare(kFs);
    for (double level : { 1.0, 1.5, 3.0, 10.0, 1000.0 }) {
        auto l = tone(97, level, 24000), r = tone(97, level * 0.5, 24000);
        lim.process(l.data(), r.data(), 24000);
        CHECK(topOf(l) <= OutputLimiter::kCeiling);
        CHECK(topOf(l) > 0.9f);
        // One gain for both sides: the image stays where it was.
        for (std::size_t i = 0; i < l.size(); i += 97)
            CHECK(std::fabs(r[i] - 0.5f * l[i]) < 1.0e-5f);
    }
    std::vector<float> quiet(static_cast<std::size_t>(5 * kFs), 0.25f);
    lim.process(quiet.data(), nullptr, static_cast<int>(quiet.size()));
    CHECK(lim.currentGain() == 1.0f);
    CHECK(quiet.back() == 0.25f);
}

TEST_CASE("limiter: a held low note stays clean and takes hold without a step", "[limiter]") {
    OutputLimiter lim;
    lim.prepare(kFs);
    const int n = 96000;
    auto x = tone(50, 3.0, n);                       // 9.5 dB over, the worst case for a fast gain
    lim.process(x.data(), nullptr, n);
    const std::size_t settled = 48000;
    const double one = magnitude(x, settled, 50);
    double rest = 0;
    for (int h = 2; h <= 20; ++h) rest += std::pow(magnitude(x, settled, 50.0 * h), 2.0);
    const double thd = std::sqrt(rest) / one;
    double step = 0;
    for (std::size_t i = 1; i < x.size(); ++i)
        step = std::max(step, std::fabs(static_cast<double>(x[i]) - static_cast<double>(x[i - 1])));
    std::printf("\n[limiter] 50 Hz at 3.0: distortion %.3f%%, largest step %.4f (the input's own is %.4f)\n",
                100 * thd, step, 3.0 * kTau * 50 / kFs);
    CHECK(thd < 0.01);
    CHECK(step <= 3.0 * kTau * 50 / kFs * 1.01);     // never steeper than what came in
}

TEST_CASE("limiter: bad samples are silenced and nothing is allocated", "[limiter]") {
    OutputLimiter lim;
    lim.prepare(kFs);
    auto x = tone(440, 2.0, 4096), y = x;
    x[100] = std::numeric_limits<float>::quiet_NaN();
    y[200] = std::numeric_limits<float>::infinity();
    const long long before = proteusQaAllocationCount();
    lim.process(x.data(), y.data(), 4096);
    CHECK(proteusQaAllocationCount() == before);
    for (std::size_t i = 0; i < x.size(); ++i) {
        REQUIRE(std::isfinite(x[i]));
        REQUIRE(std::isfinite(y[i]));
    }
    CHECK(topOf(x) <= OutputLimiter::kCeiling);
}
