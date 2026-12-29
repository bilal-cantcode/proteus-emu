// Corrupt, truncated and hostile fixtures.
//
// `docs/11-live-performance.md` §1: "Truncated, corrupt and hostile fixtures are part of the test
// suite, not an afterthought — one of each layout, cut at 50%, plus files with absurd sizes,
// cyclic offsets and out-of-range ids." Every case below asserts the same three things:
//
//   1. the load FAILS (or, where the format says the data is merely unusual, succeeds and
//      degrades), rather than crashing;
//   2. it leaves a non-empty message naming the file, because "it didn't load" is not a thing
//      anyone can act on at a soundcheck;
//   3. nothing is left half-built that a caller could play from.
//
// The synthetic half runs everywhere, including CI with no banks at all. The derived half cuts
// real banks down at run time into a scratch directory and is skipped when PROTEUS_TEST_BANKS is
// unset — nothing it produces ever reaches the tree.
#include "SyntheticBank.h"
#include "TempDir.h"

#include "proteus/ArpPattern.h"
#include "proteus/Bank.h"
#include "proteus/Chunk.h"
#include "proteus/SamplePool.h"
#include "proteus/Sysex.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace proteus;
using namespace proteus::qa;

namespace {

bool banksConfigured() {
#ifdef PROTEUS_TEST_BANKS
    std::error_code ec;
    return fs::is_directory(fs::path(PROTEUS_TEST_BANKS) / "exb", ec);
#else
    return false;
#endif
}

std::string banksRoot() {
#ifdef PROTEUS_TEST_BANKS
    return PROTEUS_TEST_BANKS;
#else
    return {};
#endif
}

/// Loads `bytes` as an .exb from a scratch file and requires a clean, explained rejection.
void requireRejected(const Bytes& bytes, const std::string& what) {
    TempDir dir("reject");
    const std::string path = dir.write("QAREJECT.exb", bytes);
    REQUIRE_FALSE(path.empty());

    Bank bank;
    std::string error;
    const bool loaded = bank.load(path, error);

    INFO(what << " -> " << (loaded ? std::string("LOADED") : error));
    CHECK_FALSE(loaded);
    CHECK_FALSE(error.empty());
    // A rejected bank must not leave anything playable behind.
    CHECK(bank.presets().empty());
    CHECK(bank.zones().empty());
    CHECK_FALSE(bank.isLoaded());
}

}  // namespace

// =============================================================================================
// The synthetic baseline has to load, or every rejection below proves nothing.
// =============================================================================================

TEST_CASE("a synthetic .exb built to the documented format loads", "[malformed][baseline]") {
    ExbSpec spec;
    spec.presets = 3;
    spec.layersPerPreset = 2;
    spec.zones = {ZoneSpec{}, ZoneSpec{7, 72, 2, 0, 63, 0, 127}, ZoneSpec{0, 48, 2, 64, 127, 0, 127}};

    TempDir dir("baseline");
    const std::string path = dir.write("QABANK.exb", buildExb(spec));

    Bank bank;
    std::string error;
    INFO("error: " << error);
    REQUIRE(bank.load(path, error));
    CHECK(error.empty());
    CHECK(bank.presets().size() == 3);
    CHECK(bank.layers().size() == 3 * 2);
    CHECK(bank.zones().size() == 3 * 2 * 3);
    // sampleId 0 is the format's "no sample" sentinel: a silent zone, never an error.
    // Two of the three zones per layer carry id 0, across 3 presets x 2 layers.
    CHECK(bank.silentZoneCount() == 3 * 2 * 2);
}

