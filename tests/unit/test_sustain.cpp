// test_sustain.cpp — the sustain pedal in the engine. A stuck note is graded with a crash (docs/11), so
// most of this is about letting go.

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>
#include <vector>

#include "proteus/Bank.h"
#include "proteus/VoiceEngine.h"

using namespace proteus;

namespace {

const Bank* bankOrNull() {
#ifdef PROTEUS_TEST_BANKS
    static const std::unique_ptr<Bank> bank = [] {
        auto b = std::make_unique<Bank>();
        std::string error;
        return b->load(std::string(PROTEUS_TEST_BANKS) + "/exb/Xtreme Lead-1/Xtreme Lead-1.exb", error)
                   ? std::move(b) : nullptr;
    }();
    return bank.get();
#else
    return nullptr;
#endif
}

bool wired(const LayerProgram* lp) {
    for (std::size_t i = 0; lp != nullptr && lp->valid && i < lp->cords.count; ++i)
        if (lp->cords.cord[i].dest == ModDest::KeySustain) return true;
    return false;
}

/// The first preset whose every layer carries the pedal cord (`want`), or whose none does, that gives at
/// least two voices at key 60.
int presetWhere(const Bank& bank, bool want) {
    for (std::size_t i = 0; i < bank.presets().size(); ++i) {
        const auto& p = bank.presets()[i];
        bool all = p.layerCount > 0;
        for (std::uint32_t l = 0; l < p.layerCount; ++l)
            all = all && wired(bank.layerProgram(p.firstLayer + l)) == want;
        if (!all) continue;
        auto e = std::make_unique<VoiceEngine>();
        e->prepare(48000.0);
        e->publishPreset(&bank, static_cast<std::uint16_t>(i));
        e->noteOn(60, 100);
        if (e->activeVoiceCount() >= 2) return static_cast<int>(i);
    }
    return -1;
}

struct Play {
    std::unique_ptr<VoiceEngine> e = std::make_unique<VoiceEngine>();
    std::vector<float> l = std::vector<float>(64), r = l;
    explicit Play(const Bank& bank, int preset) {
        e->prepare(48000.0);
        for (int p = 0; p < 2; ++p) e->publishPreset(p, &bank, static_cast<std::uint16_t>(preset));
    }
    void pedal(bool down, int part = 0) {
        auto c = e->partControllers(part);
        c.foot[0] = down ? 1.0f : 0.0f;
        e->setPartControllers(part, c);
    }
    void run(int blocks) { for (int i = 0; i < blocks; ++i) e->render(l.data(), r.data(), 64); }
};

}  // namespace

TEST_CASE("the pedal holds a note past its key-up and lets it go", "[sustain][banks]") {
    const Bank* bank = bankOrNull();
    if (bank == nullptr) SKIP("no banks");
    for (const bool cord : { true, false }) {
        const int preset = presetWhere(*bank, cord);
        if (preset < 0) continue;
        INFO("preset " << preset << (cord ? ", wired" : ", no pedal cord anywhere"));
        Play p(*bank, preset);
        p.pedal(true);
        p.e->noteOn(60, 100);
        const int n = p.e->heldVoiceCount();
        p.run(2);
        p.e->noteOff(60);
        CHECK(p.e->heldVoiceCount() == n);
        p.pedal(false);
        CHECK(p.e->heldVoiceCount() == 0);

        // A key still under a finger when the pedal lifts stays.
        p.pedal(true);
        p.e->noteOn(64, 100);
        p.pedal(false);
        CHECK(p.e->heldVoiceCount() > 0);
        p.e->noteOff(64);
        CHECK(p.e->heldVoiceCount() == 0);
    }
}

