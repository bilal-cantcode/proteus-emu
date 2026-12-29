// Tests for the E-MU SysEx reader.
//
// The corpus tests point at the user's real bank directory via PROTEUS_TEST_BANKS, configured
// with -DPROTEUS_TEST_BANKS=/path/to/banks. CI has no banks, so those tests skip gracefully
// rather than fail. The structural and corrupt-input tests need no data and always run.
//
// File IO lives here, in the tests, never in src/core: the parsers take a span of bytes the
// caller already has.

#include <catch2/catch_test_macros.hpp>

#include "proteus/ArpPattern.h"
#include "proteus/Sysex.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace proteus;
namespace fs = std::filesystem;

namespace {

bool readFile(const fs::path& p, std::vector<std::uint8_t>& out)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        return false;
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    if (size < 0)
        return false;
    in.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(size));
    if (!out.empty())
        in.read(reinterpret_cast<char*>(out.data()), size);
    return in.good() || in.eof();
}

// Returns the directory that contains `syx/`, or an empty path when the build was configured
// without banks.
//
// PROTEUS_TEST_BANKS is shared with the .exb/.ebl reader's tests, which are configured with it
// pointing at banks/exb rather than banks. Accept either, so whichever value is in the CMake
// cache both suites still find their data and neither engineer has to keep re-configuring.
fs::path banksRoot()
{
#ifdef PROTEUS_TEST_BANKS
    std::error_code ec;
    const fs::path given{PROTEUS_TEST_BANKS};
    for (const fs::path& candidate : {given, given.parent_path()}) {
        if (!candidate.empty() && fs::is_directory(candidate / "syx", ec))
            return candidate;
    }
#endif
    return {};
}

