#include "proteus/PresetArp.h"

namespace proteus {

namespace {

constexpr std::uint16_t clampTo(std::uint16_t v, std::uint16_t lo, std::uint16_t hi) noexcept
{
    return v < lo ? lo : (v > hi ? hi : v);
}

}  // namespace

void readPresetArp(const sysex::PresetRecord& record, PresetArpSettings& out) noexcept
{
    out = PresetArpSettings{};

    // `presetPayloadWord` reads inside a fixed-size array that `parsePreset` always fills, so the
    // only way this can be out of range is a word index past 753. The block ends at 79.
    static_assert(kPresetArpFirstWord + kPresetArpWordCount <= 754,
                  "the arp block must lie inside the 754 words of the preset payload");

    for (std::size_t i = 0; i < kPresetArpWordCount; ++i)
        out.raw[i] = sysex::presetPayloadWord(record, kPresetArpFirstWord + i);

    const auto w = [&out](std::size_t i) noexcept { return out.raw[i - kPresetArpFirstWord]; };

    out.enabled           = w(64) != 0;
    out.mode              = static_cast<PresetArpMode>(clampTo(w(65), 0, 7));
    out.pattern           = clampTo(w(66), 0, kArpMaxSlot);
    out.noteValue         = static_cast<std::uint8_t>(
                                clampTo(w(67), kPresetArpNoteValueMin, kPresetArpNoteValueMax));
    out.velocity          = static_cast<std::uint8_t>(clampTo(w(68), 0, 127));
    out.gatePercent       = static_cast<std::uint8_t>(clampTo(w(69), 1, 100));
    // A stored 1 is what an untouched field reads as in half the ROMs, and one percent of every
    // entry in the duration table is a click rather than a note. `PresetArp.h` shows the working.
    out.gateWritten       = out.gatePercent != kPresetArpGateUnwritten;
    out.extensionCount    = static_cast<std::uint8_t>(clampTo(w(70), 0, 15));
    out.extensionInterval = static_cast<std::uint8_t>(clampTo(w(71), 1, 16));
    out.sync              = w(72) != 0 ? PresetArpSync::Quantized : PresetArpSync::KeySync;
    out.preDelay          = static_cast<std::uint8_t>(clampTo(w(73), 0, kPresetArpNoteValueMax));
    out.duration          = static_cast<std::uint8_t>(clampTo(w(74), 0, kPresetArpNoteValueMax));
    out.recycle           = static_cast<PresetArpRecycle>(clampTo(w(75), 0, 2));
    out.keyboardThru      = w(76) != 0;
    out.latch             = w(77) != 0;
    out.keyRangeLow       = static_cast<std::uint8_t>(clampTo(w(78), 0, 127));
    out.keyRangeHigh      = static_cast<std::uint8_t>(clampTo(w(79), 0, 127));

    // A low above a high would arpeggiate nothing at all. No factory dump does it; a corrupt one
    // could, and a silent keyboard on stage is the worst possible way to find out.
    if (out.keyRangeLow > out.keyRangeHigh) {
        out.keyRangeLow  = 0;
        out.keyRangeHigh = 127;
    }

    out.valid = true;
}

sysex::Status parsePresetArp(std::span<const std::uint8_t> file, sysex::PresetRecord& record,
                             PresetArpSettings& out) noexcept
{
    const sysex::Status status = sysex::parsePreset(file, record);
    if (status != sysex::Status::Ok) {
        out = PresetArpSettings{};
        return status;
    }
    readPresetArp(record, out);
    return sysex::Status::Ok;
}

}  // namespace proteus
