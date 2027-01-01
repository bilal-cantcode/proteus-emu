// The hardware's own preset dumps: decoded by the published layout, and matched to the .exb presets.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "proteus/Bank.h"
#include "proteus/DumpPreset.h"
#include "proteus/LayerProgram.h"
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

TEST_CASE("every preset dump in the library decodes", "[dump][corpus]") {
    if (library().size() == 0) SKIP("PROTEUS_TEST_BANKS is not set.");
    CHECK(library().size() == 11904);
}

TEST_CASE("choosing a preset loads its dump's settings, every one of them", "[dump][corpus]") {
    if (library().size() == 0) SKIP("PROTEUS_TEST_BANKS is not set.");
    const std::string exb = std::string(std::getenv("PROTEUS_TEST_BANKS")) + "/exb/Vintage Pro/Vintage Pro.exb";
    Bank converted, bank;
    std::string error;
    REQUIRE(converted.load(exb, error));
    REQUIRE(bank.load(exb, error, &library()));

    std::vector<std::string> names;
    for (const auto& p : bank.presets()) names.push_back(p.name);
    const auto origin = library().originOf(names);

    int fromDump = 0, layers = 0, wrong = 0, changed = 0, named = 0;
    for (std::size_t i = 0; i < bank.presets().size(); ++i) {
        const Bank::Preset& p = bank.presets()[i];
        if (!p.fromDump) continue;
        ++fromDump;
        CHECK(p.dumpRom == "VROM");
        named += p.effects.a.algorithm != 0;
        // Each layer of the loaded preset must be a layer of the dump, setting for setting.
        const DumpPreset* d = nullptr;
        {
            std::vector<LayerParams> probe(p.layerCount);
            for (std::uint32_t k = 0; k < p.layerCount; ++k) {
                const LayerProgram& l = *bank.layerProgram(p.firstLayer + k);
                probe[k].filter.typeCode = l.filterTypeCode;
                probe[k].filter.frequency01 = l.filterFreq01;
                probe[k].filter.q01 = l.filterQ01;
            }
            d = library().find(p.name, probe, origin).preset;
        }
        if (d == nullptr) { ++wrong; continue; }
        for (std::uint32_t k = 0; k < p.layerCount; ++k) {
            const LayerProgram& got = *bank.layerProgram(p.firstLayer + k);
            const LayerProgram& was = *converted.layerProgram(p.firstLayer + k);
            ++layers;
            bool found = false;
            for (const DumpLayer& want : d->layer) {
                LayerParams w;
                w.envelope[0] = EnvelopeParams{};
                applyDumpLayer(want, w);
                LayerProgram c;
                compileLayerProgram(w, c);
                applyInitialControllers([&] {
                    static std::uint8_t knobs[16];
                    for (int n = 0; n < 16; ++n) knobs[n] = d->controller[n] < 0 ? 255 : static_cast<std::uint8_t>(d->controller[n]);
                    return std::cref(knobs);
                }().get(), c);
                bool same = c.filterTypeCode == got.filterTypeCode && c.filterFreq01 == got.filterFreq01
                         && c.filterQ01 == got.filterQ01 && c.controllerFreq01 == got.controllerFreq01
                         && c.cords.count == got.cords.count;
                for (std::size_t n = 0; same && n < 24; ++n)
                    same = c.cords.cord[n].source == got.cords.cord[n].source && c.cords.cord[n].dest == got.cords.cord[n].dest
                        && c.cords.cord[n].amount01 == got.cords.cord[n].amount01;
                for (int e = 1; same && e < 3; ++e)
                    for (int n = 0; same && n < 6; ++n)
                        same = c.env[e].level[n] == got.env[e].level[n] && c.env[e].seconds[n] == got.env[e].seconds[n];
                for (int n = 0; same && n < 2; ++n)
                    same = c.lfo[n].rateHz == got.lfo[n].rateHz && c.lfo[n].shapeIndex == got.lfo[n].shapeIndex;
                found = found || same;
            }
            wrong += !found;
            // A filter envelope that now runs more than a tenth faster or slower at some stage.
            bool differs = false;
            for (int n = 0; n < 6; ++n)
                differs = differs || std::fabs(was.env[1].seconds[n] - got.env[1].seconds[n]) > 0.1f * (0.1f + was.env[1].seconds[n]);
            changed += differs;
        }
    }
    std::printf("\n[dump] Vintage Pro: %d of %zu presets from their dumps, %d layers, %d not matching a dump layer, "
                "%d layers whose filter envelope times differ audibly from the converted copy, %d presets with a named effect\n",
                fromDump, bank.presets().size(), layers, wrong, changed, named);
    CHECK(fromDump >= 500);
    CHECK(named == fromDump);
    CHECK(wrong <= layers / 50);
}
