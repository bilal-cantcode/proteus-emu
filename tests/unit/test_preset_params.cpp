// Preset DSP parameter tests.
//
// These run against the user's real banks via PROTEUS_TEST_BANKS:
//
//   cmake -B build -DPROTEUS_BUILD_PLUGIN=OFF -DCMAKE_BUILD_TYPE=Release \
//         -DPROTEUS_TEST_BANKS=/path/to/banks
//
// Without it they skip loudly, because CI has no banks and must not fail for that.
//
// ---------------------------------------------------------------------------------
// WHY THESE PARTICULAR ASSERTIONS
// ---------------------------------------------------------------------------------
// A parameter mis-parse is silent. Nothing crashes; the preset just sounds wrong, in a
// way nobody can attribute to a reader. So the tests here are not "does it parse" —
// they are the specific invariants that would break first if an offset moved:
//
//   * Range invariants that match the MANUAL's printed ranges, not ours. Amp volume
//     lands in exactly [-96, +10] dB and pan in exactly [-64, +63] because that is what
//     the Proteus 2000 Operation Manual says those controls do. If an offset shifts by
//     one byte these ranges explode immediately — a float read one byte off is almost
//     never a plausible decibel value.
//   * The Volume-envelope sign rule. The manual says only the Volume Envelope is
//     restricted to positive levels, and in all 104,329 layers envelope slot 0 has no
//     negative level while slots 1 and 2 do. That is the whole evidence for which of the
//     three envelope slots is which, so it is pinned here.
//   * Golden census counts. A reader that quietly drops the second half of a list, or
//     reads a container from the wrong base, returns fewer records and no error at all.
//
// Counts come from the 17 banks in this corpus. They are NOT corpus-dependent in the way
// docs/08's sample counts are: these come from the .exb files alone, and every .exb here
// is complete. If a bank is added the totals move and these fail — correctly.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "proteus/Chunk.h"
#include "proteus/PresetParams.h"

using namespace proteus;
namespace fs = std::filesystem;