TEST_CASE("the pedal belongs to its part", "[sustain][banks]") {
    const Bank* bank = bankOrNull();
    if (bank == nullptr) SKIP("no banks");
    Play p(*bank, presetWhere(*bank, true));
    p.pedal(true, 1);
    p.e->noteOn(0, 60, 100);
    p.e->noteOn(1, 60, 100);
    p.e->noteOff(0, 60);
    const int both = p.e->heldVoiceCount();
    CHECK(both > 0);
    p.e->noteOff(1, 60);
    CHECK(p.e->heldVoiceCount() == both);
    p.pedal(false, 1);
    CHECK(p.e->heldVoiceCount() == 0);
}

TEST_CASE("taking the cord off a layer takes the pedal off it", "[sustain][edits][banks]") {
    const Bank* bank = bankOrNull();
    if (bank == nullptr) SKIP("no banks");
    const int preset = presetWhere(*bank, true);
    Play p(*bank, preset);
    const auto& ps = bank->presets()[static_cast<std::size_t>(preset)];
    PlayerEdits edits{};
    for (std::uint32_t l = 0; l < ps.layerCount && l < kEditLayers; ++l)
        for (int k = 0; k < kUserCordCount; ++k)
            if (bank->layerProgram(ps.firstLayer + l)->cords.cord[k].dest == ModDest::KeySustain) {
                edits.layer[l].anyCord = true;
                edits.layer[l].cord[k].amount01 = -1.0f;
            }
    p.e->setPlayerEdits(edits);
    p.pedal(true);
    p.e->noteOn(60, 100);
    p.e->noteOff(60);
    CHECK(p.e->heldVoiceCount() == 0);
}

TEST_CASE("nothing is stranded by transpose, stealing, panic or a shared pool", "[sustain][stealing][banks]") {
    const Bank* bank = bankOrNull();
    if (bank == nullptr) SKIP("no banks");
    const int preset = presetWhere(*bank, true);

    SECTION("the part's transpose moves while the key is down") {
        Play p(*bank, preset);
        p.e->noteOn(0, 60, 100);
        VoiceEngine::PartState ps{};
        ps.transpose = 7;
        p.e->setPart(0, ps);
        p.e->noteOff(0, 60);
        CHECK(p.e->heldVoiceCount() == 0);
    }
    SECTION("one part's note parked on a voice stolen from another") {
        Play p(*bank, preset);
        for (int k = 20; k < 110; ++k) p.e->noteOn(0, static_cast<std::uint8_t>(k), 100);
        for (int k = 40; k < 60; ++k) p.e->noteOn(1, static_cast<std::uint8_t>(k), 100);
        CHECK(p.e->pendingVoiceCount() > 0);
        for (int k = 40; k < 60; ++k) p.e->noteOff(1, static_cast<std::uint8_t>(k));
        for (int k = 20; k < 110; ++k) p.e->noteOff(0, static_cast<std::uint8_t>(k));
        p.run(20);
        CHECK(p.e->heldVoiceCount() == 0);
    }
    SECTION("keys let go under the pedal while their notes are still parked") {
        Play p(*bank, preset);
        p.pedal(true);
        for (int k = 20; k < 110; ++k) p.e->noteOn(0, static_cast<std::uint8_t>(k), 100);
        for (int k = 20; k < 110; ++k) p.e->noteOff(0, static_cast<std::uint8_t>(k));
        p.run(20);
        CHECK(p.e->heldVoiceCount() > 0);
        p.pedal(false);
        p.run(20);
        CHECK(p.e->heldVoiceCount() == 0);
    }
    SECTION("panic with the pedal down") {
        Play p(*bank, preset);
        p.pedal(true);
        p.e->noteOn(60, 100);
        p.e->noteOff(60);
        p.e->allNotesOff(0);
        CHECK(p.e->activeVoiceCount() == 0);
        // And what is played next is still held by a pedal that is still down.
        p.e->noteOn(60, 100);
        p.e->noteOff(60);
        CHECK(p.e->heldVoiceCount() > 0);
        p.e->prepare(44100.0);
        CHECK(p.e->partControllers(0).foot[0] == 0.0f);
    }
}
