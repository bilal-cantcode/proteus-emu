#pragma once

// A bank's presets grouped for a picker: ROM -> category -> preset.
//
// WHERE THE CATEGORIES COME FROM. Not the manual -- the ROMs themselves. Every preset record
// carries a second name field in `Phdr` holding a category word, which `PresetParams::groupName`
// has read since the parser was written and which nothing used. Measured over all 7,331 presets
// in the seventeen banks:
//
//   groupName set                 5,642 presets, 70 distinct categories
//     ("Bass", "Guitar", "Keyboard", "Brass", "Arpeggiated", "Pad", "Kit", "Hit", ...)
//   groupName empty, name prefixed  1,018  (PX-7 512, Vintage Keys 253, Synth Mania 253)
//   neither                           671  (SP-1200 346, PROcussion 181, Proteus 3 128, ...)
//
// So three sources in order of trust, and the third is honest about being nothing:
//
//   1. `groupName`, the ROM's own word. Case-folded for grouping because the same ROM writes
//      "BEATS", "BEATs" and "Beats", and "Drum Kit" next to "Drum kit"; the first spelling seen
//      is kept for display. Numbered groups ("Bass 1".."Bass 5", "Keyboard 1".."Keyboard 4") are
//      NOT folded together -- that numbering is the ROM author's own organisation, not noise.
//   2. The three-letter prefix in the preset name (`bas:`, `pad:`, `arp:`). Only used where
//      groupName is empty, and shown as the raw code because the codes are not documented
//      anywhere -- inventing expansions for them would be guessing in the user's face.
//   3. "Uncategorised". Six banks set no category at all; pretending otherwise would file
//      346 SP-1200 presets under a word nobody wrote.
//
// Name parsing is deliberately NOT the primary source. It covers 4,581 of 7,331 presets, and
// among the rest are a third-party bank's credits -- "(C) 2005", "Keith R. Crosley",
// "krc@gehenna.com" are preset names in AstroTones, not categories.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace proteus {

class Bank;

/// The label shown for a category whose presets carry none.
inline constexpr const char* kUncategorised = "Uncategorised";

/// One ROM that can be loaded: an `.exb` found under the banks folder. Listing these is what
/// makes the picker a MACHINE picker rather than a preset picker -- `banks/exb/` holds seventeen
/// of them and the plugin loads exactly one at a time, so without this the tree can only ever
/// show whichever one a folder walk happened to pick first. It picked AstroTones: eight presets,
/// three of which are the bank author's copyright line.
struct PresetTree;
struct RomEntry {
    std::string name;  ///< the ROM's own name, from the folder or the .exb stem
    std::string path;  ///< absolute path to the .exb
    /// Every preset in it, read without loading it. Null when the file did not read.
    std::shared_ptr<const PresetTree> tree;
};

struct PresetTree {
    struct Entry {
        std::string   name;    ///< the preset's own name, as the ROM spells it
        std::uint16_t index{0};  ///< index into `Bank::presets()`
    };

    struct Category {
        std::string        name;      ///< display spelling: the first one encountered
        std::vector<Entry> presets;   ///< in bank order, not re-sorted
    };

    std::string           bank;        ///< the .exb stem, i.e. the ROM
    std::vector<Category> categories;  ///< sorted by name, `kUncategorised` last

    /// Total across every category; equals `bank.presets().size()`.
    [[nodiscard]] std::size_t presetCount() const noexcept;
};

/// Groups a loaded bank. Never fails and never drops a preset: every entry in `bank.presets()`
/// appears in exactly one category, so a picker built from this can reach the whole ROM.
[[nodiscard]] PresetTree buildPresetTree(const Bank& bank);

/// The same tree straight from the file, without loading the bank: names and categories only, a few
/// milliseconds even for the largest ROM. This is what lets a picker list every ROM's presets at once.
/// False, with `out` empty, when the file is not a readable bank.
[[nodiscard]] bool readPresetTree(const std::string& exbPath, PresetTree& out);

}  // namespace proteus
