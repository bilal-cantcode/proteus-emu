// E-MU bank reader tests.
//
// These run against the user's real banks via the PROTEUS_TEST_BANKS compile definition:
//
//   cmake -B build -DPROTEUS_BUILD_PLUGIN=OFF -DCMAKE_BUILD_TYPE=Release \
//         -DPROTEUS_TEST_BANKS=/path/to/banks/exb
//
// Without it they skip, because CI has no banks and must not fail for that. Skipping is
// reported loudly rather than silently passing.
//
// Every number asserted below was read off the real corpus first, then pinned here. A
// mis-parse of this format is invisible until a count is nailed down: a reader that
// special-cases the one-sample-per-file layout returns 1 sample for Beat Garden instead
// of 767 and reports no error at all.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "proteus/Bank.h"
#include "proteus/Chunk.h"
#include "proteus/SamplePool.h"

using namespace proteus;
namespace fs = std::filesystem;

namespace {

// PROTEUS_TEST_BANKS is shared with the .syx reader's tests. The documented convention
// (docs/04) is that it names the banks/ ROOT, which holds exb/ and syx/ — but it was also
// briefed as banks/exb, so accept either and resolve our own subdirectory from it. A suite
// that silently finds nothing looks identical to a suite that passes.
#ifdef PROTEUS_TEST_BANKS
const std::string kBanksDir = [] {
    std::error_code ec;
    const std::filesystem::path given{PROTEUS_TEST_BANKS};
    // given may already be the exb dir, or the root holding it.
    for (const std::filesystem::path& c : {given, given / "exb", given.parent_path() / "exb"})
        if (!c.empty() && std::filesystem::is_directory(c / "Xtreme Lead-1", ec))
            return c.string();
    return given.string();
}();
const bool kHaveBanks = !kBanksDir.empty();
#else
constexpr bool kHaveBanks = false;
const std::string kBanksDir;
#endif

// ---------------------------------------------------------------------------------
// A note on the golden numbers below
// ---------------------------------------------------------------------------------
// Two kinds of constant appear in this file and they age differently.
//
// DECLARED counts (goldenCensus, 12,508, the preset/layer/zone totals, the dangling ids)
// come from the .exb files alone. They are stable: every .exb in this corpus is complete.
//
// RESOLVED counts -- the 4,640 EXLZ trailers, the 399 split-stereo samples, the loop
// tallies, the frame totals and the PCM checksum -- are measured over the samples the pool
// actually yields. They move whenever the set of readable pool files changes: a bank added
// or removed, or files appearing that were not there before. If that happens, re-measure
// against the new pool rather than relaxing an assertion: a loose number here is how a
// mis-parse gets through.
//
// *** These RESOLVED numbers moved once already, and this is the record of it. ***
//
// Mo'Phatt and Orbit-3 ship 45 and 156 pool files whose FILENAMES were renumbered
// sequentially (SL001 upward) instead of carrying the sample ids their .exb asks for. The
// files were read as missing, so this suite used to assert 12,307 resolved, 4,630 trailers
// and 199 split-stereo samples, and recorded that 201 files "cannot be inspected". They
// could: every one of them carries the sample's NAME, and the loader now matches on it (see
// SamplePool.h). Nothing in the corpus changed -- only the reader did.
//
// Two of those numbers are worth keeping in view, because they are the reason to believe
// the 201 recovered samples are the right ones. The brief this suite was built from, drawn
// from a source outside this corpus, quoted 399 split-stereo samples and 4,640 EXLZ
// trailers. Measured over the incomplete pool they came to 199 and 4,630. With the 201
// recovered they come to exactly 399 and 4,640 -- MARK agreeing with the computed loop on
// all 4,640. A wrong id-to-file pairing would have resolved 201 samples and closed neither.
// ---------------------------------------------------------------------------------

/// Per-bank golden census: directory name -> number of samples the bank DECLARES in its
/// table of contents. 12,508 across the 17 banks.
const std::map<std::string, std::size_t>& goldenCensus() {
    static const std::map<std::string, std::size_t> table = {
        {"AstroTones", 4},
        {"Beat Garden", 767},
        {"Mo'Phatt", 1283},
        {"Orbit 8080", 550},
        {"Orbit-3", 1298},
        {"PROcussion", 191},
        {"PX-7", 702},
        {"Planet Earth", 748},
        {"Planet Phatt", 516},
        {"Proteus 3", 171},
        {"Proteus X Composer v2.0.1", 1899},
        {"SP-1200", 334},
        {"Synth Mania", 311},
        {"Techno Synth Construction Yard", 574},
        {"Vintage Keys", 727},
        {"Vintage Pro", 1061},
        {"Xtreme Lead-1", 1372},
    };
    return table;
}

/// Samples whose <stem>SL<id>.ebl is absent and that resolve through an unclaimed pool file
/// carrying the same name. These two banks renumbered their pool filenames; nothing is
/// missing from either. Every other bank must be 0 here AND must never list its pool
/// directory at all -- see the "complete banks" case below.
const std::map<std::string, std::size_t>& goldenRecovered() {
    static const std::map<std::string, std::size_t> table = {
        {"Mo'Phatt", 45},
        {"Orbit-3", 156},
    };
    return table;
}

/// Zones pointing at sample ids the bank never declared. Normal data.
const std::map<std::string, std::set<std::uint16_t>>& goldenDangling() {
    static const std::map<std::string, std::set<std::uint16_t>> table = {
        {"SP-1200", {335, 336, 337, 338}},
        {"Mo'Phatt", {371}},
        {"Proteus X Composer v2.0.1", {1997}},
    };
    return table;
}

/// The .exb inside a bank directory. Filenames do not always match the directory
/// (Techno Synth Construction Yard ships TSCY.exb), so it is discovered, not derived.
std::string findExb(const std::string& bankDir) {
    std::error_code ec;
    for (const auto& item : fs::directory_iterator(bankDir, ec)) {
        if (!ec && item.is_regular_file(ec) && item.path().extension() == ".exb") {
            return item.path().string();
        }
    }
    return {};
}

std::vector<std::string> bankDirectories() {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& item : fs::directory_iterator(kBanksDir, ec)) {
        if (ec) break;
        if (item.is_directory(ec) && !findExb(item.path().string()).empty()) {
            out.push_back(item.path().filename().string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool banksAvailable() {
    if (!kHaveBanks) return false;
    std::error_code ec;
    return fs::is_directory(kBanksDir, ec);
}

/// Loads every bank once and caches them: 17 banks, 12,307 mappings. Rebuilding that per
/// test case would dominate the run.
const std::vector<std::unique_ptr<Bank>>& allBanks() {
    static std::vector<std::unique_ptr<Bank>> banks = [] {
        std::vector<std::unique_ptr<Bank>> loaded;
        if (!banksAvailable()) return loaded;
        for (const std::string& dir : bankDirectories()) {
            const std::string exb = findExb(kBanksDir + "/" + dir);
            auto bank = std::make_unique<Bank>();
            std::string error;
            if (bank->load(exb, error)) {
                loaded.push_back(std::move(bank));
            } else {
                UNSCOPED_INFO("failed to load " << exb << ": " << error);
            }
        }
        return loaded;
    }();
    return banks;
}

const Bank* bankByDirectory(const std::string& dirName) {
    const std::string exb = findExb(kBanksDir + "/" + dirName);
    if (exb.empty()) return nullptr;
    for (const auto& bank : allBanks()) {
        if (bank->path() == exb) return bank.get();
    }
    return nullptr;
}

/// Where truncated fixtures are built. Never under banks/: that directory is the user's
/// data and is gitignored for a reason.
fs::path scratchDir() {
    const char* fromEnv = std::getenv("PROTEUS_TEST_SCRATCH");
    fs::path base = (fromEnv != nullptr && *fromEnv != '\0')
                        ? fs::path(fromEnv)
                        : fs::temp_directory_path();
    const fs::path dir = base / "proteus-bank-fixtures";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

/// Copies the first `fraction` of `source` to a new file and returns its path.
/// Empty on failure.
std::string truncatedCopy(const std::string& source, double fraction, const std::string& as) {
    std::error_code ec;
    const auto total = fs::file_size(source, ec);
    if (ec || total == 0) return {};
    const auto keep = static_cast<std::streamsize>(static_cast<double>(total) * fraction);
    if (keep <= 0) return {};

    std::ifstream in(source, std::ios::binary);
    if (!in) return {};
    const fs::path out = scratchDir() / as;
    std::ofstream dst(out, std::ios::binary | std::ios::trunc);
    if (!dst) return {};

    std::vector<char> buffer(1 << 16);
    std::streamsize written = 0;
    while (written < keep && in) {
        const auto want = std::min<std::streamsize>(
            static_cast<std::streamsize>(buffer.size()), keep - written);
        in.read(buffer.data(), want);
        const auto got = in.gcount();
        if (got <= 0) break;
        dst.write(buffer.data(), got);
        written += got;
    }
    dst.close();
    return (written > 0) ? out.string() : std::string{};
}

/// Copies AstroTones -- 4 samples, 700 KB, ids 1, 2, 3 and 44 with known names -- into a
/// fresh scratch directory, so a fixture can rename and duplicate pool files freely. Empty
/// on failure. Never touches banks/.
fs::path stageAstroTones(const std::string& as) {
    const std::string source = findExb(kBanksDir + "/AstroTones");
    if (source.empty()) return {};

    const fs::path staged = scratchDir() / as;
    std::error_code ec;
    fs::remove_all(staged, ec);
    fs::create_directories(staged / "SamplePool", ec);
    if (ec) return {};

    fs::copy_file(source, staged / "AstroTones.exb", fs::copy_options::overwrite_existing, ec);
    if (ec) return {};

    const fs::path from = fs::path(kBanksDir) / "AstroTones" / "SamplePool";
    for (const auto& item : fs::directory_iterator(from, ec)) {
        fs::copy_file(item.path(), staged / "SamplePool" / item.path().filename(),
                      fs::copy_options::overwrite_existing, ec);
        if (ec) return {};
    }
    return staged;
}

}  // namespace

// ===========================================================================
// Primitives -- these need no banks and always run
// ===========================================================================

TEST_CASE("FourCC round-trips", "[chunk]") {
    REQUIRE(toString(tags::FORM) == "FORM");
    REQUIRE(toString(tags::E5B0) == "E5B0");
    REQUIRE(toString(tags::TWL) == "TWL ");
    REQUIRE(makeFourCC('T', 'O', 'C', '2') == tags::TOC2);
}

TEST_CASE("ByteView bounds checks cannot be tricked into reading out of range", "[chunk]") {
    const std::uint8_t bytes[8] = {0x01, 0x02, 0x03, 0x04, 0xFF, 0xFE, 0xFD, 0xFC};
    const ByteView view(bytes, sizeof(bytes));

    std::uint32_t be = 0, le = 0;
    REQUIRE(view.readBE32(0, be));
    REQUIRE(be == 0x01020304u);
    REQUIRE(view.readLE32(0, le));
    REQUIRE(le == 0x04030201u);

    REQUIRE(view.readBE32(4, be));
    REQUIRE_FALSE(view.readBE32(5, be));
    REQUIRE_FALSE(view.readU8(8, reinterpret_cast<std::uint8_t&>(be)));

    SECTION("offset + length overflow must not wrap into a false positive") {
        REQUIRE_FALSE(view.contains(static_cast<std::size_t>(-1), 4));
        REQUIRE_FALSE(view.contains(4, static_cast<std::size_t>(-1)));
        REQUIRE(view.pointer(static_cast<std::size_t>(-4), 4) == nullptr);
    }
}

TEST_CASE("ChunkWalker rejects a chunk that leaves its range", "[chunk]") {
    // tag "ABCD", size 0x7FFFFFFF -- a size field far larger than the buffer.
    std::vector<std::uint8_t> bytes = {'A', 'B', 'C', 'D', 0x7F, 0xFF, 0xFF, 0xFF, 0x00};
    const ByteView view(bytes.data(), bytes.size());

    ChunkWalker walker(view, 0, bytes.size());
    Chunk chunk{};
    REQUIRE_FALSE(walker.next(chunk));
    REQUIRE(walker.failed());
    REQUIRE_FALSE(walker.landedExactly());
    REQUIRE_FALSE(walker.error().empty());
}

TEST_CASE("ChunkWalker reports a stream that does not end on a boundary", "[chunk]") {
    // One valid 0-byte chunk, then 3 bytes of slack: not a clean end.
    std::vector<std::uint8_t> bytes = {'A', 'B', 'C', 'D', 0, 0, 0, 0, 1, 2, 3};
    const ByteView view(bytes.data(), bytes.size());

    ChunkWalker walker(view, 0, bytes.size());
    Chunk chunk{};
    REQUIRE(walker.next(chunk));
    REQUIRE(chunk.size == 0);
    REQUIRE(chunk.payload() == 8);
    REQUIRE(chunk.body() == 10);
    REQUIRE_FALSE(walker.next(chunk));
    REQUIRE(walker.failed());
}

TEST_CASE("readFormHeader rejects a header that disagrees with the file size", "[chunk]") {
    std::vector<std::uint8_t> bytes(32, 0);
    bytes[0] = 'F'; bytes[1] = 'O'; bytes[2] = 'R'; bytes[3] = 'M';
    bytes[4] = 0; bytes[5] = 0; bytes[6] = 0; bytes[7] = 99;  // formSize 99 != 32 - 8
    bytes[8] = 'E'; bytes[9] = '5'; bytes[10] = 'B'; bytes[11] = '0';

    FormHeader header{};
    std::string error;
    REQUIRE_FALSE(readFormHeader(ByteView(bytes.data(), bytes.size()), "fake", header, error));
    REQUIRE(error.find("truncated or corrupt") != std::string::npos);

    SECTION("and a correct one is accepted") {
        bytes[7] = 24;  // 24 + 8 == 32
        REQUIRE(readFormHeader(ByteView(bytes.data(), bytes.size()), "fake", header, error));
        REQUIRE(header.formType == tags::E5B0);
        REQUIRE(header.streamBegin == 12);
        REQUIRE(header.streamEnd == 32);
    }
}

TEST_CASE("a missing file is a distinguishable status, not a crash", "[chunk]") {
    MappedFile file;
    std::string error;
    REQUIRE(file.open("/definitely/not/a/real/path/nope.ebl", error)
            == MappedFile::Status::NotFound);
    REQUIRE_FALSE(file.isOpen());
    REQUIRE_FALSE(error.empty());
}

TEST_CASE("SamplePool builds the right pool paths", "[pool]") {
    // Zero-padded to three digits, but never truncated past that.
    REQUIRE(SamplePool::pathFor("/p", "Bank", 1, PoolLayout::OnePerFile) == "/p/BankSL001.ebl");
    REQUIRE(SamplePool::pathFor("/p", "Bank", 44, PoolLayout::OnePerFile) == "/p/BankSL044.ebl");
    REQUIRE(SamplePool::pathFor("/p", "Bank", 998, PoolLayout::OnePerFile) == "/p/BankSL998.ebl");
    REQUIRE(SamplePool::pathFor("/p", "Bank", 1000, PoolLayout::OnePerFile)
            == "/p/BankSL1000.ebl");
    REQUIRE(SamplePool::pathFor("/p", "Bank", 2523, PoolLayout::OnePerFile)
            == "/p/BankSL2523.ebl");
    REQUIRE(SamplePool::pathFor("/p", "Bank", 7, PoolLayout::Monolithic) == "/p/Bank.ebl");
}

TEST_CASE("Bank derives stem and pool directory from the .exb path", "[bank]") {
    REQUIRE(Bank::stemFor("/a/b/Techno Synth Construction Yard/TSCY.exb") == "TSCY");
    REQUIRE(Bank::poolDirFor("/a/b/TSCY/TSCY.exb") == "/a/b/TSCY/SamplePool");
    REQUIRE(Bank::stemFor("Mo'Phatt.exb") == "Mo'Phatt");
}

// ===========================================================================
// The real corpus
// ===========================================================================

TEST_CASE("the real banks are present", "[banks]") {
    if (!kHaveBanks) {
        WARN("PROTEUS_TEST_BANKS is not defined: every corpus test is skipped. "
             "Configure with -DPROTEUS_TEST_BANKS=<path to banks/exb> to run them.");
        SUCCEED("skipped, no banks configured");
        return;
    }
    if (!banksAvailable()) {
        WARN("PROTEUS_TEST_BANKS points at " << kBanksDir
             << ", which is not a directory: corpus tests are skipped.");
        SUCCEED("skipped, banks directory missing");
        return;
    }
    INFO("banks directory: " << kBanksDir);
    REQUIRE(bankDirectories().size() == goldenCensus().size());
    REQUIRE(allBanks().size() == goldenCensus().size());
}

TEST_CASE("every bank loads and matches its golden sample census", "[banks][census]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    REQUIRE(allBanks().size() == goldenCensus().size());

    std::size_t grandTotal = 0;
    for (const auto& [dirName, expected] : goldenCensus()) {
        INFO("bank: " << dirName);
        const Bank* bank = bankByDirectory(dirName);
        REQUIRE(bank != nullptr);
        REQUIRE(bank->isLoaded());

        // The census: what the bank's table of contents declares.
        CHECK(bank->declaredSampleCount() == expected);
        grandTotal += bank->declaredSampleCount();

        // Every declared sample resolves, in every bank. Nothing in this corpus is
        // unresolvable: the 201 that used to be counted missing are renumbered, not absent.
        CHECK(bank->pool().missing().empty());
        CHECK(bank->resolvedSampleCount() == expected);

        // Of those, the ones that came through the name fallback.
        const auto recoveredIt = goldenRecovered().find(dirName);
        const std::size_t expectedRecovered =
            (recoveredIt == goldenRecovered().end()) ? 0u : recoveredIt->second;
        CHECK(bank->pool().recoveredByName().size() == expectedRecovered);

        // A pool that is not laid out as its .exb says must say so, even though every
        // sample resolved. A clean census is not the same as a clean bank.
        if (expectedRecovered > 0) {
            CHECK_FALSE(bank->diagnostics().empty());
        }
    }
    CHECK(grandTotal == 12508);
}

TEST_CASE("Mo'Phatt and Orbit-3 recover their renumbered pool files by name",
          "[banks][census][recovery]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // The counts this whole change exists for. Before the name fallback these two came up
    // 45 and 156 short and reported those samples as missing files.
    struct Expected {
        const char* dir;
        std::size_t declared;
        std::size_t recovered;
    };
    for (const Expected& e : {Expected{"Mo'Phatt", 1283, 45}, Expected{"Orbit-3", 1298, 156}}) {
        INFO("bank: " << e.dir);
        const Bank* bank = bankByDirectory(e.dir);
        REQUIRE(bank != nullptr);
        REQUIRE(bank->isLoaded());
        REQUIRE(bank->layout() == PoolLayout::OnePerFile);

        CHECK(bank->declaredSampleCount() == e.declared);
        CHECK(bank->resolvedSampleCount() == e.declared);
        CHECK(bank->pool().missing().empty());
        CHECK(bank->pool().recoveredByName().size() == e.recovered);

        // The scan happened, and it considered exactly the orphans: these pools hold one
        // file per declared sample, so the number of unclaimed files equals the number of
        // ids whose own filename is absent.
        CHECK(bank->pool().nameIndexBuilt());
        CHECK(bank->pool().nameIndexSize() == e.recovered);

        // And it is reported rather than quietly papered over.
        bool mentioned = false;
        for (const std::string& line : bank->diagnostics()) {
            if (line.find("renumbered") != std::string::npos) mentioned = true;
        }
        CHECK(mentioned);
    }

    // The two the brief named, end to end: the .exb asks for an id, the file that answers
    // is named for a completely different number, and the name is what ties them together.
    const Bank* mophatt = bankByDirectory("Mo'Phatt");
    REQUIRE(mophatt != nullptr);
    const SamplePool::Entry* clap = mophatt->pool().findEntry(1742);
    REQUIRE(clap != nullptr);
    CHECK(clap->name == "Clap Group");
    CHECK_FALSE(fs::exists(fs::path(kBanksDir) / "Mo'Phatt" / "SamplePool"
                           / "Mo'PhattSL1742.ebl"));
    CHECK(fs::exists(fs::path(kBanksDir) / "Mo'Phatt" / "SamplePool" / "Mo'PhattSL001.ebl"));

    const Bank* orbit = bankByDirectory("Orbit-3");
    REQUIRE(orbit != nullptr);
    const SamplePool::Entry* snare = orbit->pool().findEntry(1362);
    REQUIRE(snare != nullptr);
    CHECK(snare->name == "808 SNR1STERE");
    CHECK_FALSE(fs::exists(fs::path(kBanksDir) / "Orbit-3" / "SamplePool"
                           / "Orbit-3SL1362.ebl"));
}

TEST_CASE("recovered samples decode to real audio, not merely to a pointer",
          "[banks][recovery][samples]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // Resolving 201 extra samples proves nothing on its own -- a wrong pairing resolves just
    // as many. This is the check that they decode: sane extents, a believable rate, loops
    // inside the buffer, a name that matches the id's own TOC entry, and audio with actual
    // level in it. Every one of the 201 is checked, not a sample of them.
    //
    // Measured independently (a separate decoder, over the same 201 files): all are header
    // version 2 with data start 188, 200 of the 201 are split stereo, none is all-zero, the
    // quietest peaks at 12,902 of 32,768 and the median is at full scale. If an id had been
    // paired with the wrong file the extents would still be sane -- but the name check below
    // would fail, and so would the corpus-wide MARK and checksum cases.
    std::size_t checked = 0, stereo = 0, looped = 0;
    int quietestPeak = 32767;

    for (const char* dirName : {"Mo'Phatt", "Orbit-3"}) {
        const Bank* bank = bankByDirectory(dirName);
        REQUIRE(bank != nullptr);

        // The .exb's own names, to check the pairing against its source rather than against
        // the entry the loader built from the same bytes.
        MappedFile file;
        std::string error;
        REQUIRE(file.open(bank->path(), error) == MappedFile::Status::Ok);
        Container container;
        REQUIRE(readContainer(file.view(), bank->path(), container, error));
        std::map<std::uint16_t, std::string> tocNames;
        for (const TocEntry& entry : container.toc) {
            if (entry.tag == tags::E5SL || entry.tag == tags::EXSL) {
                tocNames[entry.index] = entry.name;
            }
        }

        for (const SamplePool::RecoveredSample& rec : bank->pool().recoveredByName()) {
            INFO(dirName << " id " << rec.id << " \"" << rec.name << "\" from " << rec.path);
            ++checked;

            // The file it came from is not the file its id names.
            CHECK(rec.path != SamplePool::pathFor(Bank::poolDirFor(bank->path()), bank->name(),
                                                  rec.id, PoolLayout::OnePerFile));

            // The pairing agrees with the .exb, exactly.
            const auto tocIt = tocNames.find(rec.id);
            REQUIRE(tocIt != tocNames.end());
            CHECK(tocIt->second == rec.name);

            const SamplePool::Entry* sample = bank->pool().findEntry(rec.id);
            REQUIRE(sample != nullptr);
            CHECK(sample->id == rec.id);
            CHECK(sample->name == rec.name);

            // Decoded extents, held to exactly the bar every other sample is held to.
            const SampleRef& ref = sample->ref;
            REQUIRE(ref.valid());
            CHECK(ref.frames > 0);
            CHECK(ref.sampleRate >= 2001);
            CHECK(ref.sampleRate <= 192000);
            REQUIRE(ref.data[0] != nullptr);
            REQUIRE(ref.data[1] != nullptr);
            if (ref.channels == 2) {
                ++stereo;
                CHECK(ref.data[1] != ref.data[0]);
            } else {
                CHECK(ref.data[1] == ref.data[0]);
            }
            if (ref.loopEnabled) {
                ++looped;
                CHECK(ref.loopStart < ref.loopEnd);
                CHECK(ref.loopEnd <= ref.frames);
            } else {
                CHECK(ref.loopStart == 0);
                CHECK(ref.loopEnd == 0);
            }

            // And it is audio. A mis-paired or mis-offset read lands on padding or on
            // header bytes, which is near-silent or wildly discontinuous; this is neither.
            int peak = 0;
            std::int64_t energy = 0;
            for (std::uint8_t c = 0; c < ref.channels; ++c) {
                for (std::uint32_t i = 0; i < ref.frames; ++i) {
                    const int v = std::abs(static_cast<int>(ref.data[c][i]));
                    peak = std::max(peak, v);
                    energy += v;
                }
            }
            quietestPeak = std::min(quietestPeak, peak);
            CHECK(peak > 1000);
            CHECK(energy > 0);
        }
    }

    INFO("quietest recovered peak: " << quietestPeak);
    CHECK(checked == 201);
    CHECK(stereo == 200);   // 200 of the 201 are split stereo; one Orbit-3 sample is mono
    CHECK(looped == 10);    // and 10 carry a real loop -- see the MARK case
    CHECK(quietestPeak > 10000);
}

TEST_CASE("the 15 complete banks never list their pool directory",
          "[banks][census][recovery]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // The fallback must cost a well-formed bank nothing. The index is built lazily, on the
    // first file that is actually absent, so a bank with no absent file must never have
    // scanned -- and this is the assertion that says so rather than trusting the comment.
    std::size_t clean = 0;
    for (const auto& bank : allBanks()) {
        const std::string dir = fs::path(bank->path()).parent_path().filename().string();
        if (goldenRecovered().count(dir) != 0) continue;
        INFO("bank: " << dir);
        ++clean;
        CHECK_FALSE(bank->pool().nameIndexBuilt());
        CHECK(bank->pool().nameIndexSize() == 0);
        CHECK(bank->pool().recoveredByName().empty());
        CHECK(bank->pool().missing().empty());
        CHECK(bank->resolvedSampleCount() == bank->declaredSampleCount());
    }
    CHECK(clean == 15);
}

TEST_CASE("Beat Garden yields 767 samples from one monolithic .ebl, not 1",
          "[banks][monolith]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // The single assertion that catches the monolith bug. A reader that parses one FORM,
    // reads one sample's headers and stops returns 1 here and reports no error.
    const Bank* bank = bankByDirectory("Beat Garden");
    REQUIRE(bank != nullptr);
    REQUIRE(bank->layout() == PoolLayout::Monolithic);
    REQUIRE(bank->declaredSampleCount() == 767);
    REQUIRE(bank->resolvedSampleCount() == 767);
    REQUIRE(bank->pool().missing().empty());

    // One mapping, not 767 files on disk.
    REQUIRE(fs::exists(fs::path(kBanksDir) / "Beat Garden" / "SamplePool" / "Beat Garden.ebl"));

    const Bank* tscy = bankByDirectory("Techno Synth Construction Yard");
    REQUIRE(tscy != nullptr);
    REQUIRE(tscy->layout() == PoolLayout::Monolithic);
    REQUIRE(tscy->resolvedSampleCount() == 574);

    // Both monolithic banks are the ones carrying the optional INFO chunk before TOC2.
    CHECK(bank->hasInfoChunk());
    CHECK(tscy->hasInfoChunk());
    CHECK_FALSE(bankByDirectory("Xtreme Lead-1")->hasInfoChunk());
}

TEST_CASE("the split layout resolves one sample per numbered file", "[banks][split]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    const Bank* bank = bankByDirectory("Xtreme Lead-1");
    REQUIRE(bank != nullptr);
    REQUIRE(bank->layout() == PoolLayout::OnePerFile);
    REQUIRE(bank->declaredSampleCount() == 1372);
    REQUIRE(bank->resolvedSampleCount() == 1372);

    // Ids run well past 999, so the three-digit padding must be a minimum, not a width.
    const auto& ids = bank->declaredSampleIds();
    CHECK(*std::max_element(ids.begin(), ids.end()) > 999);
}

TEST_CASE("TOC name equals body name for all 12,508 samples", "[banks][names]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    std::size_t compared = 0, mismatched = 0, declared = 0;
    for (const auto& bank : allBanks()) {
        declared += bank->declaredSampleCount();

        // Rebuild the .exb side of the comparison from the container itself.
        MappedFile file;
        std::string error;
        REQUIRE(file.open(bank->path(), error) == MappedFile::Status::Ok);
        Container container;
        REQUIRE(readContainer(file.view(), bank->path(), container, error));

        for (const TocEntry& entry : container.toc) {
            if (entry.tag != tags::E5SL && entry.tag != tags::EXSL) continue;
            const SamplePool::Entry* sample = bank->pool().findEntry(entry.index);
            if (sample == nullptr) continue;  // genuinely missing file; counted elsewhere
            ++compared;
            if (sample->name != entry.name) {
                ++mismatched;
                UNSCOPED_INFO("name mismatch in " << bank->name() << " id " << entry.index
                              << ": TOC \"" << entry.name << "\" vs body \""
                              << sample->name << "\"");
            }
        }
    }
    CHECK(declared == 12508);
    // All 12,508, not 12,307: the 201 renumbered files resolve by name, and this case is
    // what proves the pairing is right. Their body names must equal the TOC name of the id
    // they were matched to -- which is the very thing the match was made on, so a wrong
    // pairing shows up here as a mismatch rather than as a missing comparison.
    CHECK(compared == 12508);
    CHECK(mismatched == 0);
}

TEST_CASE("MARK in the EXLZ trailer agrees with the computed loop, 4,630 times",
          "[banks][loop][mark]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // The trailer is an independent record of the loop written by the same tool that wrote
    // the header. If the frame arithmetic -- or the two-byte payload base it rests on --
    // were wrong, every one of these would disagree.
    std::size_t withTrailer = 0, agree = 0, disagree = 0;
    for (const auto& bank : allBanks()) {
        for (const SamplePool::Entry& sample : bank->pool().entries()) {
            if (!sample.hasTrailer) continue;
            ++withTrailer;
            if (sample.markLoopStart == sample.ref.loopStart
                && sample.markLoopEnd == sample.ref.loopEnd) {
                ++agree;
            } else {
                ++disagree;
                UNSCOPED_INFO("MARK disagrees in " << bank->name() << " \"" << sample.name
                              << "\": header says [" << sample.ref.loopStart << ", "
                              << sample.ref.loopEnd << ") but MARK says ["
                              << sample.markLoopStart << ", " << sample.markLoopEnd << ")");
            }
        }
    }
    // 4,640 -- the figure the external brief quoted, reached only once the 201 renumbered
    // files are read. 10 of them carry a trailer, and MARK agrees on all 10.
    CHECK(withTrailer == 4640);
    CHECK(disagree == 0);
    CHECK(agree == withTrailer);
}

TEST_CASE("Xtreme Lead-1 \"Sine A2\" decodes to a 220 Hz single cycle",
          "[banks][loop][sample]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    const Bank* bank = bankByDirectory("Xtreme Lead-1");
    REQUIRE(bank != nullptr);
    const SamplePool::Entry* sample = bank->pool().findEntry(2523);
    REQUIRE(sample != nullptr);

    CHECK(sample->name == "Sine A2");
    CHECK(sample->ref.frames == 174);
    CHECK(sample->ref.sampleRate == 22001);
    CHECK(sample->ref.channels == 1);
    CHECK(sample->ref.loopEnabled);
    CHECK(sample->ref.loopStart == 69);
    CHECK(sample->ref.loopEnd == 169);

    // The loop should be exactly one cycle of A3 (220 Hz). Off-by-one anywhere in the
    // frame arithmetic moves this by over 2 Hz, so it is a tight check on the formulas.
    const double loopFrames = static_cast<double>(sample->ref.loopEnd - sample->ref.loopStart);
    const double pitch = static_cast<double>(sample->ref.sampleRate) / loopFrames;
    INFO("loop length " << loopFrames << " frames at " << sample->ref.sampleRate
         << " Hz -> " << pitch << " Hz");
    CHECK(std::abs(pitch - 220.0) < 0.5);

    // A clean single-cycle loop joins without a step. Both ends are in range: loopEnd is
    // 169 and the sample is 174 frames, so reading the join point is safe.
    REQUIRE(sample->ref.loopEnd < sample->ref.frames);
    const std::int16_t atStart = sample->ref.data[0][sample->ref.loopStart];
    const std::int16_t atEnd = sample->ref.data[0][sample->ref.loopEnd];
    INFO("loop join: " << atStart << " -> " << atEnd);
    CHECK(std::abs(static_cast<int>(atStart) - static_cast<int>(atEnd)) < 64);

    // Mono samples address one buffer through both channel pointers, so a voice needs no
    // mono/stereo branch in its inner loop.
    CHECK(sample->ref.data[1] == sample->ref.data[0]);
}

TEST_CASE("AstroTones \"AstroSound 1 C\" is genuine split stereo", "[banks][stereo]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    const Bank* bank = bankByDirectory("AstroTones");
    REQUIRE(bank != nullptr);
    REQUIRE(bank->declaredSampleCount() == 4);

    const SamplePool::Entry* sample = bank->findSampleByName("AstroSound 1 C");
    REQUIRE(sample != nullptr);
    CHECK(sample->channelCode == 3);
    CHECK(sample->ref.channels == 2);
    REQUIRE(sample->ref.frames > 0);
    REQUIRE(sample->ref.data[0] != nullptr);
    REQUIRE(sample->ref.data[1] != nullptr);
    REQUIRE(sample->ref.data[1] != sample->ref.data[0]);

    // Both channels carry audio, and they are not the same audio: that is what proves the
    // two blocks were paired as (start1,last1),(start2,last2) and not crosswise.
    int peakL = 0, peakR = 0;
    std::size_t differing = 0;
    for (std::uint32_t i = 0; i < sample->ref.frames; ++i) {
        const int l = std::abs(static_cast<int>(sample->ref.data[0][i]));
        const int r = std::abs(static_cast<int>(sample->ref.data[1][i]));
        peakL = std::max(peakL, l);
        peakR = std::max(peakR, r);
        if (sample->ref.data[0][i] != sample->ref.data[1][i]) ++differing;
    }
    INFO("frames " << sample->ref.frames << " peakL " << peakL << " peakR " << peakR
         << " differing " << differing);
    CHECK(peakL > 1000);
    CHECK(peakR > 1000);
    CHECK(differing > sample->ref.frames / 10);
}

TEST_CASE("split stereo channels always have equal frame counts", "[banks][stereo]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    std::size_t split = 0, monoShaped = 0, plainMono = 0;
    for (const auto& bank : allBanks()) {
        for (const SamplePool::Entry& sample : bank->pool().entries()) {
            switch (sample.channelCode) {
                case 3:
                    ++split;
                    REQUIRE(sample.ref.channels == 2);
                    REQUIRE(sample.ref.data[1] != sample.ref.data[0]);
                    break;
                case 2:
                    // Composer (136) and Vintage Pro (38). Shaped exactly like mono.
                    ++monoShaped;
                    CHECK(sample.ref.channels == 1);
                    break;
                default:
                    ++plainMono;
                    CHECK(sample.ref.channels == 1);
                    break;
            }
        }
    }
    INFO("split " << split << " code-2 " << monoShaped << " mono " << plainMono);
    // 399, the external brief's figure: 200 of the 201 recovered samples are split stereo,
    // which is why the incomplete pool came to 199.
    CHECK(split == 399);
    CHECK(monoShaped == 174);
    CHECK(split + monoShaped + plainMono == 12508);
}

TEST_CASE("PROcussion's placeholder headers still decode to playable mono samples",
          "[banks][procussion]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    const Bank* bank = bankByDirectory("PROcussion");
    REQUIRE(bank != nullptr);
    REQUIRE(bank->resolvedSampleCount() == 191);

    // Every one of them parks ch2 start at chunkSize - 2, and 141 of them park both loop
    // points at the data start. The general path handles both: channel code 1 means ch2 is
    // never read, and loopLast == loopStart already means "no loop".
    //
    // The other 50 have REAL loops. "Fall back to mono, no loop" -- the obvious reading of
    // this bank's placeholder headers -- would silently throw those away: "Real 808 Kick"
    // loops [4166, 4483) of 4503 frames, a tail loop that is plainly deliberate. The
    // placeholder is in the ch2 and (for 141 of them) the loop fields, not in the bank.
    std::size_t looped = 0, unlooped = 0;
    for (const SamplePool::Entry& sample : bank->pool().entries()) {
        INFO("PROcussion sample " << sample.id << " \"" << sample.name << "\"");
        CHECK(sample.ref.channels == 1);
        CHECK(sample.channelCode == 1);
        CHECK(sample.ref.frames > 0);
        CHECK(sample.ref.sampleRate > 0);
        REQUIRE(sample.ref.data[0] != nullptr);
        REQUIRE(sample.ref.data[1] == sample.ref.data[0]);

        if (sample.ref.loopEnabled) {
            ++looped;
            CHECK(sample.ref.loopEnd <= sample.ref.frames);
            CHECK(sample.ref.loopStart < sample.ref.loopEnd);
        } else {
            ++unlooped;
        }
    }
    CHECK(looped == 50);
    CHECK(unlooped == 141);

    const SamplePool::Entry* kick = bank->pool().findEntry(13);
    REQUIRE(kick != nullptr);
    CHECK(kick->name == "Real 808 Kick");
    CHECK(kick->ref.frames == 4503);
    CHECK(kick->ref.loopEnabled);
    CHECK(kick->ref.loopStart == 4166);
    CHECK(kick->ref.loopEnd == 4483);

    // None of them needed its loop forcibly disabled by the out-of-range clamp path.
    CHECK(bank->pool().disabledLoops().empty());
}

TEST_CASE("every sample in the corpus decodes to a sane extent", "[banks][samples]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    std::size_t total = 0, looped = 0;
    std::uint32_t minRate = 0xFFFFFFFFu, maxRate = 0;
    std::set<std::uint32_t> starts;
    std::set<std::uint16_t> versions;

    for (const auto& bank : allBanks()) {
        for (const SamplePool::Entry& sample : bank->pool().entries()) {
            ++total;
            REQUIRE(sample.ref.valid());
            REQUIRE(sample.ref.data[0] != nullptr);
            REQUIRE(sample.ref.data[1] != nullptr);
            REQUIRE(sample.ref.sampleRate > 0);
            minRate = std::min(minRate, sample.ref.sampleRate);
            maxRate = std::max(maxRate, sample.ref.sampleRate);
            starts.insert(sample.dataStart);
            versions.insert(sample.version);

            if (sample.ref.loopEnabled) {
                ++looped;
                // A loop that reaches past the buffer reads out of bounds every cycle.
                REQUIRE(sample.ref.loopEnd <= sample.ref.frames);
                REQUIRE(sample.ref.loopStart < sample.ref.loopEnd);
            } else {
                CHECK(sample.ref.loopStart == 0);
                CHECK(sample.ref.loopEnd == 0);
            }
        }
    }

    INFO("rates " << minRate << " .. " << maxRate << ", " << looped << " of " << total
         << " looped");
    CHECK(total == 12508);
    // 4,574 samples carry a disabled-loop sentinel: 4,433 park loopLast at loopStart - 2
    // and 141 (all of them PROcussion) park it exactly at loopStart. A further 36 pass the
    // sentinel test but name a loop that leaves the data; see the next test case.
    //
    // Of the 201 recovered by name, 191 carry the loopLast < loopStart sentinel and 10 have
    // a real loop, which is where 4,383 + 191 and 7,888 + 10 come from.
    CHECK(looped == 7934 - 36);
    CHECK(total - looped == 4574 + 36);
    CHECK(minRate == 2001);
    CHECK(maxRate == 192000);

    // Data start varies and must be read, never assumed.
    CHECK(starts == std::set<std::uint32_t>{182, 184, 188});
    CHECK(versions == std::set<std::uint16_t>{1, 2});
}

TEST_CASE("loops that leave the sample data are disabled, not followed",
          "[banks][loop][safety]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // 36 samples pass the loopLast > loopStart sentinel test but name a loop end past the
    // end of their own data: 35 in Proteus X Composer and 1 in TSCY. They are one-shot
    // percussion -- hats, snares, a triangle, a conga -- whose loop fields are leftovers.
    //
    // This is the one that ends a set. A reader that trusts loopLast reads up to 26,387
    // frames (52 KB) past the sample on every loop cycle: into the next sample inside a
    // monolith, and past the end of the mapping for a one-sample-per-file pool, where the
    // next page is unmapped and the read is a SIGBUS. It cannot be caught and it happens
    // mid-note. The loop is dropped and the sample plays as the one-shot it already is.
    //
    // None of the 36 carry an EXLZ trailer, so nothing in the file contradicts the call.
    std::map<std::string, std::size_t> perBank;
    std::size_t totalDisabled = 0;
    for (const auto& bank : allBanks()) {
        const std::size_t n = bank->pool().disabledLoops().size();
        if (n == 0) continue;
        perBank[bank->name()] = n;
        totalDisabled += n;

        for (std::uint16_t id : bank->pool().disabledLoops()) {
            const SamplePool::Entry* sample = bank->pool().findEntry(id);
            REQUIRE(sample != nullptr);
            INFO(bank->name() << " \"" << sample->name << "\"");
            // Dropped, not clamped to something that still reads out of bounds.
            CHECK_FALSE(sample->ref.loopEnabled);
            CHECK(sample->ref.loopStart == 0);
            CHECK(sample->ref.loopEnd == 0);
            CHECK(sample->ref.frames > 0);
            // And no trailer disagrees with that decision.
            CHECK_FALSE(sample->hasTrailer);
        }
    }

    CHECK(totalDisabled == 36);
    CHECK(perBank["Proteus X Composer v2.0.1"] == 35);
    CHECK(perBank["TSCY"] == 1);
    CHECK(perBank.size() == 2);

    // Every surviving loop in the corpus is inside its buffer. This is the invariant a
    // voice depends on and the only one that keeps the inner loop branch-free.
    for (const auto& bank : allBanks()) {
        for (const SamplePool::Entry& sample : bank->pool().entries()) {
            if (!sample.ref.loopEnabled) continue;
            REQUIRE(sample.ref.loopEnd <= sample.ref.frames);
            REQUIRE(sample.ref.loopStart < sample.ref.loopEnd);
        }
    }
}

TEST_CASE("every frame of every sample is actually readable", "[banks][samples][safety]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // Bounds checks prove the extents are consistent with the headers. This proves they are
    // consistent with the mapping: it touches all ~620 MB of sample data, both channels,
    // every frame. A block that reached past the end of its file would fault here instead
    // of on stage -- and nothing else in the suite would catch it, because a read a few
    // bytes past a mapping lands on the same page and neither ASan nor the header checks
    // can see it.
    std::uint64_t frameTotal = 0;   // sum of frames, counting a stereo sample once
    std::uint64_t samplesRead = 0;  // sum over channels, i.e. 16-bit words touched
    std::int64_t checksum = 0;
    std::size_t silent = 0;

    for (const auto& bank : allBanks()) {
        for (const SamplePool::Entry& sample : bank->pool().entries()) {
            const std::uint32_t frames = sample.ref.frames;
            REQUIRE(frames > 0);
            std::int64_t energy = 0;
            for (std::uint8_t c = 0; c < sample.ref.channels; ++c) {
                const std::int16_t* data = sample.ref.data[c];
                REQUIRE(data != nullptr);
                for (std::uint32_t i = 0; i < frames; ++i) {
                    energy += data[i];
                }
                samplesRead += frames;
            }
            frameTotal += frames;
            checksum += energy;
            if (energy == 0) ++silent;
        }
    }

    INFO("frames " << frameTotal << ", words read " << samplesRead << ", checksum "
         << checksum << ", all-zero samples " << silent);

    CHECK(frameTotal == 184765100u);
    CHECK(samplesRead == 192452083u);  // 399 split-stereo samples counted twice

    // The sum of every PCM word in the corpus. This number was produced by a separate,
    // independently written decoder and agrees exactly, which is what makes it worth
    // pinning: it says the data is read from the right offset, in the right byte order,
    // for the right length, for all 12,508 samples. A one-frame shift anywhere, or the
    // wrong payload base, changes it.
    //
    // It moved from 88,038,279 when the 201 renumbered files started resolving. The same
    // independent decoder was pointed at those 201 on their own and produced the delta
    // (-15,742,584, over 2,315,811 added frames) exactly, so the new total is a second
    // measurement and not this reader agreeing with itself.
    CHECK(checksum == 72295695);

    // Still nine, not 210: not one of the 201 recovered samples is all-zero. That is the
    // cheapest evidence that the name fallback found audio rather than padding.
    CHECK(silent == 9);
}

TEST_CASE("presets, layers and zones parse across the whole corpus", "[banks][presets]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    std::size_t presets = 0, layers = 0, zones = 0, silent = 0, resolved = 0;
    std::set<std::uint32_t> zoneVersions;

    for (const auto& bank : allBanks()) {
        presets += bank->presets().size();
        layers += bank->layers().size();
        zones += bank->zones().size();
        silent += bank->silentZoneCount();

        for (const Bank::Zone& zone : bank->zones()) {
            zoneVersions.insert(zone.version);
            // Ranges come from the sibling ETW chunks, not the zone header.
            CHECK(zone.keys.low <= zone.keys.high);
            CHECK(zone.velocity.low <= zone.velocity.high);
            CHECK(zone.keys.high <= 127);
            CHECK(zone.velocity.high <= 127);
            if (zone.sample != nullptr) {
                ++resolved;
                CHECK(zone.sample->id == zone.sampleId);
                CHECK(zone.sample->frames > 0);
            }
        }
    }

    INFO("presets " << presets << " layers " << layers << " zones " << zones);
    CHECK(presets == 7331);
    CHECK(layers == 104329);
    CHECK(zones == 235545);
    CHECK(silent == 44);          // sampleId 0, the "no sample" sentinel
    CHECK(zoneVersions == std::set<std::uint32_t>{1, 2});
    CHECK(resolved > 0);
}

TEST_CASE("dangling sample ids are data, not failures", "[banks][dangling]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    for (const auto& [dirName, expected] : goldenDangling()) {
        INFO("bank: " << dirName);
        const Bank* bank = bankByDirectory(dirName);
        REQUIRE(bank != nullptr);
        REQUIRE(bank->isLoaded());  // a dangling id never fails a load

        std::set<std::uint16_t> found;
        for (const Bank::DanglingReference& ref : bank->danglingReferences()) {
            found.insert(ref.sampleId);
        }
        CHECK(found == expected);
    }

    // And no other bank has any.
    for (const auto& bank : allBanks()) {
        const std::string dir = fs::path(bank->path()).parent_path().filename().string();
        if (goldenDangling().count(dir) != 0) continue;
        INFO("bank: " << dir);
        CHECK(bank->danglingReferences().empty());
    }
}

TEST_CASE("every zone's sample pointer is resolved once, at load", "[banks][zones]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // A resolved zone must point into its own bank's pool, so a voice holding the pointer
    // outlives nothing it does not control.
    const Bank* bank = bankByDirectory("Xtreme Lead-1");
    REQUIRE(bank != nullptr);

    std::size_t checked = 0;
    for (const Bank::Zone& zone : bank->zones()) {
        if (zone.sample == nullptr) continue;
        const SamplePool::Entry* entry = bank->pool().findEntry(zone.sampleId);
        REQUIRE(entry != nullptr);
        REQUIRE(zone.sample == &entry->ref);
        ++checked;
    }
    INFO("resolved zones checked: " << checked);
    CHECK(checked > 0);
}

TEST_CASE("bank load time is bounded", "[banks][timing]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // Doc 11 requires load time to be bounded and stated, not discovered on stage. Measured
    // on an M-series Mac: 0.3 ms (AstroTones, 4 samples) to 36.5 ms (Proteus X Composer,
    // 1,899 pool files mapped), 238 ms for all 17 banks. mmap is what keeps it there --
    // reading 620 MB of samples into the heap instead would make this seconds.
    //
    // The bound below is deliberately loose. It is here to catch an order-of-magnitude
    // regression -- someone replacing the mapping with a read, or re-opening a pool file
    // per zone -- not to measure the machine, so it will not flake on a busy CI box or a Pi.
    constexpr double kBudgetMs = 1000.0;

    double worst = 0.0;
    std::string worstBank;
    for (const std::string& dirName : bankDirectories()) {
        const std::string exb = findExb(kBanksDir + "/" + dirName);
        REQUIRE_FALSE(exb.empty());

        const auto started = std::chrono::steady_clock::now();
        Bank bank;
        std::string error;
        const bool ok = bank.load(exb, error);
        const auto finished = std::chrono::steady_clock::now();

        INFO("bank: " << dirName << " -- " << error);
        REQUIRE(ok);

        const double ms = std::chrono::duration<double, std::milli>(finished - started).count();
        if (ms > worst) {
            worst = ms;
            worstBank = dirName;
        }
    }

    INFO("slowest bank: " << worstBank << " at " << worst << " ms");
    CHECK(worst < kBudgetMs);
}

// ===========================================================================
// Corrupt and truncated fixtures -- built in the scratch dir, never under banks/
// ===========================================================================

TEST_CASE("a .exb truncated at 50% errors cleanly", "[banks][truncated]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    const std::string source = findExb(kBanksDir + "/AstroTones");
    REQUIRE_FALSE(source.empty());

    const std::string cut = truncatedCopy(source, 0.5, "truncated-AstroTones.exb");
    REQUIRE_FALSE(cut.empty());

    Bank bank;
    std::string error;
    REQUIRE_FALSE(bank.load(cut, error));
    INFO("error: " << error);
    CHECK_FALSE(error.empty());

    // Not a partial load: nothing is left behind for a caller to walk into.
    CHECK_FALSE(bank.isLoaded());
    CHECK(bank.presets().empty());
    CHECK(bank.zones().empty());
    CHECK(bank.declaredSampleCount() == 0);
    CHECK(bank.resolvedSampleCount() == 0);

    std::error_code ec;
    fs::remove(cut, ec);
}

TEST_CASE("a split .ebl truncated at 50% errors cleanly", "[banks][truncated]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // Stage a whole AstroTones bank in scratch, then cut one pool file in half. The bank
    // itself is intact, so this isolates the .ebl reader.
    const fs::path staged = scratchDir() / "split-fixture";
    std::error_code ec;
    fs::remove_all(staged, ec);
    fs::create_directories(staged / "SamplePool", ec);

    const std::string source = findExb(kBanksDir + "/AstroTones");
    REQUIRE_FALSE(source.empty());
    fs::copy_file(source, staged / "AstroTones.exb",
                  fs::copy_options::overwrite_existing, ec);
    REQUIRE_FALSE(ec);

    const fs::path poolSource = fs::path(kBanksDir) / "AstroTones" / "SamplePool";
    for (const auto& item : fs::directory_iterator(poolSource, ec)) {
        fs::copy_file(item.path(), staged / "SamplePool" / item.path().filename(),
                      fs::copy_options::overwrite_existing, ec);
    }
    REQUIRE_FALSE(ec);

    SECTION("intact, the staged copy loads") {
        Bank bank;
        std::string error;
        INFO("error: " << error);
        REQUIRE(bank.load((staged / "AstroTones.exb").string(), error));
        CHECK(bank.resolvedSampleCount() == 4);
    }

    SECTION("with one pool file cut in half, the load fails with a message") {
        const fs::path victim = staged / "SamplePool" / "AstroTonesSL001.ebl";
        const auto total = fs::file_size(victim, ec);
        REQUIRE_FALSE(ec);
        {
            std::vector<char> buffer(static_cast<std::size_t>(total));
            std::ifstream in(victim, std::ios::binary);
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            std::ofstream out(victim, std::ios::binary | std::ios::trunc);
            out.write(buffer.data(), static_cast<std::streamsize>(buffer.size() / 2));
        }

        Bank bank;
        std::string error;
        REQUIRE_FALSE(bank.load((staged / "AstroTones.exb").string(), error));
        INFO("error: " << error);
        CHECK_FALSE(error.empty());
        CHECK(error.find("AstroTonesSL001.ebl") != std::string::npos);
        CHECK_FALSE(bank.isLoaded());
        CHECK(bank.resolvedSampleCount() == 0);
    }

    fs::remove_all(staged, ec);
}

TEST_CASE("a monolithic .ebl truncated at 50% errors cleanly", "[banks][truncated]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // The monolith is 33 MB; copying half of it is the point of the test, but copying the
    // whole 19 MB .exb beside it is not. Hard-link the .exb where the filesystem allows.
    const fs::path staged = scratchDir() / "monolith-fixture";
    std::error_code ec;
    fs::remove_all(staged, ec);
    fs::create_directories(staged / "SamplePool", ec);

    const std::string source = findExb(kBanksDir + "/Beat Garden");
    REQUIRE_FALSE(source.empty());
    fs::create_hard_link(source, staged / "Beat Garden.exb", ec);
    if (ec) {
        ec.clear();
        fs::copy_file(source, staged / "Beat Garden.exb",
                      fs::copy_options::overwrite_existing, ec);
    }
    REQUIRE_FALSE(ec);

    const fs::path poolSource =
        fs::path(kBanksDir) / "Beat Garden" / "SamplePool" / "Beat Garden.ebl";
    REQUIRE(fs::exists(poolSource));

    const auto total = fs::file_size(poolSource, ec);
    REQUIRE_FALSE(ec);
    {
        std::ifstream in(poolSource, std::ios::binary);
        std::ofstream out(staged / "SamplePool" / "Beat Garden.ebl",
                          std::ios::binary | std::ios::trunc);
        std::vector<char> buffer(1 << 20);
        std::streamsize written = 0;
        const auto keep = static_cast<std::streamsize>(total / 2);
        while (written < keep && in) {
            const auto want = std::min<std::streamsize>(
                static_cast<std::streamsize>(buffer.size()), keep - written);
            in.read(buffer.data(), want);
            const auto got = in.gcount();
            if (got <= 0) break;
            out.write(buffer.data(), got);
            written += got;
        }
    }

    Bank bank;
    std::string error;
    REQUIRE_FALSE(bank.load((staged / "Beat Garden.exb").string(), error));
    INFO("error: " << error);
    CHECK_FALSE(error.empty());
    CHECK(error.find("Beat Garden.ebl") != std::string::npos);
    CHECK_FALSE(bank.isLoaded());
    CHECK(bank.resolvedSampleCount() == 0);
    CHECK(bank.zones().empty());

    fs::remove_all(staged, ec);
}

TEST_CASE("an absent SamplePool is a diagnostic, not a crash", "[banks][missing]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // The .exb alone, with no SamplePool directory at all: the bank must still load, with
    // every zone silent and a diagnostic saying so.
    const fs::path staged = scratchDir() / "no-pool-fixture";
    std::error_code ec;
    fs::remove_all(staged, ec);
    fs::create_directories(staged, ec);

    const std::string source = findExb(kBanksDir + "/AstroTones");
    fs::copy_file(source, staged / "AstroTones.exb",
                  fs::copy_options::overwrite_existing, ec);
    REQUIRE_FALSE(ec);

    Bank bank;
    std::string error;
    INFO("error: " << error);
    REQUIRE(bank.load((staged / "AstroTones.exb").string(), error));
    CHECK(bank.isLoaded());
    CHECK(bank.declaredSampleCount() == 4);
    CHECK(bank.resolvedSampleCount() == 0);
    CHECK(bank.pool().missing().size() == 4);
    CHECK_FALSE(bank.diagnostics().empty());
    for (const Bank::Zone& zone : bank.zones()) {
        CHECK(zone.sample == nullptr);
    }

    fs::remove_all(staged, ec);
}

TEST_CASE("an ambiguous name is left missing rather than guessed",
          "[banks][recovery][ambiguous]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // Reproduces Mo'Phatt's and Orbit-3's problem in miniature, then makes it unanswerable.
    // AstroTones id 44 is "Space Ahhs C"; moving its file to a filename no declared id asks
    // for leaves the id absent and the file unclaimed, exactly as those two banks ship.
    const fs::path staged = stageAstroTones("ambiguous-fixture");
    REQUIRE_FALSE(staged.empty());
    std::error_code ec;

    const fs::path pool = staged / "SamplePool";
    REQUIRE(fs::exists(pool / "AstroTonesSL044.ebl"));
    fs::rename(pool / "AstroTonesSL044.ebl", pool / "AstroTonesSL007.ebl", ec);
    REQUIRE_FALSE(ec);

    SECTION("one unclaimed file carrying the name is recovered") {
        Bank bank;
        std::string error;
        INFO("error: " << error);
        REQUIRE(bank.load((staged / "AstroTones.exb").string(), error));
        CHECK(bank.declaredSampleCount() == 4);
        CHECK(bank.resolvedSampleCount() == 4);
        CHECK(bank.pool().missing().empty());
        CHECK(bank.pool().nameIndexBuilt());
        CHECK(bank.pool().nameIndexSize() == 1);

        REQUIRE(bank.pool().recoveredByName().size() == 1);
        CHECK(bank.pool().recoveredByName().front().id == 44);
        CHECK(bank.pool().recoveredByName().front().name == "Space Ahhs C");

        const SamplePool::Entry* sample = bank.pool().findEntry(44);
        REQUIRE(sample != nullptr);
        CHECK(sample->name == "Space Ahhs C");
        CHECK(sample->ref.frames > 0);
        CHECK(sample->ref.sampleRate > 0);
    }

    SECTION("two unclaimed files carrying it are not guessed between") {
        fs::copy_file(pool / "AstroTonesSL007.ebl", pool / "AstroTonesSL008.ebl",
                      fs::copy_options::overwrite_existing, ec);
        REQUIRE_FALSE(ec);

        Bank bank;
        std::string error;
        INFO("error: " << error);
        // Still a load, not a failure: ambiguity is a silent zone, like any unresolved id.
        REQUIRE(bank.load((staged / "AstroTones.exb").string(), error));
        CHECK(bank.isLoaded());
        CHECK(bank.declaredSampleCount() == 4);
        CHECK(bank.resolvedSampleCount() == 3);
        CHECK(bank.pool().recoveredByName().empty());
        CHECK(bank.pool().nameIndexSize() == 2);

        REQUIRE(bank.pool().missing().size() == 1);
        const SamplePool::MissingSample& miss = bank.pool().missing().front();
        CHECK(miss.id == 44);
        INFO("diagnostic: " << miss.path);
        CHECK(miss.path.find("ambiguous") != std::string::npos);
        CHECK(miss.path.find("Space Ahhs C") != std::string::npos);
        CHECK_FALSE(bank.diagnostics().empty());

        // Neither candidate was picked, and the zones that wanted it play silence.
        CHECK(bank.pool().find(44) == nullptr);
        std::size_t silentFor44 = 0;
        for (const Bank::Zone& zone : bank.zones()) {
            if (zone.sampleId != 44) continue;
            CHECK(zone.sample == nullptr);
            ++silentFor44;
        }
        CHECK(silentFor44 > 0);
    }

    fs::remove_all(staged, ec);
}

TEST_CASE("one pool file is never claimed for two ids", "[pool][recovery][ambiguous]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // No bank in the corpus declares two ids under one name, so this drives SamplePool
    // directly: three ids whose own files are all absent, one unclaimed file between them.
    const fs::path staged = scratchDir() / "double-claim-fixture";
    std::error_code ec;
    fs::remove_all(staged, ec);
    fs::create_directories(staged, ec);
    REQUIRE_FALSE(ec);

    // AstroTonesSL001.ebl holds "AstroSound 1 C". Under a filename no request asks for, it
    // is the single unclaimed candidate.
    fs::copy_file(fs::path(kBanksDir) / "AstroTones" / "SamplePool" / "AstroTonesSL001.ebl",
                  staged / "AstroTonesSL900.ebl", fs::copy_options::overwrite_existing, ec);
    REQUIRE_FALSE(ec);

    const std::vector<SampleRequest> requests = {
        SampleRequest{500, PoolLayout::OnePerFile, "AstroSound 1 C"},
        SampleRequest{501, PoolLayout::OnePerFile, "AstroSound 1 C"},
        SampleRequest{502, PoolLayout::OnePerFile, ""},  // no name: unrecoverable by design
    };

    SamplePool pool;
    std::string error;
    INFO("error: " << error);
    REQUIRE(pool.load(staged.string(), "AstroTones", requests, error));

    // Exactly one id got the file. The lowest id wins because requests are processed in id
    // order, which is also what makes the outcome the same on every load.
    CHECK(pool.size() == 1);
    REQUIRE(pool.recoveredByName().size() == 1);
    CHECK(pool.recoveredByName().front().id == 500);
    CHECK(pool.find(500) != nullptr);
    CHECK(pool.find(501) == nullptr);
    CHECK(pool.find(502) == nullptr);

    REQUIRE(pool.missing().size() == 2);
    CHECK(pool.missing()[0].id == 501);
    INFO("501: " << pool.missing()[0].path);
    CHECK(pool.missing()[0].path.find("already claimed") != std::string::npos);
    CHECK(pool.missing()[1].id == 502);
    INFO("502: " << pool.missing()[1].path);
    CHECK(pool.missing()[1].path.find("no name") != std::string::npos);

    fs::remove_all(staged, ec);
}

TEST_CASE("a sample with no file and no name to match is still a clean diagnostic",
          "[banks][recovery][missing]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // The case the fallback must not swallow: a file that is genuinely gone. The scan runs,
    // finds nothing carrying the name, and the result is what it always was -- a diagnostic
    // and a silent zone, never a crash and never a failed load.
    const fs::path staged = stageAstroTones("absent-fixture");
    REQUIRE_FALSE(staged.empty());
    std::error_code ec;

    REQUIRE(fs::remove(staged / "SamplePool" / "AstroTonesSL044.ebl", ec));
    REQUIRE_FALSE(ec);

    Bank bank;
    std::string error;
    INFO("error: " << error);
    REQUIRE(bank.load((staged / "AstroTones.exb").string(), error));
    CHECK(bank.isLoaded());
    CHECK(bank.declaredSampleCount() == 4);
    CHECK(bank.resolvedSampleCount() == 3);
    CHECK(bank.pool().recoveredByName().empty());

    // It looked, and there was nothing unclaimed to look at.
    CHECK(bank.pool().nameIndexBuilt());
    CHECK(bank.pool().nameIndexSize() == 0);

    REQUIRE(bank.pool().missing().size() == 1);
    const SamplePool::MissingSample& miss = bank.pool().missing().front();
    CHECK(miss.id == 44);
    INFO("diagnostic: " << miss.path);
    CHECK(miss.path.find("AstroTonesSL044.ebl") != std::string::npos);
    CHECK(miss.path.find("Space Ahhs C") != std::string::npos);
    CHECK_FALSE(bank.diagnostics().empty());

    // And the other three are untouched by their neighbour's absence.
    for (std::uint16_t id : {std::uint16_t{1}, std::uint16_t{2}, std::uint16_t{3}}) {
        INFO("id " << id);
        const SamplePool::Entry* sample = bank.pool().findEntry(id);
        REQUIRE(sample != nullptr);
        CHECK(sample->ref.valid());
    }
    CHECK(bank.pool().find(44) == nullptr);

    fs::remove_all(staged, ec);
}

TEST_CASE("a truncation that fixes up formSize is still caught", "[banks][truncated]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    // Cutting a file in half is caught by formSize + 8 == fileSize, which is the cheapest
    // gate in the format and the first thing checked. That makes the plain 50% fixtures a
    // weak test of everything behind it.
    //
    // This one truncates AND rewrites formSize to match, so the header is self-consistent
    // and the file sails past that gate. Now it has to be caught by the walk itself: a
    // chunk whose declared size runs off the end, or a TOC entry pointing past it. That is
    // the path a partially-rewritten or mid-copy bank actually takes.
    const std::string source = findExb(kBanksDir + "/AstroTones");
    std::error_code ec;
    const auto total = fs::file_size(source, ec);
    REQUIRE_FALSE(ec);

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(total));
    {
        std::ifstream in(source, std::ios::binary);
        in.read(reinterpret_cast<char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }

    for (const double fraction : {0.25, 0.5, 0.75, 0.9}) {
        const auto keep = static_cast<std::size_t>(static_cast<double>(bytes.size()) * fraction);
        REQUIRE(keep > 12);

        std::vector<std::uint8_t> cut(bytes.begin(), bytes.begin()
                                      + static_cast<std::ptrdiff_t>(keep));
        // Make formSize agree with the new length, so the size check cannot catch it.
        const auto formSize = static_cast<std::uint32_t>(cut.size() - 8);
        cut[4] = static_cast<std::uint8_t>((formSize >> 24) & 0xFF);
        cut[5] = static_cast<std::uint8_t>((formSize >> 16) & 0xFF);
        cut[6] = static_cast<std::uint8_t>((formSize >> 8) & 0xFF);
        cut[7] = static_cast<std::uint8_t>(formSize & 0xFF);

        INFO("kept " << fraction << " of the file (" << cut.size() << " bytes)");

        FormHeader header{};
        std::string error;
        const ByteView view(cut.data(), cut.size());
        // The cheap gate now passes...
        REQUIRE(readFormHeader(view, "fixed-up", header, error));

        // ...and the walk is what must reject it.
        Container container;
        const bool ok = readContainer(view, "fixed-up truncation", container, error);
        INFO("error: " << error);
        CHECK_FALSE(ok);
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("hostile headers are rejected rather than followed", "[banks][hostile]") {
    if (!banksAvailable()) { SUCCEED("skipped, no banks"); return; }

    const std::string source = findExb(kBanksDir + "/AstroTones");
    std::error_code ec;
    const auto total = fs::file_size(source, ec);
    REQUIRE_FALSE(ec);

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(total));
    {
        std::ifstream in(source, std::ios::binary);
        in.read(reinterpret_cast<char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }

    auto expectRejected = [](std::vector<std::uint8_t> data, const char* label) {
        INFO(label);
        Container container;
        std::string error;
        const bool ok = readContainer(ByteView(data.data(), data.size()), label,
                                      container, error);
        CHECK_FALSE(ok);
        CHECK_FALSE(error.empty());
    };

    SECTION("an absurd formSize") {
        auto data = bytes;
        data[4] = 0x7F; data[5] = 0xFF; data[6] = 0xFF; data[7] = 0xFF;
        expectRejected(std::move(data), "absurd formSize");
    }

    SECTION("a TOC entry pointing outside the file") {
        auto data = bytes;
        // TOC2 is the first chunk at offset 12; its first entry's offset is at 12+8+8.
        data[28] = 0x7F; data[29] = 0xFF; data[30] = 0xFF; data[31] = 0xFF;
        expectRejected(std::move(data), "TOC offset past the end of the file");
    }

    SECTION("a TOC entry pointing back at the TOC itself (cyclic)") {
        auto data = bytes;
        data[28] = 0; data[29] = 0; data[30] = 0; data[31] = 12;  // -> the TOC2 chunk
        expectRejected(std::move(data), "cyclic TOC offset");
    }

    SECTION("a TOC entry whose size disagrees with its body") {
        auto data = bytes;
        data[16] = 0x00; data[17] = 0x00; data[18] = 0x12; data[19] = 0x34;
        expectRejected(std::move(data), "TOC payloadSize disagrees with the body chunk");
    }

    SECTION("a chunk size that overruns the stream") {
        auto data = bytes;
        // TOC2's own size field, at offset 16.
        data[16] = 0x7F; data[17] = 0xFF; data[18] = 0xFF; data[19] = 0xFF;
        expectRejected(std::move(data), "TOC2 size overruns the stream");
    }

    SECTION("the intact bytes still parse, so the mutations are what failed") {
        Container container;
        std::string error;
        INFO("error: " << error);
        REQUIRE(readContainer(ByteView(bytes.data(), bytes.size()), "intact",
                              container, error));
        CHECK(container.toc.size() == 12);
    }
}
