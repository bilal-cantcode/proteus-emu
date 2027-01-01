// The hardware's own preset dumps: decoded by the published layout, and matched to the .exb presets.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "proteus/DumpPreset.h"
#include "proteus/PresetParams.h"

using namespace proteus;

namespace {
const DumpLibrary& library() {
    static const DumpLibrary lib = [] {
        DumpLibrary l;
        if (const char* root = std::getenv("PROTEUS_TEST_BANKS")) l.scan(std::string(root) + "/syx");
        return l;
    }();
    return lib;
}

/// A dump built by hand, so the layout is tested without any E-MU data.
sysex::PresetRecord synthetic() {
    std::vector<std::uint8_t> data;
    const auto word = [&](int v) {
        const unsigned u = static_cast<unsigned>(v) & 0x3FFFu;
        data.push_back(static_cast<std::uint8_t>(u & 0x7Fu));
        data.push_back(static_cast<std::uint8_t>(u >> 7));
    };
    for (const char c : std::string("tst:Hand Built  ")) data.push_back(static_cast<std::uint8_t>(c));
    for (int i = 0; i < 56; ++i) word(i == 0 ? 127 : i == 52 ? 99 : 0);        // knob A, knob M
    for (int i = 0; i < 19 + 16 + 20; ++i) word(0);
    for (int l = 0; l < 4; ++l) {
        for (int i = 0; i < 31; ++i) word(i == 1 ? -10 - l : i == 22 ? -1 : i == 23 ? 64 : 0);
        word(131 + l); word(100 + l); word(20 + l);
        for (int i = 0; i < 10; ++i) word(i == 0 ? -4 : i == 1 ? -1 : i == 4 ? 1 : 0);
        for (int i = 0; i < 42; ++i) word(i % 13 == 0 ? 1 : i);
        for (int i = 0; i < 24; ++i) { word(20 + i); word(56); word(-100 + i); }
    }
    REQUIRE(data.size() == 1502);
    sysex::PresetRecord r{};
    const auto head = [&, at = 0](int v) mutable {
        r.headerPayload[at++] = static_cast<std::uint8_t>(v & 0x7F);
        r.headerPayload[at++] = static_cast<std::uint8_t>(v >> 7);
    };
    auto h = head;
    for (const int v : { 1502, 0, 56, 19, 16, 20, 4, 31, 3, 10, 42, 72 }) h(v);
    std::size_t at = 0, out = 0;
    while (at < data.size()) {
        unsigned sum = 0;
        for (std::size_t i = 0; i < 242 && at < data.size(); ++i) { sum += data[at]; r.payload[out++] = data[at++]; }
        r.payload[out++] = static_cast<std::uint8_t>(~sum & 0x7Fu);
    }
    REQUIRE(out == sysex::kPresetPayloadBytes);
    return r;
}
}  // namespace

TEST_CASE("a dump decodes by the published layout, every layer", "[dump]") {
    auto r = synthetic();
    DumpPreset p;
    REQUIRE(readDumpPreset(r, p));
    CHECK(p.name == "tst:Hand Built");
    CHECK(p.controller[0] == 127);
    CHECK(p.controller[12] == 99);
    for (int l = 0; l < 4; ++l) {          // layers 2 to 4 are where a missed checksum shows
        INFO("layer " << l);
        CHECK(p.layer[l].volumeDb == -10 - l);
        CHECK(p.layer[l].bendRange == -1);
        CHECK(p.layer[l].glideRate == 64);
        CHECK(p.layer[l].filterType == 131 + l);
        CHECK(p.layer[l].filterFreq == 100 + l);
        CHECK(p.layer[l].filterQ == 20 + l);
        CHECK(p.layer[l].cord[23].source == 43);
        CHECK(p.layer[l].cord[23].amount == -77);
        CHECK(p.layer[l].env[1].rate[0] == 14);    // A1
        CHECK(p.layer[l].env[1].rate[1] == 20);    // A2 is stored fourth
    }
    r.payload[300] ^= 1;
    CHECK_FALSE(readDumpPreset(r, p));             // a damaged packet is refused, not half read
}

TEST_CASE("applying a dump layer keeps what belongs to the samples", "[dump]") {
    DumpPreset p;
    REQUIRE(readDumpPreset(synthetic(), p));
    LayerParams e;
    e.amp.volumeDb = -3.0f;
    e.keyWindow = { 10, 0, 0, 20 };
    applyDumpLayer(p.layer[1], e);
    CHECK(e.filter.typeCode == 132);
    CHECK(e.filter.frequency01 == Catch::Approx(101.0f / 255.0f));
    CHECK(e.lfo[0].rateIsTempoBased);
    CHECK(e.lfo[0].rateTempoDivision == 4);
    CHECK_FALSE(e.lfo[0].keySync);
    CHECK(e.pitchBendUpSemis == -1.0f);
    CHECK(e.cord[0].source == 20);
    CHECK(e.amp.volumeDb == -3.0f);
    CHECK(e.keyWindow.low == 10);

    // "Factory" volume envelope: the instrument's own stays.
    DumpLayer d = p.layer[1];
    d.env[0].mode = 0;
    LayerParams keep;
    keep.envelope[0].stage[0].rate01 = 0.9f;
    applyDumpLayer(d, keep);
    CHECK(keep.envelope[0].stage[0].rate01 == Catch::Approx(0.9f));
}

TEST_CASE("glide times are the printed ones", "[dump]") {
    CHECK(glideSecondsPerOctave(0) == 0.0f);
    CHECK(glideSecondsPerOctave(1) == Catch::Approx(0.002f));
    CHECK(glideSecondsPerOctave(127) == Catch::Approx(32.738f));
}

TEST_CASE("every preset dump in the library decodes", "[dump][corpus]") {
    if (library().size() == 0) SKIP("PROTEUS_TEST_BANKS is not set.");
    CHECK(library().size() == 11904);
}