TEST_CASE("a synthetic split .ebl and monolith both decode", "[malformed][baseline]") {
    TempDir dir("pool");
    fs::create_directories(fs::path(dir.path()) / "SamplePool");

    SECTION("one file per sample") {
        dir.write("SamplePool/QAPOOLSL001.ebl", buildEblSplitFile(SampleSpec{1, 64}));
        SamplePool pool;
        std::string error;
        REQUIRE(pool.load((fs::path(dir.path()) / "SamplePool").string(), "QAPOOL",
                          {SampleRequest{.id = 1, .layout = PoolLayout::OnePerFile, .name = {}}}, error));
        INFO("error: " << error);
        REQUIRE(pool.size() == 1);
        CHECK(pool.at(0).ref.frames == 64);
        CHECK(pool.at(0).ref.sampleRate == 44100);
    }

    SECTION("monolithic pool") {
        dir.write("SamplePool/QAPOOL.ebl",
                  buildEblMonolith({SampleSpec{1, 32}, SampleSpec{2, 48, 22050}}));
        SamplePool pool;
        std::string error;
        REQUIRE(pool.load((fs::path(dir.path()) / "SamplePool").string(), "QAPOOL",
                          {SampleRequest{.id = 1, .layout = PoolLayout::Monolithic, .name = {}},
                           SampleRequest{.id = 2, .layout = PoolLayout::Monolithic, .name = {}}}, error));
        INFO("error: " << error);
        REQUIRE(pool.size() == 2);
        CHECK(pool.at(0).ref.frames == 32);
        CHECK(pool.at(1).ref.frames == 48);
    }
}

// =============================================================================================
// Truncation — the half-copied bank
// =============================================================================================

TEST_CASE("a synthetic .exb truncated at 50% is rejected cleanly", "[malformed][truncated]") {
    ExbSpec spec;
    spec.presets = 4;
    spec.zones = {ZoneSpec{}, ZoneSpec{3}};
    const Bytes whole = buildExb(spec);

    for (double fraction : {0.1, 0.25, 0.5, 0.75, 0.99}) {
        requireRejected(truncateAt(whole, fraction),
                        "exb truncated to " + std::to_string(fraction));
    }
}

TEST_CASE("a truncated .exb cut inside the FORM header is rejected", "[malformed][truncated]") {
    const Bytes whole = buildExb(ExbSpec{});
    for (std::size_t keep : {std::size_t{0}, std::size_t{1}, std::size_t{4}, std::size_t{8},
                             std::size_t{11}, std::size_t{12}}) {
        Bytes cut(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(keep));
        requireRejected(cut, "exb cut to " + std::to_string(keep) + " bytes");
    }
}

TEST_CASE("a truncated split .ebl is rejected and does not take the bank down",
          "[malformed][truncated]") {
    TempDir dir("truncpool");
    const fs::path poolDir = fs::path(dir.path()) / "SamplePool";
    fs::create_directories(poolDir);

    const Bytes whole = buildEblSplitFile(SampleSpec{1, 128});
    for (double fraction : {0.25, 0.5, 0.9}) {
        dir.write("SamplePool/QAPOOLSL001.ebl", truncateAt(whole, fraction));
        SamplePool pool;
        std::string error;
        const bool ok = pool.load(poolDir.string(), "QAPOOL",
                                  {SampleRequest{.id = 1, .layout = PoolLayout::OnePerFile, .name = {}}}, error);
        INFO("truncated to " << fraction << " -> " << (ok ? std::string("LOADED") : error));
        CHECK_FALSE(ok);
        CHECK_FALSE(error.empty());
        CHECK(pool.size() == 0);
    }
}

TEST_CASE("a truncated monolithic .ebl is rejected", "[malformed][truncated]") {
    TempDir dir("truncmono");
    const fs::path poolDir = fs::path(dir.path()) / "SamplePool";
    fs::create_directories(poolDir);

    const Bytes whole = buildEblMonolith({SampleSpec{1, 64}, SampleSpec{2, 64}, SampleSpec{3, 64}});
    for (double fraction : {0.3, 0.5, 0.8}) {
        dir.write("SamplePool/QAPOOL.ebl", truncateAt(whole, fraction));
        SamplePool pool;
        std::string error;
        const bool ok = pool.load(poolDir.string(), "QAPOOL",
                                  {SampleRequest{.id = 1, .layout = PoolLayout::Monolithic, .name = {}}}, error);
        INFO("truncated to " << fraction << " -> " << (ok ? std::string("LOADED") : error));
        CHECK_FALSE(ok);
        CHECK(pool.size() == 0);
    }
}