namespace {

#ifdef PROTEUS_TEST_BANKS
const std::string kExbDir = [] {
    std::error_code ec;
    const fs::path given{PROTEUS_TEST_BANKS};
    for (const fs::path& c : {given, given / "exb", given.parent_path() / "exb"})
        if (!c.empty() && fs::is_directory(c / "Xtreme Lead-1", ec)) return c.string();
    return std::string{};
}();
#else
const std::string kExbDir;
#endif
const bool kHaveBanks = !kExbDir.empty();

std::vector<std::string> exbFiles()
{
    std::vector<std::string> out;
    if (!kHaveBanks) return out;
    std::error_code ec;
    for (const fs::directory_entry& d : fs::directory_iterator(kExbDir, ec)) {
        if (!d.is_directory(ec)) continue;
        for (const fs::directory_entry& f : fs::directory_iterator(d.path(), ec))
            if (f.is_regular_file(ec) && f.path().extension() == ".exb")
                out.push_back(f.path().string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ---------------------------------------------------------------------------------
// One pass over every preset in every bank, accumulating everything the tests below
// want. Mapping 17 banks and walking 7,331 presets is not free, so it happens once.
// ---------------------------------------------------------------------------------
struct Census {
    bool ran{false};
    std::size_t banks{0}, presets{0}, layers{0};
    std::size_t parseFailures{0};

    // Range witnesses
    float volumeDbMin{1e9f}, volumeDbMax{-1e9f};
    int   panMin{127}, panMax{-128};
    float freqMin{1e9f}, freqMax{-1e9f}, qMin{1e9f}, qMax{-1e9f};
    float lfoRateMin{1e9f}, lfoRateMax{-1e9f};
    float envRateMin{1e9f}, envRateMax{-1e9f};
    float envLevelMin{1e9f}, envLevelMax{-1e9f};
    float cordAmountMin{1e9f}, cordAmountMax{-1e9f};
    int   transposeMin{127}, transposeMax{-128};
    int   coarseMin{127}, coarseMax{-128};
    float fineMin{1e9f}, fineMax{-1e9f};
    float bendMin{1e9f}, bendMax{-1e9f};

    // The envelope-slot proof
    std::size_t envNegativeLevel[3]{0, 0, 0};
    // Mode / repeat
    std::map<int, std::size_t> envMode, lfoShape;
    std::size_t envRepeat[3]{0, 0, 0};

    // Filter census
    std::map<int, std::size_t> filterCode;
    std::size_t filterBypassed{0};

    // Cord census
    std::size_t layerCordSlots{0}, layerCordsActive{0};
    std::size_t presetCordSlots{0}, presetCordsActive{0};
    std::set<int> cordSources, cordDests;

    // Function generators
    std::size_t funcGens{0}, funcGensDefault{0};

    // Structure
    std::map<std::size_t, std::size_t> presetCordCounts;  // count -> presets
    std::size_t zoneCountMismatch{0};
    std::size_t layersWithBendMismatch{0};

    std::size_t diagnostics{0};
};

const Census& census()
{
    static Census c = [] {
        Census out{};
        if (!kHaveBanks) return out;
        for (const std::string& path : exbFiles()) {
            MappedFile map;
            std::string err;
            if (map.open(path, err) != MappedFile::Status::Ok) continue;
            const ByteView view = map.view();
            Container container{};
            if (!readContainer(view, path, container, err)) continue;
            ++out.banks;

            for (const TocEntry& e : container.toc) {
                if (e.tag != tags::E5P1) continue;
                std::uint32_t size = 0;
                if (!view.readBE32(e.fileOffset + 4, size)) continue;
                const Chunk chunk{tags::E5P1, size, e.fileOffset};

                PresetParams pp{};
                std::string perr;
                if (!readPresetParams(view, chunk, pp, perr)) { ++out.parseFailures; continue; }
                ++out.presets;
                out.diagnostics += pp.diagnostics.size();
                out.presetCordCounts[pp.cordCount]++;
                out.presetCordSlots += pp.cordCount;
                for (std::size_t i = 0; i < pp.cordCount; ++i) {
                    if (pp.cord[i].isActive()) ++out.presetCordsActive;
                    out.cordAmountMin = std::min(out.cordAmountMin, pp.cord[i].amount);
                    out.cordAmountMax = std::max(out.cordAmountMax, pp.cord[i].amount);
                }

                for (const LayerParams& L : pp.layers) {
                    ++out.layers;
                    out.volumeDbMin = std::min(out.volumeDbMin, L.amp.volumeDb);
                    out.volumeDbMax = std::max(out.volumeDbMax, L.amp.volumeDb);
                    out.panMin = std::min<int>(out.panMin, L.amp.pan);
                    out.panMax = std::max<int>(out.panMax, L.amp.pan);

                    out.freqMin = std::min(out.freqMin, L.filter.frequency01);
                    out.freqMax = std::max(out.freqMax, L.filter.frequency01);
                    out.qMin    = std::min(out.qMin, L.filter.q01);
                    out.qMax    = std::max(out.qMax, L.filter.q01);
                    out.filterCode[L.filter.typeCode]++;
                    if (L.filter.isBypassed()) ++out.filterBypassed;

                    out.transposeMin = std::min<int>(out.transposeMin, L.oscillator.transposeSemis);
                    out.transposeMax = std::max<int>(out.transposeMax, L.oscillator.transposeSemis);
                    out.coarseMin = std::min<int>(out.coarseMin, L.oscillator.coarseTuneSemis);
                    out.coarseMax = std::max<int>(out.coarseMax, L.oscillator.coarseTuneSemis);
                    out.fineMin = std::min(out.fineMin, L.oscillator.fineTuneCents);
                    out.fineMax = std::max(out.fineMax, L.oscillator.fineTuneCents);

                    out.bendMin = std::min(out.bendMin, L.pitchBendUpSemis);
                    out.bendMax = std::max(out.bendMax, L.pitchBendUpSemis);
                    if (L.pitchBendUpSemis != L.pitchBendDownSemis) ++out.layersWithBendMismatch;

                    for (int e2 = 0; e2 < 3; ++e2) {
                        const EnvelopeParams& env = L.envelope[e2];
                        out.envMode[static_cast<int>(env.mode)]++;
                        if (env.repeat) ++out.envRepeat[e2];
                        bool neg = false;
                        for (const EnvelopeStage& s : env.stage) {
                            out.envRateMin = std::min(out.envRateMin, s.rate01);
                            out.envRateMax = std::max(out.envRateMax, s.rate01);
                            out.envLevelMin = std::min(out.envLevelMin, s.levelPct);
                            out.envLevelMax = std::max(out.envLevelMax, s.levelPct);
                            if (s.levelPct < 0.0f) neg = true;
                        }
                        if (neg) ++out.envNegativeLevel[e2];
                    }

                    for (const LfoParams& lfo : L.lfo) {
                        out.lfoRateMin = std::min(out.lfoRateMin, lfo.rateHz);
                        out.lfoRateMax = std::max(out.lfoRateMax, lfo.rateHz);
                        out.lfoShape[lfo.shapeIndex]++;
                    }

                    for (const FuncGenParams& fg : L.funcGen) {
                        // Absent on the older layer record; tell them apart by the
                        // default rate, which a decoded generator always carries.
                        ++out.funcGens;
                        if (fg.isDefault) ++out.funcGensDefault;
                    }

                    out.layerCordSlots += kLayerCordCount;
                    out.layerCordsActive += L.activeCordCount();
                    for (const CordParams& cd : L.cord) {
                        out.cordSources.insert(cd.source);
                        out.cordDests.insert(cd.destination);
                        out.cordAmountMin = std::min(out.cordAmountMin, cd.amount);
                        out.cordAmountMax = std::max(out.cordAmountMax, cd.amount);
                    }
                }
            }
        }
        out.ran = true;
        return out;
    }();
    return c;
}

bool skipIfNoBanks()
{
    if (kHaveBanks) return false;
    WARN("PROTEUS_TEST_BANKS is not set: preset-parameter tests SKIPPED, not passed.");
    return true;
}

}  // namespace

TEST_CASE("preset parameters: every preset in every bank parses", "[params]")
{
    if (skipIfNoBanks()) return;
    const Census& c = census();
    REQUIRE(c.banks == 17);
    CHECK(c.parseFailures == 0);
    CHECK(c.presets == 7331);
    CHECK(c.layers == 104329);
    // Diagnostics are allowed, but their exact number is pinned, because a flood of
    // them is how a moved offset announces itself. All 60 are accounted for:
    //    49  LFO Variations past 100%
    //    11  layers whose fine tune exceeds the hardware's +-64/64ths of a semitone
    // Nothing else in 7,331 presets is outside the range the hardware can produce.
    CHECK(c.diagnostics == 60);
}

TEST_CASE("preset parameters: amp volume and pan land on the manual's ranges", "[params]")
{
    if (skipIfNoBanks()) return;
    const Census& c = census();
    // The manual: "The value range for the volume is from -96 dB to +10 dB."
    CHECK(c.volumeDbMin == -96.0f);
    CHECK(c.volumeDbMax == 10.0f);
    // The manual: "the value range for Pan is from 64L to 0 (left) and 0 to 63R (right)."
    CHECK(c.panMin == -64);
    CHECK(c.panMax == 63);
}

TEST_CASE("preset parameters: filter frequency and Q are normalised and complete", "[params]")
{
    if (skipIfNoBanks()) return;
    const Census& c = census();
    CHECK(c.freqMin == 0.0f);
    CHECK(c.freqMax == 1.0f);
    CHECK(c.qMin == 0.0f);
    CHECK(c.qMax == 1.0f);

    // 54 distinct type codes, which is NOT docs/07's 50 names. The mapping is unresolved
    // and this count is the reason: see docs/12. 127 is the bypass code and the most
    // common value in the whole corpus.
    CHECK(c.filterCode.size() == 54);
    CHECK(c.filterBypassed == 51648);
    CHECK(c.filterCode.at(127) == 51648);
    // The structure that says the code is not a flat index: three groups by the top bits.
    std::size_t g[4]{0, 0, 0, 0};
    for (const auto& [code, n] : c.filterCode) { (void) n; ++g[(code >> 6) & 3]; }
    CHECK(g[0] == 11);
    CHECK(g[1] == 10);
    CHECK(g[2] == 33);
    CHECK(g[3] == 0);
}

TEST_CASE("preset parameters: envelope slot 0 is the Volume envelope", "[params]")
{
    if (skipIfNoBanks()) return;
    const Census& c = census();
    // This is the entire evidence for which envelope is which. The manual: "On the
    // Volume Envelope, levels can only be set to positive values." If this ever fails,
    // either an offset moved or the slot order is not what docs/12 claims.
    CHECK(c.envNegativeLevel[0] == 0);
    CHECK(c.envNegativeLevel[1] == 3192);
    CHECK(c.envNegativeLevel[2] == 6100);

    // Rates are normalised; levels are percentages, signed on slots 1 and 2.
    CHECK(c.envRateMin == 0.0f);
    CHECK(c.envRateMax == 1.0f);
    CHECK(c.envLevelMin == -100.0f);
    CHECK(c.envLevelMax == 100.0f);

    // Mode is 1 or 2 and never anything else, in all 312,987 envelopes.
    REQUIRE(c.envMode.size() == 2);
    CHECK(c.envMode.at(1) + c.envMode.at(2) == 312987);
    CHECK(c.envMode.at(2) == 1091);

    // Envelope Repeat is never set on the Volume envelope in this corpus.
    CHECK(c.envRepeat[0] == 0);
    CHECK(c.envRepeat[1] == 150);
    CHECK(c.envRepeat[2] == 45);
}

TEST_CASE("preset parameters: LFO rate spans exactly the manual's range", "[params]")
{
    if (skipIfNoBanks()) return;
    const Census& c = census();
    // The manual: "absolute frequency values from 0.08 Hz to 18.14 Hz". The stored
    // floats are the converter's rounding of those endpoints, so compare with a margin
    // of one display step, not exactly.
    CHECK(c.lfoRateMin == Catch::Approx(0.08f).margin(0.001f));
    CHECK(c.lfoRateMax == Catch::Approx(18.147f).margin(0.001f));
    // Rate is never zero: a zero-rate LFO is a stuck modulator, and the hardware
    // cannot produce one.
    CHECK(c.lfoRateMin > 0.0f);

    // All seventeen shapes occur: 0..15 as stored, and random.
    CHECK(c.lfoShape.begin()->first == 0);
    // 255, the converter's -1, is Random and not a default.
    CHECK(c.lfoShape.rbegin()->first == static_cast<int>(LfoShape::Random));
    CHECK(c.lfoShape.at(static_cast<int>(LfoShape::Random)) == 247);
    CHECK(c.lfoShape.at(static_cast<int>(LfoShape::Triangle)) == 82537);
    CHECK(c.lfoShape.at(static_cast<int>(LfoShape::Sine)) == 121490);
    for (const auto& [shape, n] : c.lfoShape) { (void) n; CHECK(shape < kLfoShapeCount); }
}

TEST_CASE("preset parameters: oscillator tuning stays inside the hardware's ranges", "[params]")
{
    if (skipIfNoBanks()) return;
    const Census& c = census();
    // The manual: transpose and coarse tune are +-36 semitones.
    CHECK(c.transposeMin == -36);
    CHECK(c.transposeMax == 36);
    CHECK(c.coarseMin == -36);
    CHECK(c.coarseMax == 24);
    // Fine is 1/64 semitone = 1.5625 cents per step, +-64 steps = +-100 cents. Eleven
    // layers store more than that and the reader clamps them.
    CHECK(c.fineMin == -100.0f);
    CHECK(c.fineMax == 100.0f);
}

TEST_CASE("preset parameters: pitch bend range", "[params]")
{
    if (skipIfNoBanks()) return;
    const Census& c = census();
    // 0..24 semitones, with -1 meaning "use the Master setting".
    CHECK(c.bendMin == -1.0f);
    CHECK(c.bendMax == 24.0f);
    // The hardware has one bend control; the converted bank stores it twice and the two
    // copies agree in all but a handful of layers.
    CHECK(c.layersWithBendMismatch == 164);
}

TEST_CASE("preset parameters: patchcords", "[params]")
{
    if (skipIfNoBanks()) return;
    const Census& c = census();
    // 36 cord slots per layer, in every single layer.
    CHECK(c.layerCordSlots == 104329 * kLayerCordCount);
    CHECK(c.layerCordSlots == 3755844);
    CHECK(c.layerCordsActive == 1364678);

    // 12 on the older preset record, 16 on the newer. No preset has any other count.
    REQUIRE(c.presetCordCounts.size() == 2);
    CHECK(c.presetCordCounts.at(12) == 2094);
    CHECK(c.presetCordCounts.at(16) == 5237);
    CHECK(c.presetCordsActive == 13487);

    // Amounts are bounded; a shifted offset would put absurd floats here immediately.
    CHECK(c.cordAmountMin == -100.0f);
    CHECK(c.cordAmountMax == 100.0f);

    // The source/destination numbering is NOT decoded. What is measured is how much of
    // the space is used: 75 source codes and 77 destination codes, which is roughly the
    // 64-odd of each that the manual names, plus the hardwired ones.
    CHECK(c.cordSources.size() == 75);
    CHECK(c.cordDests.size() == 77);
    CHECK(*c.cordSources.rbegin() == 211);
    CHECK(*c.cordDests.rbegin() == 196);
}

TEST_CASE("preset parameters: function generators are unused in the whole corpus", "[params]")
{
    if (skipIfNoBanks()) return;
    const Census& c = census();
    // Three per layer on the newer record only, so this is not 3 x 104,329.
    CHECK(c.funcGens == 104329 * 3);
    // Of the 245,499 real EFGn records, exactly one differs from the default — by a
    // single byte. The rest are byte-identical. A voice engine can ignore function
    // generators and still reproduce every factory preset in this corpus.
    //
    // The older layer record has no EFGn at all, and this reader leaves those slots
    // default-constructed, which also counts as default here.
    CHECK(c.funcGensDefault == c.funcGens - 1);
}

TEST_CASE("preset parameters: a known preset decodes to known values", "[params]")
{
    if (skipIfNoBanks()) return;
    // One concrete preset, read field by field. The census tests above catch an offset
    // that moves; this catches an offset that was wrong from the start, because every
    // number here was read off the hardware's own display semantics.
    //
    // The preset is picked by its TOC index, not by name: no E-MU preset name belongs in
    // this repository (CLAUDE.md rule 1), so nothing here quotes one.
    const fs::path path = fs::path(kExbDir) / "Xtreme Lead-1" / "Xtreme Lead-1.exb";
    MappedFile map;
    std::string err;
    REQUIRE(map.open(path.string(), err) == MappedFile::Status::Ok);
    const ByteView view = map.view();
    Container container{};
    REQUIRE(readContainer(view, path.string(), container, err));

    bool found = false;
    for (const TocEntry& e : container.toc) {
        if (e.tag != tags::E5P1 || e.index != 2) continue;
        std::uint32_t size = 0;
        REQUIRE(view.readBE32(e.fileOffset + 4, size));
        PresetParams pp{};
        std::string perr;
        REQUIRE(readPresetParams(view, Chunk{tags::E5P1, size, e.fileOffset}, pp, perr));
        found = true;

        // The name reads back as the TOC's own copy of it, and carries the ':' category
        // separator every preset in the corpus has at index 3.
        CHECK(pp.name == e.name);
        REQUIRE(pp.name.size() > 3);
        CHECK(pp.name[3] == ':');
        // groupName is the second Phdr string, and for this preset it is the category
        // word spelled out -- same three letters as the name's tag, capitalised.
        CHECK(pp.groupName.size() == 3);
        CHECK(pp.cordCount == 16);
        // All sixteen real-time controller slots carry a label, but only twelve carry a
        // real one: the other four are a single placeholder character. Checking the
        // split rather than the text keeps E-MU's own words out of this repository.
        std::size_t named = 0, placeholders = 0;
        for (const std::string& label : pp.controllerLabel) {
            if (label.size() > 1) ++named;
            else if (label.size() == 1) ++placeholders;
        }
        CHECK(named == 12);
        CHECK(placeholders == 4);
        CHECK(pp.initialController[0] == 21);
        CHECK(pp.initialController[2] == 70);

        REQUIRE(pp.layers.size() >= 1);
        const LayerParams& L = pp.layers[0];
        CHECK(L.zoneCount == 6);
        CHECK(L.amp.volumeDb == 0.0f);
        CHECK(L.amp.pan == -15);
        // Filter type 0 with Freq and Q both at zero. Twenty-four cords are patched in
        // this layer, so where its brightness actually comes from is a question for the
        // engine, not the parser -- the parser's job is that these three read 0, 0, 0.
        CHECK(L.filter.typeCode == 0);
        CHECK(L.filter.frequencyHw() == 0);
        CHECK(L.filter.qHw() == 0);
        CHECK(L.pitchBendUpSemis == 0.0f);
        CHECK(L.keyWindow.low == 0);
        CHECK(L.keyWindow.high == 108);       // the layer stops at C8
        CHECK(L.velocityWindow.high == 127);

        // The volume envelope: instant attack to full, then a slow fall to 95% that it
        // holds, then a release. This is what an envelope is supposed to look like, and
        // it is the shape that proved rate-then-level rather than level-then-rate.
        const EnvelopeParams& ve = L.env(EnvelopeSlot::Volume);
        CHECK(ve.mode == EnvelopeMode::TimeBased);
        CHECK(ve.repeat == false);
        CHECK(ve.attack1().rate01 == 0.0f);
        CHECK(ve.attack1().levelPct == 100.0f);
        // Hardware rate 80 of 254 -- which the front panel shows as 40 of 127.
        CHECK(ve.decay2().rate01 == Catch::Approx(80.0f / 254.0f).margin(1e-5));
        CHECK(ve.decay2().levelPct == Catch::Approx(121.0f * 100.0f / 127.0f).margin(1e-3));
        CHECK(ve.release1().rate01 == Catch::Approx(50.0f / 254.0f).margin(1e-5));
        CHECK(ve.release1().levelPct == 0.0f);

        // Both LFOs run at the default rate; LFO 2 uses a different shape.
        CHECK(L.lfo[0].rateHz == Catch::Approx(4.0815f).margin(1e-3));
        CHECK(L.lfo[1].rateHz == Catch::Approx(4.0815f).margin(1e-3));
        CHECK(L.lfo[0].shapeIndex == static_cast<std::uint8_t>(LfoShape::Triangle));
        CHECK(L.lfo[1].shapeIndex == static_cast<std::uint8_t>(LfoShape::Square));
        CHECK(L.lfo[0].rateIsTempoBased);
        CHECK_FALSE(L.lfo[1].keySync);     // stored 1, which is free run

        // 24 of the 36 cord slots are patched in this preset.
        CHECK(L.activeCordCount() == 24);
        CHECK(L.cord[0].source == 0x0C);
        CHECK(L.cord[0].destination == 0x40);
        CHECK(L.cord[0].amount == 24.0f);

        // Function generators: default, like every other one in the corpus.
        CHECK(L.funcGen[0].isDefault);
        break;
    }
    CHECK(found);
}

TEST_CASE("preset parameters: a truncated or empty chunk never reads out of range", "[params]")
{
    // No banks needed: this is the live-performance contract, tested on synthetic bytes.
    // Every one of these must return, not crash, and must leave hardware defaults.
    const std::uint8_t bytes[64] = {};
    const ByteView view(bytes, sizeof(bytes));

    for (std::uint32_t size = 0; size < 56; ++size) {
        LayerParams L{};
        std::vector<std::string> diag;
        // A layer whose declared size runs past the view must be refused, not clamped.
        const Chunk layer{tags::E5V1, size, 0};
        (void) readLayerParams(view, layer, L, diag);
        // Whatever it decided, the defaults must still be playable.
        CHECK(L.filter.frequency01 >= 0.0f);
        CHECK(L.filter.frequency01 <= 1.0f);
        CHECK(L.amp.volumeDb >= -96.0f);
        CHECK(L.amp.volumeDb <= 10.0f);
        CHECK(L.lfo[0].rateHz > 0.0f);
    }

    PresetParams pp{};
    std::string err;
    CHECK_FALSE(readPresetParams(ByteView(), Chunk{tags::E5P1, 1000, 0}, pp, err));
    CHECK(pp.layers.empty());
}

TEST_CASE("preset parameters: defaults are the hardware's defaults", "[params]")
{
    // A default-constructed layer must be audible and neutral, because that is what a
    // caller gets when a chunk is missing. Wide open filter, unity volume, centre pan.
    const LayerParams L{};
    CHECK(L.filter.isBypassed());
    CHECK(L.filter.frequency01 == 1.0f);
    CHECK(L.filter.frequencyHw() == 255);
    CHECK(L.filter.q01 == 0.0f);
    CHECK(L.filter.qHw() == 0);
    CHECK(L.amp.volumeDb == 0.0f);
    CHECK(L.amp.pan == 0);
    CHECK(L.pitchBendUpSemis == 2.0f);
    CHECK(L.lfo[0].rateHz > 0.0f);
    CHECK(L.activeCordCount() == 0);
    CHECK(L.keyWindow.high == 127);
}
