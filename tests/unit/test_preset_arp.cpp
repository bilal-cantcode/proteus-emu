// The arpeggiator block inside a preset dump: PresetArp.h.
//
// Two halves, and they prove different things.
//
//   * The synthetic half pins the LAYOUT: a dump this project wrote from its own description of
//     the format reads back field for field. It would pass on a wrong description.
//   * The corpus half pins the DECODE, and only runs where `PROTEUS_TEST_BANKS` is defined. Its
//     assertions are the measurements the field names rest on — the category correlation that
//     found word 64 in the first place, and that every enabled preset's pattern index lands
//     inside its own ROM's pattern set. Those cannot come out this way on a wrong offset.
#include "proteus/PresetArp.h"

#include "SyntheticBank.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifdef PROTEUS_TEST_BANKS
#include <filesystem>
#endif

using namespace proteus;

namespace {

PresetArpSettings decode(const qa::SyxPresetSpec& spec)
{
    const auto bytes = qa::buildSyxPresetWithArp(spec);
    sysex::PresetRecord record{};
    PresetArpSettings   out{};
    REQUIRE(parsePresetArp(bytes, record, out) == sysex::Status::Ok);
    return out;
}

}  // namespace

TEST_CASE("preset arp block round-trips every field", "[presetarp]")
{
    qa::SyxPresetSpec spec;
    spec.name                 = "arp:Field Test";
    spec.arpEnabled           = true;
    spec.arpMode              = 3;    // Fwd Assign
    spec.arpPattern           = 287;
    spec.arpNoteValue         = 13;   // the manual's 8th note
    spec.arpVelocity          = 96;
    spec.arpGatePercent       = 73;
    spec.arpExtensionCount    = 4;
    spec.arpExtensionInterval = 12;
    spec.arpSync              = 1;    // quantized
    spec.arpPreDelay          = 7;
    spec.arpDuration          = 15;
    spec.arpRecycle           = 2;    // on / no pre-delay
    spec.arpKeyboardThru      = 1;
    spec.arpLatch             = 1;
    spec.arpKeyRangeLow       = 36;
    spec.arpKeyRangeHigh      = 96;

    const auto a = decode(spec);
    CHECK(a.valid);
    CHECK(a.enabled);
    CHECK(a.mode == PresetArpMode::FwdAssign);
    CHECK(a.pattern == 287);
    CHECK(a.noteValue == 13);
    CHECK(a.velocity == 96);
    CHECK(a.gatePercent == 73);
    CHECK(a.gateWritten);
    CHECK(a.effectiveGatePercent() == 73);
    CHECK(a.extensionCount == 4);
    CHECK(a.extensionInterval == 12);
    CHECK(a.sync == PresetArpSync::Quantized);
    CHECK(a.preDelay == 7);
    CHECK(a.duration == 15);
    CHECK(a.recycle == PresetArpRecycle::OnNoPreDelay);
    CHECK(a.keyboardThru);
    CHECK(a.latch);
    CHECK(a.keyRangeLow == 36);
    CHECK(a.keyRangeHigh == 96);
    CHECK_FALSE(a.playsStoredPattern());   // Fwd Assign generates, it does not play a pattern
}

TEST_CASE("an out-of-range field is clamped, never handed on", "[presetarp]")
{
    // A corrupt dump must not be able to put an impossible pattern index or note value into an
    // arpeggiator. docs/11: degrade, do not die.
    qa::SyxPresetSpec spec;
    spec.arpPattern           = 9000;   // past the 400 slots that exist
    spec.arpNoteValue         = 0;      // the table is 1-based
    spec.arpExtensionCount    = 200;
    spec.arpExtensionInterval = 0;
    spec.arpGatePercent       = 0;
    spec.arpKeyRangeLow       = 100;    // above the high, which would arpeggiate nothing
    spec.arpKeyRangeHigh      = 20;

    const auto a = decode(spec);
    CHECK(a.pattern <= kArpMaxSlot);
    CHECK(a.noteValue >= kPresetArpNoteValueMin);
    CHECK(a.noteValue <= kPresetArpNoteValueMax);
    CHECK(a.extensionCount <= 15);
    CHECK(a.extensionInterval >= 1);
    CHECK(a.gatePercent >= 1);
    CHECK(a.effectiveGatePercent() >= 1);
    CHECK(a.keyRangeLow == 0);
    CHECK(a.keyRangeHigh == 127);
}