std::vector<fs::path> collect(const fs::path& root, const char* leaf)
{
    std::vector<fs::path> out;
    if (root.empty())
        return out;
    std::error_code ec;
    for (const auto& bank : fs::directory_iterator(root / "syx", ec)) {
        if (!bank.is_directory())
            continue;
        const fs::path dir = bank.path() / leaf;
        if (!fs::is_directory(dir, ec))
            continue;
        for (const auto& f : fs::directory_iterator(dir, ec)) {
            if (f.is_regular_file() && f.path().extension() == ".syx")
                out.push_back(f.path());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Scratch directory for the deliberately broken fixtures.
fs::path scratchDir()
{
    std::error_code ec;
    const fs::path d = fs::temp_directory_path(ec) / "proteus_sysex_fixtures";
    fs::create_directories(d, ec);
    return d;
}

std::string trimmed(const char* s)
{
    std::string t{s};
    while (!t.empty() && t.back() == ' ')
        t.pop_back();
    return t;
}

}  // namespace

// =============================================================================================
// Structural tests — no bank data needed.
// =============================================================================================

TEST_CASE("14-bit field helpers round-trip", "[sysex]")
{
    std::uint8_t buf[2]{};

    for (std::uint16_t v = 0; v < 16384; ++v) {
        sysex::write14(buf, v);
        REQUIRE(buf[0] <= 0x7F);
        REQUIRE(buf[1] <= 0x7F);
        REQUIRE(sysex::read14(buf) == v);
    }

    for (int v = -8192; v < 8192; ++v) {
        sysex::write14signed(buf, static_cast<std::int16_t>(v));
        REQUIRE(buf[0] <= 0x7F);
        REQUIRE(buf[1] <= 0x7F);
        REQUIRE(sysex::read14signed(buf) == v);
    }

    // The arpeggiator's four specials, as they appear on disk.
    const std::uint8_t endBytes[2]{0x4C, 0x7F};
    REQUIRE(sysex::read14signed(endBytes) == kArpKeyEnd);
}

TEST_CASE("duration table is monotonic and exact at 960 PPQN", "[arp]")
{
    for (std::size_t i = kArpDurMin + 1; i <= kArpDurMax; ++i)
        REQUIRE(kArpDurationTicks[i] > kArpDurationTicks[i - 1]);

    // A quarter note is one beat.
    REQUIRE(kArpDurationTicks[10] == kArpPPQN);
    // The dotted 32nd is 4.5 clocks at 24 PPQN; at 960 it is an integer, which is the whole
    // reason for working at 960.
    REQUIRE(kArpDurationTicks[3] == 180);
    REQUIRE(kArpDurationTicks[3] * 24 == 180 * 24);
    REQUIRE(kArpDurationTicks[1] * 32 == kArpDurationTicks[16]);   // 32 x 1/32 == 1/1
    REQUIRE(kArpDurationTicks[7] * 2 == kArpDurationTicks[10]);    // 2 x 1/8  == 1/4
    REQUIRE(kArpDurationTicks[12] == kArpDurationTicks[10] * 3 / 2);  // dotted quarter
}

TEST_CASE("ArpPattern is POD and trivially copyable", "[arp]")
{
    STATIC_REQUIRE(std::is_trivially_copyable_v<ArpPattern>);
    STATIC_REQUIRE(std::is_standard_layout_v<ArpPattern>);
    STATIC_REQUIRE(std::is_trivially_copyable_v<FlatArp>);
    STATIC_REQUIRE(std::is_trivially_copyable_v<ArpEvent>);
}

TEST_CASE("corrupt and truncated arp input errors cleanly", "[arp][robustness]")
{
    // A valid file to mutate, built from scratch so this test needs no bank data.
    ArpPattern p{};
    std::snprintf(p.name, sizeof(p.name), "%-12s", "fixture");
    p.slot           = 7;
    p.bankId         = 14;
    p.declaredLength = 3;
    p.length         = 3;
    for (auto& s : p.steps)
        s = ArpStep{kArpKeyEnd, 0, 1, 1};
    p.steps[0] = ArpStep{0, 100, 7, 1};
    p.steps[1] = ArpStep{7, 0, 7, 2};
    p.steps[2] = ArpStep{kArpKeyRest, 0, 4, 1};

    std::vector<std::uint8_t> good(kArpFileSize);
    REQUIRE(encodeArp(p, good) == sysex::Status::Ok);

    ArpPattern back{};
    REQUIRE(parseArp(good, back) == sysex::Status::Ok);
    REQUIRE(back.length == 3);

    SECTION("empty input") {
        REQUIRE(parseArp({}, back) == sysex::Status::EmptyInput);
    }
    SECTION("truncated at 50%") {
        std::vector<std::uint8_t> half(good.begin(), good.begin() + kArpFileSize / 2);
        REQUIRE(parseArp(half, back) == sysex::Status::WrongSize);
    }
    SECTION("one byte short and one byte long") {
        std::vector<std::uint8_t> shortv(good.begin(), good.end() - 1);
        REQUIRE(parseArp(shortv, back) == sysex::Status::WrongSize);
        std::vector<std::uint8_t> longv = good;
        longv.push_back(0x00);
        REQUIRE(parseArp(longv, back) == sysex::Status::WrongSize);
    }
    SECTION("missing F0 / F7") {
        auto v = good; v[0] = 0x00;
        REQUIRE(parseArp(v, back) == sysex::Status::NotSysEx);
        v = good; v[kArpFileSize - 1] = 0x00;
        REQUIRE(parseArp(v, back) == sysex::Status::Unterminated);
    }
    SECTION("wrong manufacturer / command") {
        auto v = good; v[1] = 0x41;
        REQUIRE(parseArp(v, back) == sysex::Status::BadManufacturer);
        v = good; v[5] = sysex::kSubCmdPreset;
        REQUIRE(parseArp(v, back) == sysex::Status::BadCommand);
    }
    SECTION("high bit set in the data region") {
        auto v = good; v[0x40] = 0x80;
        REQUIRE(parseArp(v, back) == sysex::Status::DataByteTooLarge);
        v = good; v[0x40] = 0xF7;  // an embedded terminator is just as illegal
        REQUIRE(parseArp(v, back) == sysex::Status::DataByteTooLarge);
    }
    SECTION("structural constants wrong") {
        auto v = good; sysex::write14(v.data() + 0x08, 31);
        REQUIRE(parseArp(v, back) == sysex::Status::BadStructure);
        v = good; sysex::write14(v.data() + 0x0A, 6);
        REQUIRE(parseArp(v, back) == sysex::Status::BadStructure);
    }
    SECTION("out-of-range fields") {
        auto v = good; sysex::write14(v.data() + 0x06, 4000);           // absurd slot
        REQUIRE(parseArp(v, back) == sysex::Status::FieldOutOfRange);
        v = good; sysex::write14signed(v.data() + kArpStepsOffset, -60);  // key below End
        REQUIRE(parseArp(v, back) == sysex::Status::FieldOutOfRange);
        v = good; sysex::write14signed(v.data() + kArpStepsOffset, 100);  // key above +48
        REQUIRE(parseArp(v, back) == sysex::Status::FieldOutOfRange);
        v = good; sysex::write14(v.data() + kArpStepsOffset + 2, 200);    // velocity > 127
        REQUIRE(parseArp(v, back) == sysex::Status::FieldOutOfRange);
        v = good; sysex::write14(v.data() + kArpStepsOffset + 4, 0);      // duration index 0
        REQUIRE(parseArp(v, back) == sysex::Status::FieldOutOfRange);
        v = good; sysex::write14(v.data() + kArpStepsOffset + 4, 20);     // past the table
        REQUIRE(parseArp(v, back) == sysex::Status::FieldOutOfRange);
        v = good; sysex::write14(v.data() + kArpStepsOffset + 6, 40);     // repeat > 32 plays
        REQUIRE(parseArp(v, back) == sysex::Status::FieldOutOfRange);
    }
    SECTION("cyclic / absurd bytes everywhere do not crash") {
        // Every single-byte mutation of a valid file, to every value. Must return, never crash,
        // and must never produce a record claiming more steps than exist.
        for (std::size_t i = 0; i < kArpFileSize; ++i) {
            auto v = good;
            for (int val : {0x00, 0x01, 0x7F, 0x80, 0xF0, 0xF7, 0xFF}) {
                v[i] = static_cast<std::uint8_t>(val);
                ArpPattern r{};
                const auto st = parseArp(v, r);
                if (st == sysex::Status::Ok)
                    REQUIRE(r.length <= kArpMaxSteps);
            }
        }
    }
    SECTION("a fixture written to disk and read back behaves the same") {
        const fs::path f = scratchDir() / "truncated.syx";
        {
            std::ofstream o(f, std::ios::binary);
            o.write(reinterpret_cast<const char*>(good.data()), 142);
        }
        std::vector<std::uint8_t> bytes;
        REQUIRE(readFile(f, bytes));
        REQUIRE(bytes.size() == 142);
        REQUIRE(parseArp(bytes, back) == sysex::Status::WrongSize);
    }
}

TEST_CASE("corrupt preset input errors cleanly", "[preset][robustness]")
{
    sysex::PresetRecord r{};
    REQUIRE(sysex::parsePreset({}, r) == sysex::Status::EmptyInput);

    std::vector<std::uint8_t> zeros(sysex::kPresetFileSize, 0);
    REQUIRE(sysex::parsePreset(zeros, r) == sysex::Status::NotSysEx);

    std::vector<std::uint8_t> shortv(100, 0);
    REQUIRE(sysex::parsePreset(shortv, r) == sysex::Status::WrongSize);

    // Right size, all F0: the second byte is already an illegal data byte.
    std::vector<std::uint8_t> allF0(sysex::kPresetFileSize, sysex::kSysExStart);
    REQUIRE(sysex::parsePreset(allF0, r) == sysex::Status::DataByteTooLarge);

    // Right size, one F0 then legal data bytes but no F7 at all.
    std::vector<std::uint8_t> noEnd(sysex::kPresetFileSize, 0x01);
    noEnd[0] = sysex::kSysExStart;
    REQUIRE(sysex::parsePreset(noEnd, r) == sysex::Status::Unterminated);

    // Right size, alternating F0/F7: far too many frames.
    std::vector<std::uint8_t> many(sysex::kPresetFileSize, sysex::kSysExStart);
    for (std::size_t i = 1; i < many.size(); i += 2)
        many[i] = sysex::kSysExEnd;
    const auto st = sysex::parsePreset(many, r);
    REQUIRE((st == sysex::Status::TooManyFrames || st == sysex::Status::BadStructure));
}

TEST_CASE("flatten resolves Skip, Rest, Tie and RPT", "[arp][flatten]")
{
    ArpPattern p{};
    std::snprintf(p.name, sizeof(p.name), "%-12s", "flat");
    for (auto& s : p.steps)
        s = ArpStep{kArpKeyEnd, 0, 1, 1};

    SECTION("a plain run of notes") {
        p.steps[0] = ArpStep{0, 0, 7, 1};    // 1/8
        p.steps[1] = ArpStep{7, 64, 7, 1};
        p.length   = 2;

        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count == 2);
        REQUIRE(f.truncated == 0);
        REQUIRE(f.events[0].tick == 0);
        REQUIRE(f.events[0].keyOffset == 0);
        REQUIRE(f.events[0].vel == 0);
        REQUIRE(f.events[0].durTicks == kArpDurationTicks[7]);
        REQUIRE(f.events[1].tick == kArpDurationTicks[7]);
        REQUIRE(f.events[1].vel == 64);
        REQUIRE(f.totalTicks == 2 * kArpDurationTicks[7]);
    }

    SECTION("Skip consumes no time and emits nothing") {
        p.steps[0] = ArpStep{0, 0, 7, 1};
        p.steps[1] = ArpStep{kArpKeySkip, 99, 13, 4};  // duration and repeat are ignored
        p.steps[2] = ArpStep{12, 0, 7, 1};
        p.length   = 3;

        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count == 2);
        REQUIRE(f.events[1].tick == kArpDurationTicks[7]);
        REQUIRE(f.totalTicks == 2 * kArpDurationTicks[7]);
    }

    SECTION("Rest advances time and emits nothing") {
        p.steps[0] = ArpStep{0, 0, 7, 1};
        p.steps[1] = ArpStep{kArpKeyRest, 0, 10, 1};  // 1/4 of silence
        p.steps[2] = ArpStep{12, 0, 7, 1};
        p.length   = 3;

        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count == 2);
        REQUIRE(f.events[1].tick == kArpDurationTicks[7] + kArpDurationTicks[10]);
        REQUIRE(f.totalTicks == 2 * kArpDurationTicks[7] + kArpDurationTicks[10]);
    }

    SECTION("Tie extends the previous note rather than sounding again") {
        p.steps[0] = ArpStep{0, 0, 7, 1};             // 1/8
        p.steps[1] = ArpStep{kArpKeyTie, 0, 10, 1};   // + 1/4
        p.steps[2] = ArpStep{kArpKeyTie, 0, 7, 1};    // + 1/8
        p.steps[3] = ArpStep{5, 0, 7, 1};
        p.length   = 4;

        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count == 2);
        REQUIRE(f.events[0].durTicks ==
                kArpDurationTicks[7] + kArpDurationTicks[10] + kArpDurationTicks[7]);
        REQUIRE(f.events[1].tick == f.events[0].durTicks);
        REQUIRE(f.totalTicks == f.events[0].durTicks + kArpDurationTicks[7]);
    }

    SECTION("Tie after a Rest lengthens the silence, per the manual") {
        p.steps[0] = ArpStep{0, 0, 7, 1};
        p.steps[1] = ArpStep{kArpKeyRest, 0, 7, 1};
        p.steps[2] = ArpStep{kArpKeyTie, 0, 7, 1};
        p.length   = 3;

        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count == 1);
        REQUIRE(f.events[0].durTicks == kArpDurationTicks[7]);  // the note is NOT extended
        REQUIRE(f.totalTicks == 3 * kArpDurationTicks[7]);
    }

    SECTION("a Tie as the very first step is silence, not a crash") {
        p.steps[0] = ArpStep{kArpKeyTie, 0, 7, 1};
        p.steps[1] = ArpStep{0, 0, 7, 1};
        p.length   = 2;

        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count == 1);
        REQUIRE(f.events[0].tick == kArpDurationTicks[7]);
    }

    SECTION("RPT emits N separate instances") {
        p.steps[0] = ArpStep{0, 0, 4, 4};  // four 1/16 plays
        p.length   = 1;

        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count == 4);
        for (int i = 0; i < 4; ++i) {
            REQUIRE(f.events[static_cast<std::size_t>(i)].tick == i * kArpDurationTicks[4]);
            REQUIRE(f.events[static_cast<std::size_t>(i)].durTicks == kArpDurationTicks[4]);
        }
        REQUIRE(f.totalTicks == 4 * kArpDurationTicks[4]);
    }

    SECTION("an empty pattern flattens to silence") {
        p.length = 0;
        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count == 0);
        REQUIRE(f.totalTicks == 0);
        REQUIRE(f.truncated == 0);
    }

    SECTION("the worst case fits and never overruns") {
        for (auto& s : p.steps)
            s = ArpStep{0, 0, 1, 32};
        p.length = kArpMaxSteps;

        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count == kArpMaxEvents);
        REQUIRE(f.truncated == 0);
        REQUIRE(f.totalTicks == static_cast<std::int32_t>(kArpMaxEvents) * kArpDurationTicks[1]);
    }

    SECTION("a nonsense record is clamped, not trusted") {
        // length larger than the array, a zero repeat count and an out-of-table duration can
        // only arrive from a hand-built struct, but must still be survivable.
        p.length = 200;
        for (auto& s : p.steps)
            s = ArpStep{0, 0, 250, 0};

        FlatArp f{};
        flatten(p, f);
        REQUIRE(f.count <= kArpMaxEvents);
        REQUIRE(f.totalTicks >= 0);
    }
}

