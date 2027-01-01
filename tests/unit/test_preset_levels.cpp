// The level every preset is set to at load, checked by playing it. Corpus only: skipped without
// PROTEUS_TEST_BANKS.

#include <catch2/catch_test_macros.hpp>

#include "proteus/Bank.h"
#include "proteus/PresetLevels.h"
#include "proteus/VoiceEngine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace proteus;

namespace {

std::string bankPath(const char* rom) {
    const char* root = std::getenv("PROTEUS_TEST_BANKS");
#ifdef PROTEUS_TEST_BANKS
    if (root == nullptr) root = PROTEUS_TEST_BANKS;
#endif
    if (root == nullptr) return {};
    const auto p = std::filesystem::path(root) / "exb" / rom / (std::string(rom) + ".exb");
    return std::filesystem::exists(p) ? p.string() : std::string{};
}

class Player {
public:
    Player() : engine_(std::make_unique<VoiceEngine>()) { engine_->prepare(48000.0); }
    float peak(const Bank& bank, std::size_t preset, int key, int velocity, double seconds) {
        engine_->reset();
        engine_->publishPreset(&bank, static_cast<std::uint16_t>(preset));
        engine_->noteOn(static_cast<std::uint8_t>(key), static_cast<std::uint8_t>(velocity));
        float top = 0.0f;
        for (int b = 0; b < static_cast<int>(seconds * 48000 / 256); ++b) {
            engine_->render(l_, r_, 256);
            for (int i = 0; i < 256; ++i)
                top = std::max({ top, std::fabs(l_[i]), std::fabs(r_[i]) });
            if (engine_->activeVoiceCount() == 0) break;
        }
        return top;
    }

private:
    std::unique_ptr<VoiceEngine> engine_;
    float l_[256]{}, r_[256]{};
};

}  // namespace

TEST_CASE("no single note goes over full scale, at any key or velocity", "[levels][corpus]") {
    // Keys, velocities and a length that are NOT the ones the calibration itself plays, or this
    // would only be asking it to agree with itself.
    const int keys[] = { 27, 40, 52, 63, 69, 81, 93 };
    const int velocities[] = { 127, 115, 80, 40 };
    int played = 0, over = 0;
    float worst = 0.0f;
    std::string worstName;
    Player player;
    for (const char* rom : { "Planet Earth", "Mo'Phatt", "Orbit-3" }) {
        const std::string path = bankPath(rom);
        if (path.empty()) continue;
        Bank bank;
        std::string error;
        REQUIRE(bank.load(path, error));
        calibrateBankLevels(bank);
        for (std::size_t p = 0; p < bank.presets().size(); p += 31) {
            float top = 0.0f;
            for (int k : keys)
                for (int v : velocities) top = std::max(top, player.peak(bank, p, k, v, 1.2));
            ++played;
            if (top > 1.0f) ++over;
            if (top > worst) { worst = top; worstName = std::string(rom) + "/" + bank.presets()[p].name; }
        }
    }
    if (played == 0) { SUCCEED("skipped, no banks"); return; }
    std::printf("\n[levels] %d presets, 28 notes each: %d go over 1.0, the loudest is %.2f (%s)\n",
                played, over, static_cast<double>(worst), worstName.c_str());
    // Free-running LFOs and random cords make the same key louder on one strike than another, so a
    // few can always beat a finite search. The output limiter is there for those.
    CHECK(over * 12 <= played);
    CHECK(worst < 1.5f);
}

TEST_CASE("layers that stop answering below full velocity are heard by the calibration", "[levels][corpus]") {
    // These peaked at up to 2.7 when every preset was measured at velocity 127 alone: their loud
    // layer ends at a velocity below it.
    const std::string path = bankPath("Planet Earth");
    if (path.empty()) { SUCCEED("skipped, no banks"); return; }
    Bank bank;
    std::string error;
    REQUIRE(bank.load(path, error));
    calibrateBankLevels(bank);
    Player player;
    for (const char* name : { "pr1:VelAshiko4", "pr1:Vel Rattle", "pr2:VelSeedShake", "pr1:ClayBng w" }) {
        const Bank::Preset* preset = bank.findPreset(name);
        REQUIRE(preset != nullptr);
        const auto index = static_cast<std::size_t>(preset - bank.presets().data());
        float top = 0.0f;
        for (int k : { 36, 48, 60, 72, 84 })
            for (int v : { 127, 110, 90, 60 }) top = std::max(top, player.peak(bank, index, k, v, 0.4));
        INFO(name << " peaks at " << top);
        CHECK(top < 1.1f);
        CHECK(top > 0.2f);
    }
}