TEST_CASE("a stored gate of 1 is an unwritten field, not a one percent gate", "[presetarp]")
{
    // 296 of the 493 enabled factory arps store 1, whole ROMs store it for every preset, and the
    // same preset stores 60 and 87 in the ROM that kept its designer's value. One percent of every
    // entry in the duration table is 0.4 to 10 ms at any supported tempo, which is a click.
    // `PresetArp.h` sets out the whole argument.
    qa::SyxPresetSpec spec;
    spec.name           = "arp:Unwritten   ";
    spec.arpEnabled     = true;
    spec.arpMode        = 7;
    spec.arpGatePercent = kPresetArpGateUnwritten;
    const auto a = decode(spec);
    CHECK(a.gatePercent == kPresetArpGateUnwritten);   // the byte is not hidden
    CHECK(a.raw[5] == kPresetArpGateUnwritten);
    CHECK_FALSE(a.gateWritten);
    CHECK(a.effectiveGatePercent() == kPresetArpGateDefault);

    // And 2 is NOT the sentinel: the six BEAT presets that store 2, 3, 6 and 9 are rhythm-guitar
    // chops, and a hand-set extreme staccato is taken at face value.
    spec.arpGatePercent = 2;
    const auto b = decode(spec);
    CHECK(b.gateWritten);
    CHECK(b.effectiveGatePercent() == 2);
}

TEST_CASE("a disabled block reads as disabled and leaves the rest readable", "[presetarp]")
{
    qa::SyxPresetSpec spec;
    spec.arpEnabled = false;
    spec.arpMode    = 7;
    spec.arpPattern = 12;
    const auto a = decode(spec);
    CHECK(a.valid);
    CHECK_FALSE(a.enabled);
    CHECK(a.pattern == 12);               // still decoded; Status is not a mask over the block
    CHECK_FALSE(a.playsStoredPattern());  // but it does not play
}

TEST_CASE("note value maps onto the engine's duration table", "[presetarp]")
{
    // The two tables run in opposite directions and this is the cross-check that fixes the
    // direction: the manual's Note Value 10 is a quarter note, and the engine's resolution 9
    // indexes kArpDurationTicks[10], which is 960 ticks — a quarter at 960 PPQN.
    CHECK(arpResolutionFromNoteValue(10) == 9);
    CHECK(kArpDurationTicks[arpResolutionFromNoteValue(10) + 1] == 960);
    // And the manual's 13 is an 8th, which must land on the engine's own default resolution.
    CHECK(arpResolutionFromNoteValue(13) == 6);
    CHECK(kArpDurationTicks[arpResolutionFromNoteValue(13) + 1] == 480);
    // Both ends stay inside the table whatever is handed in.
    CHECK(arpResolutionFromNoteValue(1) == 18);
    CHECK(arpResolutionFromNoteValue(19) == 0);
    // Nonsense in, something inside the table out: 19 - n saturates at the far end rather than
    // wrapping. Either end would be arbitrary; what matters is that it cannot index past 18.
    CHECK(arpResolutionFromNoteValue(-5) == 18);
    CHECK(arpResolutionFromNoteValue(99) == 0);
}

