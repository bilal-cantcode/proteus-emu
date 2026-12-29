#include "proteus/Sysex.h"

#include <cstring>

namespace proteus::sysex {
namespace {

// A preset dump's eight messages have these exact sizes, in this order, in every one of the
// 11,904 files. Anything else is not a preset dump we understand.
constexpr std::uint32_t kPresetFrameSizes[kPresetFrameCount] = {36, 253, 253, 253, 253, 253, 253, 61};

// Bytes before each message's payload: F0 18 0F <dev> 55 10 <type> <lo> <hi>
constexpr std::size_t kPresetFrameHeaderBytes = 9;
constexpr std::uint8_t kPresetFrameTypeHeader = 0x01;
constexpr std::uint8_t kPresetFrameTypeData   = 0x02;

// Replaces anything that is not printable ASCII. One factory preset
// (19-0015-btsXPolyNation) carries a 0x7F inside its name, so this is not hypothetical.
constexpr char sanitise(std::uint8_t c) noexcept
{
    return (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : ' ';
}

}  // namespace

const char* statusText(Status s) noexcept
{
    switch (s) {
        case Status::Ok:               return "ok";
        case Status::EmptyInput:       return "empty input";
        case Status::WrongSize:        return "wrong file size for this record type";
        case Status::NotSysEx:         return "does not start with F0";
        case Status::Unterminated:     return "missing F7 terminator";
        case Status::BadManufacturer:  return "not an E-MU Proteus-family message";
        case Status::BadCommand:       return "unexpected command / sub-command";
        case Status::DataByteTooLarge: return "data byte has bit 7 set";
        case Status::BadStructure:     return "structural constant does not match";
        case Status::FieldOutOfRange:  return "decoded field out of hardware range";
        case Status::TooManyFrames:    return "too many concatenated SysEx messages";
        case Status::BufferTooSmall:   return "destination buffer too small";
    }
    return "unknown";
}

Status scanFrames(std::span<const std::uint8_t> file, FrameList& out) noexcept
{
    out.count = 0;
    if (file.empty())
        return Status::EmptyInput;

    std::size_t pos = 0;
    while (pos < file.size()) {
        if (file[pos] != kSysExStart)
            return Status::NotSysEx;

        std::size_t end = pos + 1;
        while (end < file.size() && file[end] != kSysExEnd) {
            if (file[end] > 0x7F)
                return Status::DataByteTooLarge;
            ++end;
        }
        if (end >= file.size())
            return Status::Unterminated;

        if (out.count >= kMaxFrames)
            return Status::TooManyFrames;

        out.frames[out.count].offset = static_cast<std::uint32_t>(pos);
        out.frames[out.count].size   = static_cast<std::uint32_t>(end - pos + 1);
        ++out.count;
        pos = end + 1;
    }
    return Status::Ok;
}

Status parsePreset(std::span<const std::uint8_t> file, PresetRecord& out) noexcept
{
    // Zero first, so a failed parse never leaves a half-filled record a caller might use.
    std::memset(&out, 0, sizeof(out));

    if (file.empty())
        return Status::EmptyInput;
    if (file.size() != kPresetFileSize)
        return Status::WrongSize;

    FrameList frames{};
    if (const Status s = scanFrames(file, frames); s != Status::Ok)
        return s;
    if (frames.count != kPresetFrameCount)
        return Status::BadStructure;

    for (std::size_t i = 0; i < kPresetFrameCount; ++i) {
        const Frame& f = frames.frames[i];
        if (f.size != kPresetFrameSizes[i])
            return Status::BadStructure;

        const std::uint8_t* p = file.data() + f.offset;
        if (p[1] != kManufacturerEMU || p[2] != kProductFamily)
            return Status::BadManufacturer;
        if (p[4] != kCommandGroup || p[5] != kSubCmdPreset)
            return Status::BadCommand;

        const std::uint8_t type  = p[6];
        const std::uint16_t index = read14(p + 7);

        out.frameDeviceId[i] = p[3];

        if (i == 0) {
            if (type != kPresetFrameTypeHeader)
                return Status::BadStructure;
            out.presetNumber = index;
            out.deviceId     = p[3];
            std::memcpy(out.headerPayload, p + kPresetFrameHeaderBytes, kPresetHeaderPayloadBytes);
        } else {
            if (type != kPresetFrameTypeData || index != i)
                return Status::BadStructure;
        }
    }

    // Concatenate the payloads of messages 1..7.
    std::size_t written = 0;
    for (std::size_t i = 1; i < kPresetFrameCount; ++i) {
        const Frame& f = frames.frames[i];
        const std::size_t n = f.size - kPresetFrameHeaderBytes - 1;  // minus the trailing F7
        if (written + n > kPresetPayloadBytes)
            return Status::BadStructure;
        std::memcpy(out.payload + written, file.data() + f.offset + kPresetFrameHeaderBytes, n);
        written += n;
    }
    if (written != kPresetPayloadBytes)
        return Status::BadStructure;

    for (std::size_t i = 0; i < kPresetNameChars; ++i)
        out.name[i] = sanitise(out.payload[i]);
    out.name[kPresetNameChars] = '\0';

    if (out.name[3] == ':') {
        out.category[0]  = out.name[0];
        out.category[1]  = out.name[1];
        out.category[2]  = out.name[2];
        out.category[3]  = '\0';
        out.hasCategory  = 1;
    }

    return Status::Ok;
}

Status encodePreset(const PresetRecord& in, std::span<std::uint8_t> out) noexcept
{
    if (out.size() < kPresetFileSize)
        return Status::BufferTooSmall;

    std::size_t pos  = 0;
    std::size_t read = 0;
    for (std::size_t i = 0; i < kPresetFrameCount; ++i) {
        const std::uint32_t size = kPresetFrameSizes[i];
        std::uint8_t* p = out.data() + pos;

        p[0] = kSysExStart;
        p[1] = kManufacturerEMU;
        p[2] = kProductFamily;
        p[3] = in.frameDeviceId[i];
        p[4] = kCommandGroup;
        p[5] = kSubCmdPreset;
        p[6] = (i == 0) ? kPresetFrameTypeHeader : kPresetFrameTypeData;
        write14(p + 7, (i == 0) ? in.presetNumber : static_cast<std::uint16_t>(i));

        const std::size_t n = size - kPresetFrameHeaderBytes - 1;
        if (i == 0) {
            if (n != kPresetHeaderPayloadBytes)
                return Status::BadStructure;
            std::memcpy(p + kPresetFrameHeaderBytes, in.headerPayload, n);
        } else {
            if (read + n > kPresetPayloadBytes)
                return Status::BadStructure;
            std::memcpy(p + kPresetFrameHeaderBytes, in.payload + read, n);
            read += n;
        }
        p[size - 1] = kSysExEnd;
        pos += size;
    }
    return (pos == kPresetFileSize && read == kPresetPayloadBytes) ? Status::Ok
                                                                  : Status::BadStructure;
}

std::uint16_t presetPayloadWord(const PresetRecord& p, std::size_t wordIndex) noexcept
{
    const std::size_t byteIndex = wordIndex * 2;
    if (byteIndex + 1 >= kPresetPayloadBytes)
        return 0;
    return read14(p.payload + byteIndex);
}

}  // namespace proteus::sysex
