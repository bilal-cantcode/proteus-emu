// Regression tests for three defects the live-performance harness found.
// Each fails if its fix is reverted; that is the point of writing them here rather than
// trusting the fix to stay fixed.
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <filesystem>

#include "proteus/Bank.h"
#include "proteus/Envelope.h"
#include "proteus/Sysex.h"

namespace {

/// A .exb whose LISTs nest `depth` deep. Small on disk, unbounded on the stack: the walker
/// descended into every LIST it met, so this used to recurse until the process died.
std::vector<std::uint8_t> deeplyNestedBank(int depth)
{
    auto be32 = [](std::vector<std::uint8_t>& v, std::uint32_t x) {
        v.push_back(std::uint8_t(x >> 24)); v.push_back(std::uint8_t(x >> 16));
        v.push_back(std::uint8_t(x >> 8));  v.push_back(std::uint8_t(x));
    };
    // innermost first, wrapping outward
    std::vector<std::uint8_t> inner;
    for (int i = 0; i < depth; ++i) {
        std::vector<std::uint8_t> wrap;
        const char* tag = "LIST";
        wrap.insert(wrap.end(), tag, tag + 4);
        be32(wrap, std::uint32_t(4 + inner.size()));
        const char* type = "ZZZZ";                 // never the wanted type, so it descends
        wrap.insert(wrap.end(), type, type + 4);
        wrap.insert(wrap.end(), inner.begin(), inner.end());
        inner.swap(wrap);
    }
    std::vector<std::uint8_t> file;
    const char* form = "FORM";
    file.insert(file.end(), form, form + 4);
    be32(file, std::uint32_t(4 + inner.size()));
    const char* ft = "E5B0";
    file.insert(file.end(), ft, ft + 4);
    file.insert(file.end(), inner.begin(), inner.end());
    return file;
}

#ifdef PROTEUS_TEST_BANKS
/// Any one real preset dump; the test only needs a structurally valid file.
std::string firstPresetFile()
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::path(PROTEUS_TEST_BANKS);
    for (const fs::path& base : {root / "syx", root.parent_path() / "syx"}) {
        if (!fs::is_directory(base, ec)) continue;
        for (auto it = fs::recursive_directory_iterator(base, ec);
             it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (it->is_regular_file(ec) && it->path().extension() == ".syx"
                && fs::file_size(it->path(), ec) == proteus::sysex::kPresetFileSize)
                return it->path().string();
        }
    }
    return {};
}
#endif

}  // namespace

TEST_CASE("the envelope curve constant is not a lazy static and still matches kEnvCurve")
{
    // The value is written out because std::exp is not constexpr. A function-local static
    // would carry a guard variable, and AppleClang takes a lock on first use -- on the audio
    // thread, on the first note of a session. This asserts the written value has not drifted.
    REQUIRE(proteus::envelopeCurveSpanIsExact());
}

TEST_CASE("deeply nested LISTs are rejected, not followed until the stack dies")
{
    // 200 is beyond the 64 limit but nowhere near enough to overflow a stack on its own,
    // so a failure here is the limit missing rather than the test crashing by luck.
    constexpr int depthForFixture = 200;
    const std::vector<std::uint8_t> file = deeplyNestedBank(depthForFixture);
    REQUIRE(file.size() < 4096);          // tiny on disk; that was the danger

    const std::string path = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp")
                           + "/proteus-nested-" + std::to_string(depthForFixture) + ".exb";
    { std::ofstream f(path, std::ios::binary);
      f.write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size())); }

    proteus::Bank bank;
    std::string error;
    const bool ok = bank.load(path, error);   // must return, not die
    std::remove(path.c_str());

    CHECK_FALSE(ok);
    CHECK_FALSE(error.empty());
}

TEST_CASE("frames that disagree on device id still round-trip byte for byte")
{
    // Found by fuzzing. The record stored ONE device id and encode wrote it to all eight
    // frames, so a file whose frames differ came back changed -- contradicting the byte-exact
    // promise in Sysex.h's own header comment.
#ifndef PROTEUS_TEST_BANKS
    WARN("PROTEUS_TEST_BANKS is not defined; the device-id round-trip test is skipped.");
#else
    const std::string one = firstPresetFile();
    if (one.empty()) { WARN("no .syx preset found under the banks root"); return; }

    std::ifstream in(one, std::ios::binary);
    std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(in)), {});
    REQUIRE(file.size() == proteus::sysex::kPresetFileSize);

    proteus::sysex::PresetRecord rec{};
    REQUIRE(proteus::sysex::parsePreset(file, rec) == proteus::sysex::Status::Ok);

    // Make two frames disagree, which is what the fuzzer found and the old code flattened.
    rec.frameDeviceId[1] = std::uint8_t(rec.frameDeviceId[0] ^ 0x7F);
    const std::uint8_t want0 = rec.frameDeviceId[0];
    const std::uint8_t want1 = rec.frameDeviceId[1];
    REQUIRE(want0 != want1);

    std::vector<std::uint8_t> encoded(proteus::sysex::kPresetFileSize, 0);
    REQUIRE(proteus::sysex::encodePreset(rec, encoded) == proteus::sysex::Status::Ok);

    proteus::sysex::PresetRecord back{};
    REQUIRE(proteus::sysex::parsePreset(encoded, back) == proteus::sysex::Status::Ok);

    CHECK(back.frameDeviceId[0] == want0);
    CHECK(back.frameDeviceId[1] == want1);   // flattened to want0 before the fix
#endif
}
