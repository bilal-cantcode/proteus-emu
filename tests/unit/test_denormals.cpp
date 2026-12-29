// "Denormals flushed per block" — the mechanism, measured rather than reviewed.
//
// docs/11-live-performance.md §2: "Denormals flushed per block. One denormal storm mid-set is
// indistinguishable from a crash."
//
// WHY THIS IS A TEST AND NOT A CODE REVIEW
// ----------------------------------------
// `ScopedFlushDenormals` (proteus/SvfSection.h) writes a CPU control register: MXCSR's FTZ and
// DAZ bits on x86, FPCR's FZ bit on arm64, and nothing at all on anything else. Whether that
// actually takes effect is a property of the running CPU, not of the source, so the only way to
// know is to produce a subnormal and look at what came out. Reading the code tells you somebody
// meant to flush them.
//
// Every case here SELF-CHECKS FIRST: it proves this platform can produce a subnormal at all
// before it claims the flush worked. Without that, a target where the control register is a
// no-op and subnormals never arise would report a clean pass, which is the same failure mode as
// an unarmed real-time detector.
#include <catch2/catch_test_macros.hpp>

#include "proteus/SvfSection.h"

#include <chrono>
#include <cmath>
#include <cstdint>

namespace {

/// Multiplies through `volatile` so the compiler cannot constant-fold the subnormal away at
/// compile time — which it will, and then the test proves nothing.
float subnormalProduct()
{
    volatile float a = 1.0e-30f;
    volatile float b = 1.0e-10f;   // product is about 1e-40: subnormal in IEEE binary32
    return a * b;
}

}  // namespace

TEST_CASE("this platform produces subnormals, so flushing them is observable",
          "[denormal][gate]")
{
    // The self-check. If this fails, nothing else in this file means anything, and it must be
    // visible as its own failing case rather than silently making the others vacuous.
    const float product = subnormalProduct();
    INFO("product = " << product);
    REQUIRE(std::fpclassify(product) == FP_SUBNORMAL);
}

TEST_CASE("ScopedFlushDenormals flushes a subnormal result to zero", "[denormal][gate]")
{
    REQUIRE(std::fpclassify(subnormalProduct()) == FP_SUBNORMAL);   // armed

    {
        const proteus::ScopedFlushDenormals flush;
        const float inside = subnormalProduct();
        INFO("inside the scope: " << inside);
        REQUIRE(inside == 0.0f);
    }
}

TEST_CASE("ScopedFlushDenormals restores the host's floating-point mode", "[denormal][gate]")
{
    // A plugin that leaves FTZ set has changed the host's arithmetic for every other plugin in
    // the session. JUCE's own ScopedNoDenormals restores it and so must ours.
    {
        const proteus::ScopedFlushDenormals flush;
        REQUIRE(subnormalProduct() == 0.0f);
    }
    REQUIRE(std::fpclassify(subnormalProduct()) == FP_SUBNORMAL);
}

TEST_CASE("nested ScopedFlushDenormals still restores the outer mode", "[denormal]")
{
    // VoiceEngine::render, Voice::render and ZPlaneFilter each declare one, so in a real block
    // they nest three deep. The innermost going out of scope must not un-flush the others.
    {
        const proteus::ScopedFlushDenormals outer;
        {
            const proteus::ScopedFlushDenormals inner;
            REQUIRE(subnormalProduct() == 0.0f);
        }
        REQUIRE(subnormalProduct() == 0.0f);   // still flushed: the outer scope is live
    }
    REQUIRE(std::fpclassify(subnormalProduct()) == FP_SUBNORMAL);
}

TEST_CASE("scrubDenormal zeroes the subnormal range on targets with no control register",
          "[denormal]")
{
    // The belt-and-braces path, which is what runs on a target that is neither x86 nor arm64 —
    // and on a voice re-used while its state is already subnormal.
    REQUIRE(proteus::scrubDenormal(subnormalProduct()) == 0.0f);
    REQUIRE(proteus::scrubDenormal(1.0e-26f) == 0.0f);
    REQUIRE(proteus::scrubDenormal(-1.0e-26f) == 0.0f);
    // ...and leaves audible signal alone. kStateFloor is 1e-25, so 1e-20 must survive.
    REQUIRE(proteus::scrubDenormal(1.0e-20f) == 1.0e-20f);
    REQUIRE(proteus::scrubDenormal(0.5f) == 0.5f);
    REQUIRE(proteus::scrubDenormal(-0.5f) == -0.5f);
}

TEST_CASE("a subnormal workload is not dramatically slower once flushed", "[denormal]")
{
    // The reason any of this matters: a denormal storm is purely a timing failure. This is the
    // cost of the same arithmetic with and without the flush.
    //
    // It is REPORTED, not gated. Some CPUs — Apple silicon among them — handle subnormals in
    // hardware at close to full speed, so the ratio there is near 1 whether or not the flush is
    // set, and failing on it would fail an honest machine. The gate is the correctness case
    // above; this number is here so the figure exists when somebody asks.
    constexpr int kIterations = 200000;

    const auto runLoop = [](bool flushed) {
        volatile float seed = 1.0e-30f;
        const auto t0 = std::chrono::steady_clock::now();
        float acc = 0.0f;
        if (flushed) {
            const proteus::ScopedFlushDenormals flush;
            for (int i = 0; i < kIterations; ++i) {
                volatile float v = seed * 1.0e-10f;
                acc += v * 1.0e-10f;
            }
        } else {
            for (int i = 0; i < kIterations; ++i) {
                volatile float v = seed * 1.0e-10f;
                acc += v * 1.0e-10f;
            }
        }
        const auto t1 = std::chrono::steady_clock::now();
        return std::pair<double, float>{ std::chrono::duration<double>(t1 - t0).count(), acc };
    };

    const auto bare    = runLoop(false);
    const auto flushed = runLoop(true);

    WARN("subnormal workload: " << bare.first * 1e3 << " ms unflushed, "
                                << flushed.first * 1e3 << " ms flushed (ratio "
                                << (flushed.first > 0.0 ? bare.first / flushed.first : 0.0)
                                << "x). Accumulators " << bare.second << " / " << flushed.second);

    SUCCEED("timing recorded");
}
