// The picker's list, read straight from the files: it must be the list the loaded bank gives.
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "proteus/Bank.h"
#include "proteus/PresetTree.h"

using namespace proteus;

TEST_CASE("a ROM's preset list reads without loading it, and is the same list", "[presettree][corpus]") {
    const char* root = std::getenv("PROTEUS_TEST_BANKS");
    if (root == nullptr) SKIP("PROTEUS_TEST_BANKS is not set.");
    double total = 0.0, worst = 0.0;
    int roms = 0;
    for (const auto& dir : std::filesystem::directory_iterator(std::string(root) + "/exb"))
        for (const auto& f : std::filesystem::directory_iterator(dir)) {
            if (f.path().extension() != ".exb") continue;
            const auto t0 = std::chrono::steady_clock::now();
            PresetTree quick;
            REQUIRE(readPresetTree(f.path().string(), quick));
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            total += s;
            worst = std::max(worst, s);
            ++roms;
            Bank bank;
            std::string error;
            REQUIRE(bank.load(f.path().string(), error));
            const PresetTree full = buildPresetTree(bank);
            INFO(f.path().string());
            REQUIRE(quick.bank == full.bank);
            REQUIRE(quick.categories.size() == full.categories.size());
            for (std::size_t c = 0; c < full.categories.size(); ++c) {
                REQUIRE(quick.categories[c].name == full.categories[c].name);
                REQUIRE(quick.categories[c].presets.size() == full.categories[c].presets.size());
                for (std::size_t i = 0; i < full.categories[c].presets.size(); ++i) {
                    REQUIRE(quick.categories[c].presets[i].name == full.categories[c].presets[i].name);
                    REQUIRE(quick.categories[c].presets[i].index == full.categories[c].presets[i].index);
                }
            }
        }
    std::printf("\n[tree] %d ROMs listed in %.1f ms, the slowest in %.1f ms\n", roms, 1000.0 * total, 1000.0 * worst);
}

TEST_CASE("something that is not a bank lists nothing", "[presettree]") {
    PresetTree t;
    CHECK_FALSE(readPresetTree("/nonexistent/none.exb", t));
    CHECK(t.categories.empty());
}
