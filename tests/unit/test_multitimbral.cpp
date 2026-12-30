// The 16-part engine: ADR 0004's decisions, each one asserted.
//
// The gates (mute, solo, key range, velocity range, transpose) and the shared pool's stealing
// floor all need a real preset to produce a voice at all, so those cases need banks and skip
// cleanly without them. The shape assertions do not.
//
// No preset name, sample name or byte of sample data appears here (CLAUDE.md rule 1).
#include "proteus/Bank.h"
#include "proteus/VoiceEngine.h"

#include <memory>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace proteus;
using Catch::Approx;

namespace {

#ifdef PROTEUS_TEST_BANKS
const std::string kBanksDir = PROTEUS_TEST_BANKS;
const bool kHaveBanks = true;
#else
const std::string kBanksDir;
constexpr bool kHaveBanks = false;
#endif

/// One bank, loaded once. Which bank does not matter here — these cases are about the engine's
/// part dimension, not about any preset's content.
const Bank* testBank() {
    static Bank bank;
    static const bool ok = [] {
        if (!kHaveBanks) return false;
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::path(kBanksDir) / "exb";
        if (!std::filesystem::is_directory(dir, ec)) return false;
        for (std::filesystem::recursive_directory_iterator it(dir, ec), end; it != end && !ec;
             it.increment(ec)) {
            if (it->path().extension() != ".exb") continue;
            std::string error;
            if (bank.load(it->path().string(), error)) return true;
        }
        return false;
    }();
    return ok ? &bank : nullptr;
}

struct Buses {
    std::vector<float> l[VoiceEngine::kNumBuses];
    std::vector<float> r[VoiceEngine::kNumBuses];
    float* pl[VoiceEngine::kNumBuses]{};
    float* pr[VoiceEngine::kNumBuses]{};

    explicit Buses(int n) {
        for (int b = 0; b < VoiceEngine::kNumBuses; ++b) {
            l[b].assign(static_cast<std::size_t>(n), 0.0f);
            r[b].assign(static_cast<std::size_t>(n), 0.0f);
            pl[b] = l[b].data();
            pr[b] = r[b].data();
        }
    }
};

float peak(const std::vector<float>& v) {
    float m = 0.0f;
    for (float x : v) { const float a = x < 0.0f ? -x : x; if (a > m) m = a; }
    return m;
}

/// Renders until something sounds, or gives up. Returns the peak seen.
float peakOver(VoiceEngine& e, int blocks, int blockLen) {
    std::vector<float> l(static_cast<std::size_t>(blockLen));
    std::vector<float> r(static_cast<std::size_t>(blockLen));
    float m = 0.0f;
    for (int i = 0; i < blocks; ++i) {
        e.render(l.data(), r.data(), blockLen);
        const float p = peak(l) > peak(r) ? peak(l) : peak(r);
        if (p > m) m = p;
    }
    return m;
}

}  // namespace

TEST_CASE("the engine is 16 parts and 128 voices", "[multitimbral]") {
    // ADR 0004, and the manual's opening line: "128 voice polyphony".
    STATIC_REQUIRE(VoiceEngine::kMaxVoices == 128);
    STATIC_REQUIRE(VoiceEngine::kNumParts == 16);
    STATIC_REQUIRE(VoiceEngine::kNumBuses == 3);          // Main, Sub 1, Sub 2
    STATIC_REQUIRE(VoiceEngine::kMaxVoices % VoiceEngine::kLanes == 0);
}

TEST_CASE("an out-of-range part is ignored, not clamped onto part 0", "[multitimbral]") {
    // A note arriving on a channel the instrument does not have must be silent. Clamping it to
    // part 0 would make it land somewhere surprising and audible.
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    REQUIRE_FALSE(engine.publishPreset(-1, testBank(), 0));
    REQUIRE_FALSE(engine.publishPreset(VoiceEngine::kNumParts, testBank(), 0));
    REQUIRE(engine.presetIndex(-1) == 0);
    REQUIRE(engine.activeVoiceCount(VoiceEngine::kNumParts) == 0);

    engine.noteOn(-1, 60, 100);
    engine.noteOn(VoiceEngine::kNumParts, 60, 100);
    REQUIRE(engine.activeVoiceCount() == 0);
}