// =============================================================================================
// Corpus tests — real bank data. Skipped when PROTEUS_TEST_BANKS is not defined.
// =============================================================================================

TEST_CASE("every factory arp parses, round-trips and de-duplicates", "[arp][corpus]")
{
    const fs::path root = banksRoot();
    if (root.empty()) {
        WARN("PROTEUS_TEST_BANKS not set or banks/syx missing - corpus test skipped");
        return;
    }

    const auto files = collect(root, "arps");
    if (files.empty()) {
        WARN("no arp files found under banks/syx/*/arps - corpus test skipped");
        return;
    }

    REQUIRE(files.size() == 4200);

    std::size_t parsed = 0;
    std::size_t roundTripped = 0;
    std::size_t declaredAgrees = 0;
    std::size_t emptyCount = 0;
    std::size_t emptyNamed = 0;
    std::unordered_set<std::uint64_t> unique;
    std::unordered_set<std::uint64_t> uniqueNonEmpty;
    std::unordered_set<int> durationsSeenInActiveSteps;
    std::unordered_set<int> specialKeysSeen;
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint8_t> reencoded(kArpFileSize);
    std::string firstFailure;

    for (const auto& f : files) {
        if (!readFile(f, bytes)) {
            firstFailure = "could not read " + f.string();
            break;
        }
        if (bytes.size() != kArpFileSize) {
            firstFailure = "wrong size: " + f.string();
            break;
        }

        ArpPattern p{};
        if (const auto st = parseArp(bytes, p); st != sysex::Status::Ok) {
            firstFailure = std::string{sysex::statusText(st)} + " on " + f.string();
            break;
        }
        ++parsed;

        // The filename encodes bank and slot: both must match the decoded record.
        const std::string stem = f.stem().string();
        const int fileBank = std::stoi(stem.substr(0, 2));
        const int fileSlot = std::stoi(stem.substr(3, 4));
        if (p.bankId != fileBank || p.slot != fileSlot) {
            firstFailure = "bank/slot mismatch on " + f.string();
            break;
        }

        if (encodeArp(p, reencoded) != sysex::Status::Ok ||
            !std::equal(bytes.begin(), bytes.end(), reencoded.begin())) {
            firstFailure = "round-trip differs on " + f.string();
            break;
        }
        ++roundTripped;

        if (p.declaredLength == p.length)
            ++declaredAgrees;

        if (arpIsEmpty(p)) {
            ++emptyCount;
            if (trimmed(p.name) == "--empty--")
                ++emptyNamed;
        }

        const std::uint64_t h = arpContentHash(p);
        unique.insert(h);
        if (!arpIsEmpty(p))
            uniqueNonEmpty.insert(h);

        for (std::size_t s = 0; s < p.length; ++s) {
            durationsSeenInActiveSteps.insert(p.steps[s].dur);
            if (!arpKeyIsNote(p.steps[s].key))
                specialKeysSeen.insert(p.steps[s].key);
        }

        // Flattening every pattern must always succeed and stay inside its bounds.
        FlatArp flat{};
        flatten(p, flat);
        if (flat.truncated != 0 || flat.count > kArpMaxEvents) {
            firstFailure = "flatten overflowed on " + f.string();
            break;
        }
        for (std::size_t i = 1; i < flat.count; ++i) {
            if (flat.events[i].tick < flat.events[i - 1].tick) {
                firstFailure = "flatten produced out-of-order ticks on " + f.string();
                break;
            }
        }
    }

    INFO(firstFailure);
    REQUIRE(firstFailure.empty());

    CHECK(parsed == 4200);
    CHECK(roundTripped == 4200);

    // The declared step count at 0x0C is unreliable: it agrees with the End-index rule in
    // exactly 2,352 of the 4,200 files. If this number ever changes, the rule changed too.
    CHECK(declaredAgrees == 2352);

    // De-duplication is on step content only.
    CHECK(unique.size() == 604);
    CHECK(uniqueNonEmpty.size() == 603);

    CHECK(emptyCount == 43);
    CHECK(emptyNamed == 43);

    // Exactly three specials occur *inside* a pattern: Tie, Rest and Skip. End never does, by
    // construction - it is what defines where the pattern stops. That asymmetry is itself
    // evidence for the -52 = End reading: across all 134,400 step records, -52 is the only
    // value below -48 that never appears before the terminator.
    CHECK(specialKeysSeen.size() == 3);
    CHECK(specialKeysSeen.count(kArpKeyTie) == 1);
    CHECK(specialKeysSeen.count(kArpKeyRest) == 1);
    CHECK(specialKeysSeen.count(kArpKeySkip) == 1);
    CHECK(specialKeysSeen.count(kArpKeyEnd) == 0);

    // Only the first 14 of the 19 duration values are used by any musical step. Index 19
    // appears 202 times, but only in the padding after End, which the hardware ignores.
    for (int d : durationsSeenInActiveSteps) {
        CHECK(d >= 1);
        CHECK(d <= 14);
    }
}

