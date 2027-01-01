// The effects settings stored in a preset. The synthetic cases pin the two layouts; the corpus
// case measures them against each other over the user's own banks and dumps.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "proteus/PresetEffects.h"

using namespace proteus;
namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<std::uint8_t>;

void put(Bytes& to, const Bytes& from) { to.insert(to.end(), from.begin(), from.end()); }

Bytes chunk(const char* tag, const Bytes& body)
{
    Bytes out(tag, tag + 4);
    const auto n = static_cast<std::uint32_t>(body.size());
    for (int shift : { 24, 16, 8, 0 }) out.push_back(static_cast<std::uint8_t>(n >> shift));
    put(out, body);
    return out;
}

Bytes cord(std::uint8_t source, std::uint8_t destination, float amount)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &amount, sizeof bits);
    Bytes body{ 0, 0, 0, 1, source, destination };
    for (int shift : { 24, 16, 8, 0 }) body.push_back(static_cast<std::uint8_t>(bits >> shift));
    return chunk("E5Cd", body);
}

Bytes list(const char* type, const std::vector<Bytes>& children)
{
    Bytes body(type, type + 4);
    for (const Bytes& c : children) put(body, c);
    return chunk("LIST", body);
}

Bytes syntheticPreset()
{
    Bytes knobs(20, 0);
    knobs[4 + 10] = 64;   // K
    knobs[4 + 11] = 255;  // L: unset
    Bytes body{ 0, 0 };   // the index word
    put(body, chunk("E5IC", knobs));
    put(body, list("AEL ", { chunk("E5E1", { 0, 0, 0, 1, 6, 70, 71, 10, 0, 0, 0, 0 }),
                             chunk("E5E1", { 0, 0, 0, 1, 21, 32, 0, 0xF6, 20, 0, 0, 0 }) }));
    put(body, list("CrdL", { cord(42, 69, 100.0f), cord(43, 70, 100.0f), cord(17, 70, 50.0f) }));
    return chunk("E5P1", body);
}

}  // namespace

TEST_CASE("preset effects: the bank layout and its send cords", "[effects]")
{
    const Bytes data = syntheticPreset();
    const ByteView view(data.data(), data.size());
    const Chunk e5p1{ tags::E5P1, static_cast<std::uint32_t>(data.size() - 8), 0 };
    PresetEffects p;
    REQUIRE(readPresetEffects(view, e5p1, p));
    CHECK(p.a.algorithm == 6);
    CHECK(p.a.param[0] == 70);
    CHECK(p.b.algorithm == 21);
    CHECK(p.b.param[2] == -10);  // a quarter note
    CHECK(p.b.mix[0] == 20);
    CHECK(p.cordCount == 3);
    CHECK(p.knob[11] == 0);
    CHECK(p.send(0) == 64.0f / 127.0f);
    CHECK(p.send(1) == 0.2f);
    CHECK(p.send(1, 0, 1.0f) == 0.7f);  // mod wheel opens B's send
    // A live knob move wins over the stored position; a negative entry keeps the stored one.
    std::array<float, 16> knobs{};
    knobs.fill(-1.0f);
    CHECK(p.send(0, 0, 0.0f, 0.0f, 0.0f, knobs.data()) == 64.0f / 127.0f);
    knobs[10] = 0.25f;  // K
    CHECK(p.send(0, 0, 0.0f, 0.0f, 0.0f, knobs.data()) == 0.25f);
    knobs[10] = 0.0f;
    CHECK(p.send(0, 0, 0.0f, 0.0f, 0.0f, knobs.data()) == 0.0f);
    const EffectsSettings s = effectsSettings(p);
    CHECK((s.algorithmA == 6 && s.decay == 70 && s.hfDamp == 71 && s.bToA == 10 && s.delay == -10));
}

TEST_CASE("preset effects: Master processors take the Master's settings", "[effects]")
{
    const PresetEffects p;
    EffectsSettings master;
    master.algorithmA = 4;
    CHECK(effectsSettings(p, master).algorithmA == 4);
    CHECK(effectsSettings(p).algorithmA == 14);
    CHECK(p.send(0) == 0.10f);
    CHECK(p.send(1) == 0.0f);  // no B cord: dry, since the player's B send can only add
}

TEST_CASE("preset effects: a truncated preset is refused and left at defaults", "[effects]")
{
    Bytes data = syntheticPreset();
    data.resize(data.size() - 3);
    const ByteView view(data.data(), data.size());
    const Chunk e5p1{ tags::E5P1, static_cast<std::uint32_t>(data.size() - 8), 0 };
    PresetEffects p;
    CHECK_FALSE(readPresetEffects(view, e5p1, p));
    CHECK(p.a.algorithm == 0);
    CHECK(p.cordCount == 0);
}

// ---------------------------------------------------------------------------------
// Corpus
// ---------------------------------------------------------------------------------
namespace {

#ifdef PROTEUS_TEST_BANKS
const fs::path kBanks{ PROTEUS_TEST_BANKS };
#else
const fs::path kBanks{};
#endif

/// The two libraries spell the same preset "key:Dynamic Grand" and "Dynamic Grand".
std::string key(const std::string& name)
{
    std::string out;
    const std::size_t from = name.find(':') == std::string::npos ? 0 : name.find(':') + 1;
    for (std::size_t i = from; i < name.size(); ++i)
        if (std::isalnum(static_cast<unsigned char>(name[i])))
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(name[i])));
    return out;
}