TEST_CASE("solo beats mute, and any solo silences every unsoloed part", "[multitimbral]") {
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);

    REQUIRE_FALSE(engine.anySoloed());
    for (int p = 0; p < VoiceEngine::kNumParts; ++p) REQUIRE(engine.partAudible(p));

    VoiceEngine::PartState ps{};
    ps.mute = true;
    engine.setPart(3, ps);
    REQUIRE_FALSE(engine.partAudible(3));
    REQUIRE(engine.partAudible(4));

    // Soloing part 5 silences every other part, part 3 included and part 4 as well.
    VoiceEngine::PartState solo{};
    solo.solo = true;
    engine.setPart(5, solo);
    REQUIRE(engine.anySoloed());
    REQUIRE(engine.partAudible(5));
    REQUIRE_FALSE(engine.partAudible(4));
    REQUIRE_FALSE(engine.partAudible(3));

    // A part that is BOTH soloed and muted sounds: pressing solo on it is the later intent.
    VoiceEngine::PartState both{};
    both.solo = true;
    both.mute = true;
    engine.setPart(3, both);
    REQUIRE(engine.partAudible(3));
}

TEST_CASE("each part selects its own preset independently", "[multitimbral][banks]") {
    if (testBank() == nullptr) { SKIP("no banks"); }
    const Bank* bank = testBank();
    if (bank->presets().size() < 4) { SKIP("bank too small"); }

    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);

    REQUIRE(engine.publishPreset(0, bank, 0));
    REQUIRE(engine.publishPreset(1, bank, 1));
    REQUIRE(engine.publishPreset(2, bank, 2));

    REQUIRE(engine.presetIndex(0) == 0);
    REQUIRE(engine.presetIndex(1) == 1);
    REQUIRE(engine.presetIndex(2) == 2);
    REQUIRE(engine.hasPreset(0));
    REQUIRE(engine.hasPreset(1));
    REQUIRE_FALSE(engine.hasPreset(7));          // never published

    // Clearing one part leaves the others alone -- the publish handshake is per part.
    engine.clearPreset(1);
    REQUIRE_FALSE(engine.hasPreset(1));
    REQUIRE(engine.hasPreset(0));
    REQUIRE(engine.presetIndex(2) == 2);
}

TEST_CASE("a note counts against the part that played it", "[multitimbral][banks]") {
    if (testBank() == nullptr) { SKIP("no banks"); }
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    REQUIRE(engine.publishPreset(0, testBank(), 0));
    REQUIRE(engine.publishPreset(9, testBank(), 0));

    engine.noteOn(0, 60, 100);
    engine.noteOn(9, 64, 100);
    REQUIRE(engine.activeVoiceCount(0) > 0);
    REQUIRE(engine.activeVoiceCount(9) > 0);
    REQUIRE(engine.activeVoiceCount(5) == 0);
    REQUIRE(engine.activeVoiceCount() >= 2);

    // Panicking one part leaves the other playing. This is what makes a part usable live.
    engine.allNotesOff(9);
    REQUIRE(engine.activeVoiceCount(9) == 0);
    REQUIRE(engine.activeVoiceCount(0) > 0);
}

TEST_CASE("mute gates a part without touching the others", "[multitimbral][banks]") {
    if (testBank() == nullptr) { SKIP("no banks"); }
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    REQUIRE(engine.publishPreset(0, testBank(), 0));
    REQUIRE(engine.publishPreset(1, testBank(), 0));

    VoiceEngine::PartState muted{};
    muted.mute = true;
    engine.setPart(0, muted);

    engine.noteOn(0, 60, 100);
    REQUIRE(engine.activeVoiceCount(0) == 0);     // gated before a voice was taken
    engine.noteOn(1, 60, 100);
    REQUIRE(engine.activeVoiceCount(1) > 0);
}