TEST_CASE("mode and extension translation say what they drop", "[presetarp]")
{
    CHECK(arpModeFromPreset(PresetArpMode::Up) == ArpMode::Up);
    CHECK(arpModeFromPreset(PresetArpMode::Pattern) == ArpMode::Pattern);
    CHECK(arpModeFromPreset(PresetArpMode::Random) == ArpMode::Random);
    // The one mode the frozen choice list cannot express.
    CHECK_FALSE(arpModeIsRepresentable(PresetArpMode::FwdBkwd));
    CHECK(arpModeFromPreset(PresetArpMode::FwdBkwd) == ArpMode::UpDown);

    // Extensions only survive at an interval of an octave, and never silently at another.
    CHECK(arpOctaveRangeFromPreset(2, 12) == 2);
    CHECK(arpOctaveRangeFromPreset(9, 12) == 3);   // the engine has four copies, not sixteen
    CHECK(arpOctaveRangeFromPreset(2, 7) == 0);    // a fifth is not an octave
    CHECK(arpOctaveRangeFromPreset(0, 12) == 0);
}

#ifdef PROTEUS_TEST_BANKS
TEST_CASE("the arp block decodes the real preset dumps", "[presetarp][census]")
{
    namespace fs = std::filesystem;
    const fs::path syx = fs::path{PROTEUS_TEST_BANKS} / "syx";
    if (!fs::is_directory(syx)) {
        WARN("no syx/ under PROTEUS_TEST_BANKS; skipping the corpus census");
        return;
    }

    int total = 0, enabled = 0, patternMode = 0, arpCategory = 0, arpCategoryEnabled = 0;
    int patternOutsideItsRom = 0;
    std::map<std::string, std::set<int>> slotsPerRom, namedPerRom;

    for (const auto& e : fs::recursive_directory_iterator(syx)) {
        if (!e.is_regular_file() || e.path().extension() != ".syx") continue;
        const auto size = fs::file_size(e.path());
        const auto rom  = e.path().parent_path().parent_path().filename().string();

        if (size == kArpFileSize) {
            std::vector<std::uint8_t> bytes(size);
            std::ifstream in(e.path(), std::ios::binary);
            in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
            ArpPattern p{};
            if (parseArp(bytes, p) == sysex::Status::Ok) slotsPerRom[rom].insert(p.slot);
            continue;
        }
        if (size != sysex::kPresetFileSize) continue;

        std::vector<std::uint8_t> bytes(size);
        std::ifstream in(e.path(), std::ios::binary);
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));

        sysex::PresetRecord record{};
        PresetArpSettings   a{};
        REQUIRE(parsePresetArp(bytes, record, a) == sysex::Status::Ok);
        ++total;

        const std::string name = record.name;
        const bool isArpCategory = name.rfind("arp:", 0) == 0;
        if (isArpCategory) ++arpCategory;
        if (a.enabled) {
            ++enabled;
            if (isArpCategory) ++arpCategoryEnabled;
            if (a.mode == PresetArpMode::Pattern) {
                ++patternMode;
                namedPerRom[rom].insert(a.pattern);
            }
        }
    }

    REQUIRE(total > 0);

    // THE MEASUREMENT THAT FOUND THE BLOCK. Word 64 is the only one of 754 whose value tracks the
    // `arp:` category, and it tracks it almost perfectly: a category tag written by E-MU and a
    // field position derived from the bytes cannot agree to this degree by accident.
    CHECK(arpCategory > 0);
    CHECK(static_cast<double>(arpCategoryEnabled) / static_cast<double>(arpCategory) > 0.95);
    CHECK(static_cast<double>(arpCategoryEnabled) / static_cast<double>(enabled) > 0.95);

    // Pattern is the hardware's eighth mode and all but a handful of enabled presets use it.
    CHECK(static_cast<double>(patternMode) / static_cast<double>(enabled) > 0.9);

    // THE MEASUREMENT THAT NAMES WORD 66. Every pattern index an enabled preset holds must be a
    // slot that exists in that preset's own ROM. A ROM dumping 100 patterns never names 150; a
    // ROM dumping 400 reaches 368. On a wrong offset this would fail in hundreds of presets.
    for (const auto& [rom, named] : namedPerRom) {
        const auto slots = slotsPerRom.find(rom);
        if (slots == slotsPerRom.end() || slots->second.empty()) continue;  // no arps dumped
        for (int s : named)
            if (slots->second.count(s) == 0) ++patternOutsideItsRom;
    }
    CHECK(patternOutsideItsRom == 0);
}
#endif