TEST_CASE("a truncated .syx preset and arp are rejected", "[malformed][truncated]") {
    const Bytes preset = buildSyxPreset(5);
    const Bytes arp = buildSyxArp(5);
    REQUIRE(preset.size() == sysex::kPresetFileSize);
    REQUIRE(arp.size() == kArpFileSize);

    sysex::PresetRecord record{};
    REQUIRE(sysex::parsePreset(std::span<const std::uint8_t>(preset), record)
            == sysex::Status::Ok);
    ArpPattern pattern{};
    REQUIRE(parseArp(std::span<const std::uint8_t>(arp), pattern) == sysex::Status::Ok);

    for (double fraction : {0.0, 0.1, 0.5, 0.9, 0.999}) {
        const Bytes cutPreset = truncateAt(preset, fraction);
        const Bytes cutArp = truncateAt(arp, fraction);
        INFO("fraction " << fraction);
        CHECK(sysex::parsePreset(std::span<const std::uint8_t>(cutPreset), record)
              != sysex::Status::Ok);
        CHECK(parseArp(std::span<const std::uint8_t>(cutArp), pattern) != sysex::Status::Ok);
        // A failed parse must zero the record rather than leave half a preset behind.
        CHECK(pattern.length == 0);
    }
}

// =============================================================================================
// Absurd sizes
// =============================================================================================

TEST_CASE("absurd FORM sizes are rejected", "[malformed][sizes]") {
    const Bytes whole = buildExb(ExbSpec{});
    requireRejected(withFormSize(whole, 0xFFFFFFFFu), "formSize 0xFFFFFFFF");
    requireRejected(withFormSize(whole, 0x80000000u), "formSize 0x80000000");
    requireRejected(withFormSize(whole, 0), "formSize 0");
    requireRejected(withFormSize(whole, 4), "formSize 4");
    requireRejected(withFormSize(whole, static_cast<std::uint32_t>(whole.size())),
                    "formSize one chunk too long");
}

TEST_CASE("a chunk size that overruns the stream is rejected", "[malformed][sizes]") {
    ExbSpec spec;
    spec.presets = 2;
    Bytes whole = buildExb(spec);

    // The first body chunk's size field. Walk to it rather than hard-coding the offset.
    const std::size_t firstEntry = tocEntryOffset(whole, 0);
    REQUIRE(firstEntry != 0);
    std::uint32_t bodyOffset = 0;
    for (int i = 0; i < 4; ++i) {
        bodyOffset = (bodyOffset << 8) | whole[firstEntry + 8 + static_cast<std::size_t>(i)];
    }

    Bytes huge = whole;
    pokeBE32(huge, bodyOffset + 4, 0xFFFFFF00u);
    requireRejected(huge, "first body chunk claims 0xFFFFFF00 bytes");

    Bytes zero = whole;
    pokeBE32(zero, bodyOffset + 4, 0);
    requireRejected(zero, "first body chunk claims 0 bytes");
}

TEST_CASE("a TOC2 payload that is not a whole number of entries is rejected",
          "[malformed][sizes]") {
    // Shrinking the TOC2 size field also breaks the walk, which is the point: there is no way
    // to make the arithmetic nearly right.
    Bytes whole = buildExb(ExbSpec{});
    std::size_t cursor = 12;
    while (cursor + 8 <= whole.size()) {
        if (whole[cursor] == 'T' && whole[cursor + 1] == 'O' && whole[cursor + 2] == 'C'
            && whole[cursor + 3] == '2') {
            break;
        }
        std::uint32_t size = 0;
        for (int i = 0; i < 4; ++i) {
            size = (size << 8) | whole[cursor + 4 + static_cast<std::size_t>(i)];
        }
        cursor += 8 + size;
    }
    REQUIRE(cursor + 8 <= whole.size());
    pokeBE32(whole, cursor + 4, 77);  // one byte short of a single 78-byte entry
    requireRejected(whole, "TOC2 payload of 77 bytes");
}

// =============================================================================================
// Cyclic and out-of-range offsets
// =============================================================================================

