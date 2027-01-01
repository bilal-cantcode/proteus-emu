// The modulation findings, checked against the WHOLE corpus rather than a sample.
//
// Every number `CordMap.h` and `LayerProgram.h` rest on is re-measured here from the banks on
// disk, and the test fails if the reader and the claim disagree. That is the point: a decode that
// does not hold across all 104,329 layers is wrong, and a comment saying "99.94%" with nothing
// checking it is a comment, not a result.
//
// The whole file skips cleanly without `PROTEUS_TEST_BANKS`, and it reads only counts and code
// numbers — no preset name, no sample name, no byte of sample data (CLAUDE.md rule 1).
#include "proteus/Bank.h"
#include "proteus/CordMap.h"
#include "proteus/Chunk.h"
#include "proteus/FilterTypeCode.h"
#include "proteus/LayerProgram.h"
#include "proteus/ModMatrix.h"
#include "proteus/PresetParams.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace proteus;

namespace {

bool haveBanks() {
#ifdef PROTEUS_TEST_BANKS
    std::error_code ec;
    return fs::is_directory(fs::path(PROTEUS_TEST_BANKS) / "exb", ec);
#else
    return false;
#endif
}

/// Must COMPILE in a build with no PROTEUS_TEST_BANKS, not merely skip at run time: a bare
/// PROTEUS_TEST_BANKS in a function body is an undeclared identifier however unreachable the SKIP
/// above it makes it. Same shape as test_census.cpp, for the same reason.
std::string banksRoot() {
#ifdef PROTEUS_TEST_BANKS
    return PROTEUS_TEST_BANKS;
#else
    return {};
#endif
}

std::vector<fs::path> exbFiles() {
    std::vector<fs::path> out;
    const fs::path root = fs::path(banksRoot()) / "exb";
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; it != end && !ec; it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == ".exb") out.push_back(it->path());
    }
    return out;
}

/// What one pass over the corpus measures. Counts and code numbers only.
struct Tally {
    long long banks{0};
    long long presets{0};
    long long layers{0};

    // Cord slots
    long long cordSlots{0};
    long long patchedCords{0};
    long long emptySlotsBeyond24{0};
    long long patchedBeyond24{0};
    long long patchedBeyond30{0};

    // Cord 1-24 Amount: does a cord targeting 168+k point at a patched slot k?
    long long amountCords{0};
    long long amountCordsHittingPatchedSlot{0};

    // Amount range
    double maxAbsAmount{0.0};
    long long amountsOutOf100{0};

    // Envelope rate grid (ADR 0003 part 2)
    long long nonZeroRates{0};
    long long onGrid127{0};
    long long onGrid254{0};

    // Stuck-note guard
    long long volumeEnvNeverReachesZero{0};
    long long volumeEnvAllZero{0};

    // Filter codes
    std::map<std::uint8_t, long long> filterCodes;

    // Routing coverage
    long long routedCords{0};
    long long unresolvedCords{0};

    // The preset cord tier
    long long presetsWith12{0};
    long long presetsWith16{0};
    long long presetSlotPatched[16]{};
    long long presetAmountCords{0};
    long long presetAmountCordsHittingPatchedSlot{0};
};