TEST_CASE("key and velocity range gate on the note AS PLAYED", "[multitimbral][banks]") {
    if (testBank() == nullptr) { SKIP("no banks"); }
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    REQUIRE(engine.publishPreset(0, testBank(), 0));

    VoiceEngine::PartState ps{};
    ps.keyLow = 60; ps.keyHigh = 72;
    ps.velLow = 64; ps.velHigh = 127;
    engine.setPart(0, ps);

    engine.noteOn(0, 59, 100);                    // below the split
    REQUIRE(engine.activeVoiceCount(0) == 0);
    engine.noteOn(0, 73, 100);                    // above it
    REQUIRE(engine.activeVoiceCount(0) == 0);
    engine.noteOn(0, 65, 40);                     // in range, too soft
    REQUIRE(engine.activeVoiceCount(0) == 0);
    engine.noteOn(0, 65, 100);                    // in both windows
    REQUIRE(engine.activeVoiceCount(0) > 0);
}

TEST_CASE("transpose shifts the note AND its key-up still releases it",
          "[multitimbral][banks]") {
    // The stuck-note trap. noteOn transposes, so noteOff has to transpose the same way or the
    // voice is never released and the part fills up. docs/11 grades a stuck note with a crash.
    if (testBank() == nullptr) { SKIP("no banks"); }
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    REQUIRE(engine.publishPreset(0, testBank(), 0));

    VoiceEngine::PartState ps{};
    ps.transpose = -12;
    engine.setPart(0, ps);

    engine.noteOn(0, 60, 100);
    const int held = engine.activeVoiceCount(0);
    REQUIRE(held > 0);

    engine.noteOff(0, 60);                        // the key the player actually lifted
    // Released, not killed: the voice is still active but no longer held.
    std::vector<float> l(256), r(256);
    for (int i = 0; i < 400; ++i) engine.render(l.data(), r.data(), 256);
    REQUIRE(engine.activeVoiceCount(0) == 0);
}

TEST_CASE("a part transposed off the keyboard takes no voice", "[multitimbral][banks]") {
    if (testBank() == nullptr) { SKIP("no banks"); }
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    REQUIRE(engine.publishPreset(0, testBank(), 0));

    VoiceEngine::PartState ps{};
    ps.transpose = 24;
    engine.setPart(0, ps);

    engine.noteOn(0, 120, 100);                   // 120 + 24 = 144, off the end
    REQUIRE(engine.activeVoiceCount(0) == 0);
    engine.noteOff(0, 120);                       // must not throw or strand anything
    REQUIRE(engine.activeVoiceCount(0) == 0);
}

TEST_CASE("a part on Sub 1 renders to bus 1 and not to Main", "[multitimbral][banks]") {
    if (testBank() == nullptr) { SKIP("no banks"); }
    const int kLen = 512;

    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    REQUIRE(engine.publishPreset(4, testBank(), 0));

    VoiceEngine::PartState ps{};
    ps.outputBus = 1;                             // Sub 1
    engine.setPart(4, ps);

    engine.noteOn(4, 60, 110);

    Buses buses(kLen);
    float mainPeak = 0.0f, sub1Peak = 0.0f, sub2Peak = 0.0f;
    for (int i = 0; i < 40; ++i) {
        engine.renderBuses(buses.pl, buses.pr, VoiceEngine::kNumBuses, kLen);
        const float m = peak(buses.l[0]) > peak(buses.r[0]) ? peak(buses.l[0]) : peak(buses.r[0]);
        const float s1 = peak(buses.l[1]) > peak(buses.r[1]) ? peak(buses.l[1]) : peak(buses.r[1]);
        const float s2 = peak(buses.l[2]) > peak(buses.r[2]) ? peak(buses.l[2]) : peak(buses.r[2]);
        if (m > mainPeak) mainPeak = m;
        if (s1 > sub1Peak) sub1Peak = s1;
        if (s2 > sub2Peak) sub2Peak = s2;
    }

    INFO("main " << mainPeak << "  sub1 " << sub1Peak << "  sub2 " << sub2Peak);
    REQUIRE(sub1Peak > 0.0f);                     // it sounds
    REQUIRE(mainPeak == 0.0f);                    // and not on Main
    REQUIRE(sub2Peak == 0.0f);
}