TEST_CASE("the 5ths pattern decodes to stacked perfect fifths", "[arp][corpus]")
{
    const fs::path root = banksRoot();
    if (root.empty()) {
        WARN("PROTEUS_TEST_BANKS not set - skipped");
        return;
    }
    const fs::path f = root / "syx" / "WORLD" / "arps" / "09-0035-5ths_ARP.syx";
    std::error_code ec;
    if (!fs::exists(f, ec)) {
        WARN("09-0035-5ths_ARP.syx not present - skipped");
        return;
    }

    std::vector<std::uint8_t> bytes;
    REQUIRE(readFile(f, bytes));

    ArpPattern p{};
    REQUIRE(parseArp(bytes, p) == sysex::Status::Ok);

    CHECK(trimmed(p.name) == "5ths");
    CHECK(p.slot == 35);
    CHECK(p.bankId == 9);

    // Three stacked-fifth voicings, then the second one again: 16 steps, not 12. The first
    // twelve are the documented +0 +7 +14 +21 / -2 +5 +12 +19 / -4 +3 +10 +17.
    const std::int8_t expected[16] = {0, 7, 14, 21, -2, 5, 12, 19, -4, 3, 10, 17, -2, 5, 12, 19};
    REQUIRE(p.length == 16);
    for (std::size_t i = 0; i < 16; ++i) {
        INFO("step " << i);
        CHECK(p.steps[i].key == expected[i]);
        CHECK(p.steps[i].vel == 0);   // play the held velocity
        CHECK(p.steps[i].dur == 7);   // every step is a 1/8
        CHECK(p.steps[i].rpt == 1);
    }
    CHECK(p.steps[16].key == kArpKeyEnd);

    // Each step is a semitone offset, so the whole pattern is a monophonic 16 x 1/8 run.
    FlatArp flat{};
    flatten(p, flat);
    CHECK(flat.count == 16);
    CHECK(flat.totalTicks == 16 * kArpDurationTicks[7]);
    for (std::size_t i = 0; i < 16; ++i) {
        CHECK(flat.events[i].tick == static_cast<std::int32_t>(i) * kArpDurationTicks[7]);
        CHECK(flat.events[i].keyOffset == expected[i]);
    }
}