Tally measure() {
    Tally t{};
    for (const fs::path& path : exbFiles()) {
        Bank bank;
        std::string error;
        if (!bank.load(path.string(), error)) continue;   // test_malformed owns load failures
        ++t.banks;
        t.presets += static_cast<long long>(bank.presets().size());
        t.layers  += static_cast<long long>(bank.layers().size());

        // The compiled programs, which is what the engine plays.
        for (const LayerProgram& prog : bank.layerPrograms()) {
            if (!prog.valid) continue;
            if (prog.clampedVolumeRelease) ++t.volumeEnvNeverReachesZero;
            if (!prog.hasVolumeEnvelope) ++t.volumeEnvAllZero;
            t.unresolvedCords += prog.cords.unresolved;
            for (std::size_t i = 0; i < prog.cords.count; ++i)
                if (prog.cords.cord[i].source != ModSource::Off) ++t.routedCords;
        }

        // The raw records, read again from the file, because the claims in CordMap.h are about
        // the STORED bytes and a compiled program has already dropped the unroutable ones.
        MappedFile map;
        if (map.open(path.string(), error) != MappedFile::Status::Ok) continue;
        const ByteView view = map.view();
        ChunkWalker top(view, 12, view.size());
        Chunk chunk{};
        while (top.next(chunk)) {
            if (chunk.tag != tags::E5P1) continue;
            PresetParams params;
            std::string paramError;
            if (!readPresetParams(view, chunk, params, paramError)) continue;

            if (params.cordCount == 12) ++t.presetsWith12;
            if (params.cordCount == 16) ++t.presetsWith16;
            for (std::size_t i = 0; i < params.cordCount && i < 16; ++i) {
                const CordParams& c = params.cord[i];
                if (c.source != 0 || c.destination != 0 || c.amount != 0.0f)
                    ++t.presetSlotPatched[i];
                // The same prediction that proved the layer tier's cord-amount block, applied to
                // the preset tier's candidate block. It is expected to FAIL, which is the finding.
                if (c.destination >= 128 && c.destination <= 143) {
                    ++t.presetAmountCords;
                    const std::size_t k = static_cast<std::size_t>(c.destination) - 128;
                    if (k < params.cordCount) {
                        const CordParams& target = params.cord[k];
                        if (target.source != 0 || target.destination != 0
                            || target.amount != 0.0f)
                            ++t.presetAmountCordsHittingPatchedSlot;
                    }
                }
            }

            for (const LayerParams& layer : params.layers) {
                for (std::size_t i = 0; i < kLayerCordCount; ++i) {
                    const CordParams& c = layer.cord[i];
                    ++t.cordSlots;
                    const bool patched = c.source != 0 || c.destination != 0 || c.amount != 0.0f;
                    if (patched) ++t.patchedCords;

                    if (i >= 24) {
                        if (patched) ++t.patchedBeyond24; else ++t.emptySlotsBeyond24;
                    }
                    if (i >= 30 && patched) ++t.patchedBeyond30;

                    const double a = c.amount < 0 ? -static_cast<double>(c.amount)
                                                  : static_cast<double>(c.amount);
                    if (a > t.maxAbsAmount) t.maxAbsAmount = a;
                    if (a > 100.0) ++t.amountsOutOf100;

                    if (c.destination >= 168 && c.destination <= 191) {
                        ++t.amountCords;
                        const std::size_t k = static_cast<std::size_t>(c.destination) - 168;
                        const CordParams& target = layer.cord[k];
                        if (target.source != 0 || target.destination != 0 || target.amount != 0.0f)
                            ++t.amountCordsHittingPatchedSlot;
                    }
                }

                for (int slot = 0; slot < 3; ++slot) {
                    for (int s = 0; s < 6; ++s) {
                        const float r = layer.envelope[slot].stage[s].rate01;
                        if (r <= 0.0f) continue;
                        ++t.nonZeroRates;
                        const float h127 = r * 127.0f;
                        const float h254 = r * 254.0f;
                        if (std::abs(h127 - std::round(h127)) < 1.0e-3f) ++t.onGrid127;
                        if (std::abs(h254 - std::round(h254)) < 1.0e-3f) ++t.onGrid254;
                    }
                }

                ++t.filterCodes[layer.filter.typeCode];
            }
        }
    }
    return t;
}

/// One pass, shared by every case below: the corpus is 620 MB and reading it four times would put
/// a minute on the suite for nothing.
const Tally& corpus() {
    static const Tally t = measure();
    return t;
}

}  // namespace

TEST_CASE("the corpus is present and the readers agree on its size", "[modcorpus][corpus]")
{
    if (!haveBanks())
        SKIP("PROTEUS_TEST_BANKS is not set, so there is no corpus to measure against. "
             "Configure with -DPROTEUS_TEST_BANKS=<path>.");

    const Tally& t = corpus();
    INFO("banks " << t.banks << " presets " << t.presets << " layers " << t.layers);
    REQUIRE(t.banks == 17);
    REQUIRE(t.presets == 7331);
    REQUIRE(t.layers == 104329);
    REQUIRE(t.layers == static_cast<long long>(kFilterTypeCensusLayers));
    REQUIRE(t.cordSlots == 3755844);          // 104,329 x 36
    REQUIRE(t.cordSlots == t.layers * static_cast<long long>(kLayerCordCount));
}

TEST_CASE("destination 168+k is Cord k+1 Amount, over every cord in the corpus",
          "[modcorpus][corpus]")
{
    if (!haveBanks()) SKIP("PROTEUS_TEST_BANKS is not set.");
    const Tally& t = corpus();

    // The falsifiable prediction: modulating the amount of an EMPTY cord does nothing, so a cord
    // targeting 168+k should only exist where slot k is itself patched.
    REQUIRE(t.amountCords > 250000);
    const double hitRate = static_cast<double>(t.amountCordsHittingPatchedSlot)
                         / static_cast<double>(t.amountCords);
    INFO(t.amountCordsHittingPatchedSlot << " of " << t.amountCords << " = " << (hitRate * 100.0)
         << "%");
    REQUIRE(hitRate > 0.999);

    // And the mapping the engine uses is the one that was measured.
    for (int k = 0; k < kUserCordCount; ++k)
        REQUIRE(cordDestForCode(static_cast<std::uint8_t>(168 + k)) == cordAmountDest(k + 1));
}