std::array<int, 8> fields(const PresetEffects& p)
{
    return { p.a.algorithm, p.a.param[0], p.a.param[1], p.a.param[2],
             p.b.algorithm, p.b.param[0], p.b.param[1], p.b.param[2] };
}

}  // namespace

TEST_CASE("preset effects: bank and hardware dump agree on the same presets", "[effects][corpus]")
{
    std::error_code ec;
    if (kBanks.empty() || !fs::is_directory(kBanks / "syx", ec))
        SKIP("PROTEUS_TEST_BANKS is not set, or holds no syx dumps");

    std::map<std::string, std::vector<std::array<int, 8>>> dumps;
    std::size_t parsed = 0, refused = 0;
    for (const auto& f : fs::recursive_directory_iterator(kBanks / "syx", ec)) {
        if (!f.is_regular_file(ec) || f.file_size(ec) != sysex::kPresetFileSize) continue;
        std::ifstream in(f.path(), std::ios::binary);
        Bytes bytes(sysex::kPresetFileSize);
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        sysex::PresetRecord record{};
        if (sysex::parsePreset(bytes, record) != sysex::Status::Ok) continue;
        PresetEffects p;
        if (!readPresetEffects(record, p)) { ++refused; continue; }
        ++parsed;
        dumps[key(record.name)].push_back(fields(p));
    }

    std::size_t presets = 0, matched = 0, patched = 0;
    std::array<std::size_t, 8> agree{};
    for (const auto& f : fs::recursive_directory_iterator(kBanks / "exb", ec)) {
        if (f.path().extension() != ".exb") continue;
        MappedFile map;
        std::string error;
        if (map.open(f.path().string(), error) != MappedFile::Status::Ok) continue;
        const ByteView view = map.view();
        Container container{};
        if (!readContainer(view, f.path().string(), container, error)) continue;
        for (const TocEntry& e : container.toc) {
            std::uint32_t size = 0;
            if (e.tag != tags::E5P1 || !view.readBE32(e.fileOffset + 4, size)) continue;
            PresetEffects p;
            REQUIRE(readPresetEffects(view, Chunk{ tags::E5P1, size, e.fileOffset }, p));
            ++presets;
            patched += p.cordCount > 0 ? 1 : 0;
            if (p.a.algorithm == 0) continue;  // "Master": nothing to compare
            const auto found = dumps.find(key(e.name));
            if (found == dumps.end()) continue;
            const auto mine = fields(p);
            auto score = [&mine](const std::array<int, 8>& other) {
                int n = 0;
                for (std::size_t i = 0; i < 8; ++i) n += mine[i] == other[i] ? 1 : 0;
                return n;
            };
            const auto& best = *std::max_element(found->second.begin(), found->second.end(),
                [&](const auto& x, const auto& y) { return score(x) < score(y); });
            ++matched;
            for (std::size_t i = 0; i < 8; ++i) agree[i] += mine[i] == best[i] ? 1u : 0u;
        }
    }
    std::printf("[effects] dumps read %zu, refused %zu; bank presets %zu, with send cords %zu; matched %zu;"
                " agreement %zu %zu %zu %zu %zu %zu %zu %zu\n",
                parsed, refused, presets, patched, matched, agree[0], agree[1], agree[2], agree[3],
                agree[4], agree[5], agree[6], agree[7]);
    CHECK(refused == 0);
    CHECK(matched > 900);
    for (std::size_t i = 0; i < 8; ++i) CHECK(agree[i] * 100 >= matched * 99);
}

TEST_CASE("preset effects: dumps that send from knobs M to P reach the processors", "[effects][corpus]")
{
    std::error_code ec;
    if (kBanks.empty() || !fs::is_directory(kBanks / "syx", ec))
        SKIP("PROTEUS_TEST_BANKS is not set, or holds no syx dumps");

    std::size_t using_ = 0, heard = 0;
    for (const auto& f : fs::recursive_directory_iterator(kBanks / "syx", ec)) {
        if (!f.is_regular_file(ec) || f.file_size(ec) != sysex::kPresetFileSize) continue;
        std::ifstream in(f.path(), std::ios::binary);
        Bytes bytes(sysex::kPresetFileSize);
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        sysex::PresetRecord record{};
        if (sysex::parsePreset(bytes, record) != sysex::Status::Ok) continue;
        PresetEffects p;
        if (!readPresetEffects(record, p)) continue;
        bool fromMtoP = false, audible = false;
        for (int i = 0; i < p.cordCount; ++i)
            fromMtoP = fromMtoP || (p.cord[i].source >= 44 && p.cord[i].source <= 47);
        if (!fromMtoP) continue;
        ++using_;
        for (int bus = 0; bus < kFxBusCount; ++bus)
            audible = audible || p.send(0, bus) > 0.0f || p.send(1, bus) > 0.0f;
        heard += audible ? 1 : 0;
    }
    std::printf("[effects] dumps sending from knobs M..P %zu, of which heard %zu\n", using_, heard);
    CHECK(using_ > 1000);
    CHECK(heard * 100 >= using_ * 90);
}
