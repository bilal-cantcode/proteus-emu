// The 50 Z-plane filter names, in the order of `docs/07-filter-types.md`.
//
// TODO(engineer-shell/engineer-core): this table belongs in the core filter model. It lives here
// only because `ParameterIds.h` is the single core file this branch adds, and the filter model is
// being written in parallel on another branch. When that lands, delete this file and read the
// names from `proteus::FilterModel`. `kFilterTypeCount` in `ParameterIds.h` is already the
// contract for the count, so the choice range does not depend on this file.
//
// The index IS the parameter value, so this list is ORDER-CRITICAL and append-only in the same
// way every other choice list is. Reordering it silently remaps every saved preset's filter.
#pragma once

#include <juce_core/juce_core.h>

#include "proteus/ParameterIds.h"

namespace proteus::ui {

inline constexpr const char* kFilterTypeNames[] = {
    "Smooth",      "Classic",     "Steeper",     "MegaSweepz",  "EarlyRizer",
    "Millennium",  "KlubKlassik", "BassBox-303", "Shallow",     "Deeper",
    "Band-pass1",  "Band-pass2",  "ContraBand",  "Swept1>1oct", "Swept2>1oct",
    "Swept3>1oct", "DJAlkaline",  "AceOfBass",   "TB-OrNot-TB", "BolandBass",
    "BassTracer",  "RogueHertz",  "RazorBlades", "RadioCraze",  "AahAyEeh",
    "Ooh-To-Aah",  "MultiQVox",   "Ooh-To-Eee",  "TalkingHedz", "Eeh-To-Aah",
    "UbuOrator",   "DeepBouche",  "PhazeShift1", "PhazeShift2", "FreakShifta",
    "CruzPusher",  "FlangerLite", "AngelzHairz", "DreamWeava",  "MeatyGizmo",
    "DeadRinger",  "ZoomPeaks",   "AcidRavage",  "BassOMatic",  "LucifersQ",
    "ToothComb",   "EarBender",   "FuzziFace",   "BlissBatz",   "KlangKling",
};

static_assert(sizeof(kFilterTypeNames) / sizeof(kFilterTypeNames[0])
                  == static_cast<std::size_t>(params::kFilterTypeCount),
              "Filter name table must match kFilterTypeCount in ParameterIds.h");

/// Pole order per type, same order as the names. From `docs/07-filter-types.md`. The UI shows it
/// next to the type so the player can see what they are asking the Pi to run.
inline constexpr int kFilterTypePoles[] = {
    2,  4,  6,  12, 12, 12, 12, 12, 2,  4,
    2,  4,  6,  6,  6,  6,  12, 12, 12, 12,
    12, 12, 12, 12, 6,  6,  12, 12, 12, 12,
    12, 12, 6,  6,  12, 12, 6,  12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 6,  12,
};

static_assert(sizeof(kFilterTypePoles) / sizeof(kFilterTypePoles[0])
                  == static_cast<std::size_t>(params::kFilterTypeCount),
              "Filter pole table must match kFilterTypeCount in ParameterIds.h");

/// Filter class, same order. BPF, DST, EQ+, EQ-, FLG, HPF, LPF, PHA, REZ, SFX, VOW, WAH.
inline constexpr const char* kFilterTypeClass[] = {
    "LPF", "LPF", "LPF", "LPF", "LPF", "LPF", "LPF", "LPF", "HPF", "HPF",
    "BPF", "BPF", "BPF", "EQ+", "EQ+", "EQ+", "EQ+", "EQ+", "EQ+", "EQ+",
    "EQ+", "EQ+", "EQ-", "EQ-", "VOW", "VOW", "VOW", "VOW", "VOW", "VOW",
    "VOW", "VOW", "PHA", "PHA", "PHA", "PHA", "FLG", "FLG", "FLG", "REZ",
    "REZ", "REZ", "REZ", "REZ", "REZ", "REZ", "WAH", "DST", "SFX", "SFX",
};

static_assert(sizeof(kFilterTypeClass) / sizeof(kFilterTypeClass[0])
                  == static_cast<std::size_t>(params::kFilterTypeCount),
              "Filter class table must match kFilterTypeCount in ParameterIds.h");

[[nodiscard]] inline juce::StringArray filterTypeChoices()
{
    juce::StringArray out;
    for (int i = 0; i < params::kFilterTypeCount; ++i) out.add(kFilterTypeNames[i]);
    return out;
}

}  // namespace proteus::ui
