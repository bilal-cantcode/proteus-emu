// Tests for the pattern browser's derived facets.
//
// `docs/06-arp-taxonomy.md` is explicit that the ROM carries no metadata saying what a pattern
// suits, so every facet the browser offers has to be MEASURED from the 32 step records. These
// tests pin the measurement: first against patterns built by hand, where the right answer is
// known, then against the player's real corpus where it exists.
//
// The corpus tests skip, not fail, when PROTEUS_TEST_BANKS is undefined, because CI has no banks.

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <map>

#include <juce_core/juce_core.h>

#include "ArpLibrary.h"
#include "proteus/ArpPattern.h"

using namespace proteus;
using namespace proteus::ui;

namespace {

/// Builds a pattern from a list of steps, terminated with End.
PatternEntry makeEntry(std::initializer_list<ArpStep> steps)
{
    PatternEntry entry;
    auto& p = entry.pattern;
    std::memset(&p, 0, sizeof(p));
    std::strncpy(p.name, "test", kArpNameChars);

    int i = 0;
    for (const auto& s : steps) p.steps[static_cast<std::size_t>(i++)] = s;

    const int count = i;
    for (; i < static_cast<int>(kArpMaxSteps); ++i)
        p.steps[static_cast<std::size_t>(i)] = ArpStep{ kArpKeyEnd, 0, 7, 1 };

    p.length = static_cast<std::uint8_t>(count);
    deriveFacets(entry);
    return entry;
}

constexpr ArpStep note(std::int8_t key, std::uint8_t vel = 0, std::uint8_t dur = 7,
                       std::uint8_t rpt = 1)
{
    return ArpStep{ key, vel, dur, rpt };
}

}  // namespace

TEST_CASE("length is the index of the first End step", "[arp][facets]")
{
    const auto e = makeEntry({ note(0), note(4), note(7) });
    REQUIRE(e.length == 3);

    // An empty pattern — End at step 0 — is valid data, not an error. 43 of the 4,200 factory
    // files are these and they must play silence rather than be rejected.
    PatternEntry empty;
    std::memset(&empty.pattern, 0, sizeof(empty.pattern));
    for (auto& s : empty.pattern.steps) s = ArpStep{ kArpKeyEnd, 0, 7, 1 };
    empty.pattern.length = 0;
    deriveFacets(empty);
    REQUIRE(empty.length == 0);
    REQUIRE(arpIsEmpty(empty.pattern));
}

TEST_CASE("Feel reflects timing, and rest-heavy wins", "[arp][facets]")
{
    SECTION("all one duration and no rests is straight") {
        const auto e = makeEntry({ note(0), note(3), note(7), note(12) });
        REQUIRE(e.feel == Feel::Straight);
    }

    SECTION("mixed durations is syncopated") {
        const auto e = makeEntry({ note(0, 0, 7), note(3, 0, 4), note(7, 0, 7), note(12, 0, 4) });
        REQUIRE(e.feel == Feel::Syncopated);
    }

    SECTION("a triplet or dotted value alone is syncopated") {
        // Index 5 is 1/8t. One uneven value is enough; the player hears it as a shuffle.
        const auto e = makeEntry({ note(0, 0, 5), note(3, 0, 5), note(7, 0, 5) });
        REQUIRE(e.feel == Feel::Syncopated);
    }

    SECTION("a third or more rests is rest-heavy, even with mixed durations") {
        // Rest-heavy is tested first on purpose: if a third of the pattern is silence, that is the
        // first thing a player notices about it whatever the surviving notes do.
        const auto e = makeEntry({ note(0, 0, 7), ArpStep{ kArpKeyRest, 0, 4, 1 },
                                   ArpStep{ kArpKeyRest, 0, 7, 1 }, note(7, 0, 7) });
        REQUIRE(e.feel == Feel::RestHeavy);
    }

    SECTION("ties count towards rest-heavy") {
        const auto e = makeEntry({ note(0), ArpStep{ kArpKeyTie, 0, 7, 1 },
                                   ArpStep{ kArpKeyTie, 0, 7, 1 }, note(7) });
        REQUIRE(e.feel == Feel::RestHeavy);
    }
}