TEST_CASE("the COIN pattern proves the duration table order", "[arp][corpus]")
{
    const fs::path root = banksRoot();
    if (root.empty()) {
        WARN("PROTEUS_TEST_BANKS not set - skipped");
        return;
    }
    const fs::path f = root / "syx" / "DRUM" / "arps" / "19-0269-COIN_ARP.syx";
    std::error_code ec;
    if (!fs::exists(f, ec)) {
        WARN("19-0269-COIN_ARP.syx not present - skipped");
        return;
    }

    std::vector<std::uint8_t> bytes;
    REQUIRE(readFile(f, bytes));
    ArpPattern p{};
    REQUIRE(parseArp(bytes, p) == sysex::Status::Ok);

    // COIN walks the duration table from index 13 down to 1 in consecutive steps. That is what
    // fixes the table's order, independently of either manual.
    REQUIRE(p.length == 13);
    for (std::size_t i = 0; i < 13; ++i) {
        INFO("step " << i);
        CHECK(p.steps[i].dur == 13 - i);
    }
    for (std::size_t i = 1; i < 13; ++i)
        CHECK(kArpDurationTicks[p.steps[i].dur] < kArpDurationTicks[p.steps[i - 1].dur]);
}

TEST_CASE("every factory preset parses and round-trips", "[preset][corpus]")
{
    const fs::path root = banksRoot();
    if (root.empty()) {
        WARN("PROTEUS_TEST_BANKS not set or banks/syx missing - corpus test skipped");
        return;
    }

    const auto files = collect(root, "presets");
    if (files.empty()) {
        WARN("no preset files found under banks/syx/*/presets - corpus test skipped");
        return;
    }

    REQUIRE(files.size() == 11904);

    std::size_t parsed = 0;
    std::size_t roundTripped = 0;
    std::size_t withCategory = 0;
    std::size_t editBuffer = 0;
    std::unordered_set<std::string> categories;
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint8_t> reencoded(sysex::kPresetFileSize);
    std::string firstFailure;

    // Heap, not stack: 11,904 iterations of a 1.5 KB record is fine either way, but this keeps
    // the frame small.
    auto rec = std::make_unique<sysex::PresetRecord>();

    for (const auto& f : files) {
        if (!readFile(f, bytes)) {
            firstFailure = "could not read " + f.string();
            break;
        }
        if (const auto st = sysex::parsePreset(bytes, *rec); st != sysex::Status::Ok) {
            firstFailure = std::string{sysex::statusText(st)} + " on " + f.string();
            break;
        }
        ++parsed;

        if (sysex::encodePreset(*rec, reencoded) != sysex::Status::Ok ||
            !std::equal(bytes.begin(), bytes.end(), reencoded.begin())) {
            firstFailure = "round-trip differs on " + f.string();
            break;
        }
        ++roundTripped;

        if (rec->hasCategory) {
            ++withCategory;
            categories.insert(rec->category);
        }
        if (rec->presetNumber == sysex::kPresetNumberEditBuffer)
            ++editBuffer;
    }

    INFO(firstFailure);
    REQUIRE(firstFailure.empty());

    CHECK(parsed == 11904);
    CHECK(roundTripped == 11904);

    // The name is 16 characters with a 3-letter category and a ':' at index 3, in every file.
    CHECK(withCategory == 11904);
    CHECK(categories.size() == 85);

    // 1,024 dumps carry 0x3FFF where the others carry a preset number.
    CHECK(editBuffer == 1024);
}

TEST_CASE("a preset name is 16 characters and matches its filename", "[preset][corpus]")
{
    const fs::path root = banksRoot();
    if (root.empty()) {
        WARN("PROTEUS_TEST_BANKS not set - skipped");
        return;
    }
    const fs::path f = root / "syx" / "AORCH" / "presets" / "66-0000-cmbAdvancedOrch_PRES.syx";
    std::error_code ec;
    if (!fs::exists(f, ec)) {
        WARN("66-0000-cmbAdvancedOrch_PRES.syx not present - skipped");
        return;
    }

    std::vector<std::uint8_t> bytes;
    REQUIRE(readFile(f, bytes));

    auto rec = std::make_unique<sysex::PresetRecord>();
    REQUIRE(sysex::parsePreset(bytes, *rec) == sysex::Status::Ok);

    // 16 characters: docs/04-sysex-format.md says 12, which truncates this to "cmb:Advanced".
    CHECK(std::string{rec->name} == "cmb:AdvancedOrch");
    CHECK(std::string{rec->category} == "cmb");
    CHECK(rec->presetNumber == 0);
}
