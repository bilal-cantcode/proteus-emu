#include "proteus/PresetTree.h"

#include "proteus/Bank.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>

using namespace proteus;

#ifdef PROTEUS_TEST_BANKS

namespace {
std::string banksDir() { return PROTEUS_TEST_BANKS; }
}  // namespace

TEST_CASE("the preset tree files every preset in a bank exactly once", "[presettree][corpus]")
{
    // The property a picker depends on: if the tree drops a preset, that preset becomes
    // unreachable in the UI and nobody finds out until a player goes looking for it.
    Bank bank;
    std::string error;
    const std::string path = banksDir() + "/exb/Xtreme Lead-1/Xtreme Lead-1.exb";
    REQUIRE(bank.load(path, error));

    const PresetTree tree = buildPresetTree(bank);
    CHECK(tree.bank == bank.name());
    REQUIRE(tree.presetCount() == bank.presets().size());

    // Every index appears once and only once, and points at the preset it claims.
    std::vector<int> seen(bank.presets().size(), 0);
    for (const auto& cat : tree.categories) {
        CHECK_FALSE(cat.name.empty());
        CHECK_FALSE(cat.presets.empty());
        for (const auto& e : cat.presets) {
            REQUIRE(e.index < bank.presets().size());
            ++seen[e.index];
            CHECK(e.name == bank.presets()[e.index].name);
        }
    }
    for (std::size_t i = 0; i < seen.size(); ++i) {
        INFO("preset " << i << " '" << bank.presets()[i].name << "' appears " << seen[i] << " times");
        REQUIRE(seen[i] == 1);
    }
}

TEST_CASE("the tree uses the ROM's own category words", "[presettree][corpus]")
{
    Bank bank;
    std::string error;
    REQUIRE(bank.load(banksDir() + "/exb/Xtreme Lead-1/Xtreme Lead-1.exb", error));
    const PresetTree tree = buildPresetTree(bank);

    // This bank sets groupName, so the categories must be real words and not three-letter codes.
    const auto hasCategory = [&](const char* want) {
        return std::any_of(tree.categories.begin(), tree.categories.end(),
                           [&](const PresetTree::Category& c) { return c.name == want; });
    };
    CHECK(hasCategory("Bass"));
    CHECK(hasCategory("Arpeggiated"));
    CHECK(tree.categories.size() > 5);

    // Case variants must have merged: "BEATS"/"BEATs"/"Beats" is one category typed three ways.
    for (std::size_t i = 1; i < tree.categories.size(); ++i) {
        std::string a = tree.categories[i - 1].name, b = tree.categories[i].name;
        std::transform(a.begin(), a.end(), a.begin(), ::tolower);
        std::transform(b.begin(), b.end(), b.begin(), ::tolower);
        INFO("adjacent categories '" << tree.categories[i - 1].name << "' and '"
             << tree.categories[i].name << "' fold to the same key");
        CHECK(a != b);
    }
}

TEST_CASE("a bank that sets no category still yields a reachable tree", "[presettree][corpus]")
{
    // SP-1200 sets groupName on none of its 346 presets and uses no name prefixes either. The
    // tree must still contain all of them rather than inventing a category or losing them.
    Bank bank;
    std::string error;
    if (!bank.load(banksDir() + "/exb/SP-1200/SP-1200.exb", error)) {
        WARN("SP-1200 not present; skipping");
        return;
    }
    const PresetTree tree = buildPresetTree(bank);
    REQUIRE(tree.presetCount() == bank.presets().size());
    REQUIRE(tree.categories.size() == 1);
    CHECK(tree.categories.front().name == std::string(kUncategorised));
}

#endif  // PROTEUS_TEST_BANKS