TEST_CASE("the 36 stored cord slots are 24 cords and twelve spares", "[modcorpus][corpus]")
{
    if (!haveBanks()) SKIP("PROTEUS_TEST_BANKS is not set.");
    const Tally& t = corpus();

    // The brief for this work assumed the extra twelve were hardwired routings the front panel
    // never showed. The corpus says otherwise: slots 30..35 are empty in EVERY layer, and slots
    // 24..29 are empty in all but a few hundred. They are spare record space.
    INFO("slots 30..35 patched in " << t.patchedBeyond30 << " cases");
    REQUIRE(t.patchedBeyond30 == 0);
    // Slots 24..29 are patched in exactly 3,812 of the 1,251,948 slots the corpus has there --
    // 0.3%, from a few hundred layers. Written down rather than bounded loosely, because the
    // whole value of this test is that it is a number somebody measured in advance.
    INFO("slots 24..29 patched in " << t.patchedBeyond24 << " cases, empty in "
         << t.emptySlotsBeyond24);
    REQUIRE(t.patchedBeyond24 == 3812);
    REQUIRE(t.patchedBeyond24 + t.emptySlotsBeyond24 == t.layers * 12);

    // Which is why the engine applies all 36 anyway: it costs nothing and the few hundred layers
    // that use slots 24..28 get their modulation.
    REQUIRE(kMaxCords == 36);
}

TEST_CASE("every cord amount in the corpus is inside +-100", "[modcorpus][corpus]")
{
    if (!haveBanks()) SKIP("PROTEUS_TEST_BANKS is not set.");
    const Tally& t = corpus();
    INFO("maximum |amount| over " << t.cordSlots << " slots: " << t.maxAbsAmount);
    REQUIRE(t.amountsOutOf100 == 0);
    REQUIRE(t.maxAbsAmount <= 100.0);
    REQUIRE(t.maxAbsAmount > 99.9);    // and it does reach it, so +-100 is the real range
    REQUIRE(kCordAmountFullScale == 100.0f);
}

TEST_CASE("no integer range can hold the factory envelope rates", "[modcorpus][corpus]")
{
    if (!haveBanks()) SKIP("PROTEUS_TEST_BANKS is not set.");
    const Tally& t = corpus();

    // ADR 0003 part 2, re-measured. The shares are what justify the contract carrying a float.
    REQUIRE(t.nonZeroRates > 280000);
    const double on127 = static_cast<double>(t.onGrid127) / static_cast<double>(t.nonZeroRates);
    const double on254 = static_cast<double>(t.onGrid254) / static_cast<double>(t.nonZeroRates);
    INFO(t.nonZeroRates << " non-zero stage rates: " << (on127 * 100.0) << "% on the 1/127 grid, "
         << (on254 * 100.0) << "% on the 1/254 grid");
    REQUIRE(on127 < 0.5);                 // an Int 0..127 parameter would lose over half
    REQUIRE(on254 < 0.7);                 // an Int 0..254 parameter would lose over a quarter
    REQUIRE(on254 > on127);               // the finer grid does recover some, as the ADR says
}

TEST_CASE("the filter type code census is exactly what ADR 0003 recorded", "[modcorpus][corpus]")
{
    if (!haveBanks()) SKIP("PROTEUS_TEST_BANKS is not set.");
    const Tally& t = corpus();

    REQUIRE(t.filterCodes.size() == kFilterTypeCensusCodes);
    REQUIRE(t.filterCodes.size() == 54);

    std::size_t n = 0;
    const FilterTypeCodeCount* census = filterTypeCodeCensus(n);
    long long total = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const auto it = t.filterCodes.find(census[i].code);
        INFO("code " << static_cast<int>(census[i].code));
        REQUIRE(it != t.filterCodes.end());
        REQUIRE(it->second == static_cast<long long>(census[i].layers));
        total += it->second;
    }
    REQUIRE(total == t.layers);

    // Bypass is half the corpus on its own.
    REQUIRE(t.filterCodes.at(kFilterBypassCode) == 51648);

    // Sixteen further codes resolve: the ones the group structure pins whose model has designed
    // frames. Together with bypass they cover 96.2% of every layer in the library, and that
    // share is the number to watch -- it is what decides whether a preset plays as itself or as
    // whatever filter the player last touched.
    long long resolved = 0;
    for (const auto& [code, count] : t.filterCodes) {
        INFO("code " << static_cast<int>(code));
        if (isKnownFilterTypeCode(code)) resolved += count;
    }
    REQUIRE(resolved == 100377);
    REQUIRE(static_cast<double>(resolved) / static_cast<double>(t.layers) > 0.96);
}