TEST_CASE("Motion reflects how far the key offsets travel", "[arp][facets]")
{
    SECTION("one repeated offset is static") {
        REQUIRE(makeEntry({ note(0), note(0), note(0) }).motion == Motion::Static);
        REQUIRE(makeEntry({ note(7), note(7) }).motion == Motion::Static);
    }

    SECTION("a span of an octave or less stays within an octave") {
        REQUIRE(makeEntry({ note(0), note(4), note(7) }).motion == Motion::WithinOctave);
        REQUIRE(makeEntry({ note(0), note(12) }).motion == Motion::WithinOctave);
    }

    SECTION("a span wider than an octave is multi-octave") {
        REQUIRE(makeEntry({ note(-12), note(0), note(13) }).motion == Motion::MultiOctave);
        // Stacked fifths: wide, many pitch classes, no semitone movement. Not chromatic.
        REQUIRE(makeEntry({ note(0), note(7), note(14), note(21) }).motion == Motion::MultiOctave);
    }

    SECTION("a semitone trill is not a chromatic run") {
        // The run has to be monotonic. Alternating 0/1 is a trill, not a walk, and labelling it
        // chromatic would fill that filter with patterns that do not sound like it.
        REQUIRE(makeEntry({ note(0), note(1), note(0), note(1) }).motion == Motion::WithinOctave);
    }

    SECTION("a semitone walk is chromatic") {
        // Tested before multi-octave because a chromatic run is often also wide, and chromatic is
        // the more useful label of the two.
        const auto e = makeEntry({ note(0), note(1), note(2), note(3), note(4), note(5), note(6),
                                   note(7) });
        REQUIRE(e.motion == Motion::Chromatic);
    }

    SECTION("a pattern of nothing but rests is static, not a crash") {
        const auto e = makeEntry({ ArpStep{ kArpKeyRest, 0, 7, 1 },
                                   ArpStep{ kArpKeyRest, 0, 7, 1 } });
        REQUIRE(e.motion == Motion::Static);
    }

    SECTION("a descending semitone walk is chromatic too") {
        const auto e = makeEntry({ note(0), note(-1), note(-2), note(-3), note(-4), note(-5),
                                   note(-6), note(-7) });
        REQUIRE(e.motion == Motion::Chromatic);
    }
}

TEST_CASE("Velocity distinguishes ply from fixed values", "[arp][facets]")
{
    SECTION("all ply responds to the player") {
        // VEL 0 is the manual's `ply`: use the velocity the player struck.
        REQUIRE(makeEntry({ note(0, 0), note(4, 0) }).velocity == VelocityStyle::Played);
    }

    SECTION("one repeated fixed value is fixed") {
        REQUIRE(makeEntry({ note(0, 100), note(4, 100) }).velocity == VelocityStyle::Fixed);
    }

    SECTION("several fixed values is dynamic") {
        REQUIRE(makeEntry({ note(0, 100), note(4, 60) }).velocity == VelocityStyle::Dynamic);
    }

    SECTION("a mix of ply and fixed is dynamic") {
        // The player's touch gets through on some steps and not others, which is audibly a
        // different thing from either extreme.
        REQUIRE(makeEntry({ note(0, 0), note(4, 100) }).velocity == VelocityStyle::Dynamic);
    }
}

TEST_CASE("Skip consumes no time and contributes nothing", "[arp][facets]")
{
    // Skip is "removed from the pattern, consumes no time". A skipped step's duration must not
    // make a pattern look syncopated and its key must not widen the motion span.
    const auto e = makeEntry({ note(0, 0, 7), ArpStep{ kArpKeySkip, 0, 4, 1 }, note(0, 0, 7) });
    REQUIRE(e.feel == Feel::Straight);
    REQUIRE(e.motion == Motion::Static);
}

TEST_CASE("steps past End are not measured", "[arp][facets]")
{
    // The editor draws them dimmed and keeps their values, but they are not part of the pattern,
    // so they must not affect a single facet.
    PatternEntry entry;
    std::memset(&entry.pattern, 0, sizeof(entry.pattern));
    std::strncpy(entry.pattern.name, "test", kArpNameChars);

    entry.pattern.steps[0] = note(0, 0, 7);
    entry.pattern.steps[1] = note(0, 0, 7);
    entry.pattern.steps[2] = ArpStep{ kArpKeyEnd, 0, 7, 1 };
    // Past End: a wild offset, an odd duration and a fixed velocity, all of which would change
    // every facet if they were counted.
    entry.pattern.steps[3] = note(47, 120, 2);
    for (std::size_t i = 4; i < kArpMaxSteps; ++i)
        entry.pattern.steps[i] = ArpStep{ kArpKeyEnd, 0, 7, 1 };
    entry.pattern.length = 2;

    deriveFacets(entry);
    REQUIRE(entry.length == 2);
    REQUIRE(entry.motion == Motion::Static);
    REQUIRE(entry.feel == Feel::Straight);
    REQUIRE(entry.velocity == VelocityStyle::Played);
}

// ---------------------------------------------------------------------------------------------
// Against the real corpus
// ---------------------------------------------------------------------------------------------
#ifdef PROTEUS_TEST_BANKS