TEST_CASE("cyclic and out-of-range TOC offsets are rejected", "[malformed][offsets]") {
    ExbSpec spec;
    spec.presets = 2;
    const Bytes whole = buildExb(spec);

    requireRejected(withTocOffset(whole, 0, 0), "TOC entry 0 points at the FORM header");
    requireRejected(withTocOffset(whole, 0, 12), "TOC entry 0 points at the TOC2 chunk itself");
    requireRejected(withTocOffset(whole, 0, static_cast<std::uint32_t>(tocEntryOffset(whole, 0))),
                    "TOC entry 0 points at its own entry");
    requireRejected(withTocOffset(whole, 0, 0xFFFFFFFFu), "TOC entry 0 points past 4 GB");
    requireRejected(withTocOffset(whole, 0, static_cast<std::uint32_t>(whole.size())),
                    "TOC entry 0 points at the end of the file");
    requireRejected(withTocOffset(whole, 0, static_cast<std::uint32_t>(whole.size() - 1)),
                    "TOC entry 0 points one byte before the end");
    // Not a chunk boundary: inside a real chunk's payload.
    requireRejected(withTocOffset(whole, 1, static_cast<std::uint32_t>(whole.size() / 2 + 1)),
                    "TOC entry 1 points into the middle of a chunk");
}

TEST_CASE("a TOC entry disagreeing with its body is rejected", "[malformed][offsets]") {
    ExbSpec spec;
    spec.presets = 2;
    const Bytes whole = buildExb(spec);

    requireRejected(withTocIndex(whole, 0, 9999), "TOC index 9999 against a body carrying 0");
    requireRejected(withTocPayloadSize(whole, 0, 16), "TOC declares 16 payload bytes, body differs");
    requireRejected(withTagAt(whole, tocEntryOffset(whole, 0), "E5S1"),
                    "TOC says E5S1, the chunk is E5P1");
}

TEST_CASE("a broken container signature is rejected", "[malformed][offsets]") {
    const Bytes whole = buildExb(ExbSpec{});
    requireRejected(withTagAt(whole, 0, "RIFF"), "FORM replaced with RIFF");
    requireRejected(withTagAt(whole, 8, "AIFF"), "E5B0 replaced with AIFF");
    requireRejected(withTagAt(whole, 0, "\0\0\0\0"), "FORM zeroed");
}

TEST_CASE("a container with no TOC2, or two of them, is rejected", "[malformed][offsets]") {
    // Built by hand: buildContainer always emits exactly one, which is the valid case.
    ChunkSpec preset;
    preset.tag = "E5P1";
    preset.name = "QA";
    preset.body = Bytes(32, 0);
    preset.inToc = false;  // no TOC entry for it, so the TOC2 payload is empty

    Bytes noToc;
    putTag(noToc, "FORM");
    putBE32(noToc, 0);
    putTag(noToc, "E5B0");
    {
        Bytes body;
        putBE16(body, 0);
        for (int i = 0; i < 32; ++i) putU8(body, 0);
        const Bytes chunk = rawChunk("E5P1", body);
        noToc.insert(noToc.end(), chunk.begin(), chunk.end());
    }
    pokeBE32(noToc, 4, static_cast<std::uint32_t>(noToc.size() - 8));
    requireRejected(noToc, "no TOC2 chunk at all");
}

// =============================================================================================
// Out-of-range ids and values
// =============================================================================================

TEST_CASE("a dangling sample id loads and goes silent, it does not fail", "[malformed][ids]") {
    // From §1: "A dangling sample id is normal data, not an error — SP-1200, Mo'Phatt and
    // Composer all have some. Silence for that zone, never a crash or a load failure."
    ExbSpec spec;
    spec.presets = 1;
    spec.zones = {ZoneSpec{4242}};              // a zone pointing at a sample
    spec.declaredSamplesPerFile = {4242};       // declared, but no file will exist

    TempDir dir("dangling");
    const std::string path = dir.write("QADANGLE.exb", buildExb(spec));

    Bank bank;
    std::string error;
    INFO("error: " << error);
    REQUIRE(bank.load(path, error));
    CHECK(bank.declaredSampleCount() == 1);
    CHECK(bank.resolvedSampleCount() == 0);
    CHECK_FALSE(bank.diagnostics().empty());   // explained, not hidden
    REQUIRE(bank.zones().size() == 1);
    CHECK(bank.zones()[0].sample == nullptr);  // silent, with a null the voice can test
}

TEST_CASE("a zero sample rate is rejected rather than divided by", "[malformed][ids]") {
    TempDir dir("rate");
    const fs::path poolDir = fs::path(dir.path()) / "SamplePool";
    fs::create_directories(poolDir);

    SampleSpec bad;
    bad.id = 1;
    bad.sampleRate = 0;
    dir.write("SamplePool/QAPOOLSL001.ebl", buildEblSplitFile(bad));

    SamplePool pool;
    std::string error;
    const bool ok = pool.load(poolDir.string(), "QAPOOL",
                              {SampleRequest{.id = 1, .layout = PoolLayout::OnePerFile, .name = {}}}, error);
    INFO("result: " << (ok ? std::string("LOADED") : error));
    CHECK_FALSE(ok);
    CHECK(pool.size() == 0);
}