TEST_CASE("before it is measured a preset is quiet, not clipping", "[levels][corpus]") {
    const std::string path = bankPath("Planet Earth");
    if (path.empty()) { SUCCEED("skipped, no banks"); return; }
    Bank bank;
    std::string error;
    REQUIRE(bank.load(path, error));
    std::vector<float> standIn;
    for (const auto& p : bank.presets()) standIn.push_back(p.trimGain);
    CHECK_FALSE(bank.levelsCalibrated());
    REQUIRE(calibrateBankLevels(bank));
    CHECK(bank.levelsCalibrated());
    int over = 0;
    for (std::size_t i = 0; i < standIn.size(); ++i) {
        const auto& p = bank.presets()[i];
        CHECK(p.levelState == Bank::Preset::LevelState::Measured);
        if (p.trimGain >= Bank::kPresetTrimCeiling) continue;      // quiet, and held at the ceiling
        if (Bank::kCalibratedPeakTarget * standIn[i] / p.trimGain > 1.0f) ++over;
    }
    std::printf("\n[levels] %d of %zu presets would go over 1.0 on the stand-in level\n", over, standIn.size());
    CHECK(over * 100 <= static_cast<int>(standIn.size()));
}

TEST_CASE("one preset at a time, and the same answer as the whole bank", "[levels][corpus]") {
    const std::string path = bankPath("Planet Earth");
    if (path.empty()) { SUCCEED("skipped, no banks"); return; }
    Bank one, all;
    std::string error;
    REQUIRE(one.load(path, error));
    REQUIRE(all.load(path, error));
    REQUIRE(calibrateBankLevels(all));
    const float untouched = one.presets()[1].trimGain;
    for (std::size_t i : { std::size_t{0}, std::size_t{117}, std::size_t{288} }) {
        CHECK(calibratePreset(one, i));
        // Random cords make two measurements of one preset differ, and it is the same preset.
        CHECK(std::fabs(std::log2(one.presets()[i].trimGain / all.presets()[i].trimGain)) < 0.5f);
        const float first = one.presets()[i].trimGain;
        CHECK(calibratePreset(one, i));                            // already done: not done again
        CHECK(one.presets()[i].trimGain == first);
    }
    CHECK(one.presets()[1].trimGain == untouched);
    CHECK_FALSE(calibratePreset(one, one.presets().size()));
}

TEST_CASE("a run can be stopped, kept, and picked up again", "[levels][corpus]") {
    const std::string path = bankPath("Planet Earth");
    if (path.empty()) { SUCCEED("skipped, no banks"); return; }
    using State = Bank::Preset::LevelState;
    Bank bank;
    std::string error;
    REQUIRE(bank.load(path, error));

    std::atomic<bool> stop{false};
    bool finished = true;
    std::thread runner([&] { finished = calibrateBankLevels(bank, {}, { &stop, 2 }); });

    // Meanwhile the bank is played, and presets are chosen from it, as they would be.
    Player player;
    for (std::size_t p = 500; p > 490; --p) {
        CHECK(calibratePreset(bank, p));
        CHECK(player.peak(bank, p, 60, 110, 0.05) <= 1.2f);
    }
    const auto asked = std::chrono::steady_clock::now();
    stop = true;
    runner.join();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - asked).count();
    std::printf("\n[levels] stopped %.1f ms after being asked\n", ms);
    CHECK(ms < 250.0);
    CHECK_FALSE(finished);
    CHECK_FALSE(bank.levelsCalibrated());
    int measured = 0;
    for (const auto& p : bank.presets()) {
        CHECK(p.levelState != State::Measuring);                   // none left half-way
        measured += p.levelState == State::Measured;
    }
    CHECK(measured >= 10);

    // What it got is worth keeping.
    const std::uint64_t key = calibrationKey(1234, 5678);
    const auto bytes = saveLevels(bank, key);
    CHECK(bytes.size() == 24 + 4 * bank.presets().size());
    Bank again;
    REQUIRE(again.load(path, error));

    // Another file, another time, another envelope or a damaged byte: refused, and nothing changed.
    const float before = again.presets()[500].trimGain;
    CHECK_FALSE(restoreLevels(again, calibrationKey(1235, 5678), bytes.data(), bytes.size()));
    CHECK_FALSE(restoreLevels(again, calibrationKey(1234, 5679), bytes.data(), bytes.size()));
    CalibrationState other;
    other.defaultEnvelope.seconds[0] = 0.5f;
    CHECK(calibrationKey(1234, 5678, other) != key);
    auto bad = bytes;
    bad[200] ^= 1;
    CHECK_FALSE(restoreLevels(again, key, bad.data(), bad.size()));
    CHECK_FALSE(restoreLevels(again, key, bytes.data(), bytes.size() - 1));
    CHECK_FALSE(restoreLevels(again, key, nullptr, 0));
    CHECK(again.presets()[500].trimGain == before);

    REQUIRE(restoreLevels(again, key, bytes.data(), bytes.size()));
    for (std::size_t i = 0; i < bank.presets().size(); ++i) {
        CHECK(again.presets()[i].levelState == bank.presets()[i].levelState);
        CHECK(again.presets()[i].trimGain == bank.presets()[i].trimGain);
    }
    CHECK_FALSE(again.levelsCalibrated());

    // And the rest is finished without measuring those again.
    const float kept = again.presets()[500].trimGain;
    REQUIRE(calibrateBankLevels(again));
    CHECK(again.levelsCalibrated());
    CHECK(again.presets()[500].trimGain == kept);

    const auto whole = saveLevels(again, key);
    REQUIRE(bank.load(path, error));
    REQUIRE(restoreLevels(bank, key, whole.data(), whole.size()));
    CHECK(bank.levelsCalibrated());
}