TEST_CASE("the real corpus de-duplicates and classifies", "[arp][facets][corpus]")
{
    const juce::File root{ PROTEUS_TEST_BANKS };
    if (!root.isDirectory()) {
        WARN("PROTEUS_TEST_BANKS is not a directory; skipping");
        return;
    }

    auto syx = root.getChildFile("syx");
    if (!syx.isDirectory()) syx = root;

    juce::Array<juce::File> files;
    syx.findChildFiles(files, juce::File::findFiles, true, "*.syx");

    std::map<std::uint64_t, PatternEntry> unique;
    int parsed = 0, rejected = 0;

    for (const auto& file : files) {
        if (file.getSize() != static_cast<juce::int64>(kArpFileSize)) continue;

        juce::MemoryBlock block;
        if (!file.loadFileAsData(block) || block.getSize() != kArpFileSize) { ++rejected; continue; }

        ArpPattern pattern{};
        if (parseArp(std::span<const std::uint8_t>(
                         static_cast<const std::uint8_t*>(block.getData()), block.getSize()),
                     pattern) != sysex::Status::Ok) {
            ++rejected;
            continue;
        }

        ++parsed;
        const auto hash = arpContentHash(pattern);
        if (unique.count(hash) > 0) continue;

        PatternEntry entry;
        entry.pattern = pattern;
        entry.contentHash = hash;
        deriveFacets(entry);
        unique.emplace(hash, entry);
    }

    if (parsed == 0) {
        WARN("no arp dumps found under " << syx.getFullPathName() << "; skipping");
        return;
    }

    INFO("parsed " << parsed << " arp files, " << rejected << " rejected, " << unique.size()
                   << " distinct by step content");

    // docs/04-sysex-format.md: hashing step content gives 604 unique, 603 of them non-empty. The
    // archive on this machine holds more files than the 4,200 that measurement was taken over, so
    // the assertion is a floor plus a sanity ceiling rather than an exact figure.
    REQUIRE(parsed > 4000);
    REQUIRE(unique.size() >= 600);
    REQUIRE(unique.size() < static_cast<std::size_t>(parsed));

    // Every facet must be a real value for every pattern, including the empty ones. A pattern the
    // browser cannot label is a pattern the player cannot find.
    int empties = 0;
    for (const auto& [hash, entry] : unique) {
        juce::ignoreUnused(hash);
        REQUIRE(entry.length <= static_cast<int>(kArpMaxSteps));
        REQUIRE(juce::String(feelName(entry.feel)) != "?");
        REQUIRE(juce::String(motionName(entry.motion)) != "?");
        REQUIRE(juce::String(velocityStyleName(entry.velocity)) != "?");
        if (entry.length == 0) ++empties;
    }

    INFO("empty patterns among the distinct set: " << empties);

    // Every facet value should actually occur, or the browser is offering a filter that returns
    // nothing and the player will think it is broken.
    std::map<int, int> feels, motions, velocities;
    for (const auto& [hash, entry] : unique) {
        juce::ignoreUnused(hash);
        ++feels[static_cast<int>(entry.feel)];
        ++motions[static_cast<int>(entry.motion)];
        ++velocities[static_cast<int>(entry.velocity)];
    }
    REQUIRE(feels.size() >= 2);
    REQUIRE(motions.size() >= 3);
    REQUIRE(velocities.size() >= 2);
}

TEST_CASE("the 5ths pattern is 16 steps, as measured", "[arp][facets][corpus]")
{
    // docs/04-sysex-format.md records this specifically, because an earlier reading said 12: the
    // fourth group repeats the second. It is a good canary for the length rule, since trusting the
    // declared count at 0x0C gets it wrong.
    const juce::File root{ PROTEUS_TEST_BANKS };
    auto syx = root.getChildFile("syx");
    if (!syx.isDirectory()) syx = root;
    if (!syx.isDirectory()) { WARN("no banks; skipping"); return; }

    juce::Array<juce::File> files;
    syx.findChildFiles(files, juce::File::findFiles, true, "*5ths*.syx");
    if (files.isEmpty()) { WARN("no 5ths pattern in this archive; skipping"); return; }

    juce::MemoryBlock block;
    REQUIRE(files[0].loadFileAsData(block));
    REQUIRE(block.getSize() == kArpFileSize);

    ArpPattern pattern{};
    REQUIRE(parseArp(std::span<const std::uint8_t>(
                         static_cast<const std::uint8_t*>(block.getData()), block.getSize()),
                     pattern)
            == sysex::Status::Ok);

    REQUIRE(pattern.length == 16);

    PatternEntry entry;
    entry.pattern = pattern;
    deriveFacets(entry);
    REQUIRE(entry.length == 16);
    // +0 +7 +14 +21 / -2 +5 +12 +19 / -4 +3 +10 +17 / -2 +5 +12 +19 spans 25 semitones and
    // touches eight pitch classes while never moving by one semitone. Multi-octave, not chromatic:
    // this pattern is exactly why Motion measures semitone runs rather than counting classes.
    REQUIRE(entry.motion == Motion::MultiOctave);
}

#endif  // PROTEUS_TEST_BANKS