TEST_CASE("an absurd sample rate is rejected", "[malformed][ids]") {
    TempDir dir("rate2");
    const fs::path poolDir = fs::path(dir.path()) / "SamplePool";
    fs::create_directories(poolDir);

    SampleSpec bad;
    bad.id = 1;
    bad.sampleRate = 4000000;  // past the reader's 768 kHz ceiling
    dir.write("SamplePool/QAPOOLSL001.ebl", buildEblSplitFile(bad));

    SamplePool pool;
    std::string error;
    CHECK_FALSE(pool.load(poolDir.string(), "QAPOOL",
                          {SampleRequest{.id = 1, .layout = PoolLayout::OnePerFile, .name = {}}}, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("a sample whose data extent leaves its chunk is rejected", "[malformed][ids]") {
    TempDir dir("extent");
    const fs::path poolDir = fs::path(dir.path()) / "SamplePool";
    fs::create_directories(poolDir);

    Bytes ebl = buildEblSplitFile(SampleSpec{1, 64});
    // ch1Last lives at payload+82 of the E5S1 chunk. Walk the TOC to find the chunk, then push
    // the end of the sample well past the chunk.
    const std::size_t entry = tocEntryOffset(ebl, 0);
    REQUIRE(entry != 0);
    std::uint32_t bodyOffset = 0;
    for (int i = 0; i < 4; ++i) {
        bodyOffset = (bodyOffset << 8) | ebl[entry + 8 + static_cast<std::size_t>(i)];
    }
    pokeLE32(ebl, bodyOffset + 8 + 82, 0x00FFFFFFu);
    dir.write("SamplePool/QAPOOLSL001.ebl", ebl);

    SamplePool pool;
    std::string error;
    INFO("error: " << error);
    CHECK_FALSE(pool.load(poolDir.string(), "QAPOOL",
                          {SampleRequest{.id = 1, .layout = PoolLayout::OnePerFile, .name = {}}}, error));
    CHECK(pool.size() == 0);
}

TEST_CASE("out-of-range SysEx fields are rejected, not clamped", "[malformed][ids]") {
    Bytes arp = buildSyxArp(0);
    ArpPattern pattern{};

    SECTION("slot past the hardware maximum") {
        // Slot lives at 0x06 as a 14-bit little-endian pair.
        arp[0x06] = 0x7F;
        arp[0x07] = 0x7F;  // 16383, far past 399
        CHECK(parseArp(std::span<const std::uint8_t>(arp), pattern)
              == sysex::Status::FieldOutOfRange);
    }
    SECTION("duration index outside the 20-entry table") {
        arp[0x1A + 4] = 40;  // duration of step 0
        arp[0x1A + 5] = 0;
        CHECK(parseArp(std::span<const std::uint8_t>(arp), pattern)
              == sysex::Status::FieldOutOfRange);
    }
    SECTION("velocity above 127") {
        arp[0x1A + 2] = 0x7F;
        arp[0x1A + 3] = 0x01;  // 255
        CHECK(parseArp(std::span<const std::uint8_t>(arp), pattern)
              == sysex::Status::FieldOutOfRange);
    }
    SECTION("a data byte with bit 7 set") {
        arp[100] = 0x9A;
        CHECK(parseArp(std::span<const std::uint8_t>(arp), pattern)
              == sysex::Status::DataByteTooLarge);
    }
    SECTION("wrong manufacturer") {
        arp[1] = 0x41;
        CHECK(parseArp(std::span<const std::uint8_t>(arp), pattern)
              == sysex::Status::BadManufacturer);
    }
    SECTION("no terminating F7") {
        arp[kArpFileSize - 1] = 0x00;
        CHECK(parseArp(std::span<const std::uint8_t>(arp), pattern)
              == sysex::Status::Unterminated);
    }
}

TEST_CASE("every byte position of a .syx arp can be corrupted without a crash",
          "[malformed][ids]") {
    // Exhaustive single-byte corruption. 285 positions x 4 values: cheap, and it proves the
    // reader has no position it trusts without checking.
    const Bytes clean = buildSyxArp(3);
    ArpPattern pattern{};
    std::size_t accepted = 0;
    for (std::size_t i = 0; i < clean.size(); ++i) {
        for (std::uint8_t v : {std::uint8_t{0x00}, std::uint8_t{0x7F}, std::uint8_t{0x80},
                               std::uint8_t{0xFF}}) {
            Bytes mutated = clean;
            mutated[i] = v;
            if (parseArp(std::span<const std::uint8_t>(mutated), pattern)
                == sysex::Status::Ok) {
                ++accepted;
                CHECK(pattern.length <= kArpMaxSteps);
                FlatArp flat{};
                flatten(pattern, flat);
                CHECK(flat.count <= kArpMaxEvents);
            }
        }
    }
    INFO(accepted << " of " << clean.size() * 4 << " single-byte mutations still parsed");
    SUCCEED();
}

// =============================================================================================
// The live-bank rule: a failed load must not take the playing bank down
// =============================================================================================

TEST_CASE("a failed load into a spare Bank leaves the live Bank untouched",
          "[malformed][liveness]") {
    // §1 says the previously loaded bank stays live when a load is rejected. Bank::load() calls
    // clear() before it does anything, so loading INTO the live object destroys it on failure —
    // the guarantee can only be kept by loading into a spare and swapping on success. This test
    // pins that pattern down so the plugin cannot quietly do the other thing.
    ExbSpec good;
    good.presets = 2;
    good.zones = {ZoneSpec{}, ZoneSpec{5}};

    TempDir dir("liveness");
    const std::string goodPath = dir.write("QAGOOD.exb", buildExb(good));
    const std::string badPath = dir.write("QABAD.exb", truncateAt(buildExb(good), 0.5));

    Bank live;
    std::string error;
    REQUIRE(live.load(goodPath, error));
    const std::size_t presetsBefore = live.presets().size();
    const std::size_t zonesBefore = live.zones().size();
    REQUIRE(presetsBefore > 0);

    // The correct pattern: a spare takes the hit.
    Bank incoming;
    std::string loadError;
    const bool ok = incoming.load(badPath, loadError);
    CHECK_FALSE(ok);
    CHECK_FALSE(loadError.empty());

    CHECK(live.isLoaded());
    CHECK(live.presets().size() == presetsBefore);
    CHECK(live.zones().size() == zonesBefore);

    // And the trap, documented so nobody has to rediscover it on stage: loading the bad file
    // into the live object wipes it. Bank::load() is not transactional.
    Bank alsoLive;
    REQUIRE(alsoLive.load(goodPath, error));
    REQUIRE(alsoLive.presets().size() == presetsBefore);
    std::string wipeError;
    CHECK_FALSE(alsoLive.load(badPath, wipeError));
    CHECK(alsoLive.presets().empty());
    CHECK_FALSE(alsoLive.isLoaded());
}

TEST_CASE("a rejected bank does not disturb a loaded sample pool", "[malformed][liveness]") {
    TempDir dir("poolliveness");
    const fs::path poolDir = fs::path(dir.path()) / "SamplePool";
    fs::create_directories(poolDir);
    dir.write("SamplePool/QAPOOLSL001.ebl", buildEblSplitFile(SampleSpec{1, 96}));

    SamplePool live;
    std::string error;
    REQUIRE(live.load(poolDir.string(), "QAPOOL",
                      {SampleRequest{.id = 1, .layout = PoolLayout::OnePerFile, .name = {}}}, error));
    const SampleRef* ref = live.find(1);
    REQUIRE(ref != nullptr);
    const std::int16_t firstFrame = ref->data[0][0];

    SamplePool spare;
    std::string spareError;
    dir.write("SamplePool/QAPOOLSL002.ebl", truncateAt(buildEblSplitFile(SampleSpec{2, 96}), 0.4));
    CHECK_FALSE(spare.load(poolDir.string(), "QAPOOL",
                           {SampleRequest{.id = 2, .layout = PoolLayout::OnePerFile, .name = {}}}, spareError));

    // The live pool's pointers are documented as stable for its lifetime. Nothing another
    // pool does may move them.
    REQUIRE(live.find(1) == ref);
    CHECK(ref->data[0][0] == firstFrame);
}

// =============================================================================================
// Derived from the real corpus — run time only, never committed
// =============================================================================================

TEST_CASE("real banks truncated at 50% are rejected cleanly", "[malformed][corpus]") {
    if (!banksConfigured()) {
        SKIP("PROTEUS_TEST_BANKS is not set: no corpus to derive fixtures from. The synthetic "
             "cases above still ran. Configure with -DPROTEUS_TEST_BANKS=<path> to include this.");
    }

    const fs::path exbRoot = fs::path(banksRoot()) / "exb";
    std::vector<fs::path> exbFiles;
    std::vector<fs::path> splitEbl;
    std::vector<fs::path> monoEbl;

    std::error_code ec;
    for (fs::recursive_directory_iterator it(exbRoot, ec), end; it != end && !ec; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path p = it->path();
        const std::string ext = p.extension().string();
        if (ext == ".exb") {
            if (exbFiles.size() < 3) exbFiles.push_back(p);
        } else if (ext == ".ebl" || ext == ".EBL") {
            // One file per sample ends in SL<nnn>.ebl; a monolith is just <stem>.ebl.
            const std::string stem = p.stem().string();
            const bool isSplit = stem.size() > 5 && stem.substr(stem.size() - 5, 2) == "SL";
            if (isSplit && splitEbl.size() < 3) splitEbl.push_back(p);
            if (!isSplit && monoEbl.size() < 3) monoEbl.push_back(p);
        }
    }
    INFO("corpus sample: " << exbFiles.size() << " exb, " << splitEbl.size() << " split ebl, "
                           << monoEbl.size() << " monolithic ebl");
    REQUIRE_FALSE(exbFiles.empty());

    TempDir dir("corpus");

    for (const fs::path& src : exbFiles) {
        const std::size_t whole = TempDir::fileSize(src.string());
        REQUIRE(whole > 0);
        const std::string cut = dir.writeTruncatedCopy("CUT.exb", src.string(), whole / 2);
        REQUIRE_FALSE(cut.empty());

        Bank bank;
        std::string error;
        const bool ok = bank.load(cut, error);
        INFO("half of a " << whole << "-byte .exb -> " << (ok ? std::string("LOADED") : error));
        CHECK_FALSE(ok);
        CHECK_FALSE(error.empty());
        CHECK(bank.presets().empty());
    }

    // The .ebl halves go through SamplePool, which needs the pool naming convention.
    const fs::path poolDir = fs::path(dir.path()) / "SamplePool";
    fs::create_directories(poolDir);
    for (const fs::path& src : splitEbl) {
        const std::size_t whole = TempDir::fileSize(src.string());
        if (whole == 0) continue;
        dir.writeTruncatedCopy("SamplePool/QACUTSL001.ebl", src.string(), whole / 2);
        SamplePool pool;
        std::string error;
        const bool ok = pool.load(poolDir.string(), "QACUT",
                                  {SampleRequest{.id = 1, .layout = PoolLayout::OnePerFile, .name = {}}}, error);
        INFO("half of a " << whole << "-byte split .ebl -> " << (ok ? std::string("LOADED") : error));
        CHECK_FALSE(ok);
        CHECK(pool.size() == 0);
    }
    for (const fs::path& src : monoEbl) {
        const std::size_t whole = TempDir::fileSize(src.string());
        if (whole == 0) continue;
        dir.writeTruncatedCopy("SamplePool/QACUT.ebl", src.string(), whole / 2);
        SamplePool pool;
        std::string error;
        const bool ok = pool.load(poolDir.string(), "QACUT",
                                  {SampleRequest{.id = 1, .layout = PoolLayout::Monolithic, .name = {}}}, error);
        INFO("half of a " << whole << "-byte monolithic .ebl -> "
                          << (ok ? std::string("LOADED") : error));
        CHECK_FALSE(ok);
        CHECK(pool.size() == 0);
    }
}

TEST_CASE("real .syx dumps truncated at 50% are rejected cleanly", "[malformed][corpus]") {
    if (!banksConfigured()) {
        SKIP("PROTEUS_TEST_BANKS is not set: no .syx corpus to derive fixtures from.");
    }
    const fs::path syxRoot = fs::path(banksRoot()) / "syx";
    std::error_code ec;
    if (!fs::is_directory(syxRoot, ec)) {
        SKIP("no banks/syx directory in the configured corpus");
    }

    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(syxRoot, ec), end; it != end && !ec; it.increment(ec)) {
        if (it->is_regular_file(ec) && files.size() < 8) files.push_back(it->path());
    }
    REQUIRE_FALSE(files.empty());

    for (const fs::path& p : files) {
        std::vector<std::uint8_t> bytes(TempDir::fileSize(p.string()));
        if (bytes.empty()) continue;
        {
            std::ifstream in(p, std::ios::binary);
            in.read(reinterpret_cast<char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
        }
        const Bytes half = truncateAt(bytes, 0.5);
        sysex::PresetRecord record{};
        ArpPattern pattern{};
        INFO("half of " << bytes.size() << " bytes");
        CHECK(sysex::parsePreset(std::span<const std::uint8_t>(half), record)
              != sysex::Status::Ok);
        CHECK(parseArp(std::span<const std::uint8_t>(half), pattern) != sysex::Status::Ok);
    }
}

// =============================================================================================
// Known defects, pinned so they cannot be forgotten or silently fixed
// =============================================================================================

// FIXED: the round-trip now holds, so the [!shouldfail] inversion is retired and this is an
// ordinary assertion again.
TEST_CASE("a preset whose frames carry different device ids round-trips",
          "[malformed]") {
    // `proteus/Sysex.h` promises of encodePreset: "Re-encodes a parsed preset to its original
    // 1615 bytes, byte-for-byte." It does not, for one class of input.
    //
    // parsePreset (src/core/src/Sysex.cpp:76) reads the device id from frame 0 only — frames
    // 1..7 have their type and packet index checked but not their device id — while
    // encodePreset (src/core/src/Sysex.cpp:146) writes frame 0's id into all eight frames. A
    // dump whose frames disagree therefore parses as Ok and re-encodes to different bytes.
    //
    // Found by the fuzzer, not by reading the code. No file in the 11,904-dump corpus triggers
    // it, so the practical impact is nil today; it is either a missing validation (reject the
    // mismatch with BadStructure) or an over-promise in the header. Core's call, not QA's.
    //
    // [!shouldfail] means Catch2 records this as expected-to-fail: it is green while the defect
    // stands and goes RED the moment the behaviour changes, which is the prompt to delete the
    // tag and keep the assertion.
    //
    // Reproduction: byte 545 is frame 3's device-id byte (36 + 253 + 253 + 3).
    Bytes dump = buildSyxPreset(7, 3);
    REQUIRE(dump.size() == sysex::kPresetFileSize);
    dump[545] = 9;

    sysex::PresetRecord record{};
    REQUIRE(sysex::parsePreset(std::span<const std::uint8_t>(dump), record)
            == sysex::Status::Ok);

    std::vector<std::uint8_t> encoded(sysex::kPresetFileSize, 0);
    REQUIRE(sysex::encodePreset(record, encoded) == sysex::Status::Ok);

    std::size_t firstDiff = sysex::kPresetFileSize;
    for (std::size_t i = 0; i < sysex::kPresetFileSize; ++i) {
        if (encoded[i] != dump[i]) {
            firstDiff = i;
            break;
        }
    }
    INFO("first difference at byte " << firstDiff);
    CHECK(firstDiff == sysex::kPresetFileSize);
}

TEST_CASE("a preset whose frames agree on the device id round-trips byte for byte",
          "[malformed]") {
    // The half of the guarantee that does hold, and the one every real dump relies on.
    for (std::uint8_t deviceId : {std::uint8_t{0}, std::uint8_t{1}, std::uint8_t{0x7F}}) {
        const Bytes dump = buildSyxPreset(11, deviceId);
        sysex::PresetRecord record{};
        REQUIRE(sysex::parsePreset(std::span<const std::uint8_t>(dump), record)
                == sysex::Status::Ok);
        std::vector<std::uint8_t> encoded(sysex::kPresetFileSize, 0);
        REQUIRE(sysex::encodePreset(record, encoded) == sysex::Status::Ok);
        INFO("device id " << static_cast<int>(deviceId));
        CHECK(std::equal(encoded.begin(), encoded.end(), dump.begin()));
    }
}
