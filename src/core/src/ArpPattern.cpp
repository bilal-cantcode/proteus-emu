#include "proteus/ArpPattern.h"

#include <cstring>

namespace proteus {
namespace {

using sysex::Status;

constexpr std::size_t kOffSlot        = 0x06;
constexpr std::size_t kOffStepCount   = 0x08;
constexpr std::size_t kOffFieldCount  = 0x0A;
constexpr std::size_t kOffDeclaredLen = 0x0C;
constexpr std::size_t kOffName        = 0x0E;

constexpr std::uint16_t kStepArraySize = 32;
constexpr std::uint16_t kFieldsPerStep = 4;

constexpr char sanitise(std::uint8_t c) noexcept
{
    return (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : ' ';
}

}  // namespace

sysex::Status parseArp(std::span<const std::uint8_t> file, ArpPattern& out) noexcept
{
    std::memset(&out, 0, sizeof(out));

    if (file.empty())
        return Status::EmptyInput;
    if (file.size() != kArpFileSize)
        return Status::WrongSize;

    const std::uint8_t* b = file.data();

    if (b[0] != sysex::kSysExStart)
        return Status::NotSysEx;
    if (b[kArpFileSize - 1] != sysex::kSysExEnd)
        return Status::Unterminated;

    // Every interior byte must be a legal 7-bit data byte. This catches a truncated file that
    // happens to be the right length, and anything with an embedded F0/F7.
    for (std::size_t i = 1; i + 1 < kArpFileSize; ++i) {
        if (b[i] > 0x7F)
            return Status::DataByteTooLarge;
    }

    if (b[1] != sysex::kManufacturerEMU || b[2] != sysex::kProductFamily)
        return Status::BadManufacturer;
    if (b[4] != sysex::kCommandGroup || b[5] != sysex::kSubCmdArp)
        return Status::BadCommand;

    if (sysex::read14(b + kOffStepCount) != kStepArraySize)
        return Status::BadStructure;
    if (sysex::read14(b + kOffFieldCount) != kFieldsPerStep)
        return Status::BadStructure;

    const std::uint16_t slot = sysex::read14(b + kOffSlot);
    if (slot > kArpMaxSlot)
        return Status::FieldOutOfRange;

    out.slot           = slot;
    out.bankId         = sysex::read14(b + kArpBankIdOffset);
    out.declaredLength = sysex::read14(b + kOffDeclaredLen);
    out.deviceId       = b[3];

    for (std::size_t i = 0; i < kArpNameChars; ++i)
        out.name[i] = sanitise(b[kOffName + i]);
    out.name[kArpNameChars] = '\0';

    std::size_t length = kArpMaxSteps;
    for (std::size_t s = 0; s < kArpMaxSteps; ++s) {
        const std::uint8_t* p = b + kArpStepsOffset + s * kArpStepBytes;

        const std::int16_t  key = sysex::read14signed(p);
        const std::uint16_t vel = sysex::read14(p + 2);
        const std::uint16_t dur = sysex::read14(p + 4);
        const std::uint16_t rpt = sysex::read14(p + 6);  // stored as plays-1

        if (key < kArpKeyEnd || key > kArpKeyMax)
            return Status::FieldOutOfRange;
        if (vel > 127)
            return Status::FieldOutOfRange;
        if (dur < kArpDurMin || dur > kArpDurMax)
            return Status::FieldOutOfRange;
        if (rpt > 31)
            return Status::FieldOutOfRange;

        out.steps[s].key = static_cast<std::int8_t>(key);
        out.steps[s].vel = static_cast<std::uint8_t>(vel);
        out.steps[s].dur = static_cast<std::uint8_t>(dur);
        out.steps[s].rpt = static_cast<std::uint8_t>(rpt + 1);

        if (key == kArpKeyEnd && length == kArpMaxSteps)
            length = s;
    }
    out.length = static_cast<std::uint8_t>(length);

    return Status::Ok;
}

sysex::Status encodeArp(const ArpPattern& in, std::span<std::uint8_t> out) noexcept
{
    if (out.size() < kArpFileSize)
        return Status::BufferTooSmall;

    std::uint8_t* b = out.data();
    std::memset(b, 0, kArpFileSize);

    b[0] = sysex::kSysExStart;
    b[1] = sysex::kManufacturerEMU;
    b[2] = sysex::kProductFamily;
    b[3] = in.deviceId;
    b[4] = sysex::kCommandGroup;
    b[5] = sysex::kSubCmdArp;

    sysex::write14(b + kOffSlot, in.slot);
    sysex::write14(b + kOffStepCount, kStepArraySize);
    sysex::write14(b + kOffFieldCount, kFieldsPerStep);
    sysex::write14(b + kOffDeclaredLen, in.declaredLength);

    for (std::size_t i = 0; i < kArpNameChars; ++i)
        b[kOffName + i] = static_cast<std::uint8_t>(in.name[i] ? in.name[i] : ' ');

    for (std::size_t s = 0; s < kArpMaxSteps; ++s) {
        std::uint8_t* p = b + kArpStepsOffset + s * kArpStepBytes;
        const ArpStep& st = in.steps[s];
        if (st.rpt == 0 || st.rpt > 32)
            return Status::FieldOutOfRange;
        sysex::write14signed(p, st.key);
        sysex::write14(p + 2, st.vel);
        sysex::write14(p + 4, st.dur);
        sysex::write14(p + 6, static_cast<std::uint16_t>(st.rpt - 1));
    }

    // write14 covers 0x11A and 0x11B; the high byte of the bank id is 0 in all 4,200 files,
    // which is why 0x11B reads as a zero pad byte.
    sysex::write14(b + kArpBankIdOffset, in.bankId);
    b[kArpFileSize - 1] = sysex::kSysExEnd;

    return Status::Ok;
}

std::uint64_t arpContentHash(const ArpPattern& p) noexcept
{
    // FNV-1a over the step array only. Slot, bank id, name and the unreliable declared count
    // are deliberately excluded: ROM copies of one factory pattern differ in all of them.
    std::uint64_t h = 1469598103934665603ull;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(p.steps);
    for (std::size_t i = 0; i < sizeof(p.steps); ++i) {
        h ^= bytes[i];
        h *= 1099511628211ull;
    }
    return h;
}

void flatten(const ArpPattern& in, FlatArp& out) noexcept
{
    out.totalTicks = 0;
    out.count      = 0;
    out.truncated  = 0;
    out.reserved   = 0;
    out.gridTicks  = 0;

    std::int32_t tick = 0;
    int  lastEvent  = -1;  // index of the most recent sounding event, -1 if none yet
    bool lastWasRest = false;

    const std::size_t length = in.length <= kArpMaxSteps ? in.length : kArpMaxSteps;

    for (std::size_t s = 0; s < length; ++s) {
        const ArpStep& st = in.steps[s];

        if (st.key == kArpKeyEnd)
            break;  // length should already exclude this; belt and braces

        // Skip is removed from the pattern: no time, no sound, and it does not disturb what a
        // following Tie attaches to.
        if (st.key == kArpKeySkip)
            continue;

        const std::uint8_t durIndex =
            (st.dur >= kArpDurMin && st.dur <= kArpDurMax) ? st.dur : std::uint8_t{1};
        const std::int32_t d = kArpDurationTicks[durIndex];
        const std::uint8_t plays = (st.rpt >= 1 && st.rpt <= 32) ? st.rpt : 1;

        for (std::uint8_t r = 0; r < plays; ++r) {
            if (st.key == kArpKeyTie) {
                // Extends whatever came before: a note's duration, or a rest's silence.
                if (lastEvent >= 0 && !lastWasRest)
                    out.events[lastEvent].durTicks += d;
                tick += d;
                continue;  // a tie does not become the new "previous step"
            }

            if (st.key == kArpKeyRest) {
                tick += d;
                lastWasRest = true;
                continue;
            }

            if (out.count >= kArpMaxEvents) {
                out.truncated = 1;
                tick += d;
                continue;
            }

            ArpEvent& e = out.events[out.count];
            e.tick      = tick;
            e.keyOffset = st.key;
            e.vel       = st.vel;
            e.durTicks  = d;
            lastEvent   = static_cast<int>(out.count);
            lastWasRest = false;
            ++out.count;
            tick += d;
        }
    }

    out.totalTicks = tick;

    // The pattern's own grid; see the comment on `FlatArp::gridTicks`. gcd(0, x) is x, so the
    // event at tick 0 contributes nothing and needs no special case. `totalTicks` is included
    // because a pattern whose trailing rest is off-grid should not claim a grid it does not keep.
    std::int32_t grid = out.totalTicks;
    for (std::uint16_t i = 0; i < out.count; ++i) {
        std::int32_t a = grid;
        std::int32_t b = out.events[i].tick;
        while (b != 0) { const std::int32_t t = a % b; a = b; b = t; }
        grid = a < 0 ? -a : a;
        if (grid == 1) break;  // cannot get coarser; stop walking the rest
    }
    out.gridTicks = grid;
}

}  // namespace proteus