TEST_CASE("the stuck-note and silent-envelope guards fire exactly where the data needs them",
          "[modcorpus][corpus][stuck]")
{
    if (!haveBanks()) SKIP("PROTEUS_TEST_BANKS is not set.");
    const Tally& t = corpus();

    // 20 layers end their volume envelope above zero. Without the guard each of those is a voice
    // that never retires, and docs/11 grades a stuck note with a crash.
    INFO("layers whose volume envelope was forced to reach zero: " << t.volumeEnvNeverReachesZero);
    REQUIRE(t.volumeEnvNeverReachesZero == 20);

    // 99 layers have no usable volume envelope and fall back on the engine's default. None of
    // them has an all-zero-level envelope -- that case is not in the corpus at all. What they
    // have is an envelope with NO TIME IN ANY SEGMENT that waits at level 0, which reaches
    // silence before the first sample and stays there for as long as the key is held: an E5Am
    // record whose rate bytes were never written. Those 99 layers are why 30 presets -- `Doppler
    // FX 1`-`4`, `prc:Finger snap`, `prc:Vintage Metal`, `sfx:Huh of Jon`, `syn:Ting Shells`,
    // `sfx:GardenChimes` among them -- played nothing on any key. Pinned, so a change to the test
    // in `LayerProgram.cpp` has to come here and say what it did.
    INFO("layers with no usable volume envelope: " << t.volumeEnvAllZero);
    REQUIRE(t.volumeEnvAllZero == 99);
}

TEST_CASE("routing coverage is reported honestly", "[modcorpus][corpus]")
{
    if (!haveBanks()) SKIP("PROTEUS_TEST_BANKS is not set.");
    const Tally& t = corpus();

    // This is the number the project should be embarrassed about until a unit closes the mapping,
    // and it is asserted so that nobody can quietly stop reporting it. Most of the corpus's
    // patched cords do not route, because the three envelopes and the two LFOs are among the
    // source codes that are not identified.
    const long long total = t.routedCords + t.unresolvedCords;
    REQUIRE(total > 0);
    const double routed = static_cast<double>(t.routedCords) / static_cast<double>(total);
    INFO(t.routedCords << " routed, " << t.unresolvedCords << " unresolved, " << (routed * 100.0)
         << "% of patched cords route");
    REQUIRE(t.unresolvedCords > 0);     // honest: most of them do not
    REQUIRE(t.routedCords > 0);         // and some of them do
}

TEST_CASE("the preset cord tier is twelve cords, and its destinations are a different space",
          "[modcorpus][corpus]")
{
    if (!haveBanks()) SKIP("PROTEUS_TEST_BANKS is not set.");
    const Tally& t = corpus();

    // The manual: "24 cords per layer, (and 12 more cords per preset)". The older record stores
    // exactly the twelve the manual names; the newer one stores sixteen.
    INFO("presets storing 12 cords: " << t.presetsWith12 << ", storing 16: " << t.presetsWith16);
    REQUIRE(t.presetsWith12 == 2094);
    REQUIRE(t.presetsWith16 == 5237);
    REQUIRE(t.presetsWith12 + t.presetsWith16 == t.presets);

    // And slots 9..15 are patched in NO preset, so the surplus over twelve is padding, exactly as
    // the layer tier's surplus over twenty-four is.
    for (int i = 0; i < 9; ++i) {
        INFO("preset cord slot " << i << " patched in " << t.presetSlotPatched[i] << " presets");
        REQUIRE(t.presetSlotPatched[i] > 0);
    }
    for (int i = 9; i < 16; ++i) {
        INFO("preset cord slot " << i);
        REQUIRE(t.presetSlotPatched[i] == 0);
    }

    // THE NEGATIVE RESULT, asserted so nobody repeats the experiment. At layer level a cord
    // targeting 168+k points at a patched slot k in 99.94% of cases, which is what made that
    // mapping proven. The same prediction at preset level, against the candidate block 128..143,
    // lands at chance -- so the preset tier does not number its destinations the way the layer
    // tier does, and the layer code map must not be applied to it.
    REQUIRE(t.presetAmountCords > 2000);
    const double hitRate = static_cast<double>(t.presetAmountCordsHittingPatchedSlot)
                         / static_cast<double>(t.presetAmountCords);
    INFO(t.presetAmountCordsHittingPatchedSlot << " of " << t.presetAmountCords << " = "
         << (hitRate * 100.0) << "%");
    REQUIRE(hitRate < 0.2);
}