TEST_CASE("render() sums every bus, so a stereo-only host still hears every part",
          "[multitimbral][banks]") {
    // ADR 0004: the plugin "never forces a 17-bus setup on someone who only wants to play".
    if (testBank() == nullptr) { SKIP("no banks"); }
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    REQUIRE(engine.publishPreset(2, testBank(), 0));

    VoiceEngine::PartState ps{};
    ps.outputBus = 2;                             // Sub 2
    engine.setPart(2, ps);

    engine.noteOn(2, 60, 110);
    REQUIRE(peakOver(engine, 40, 512) > 0.0f);
}

TEST_CASE("a part at its floor is not robbed by a busy one", "[multitimbral][banks]") {
    // ADR 0004's bar, in its own words: "a busy drum part cannot silence a held lead".
    if (testBank() == nullptr) { SKIP("no banks"); }
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    REQUIRE(engine.publishPreset(0, testBank(), 0));
    REQUIRE(engine.publishPreset(1, testBank(), 0));

    // The lead: a few held notes on part 0, at or under the floor.
    engine.noteOn(0, 60, 100);
    const int lead = engine.activeVoiceCount(0);
    REQUIRE(lead > 0);

    // The drum part: hammer part 1 well past the pool.
    for (int n = 0; n < 400; ++n)
        engine.noteOn(1, static_cast<std::uint8_t>(36 + (n % 24)), 110);

    INFO("lead voices left: " << engine.activeVoiceCount(0) << " of " << lead
                              << ", steals " << engine.stealCount());
    REQUIRE(engine.stealCount() > 0);             // the pool really did run out
    REQUIRE(engine.activeVoiceCount(0) > 0);      // and the lead survived it
}

TEST_CASE("a part robs itself before it robs a neighbour", "[multitimbral][banks]") {
    if (testBank() == nullptr) { SKIP("no banks"); }
    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    for (int p = 0; p < 4; ++p) REQUIRE(engine.publishPreset(p, testBank(), 0));

    // Fill three parts evenly, well above the floor, then hammer one of them.
    for (int p = 0; p < 3; ++p)
        for (int n = 0; n < 12; ++n)
            engine.noteOn(p, static_cast<std::uint8_t>(48 + n), 100);

    const int before1 = engine.activeVoiceCount(1);
    const int before2 = engine.activeVoiceCount(2);
    for (int n = 0; n < 200; ++n)
        engine.noteOn(0, static_cast<std::uint8_t>(60 + (n % 12)), 100);

    INFO("part1 " << before1 << " -> " << engine.activeVoiceCount(1)
                  << ", part2 " << before2 << " -> " << engine.activeVoiceCount(2));
    // Neither neighbour is wiped out: the floor holds for both.
    REQUIRE(engine.activeVoiceCount(1) > 0);
    REQUIRE(engine.activeVoiceCount(2) > 0);
}

TEST_CASE("part volume scales the part and nothing else", "[multitimbral][banks]") {
    if (testBank() == nullptr) { SKIP("no banks"); }

    auto peakWithVolume = [](float vol) {
        auto engineOwned = std::make_unique<VoiceEngine>();
        VoiceEngine& engine = *engineOwned;
        engine.prepare(48000.0);
        REQUIRE(engine.publishPreset(0, testBank(), 0));
        VoiceEngine::PartState ps{};
        ps.volume = vol;
        engine.setPart(0, ps);
        engine.noteOn(0, 60, 110);
        return peakOver(engine, 40, 512);
    };

    const float full = peakWithVolume(1.0f);
    const float half = peakWithVolume(0.5f);
    const float off  = peakWithVolume(0.0f);

    INFO("full " << full << "  half " << half << "  off " << off);
    REQUIRE(full > 0.0f);
    REQUIRE(off == 0.0f);                         // a part at zero is silent
    REQUIRE(half < full);                         // and the fader does something monotonic
}
