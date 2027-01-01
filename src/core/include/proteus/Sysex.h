// E-MU Proteus-family MIDI System Exclusive reader.
//
// Scope: byte-level framing and record decoding for the `.syx` dumps in `banks/syx/`.
// Nothing here allocates, locks, throws or touches the filesystem. Callers hand in a view of
// bytes they already read; parsing is a load-time activity and the audio thread never calls it.
//
// Everything in this header was verified byte-for-byte against the 4,200 arpeggiator-pattern
// dumps and 11,904 preset dumps in `banks/syx/`. Where a field's *meaning* is inferred rather
// than proven, it says so. Where a field is simply not decoded, it says that too, and the raw
// bytes are handed back rather than given an invented name.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace proteus::sysex {

// ---------------------------------------------------------------------------------------------
// Result codes. The parsers never throw and never assert; a bad file is a value, not an event.
// ---------------------------------------------------------------------------------------------
enum class Status : std::uint8_t {
    Ok = 0,
    EmptyInput,        // zero bytes
    WrongSize,         // these records are fixed-size; this file is not that size
    NotSysEx,          // does not begin with F0
    Unterminated,      // no F7 where one is required
    BadManufacturer,   // bytes 1..2 are not 18 0F (E-MU, Proteus product family)
    BadCommand,        // the command / sub-command pair is not the expected dump type
    DataByteTooLarge,  // a byte other than F0/F7 has bit 7 set, which SysEx forbids
    BadStructure,      // a structural constant (step-array size, field count, frame layout) is wrong
    FieldOutOfRange,   // a decoded field is outside the range the hardware can produce
    TooManyFrames,     // more concatenated F0..F7 messages than kMaxFrames
    BufferTooSmall,    // the destination span cannot hold the encoded record
};

// A short human-readable name for a status. Static storage; safe to call from anywhere.
const char* statusText(Status s) noexcept;

// ---------------------------------------------------------------------------------------------
// 7-bit field access.
//
// CONFIRMED across every byte of all 16,104 files: no byte except the leading F0 and the
// trailing F7 of each message exceeds 0x7F. Every numeric field is a little-endian pair of
// 7-bit bytes, so a 14-bit value is  b[i] | (b[i+1] << 7).
// ---------------------------------------------------------------------------------------------
[[nodiscard]] constexpr std::uint16_t read14(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 7));
}

// Signed 14-bit, two's complement. Used by the arpeggiator key-offset field, which is the only
// place in these records where a negative number appears.
[[nodiscard]] constexpr std::int16_t read14signed(const std::uint8_t* p) noexcept
{
    const std::int32_t v = read14(p);
    return static_cast<std::int16_t>(v >= 8192 ? v - 16384 : v);
}

constexpr void write14(std::uint8_t* p, std::uint16_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>(v & 0x7F);
    p[1] = static_cast<std::uint8_t>((v >> 7) & 0x7F);
}

constexpr void write14signed(std::uint8_t* p, std::int16_t v) noexcept
{
    write14(p, static_cast<std::uint16_t>(static_cast<std::uint32_t>(v) & 0x3FFFu));
}

// ---------------------------------------------------------------------------------------------
// Message framing.
//
// CONFIRMED: a preset file is NOT one SysEx message. Every one of the 11,904 preset files holds
// exactly eight concatenated F0..F7 messages. Never assume one message per file.
// ---------------------------------------------------------------------------------------------
inline constexpr std::size_t kMaxFrames = 32;

struct Frame {
    std::uint32_t offset;  // index of the F0
    std::uint32_t size;    // total bytes including the F0 and the F7
};

struct FrameList {
    std::uint16_t count;
    Frame         frames[kMaxFrames];
};
static_assert(sizeof(FrameList) <= 264, "FrameList should stay small enough to live on the stack");

// Splits `file` into F0..F7 messages. Trailing bytes after the last F7, a missing F7, or a byte
// other than F0 where a message must start, are all reported rather than tolerated.
[[nodiscard]] Status scanFrames(std::span<const std::uint8_t> file, FrameList& out) noexcept;

// Shared header bytes. Confirmed identical in all 16,104 files.
inline constexpr std::uint8_t kSysExStart      = 0xF0;
inline constexpr std::uint8_t kSysExEnd        = 0xF7;
inline constexpr std::uint8_t kManufacturerEMU = 0x18;  // byte 1
inline constexpr std::uint8_t kProductFamily   = 0x0F;  // byte 2 — Proteus 2000 family
inline constexpr std::uint8_t kCommandGroup    = 0x55;  // byte 4
inline constexpr std::uint8_t kSubCmdPreset    = 0x10;  // byte 5 on preset dumps
inline constexpr std::uint8_t kSubCmdArp       = 0x18;  // byte 5 on arpeggiator pattern dumps

// ---------------------------------------------------------------------------------------------
// Preset dump.
//
// WHAT IS CONFIRMED (all 11,904 files, zero exceptions):
//   * File size is exactly 1615 bytes.
//   * Eight F0..F7 messages, sizes 36, 253, 253, 253, 253, 253, 253, 61 in that order.
//   * Every message starts  F0 18 0F <dev> 55 10 <type> <lo> <hi>  and ends F7.
//   * Message 0 has type 0x01 and carries the preset number in <lo>/<hi>. Messages 1..7 have
//     type 0x02 and carry 1..7 there, in order — a packet index, not a parameter.
//   * Concatenating the eight messages' payloads (the bytes after <hi>, before the F7) of
//     messages 1..7 gives exactly 1509 bytes, every time.
//   * The first 16 bytes of that payload are the preset name: 16 ASCII characters, space
//     padded. NOT 12 — `docs/04-sysex-format.md` says 12 and that is wrong. Verified by
//     reconstructing all 11,904 filenames from the name field with zero mismatches.
//   * name[3] is ':' in all 11,904 files, and name[0..2] is a category tag (kit, prc, syn,
//     bas, pad, arp, str, gtr, ...; 85 distinct values).
//
// WHAT IS NOT DECODED: everything else. The remaining 1493 payload bytes hold the layers,
// waveform and filter assignments, envelopes, LFOs, patchcords and the audition-riff index,
// but the field map is not here: it is in `DumpPreset.h`, from E-MU's published SysEx specification.
// What follows was written before that was found. Neither `reference/manuals/manual.txt` (Proteus 2000)
// nor `reference/manuals/xl7.txt` contains a SysEx appendix: both state that the SysEx
// specification is "beyond the scope of this manual" and refer to the long-dead emu.com.
// Rather than invent labels, this reader hands the payload back verbatim.
// ---------------------------------------------------------------------------------------------
inline constexpr std::size_t kPresetFileSize     = 1615;
inline constexpr std::size_t kPresetFrameCount   = 8;
inline constexpr std::size_t kPresetPayloadBytes = 1509;
inline constexpr std::size_t kPresetNameChars    = 16;
// Message 0's body: 36 bytes minus the 9-byte header and the F7. Not decoded, but kept so a
// parsed preset re-encodes to the original file byte-for-byte.
inline constexpr std::size_t kPresetHeaderPayloadBytes = 26;

// A preset number of 0x3FFF (16383) appears in 1,024 of the dumps. 14-bit all-ones reads as -1
// and almost certainly means "current / edit buffer" rather than a real slot, but that is an
// inference, not a confirmed fact.
inline constexpr std::uint16_t kPresetNumberEditBuffer = 0x3FFF;

struct PresetRecord {
    char          name[kPresetNameChars + 1];  // NUL-terminated; non-printable bytes sanitised
    char          category[4];                 // name[0..2] + NUL, when name[3] == ':'
    std::uint16_t presetNumber;
    /// Frame 0's device id, which is what a caller normally wants.
    std::uint8_t  deviceId;
    /// Every frame's device id, because they are not required to agree and real files exist
    /// where they do not. Storing only one made encodePreset write frame 0's id to all eight,
    /// which silently broke the byte-for-byte round-trip this file promises. Found by fuzzing,
    /// not by inspection.
    std::uint8_t  frameDeviceId[kPresetFrameCount];
    std::uint8_t  hasCategory;
    // Raw, exactly as it came off the wire. Offsets 0..15 are the name; see `DumpPreset.h` for the rest.
    std::uint8_t  payload[kPresetPayloadBytes];
    std::uint8_t  headerPayload[kPresetHeaderPayloadBytes];  // see `DumpPreset.h`
};
static_assert(sizeof(PresetRecord) < 1700, "PresetRecord is a load-time value, keep it predictable");

[[nodiscard]] Status parsePreset(std::span<const std::uint8_t> file, PresetRecord& out) noexcept;

// Re-encodes a parsed preset to its original 1615 bytes, byte-for-byte. `out` must be at
// least that big.
[[nodiscard]] Status encodePreset(const PresetRecord& in, std::span<std::uint8_t> out) noexcept;

// Research helper for the undecoded region. The payload is one odd byte short of being an
// even number of 7-bit pairs (1509 = 754*2 + 1), so it is *probably* 754 14-bit values plus a
// trailing 7-bit value — but the trailing byte is not a checksum under the usual schemes
// (sum&0x7F, two's-complement sum, XOR all fail on real files), and the pairing is unproven.
// Do not build behaviour on this; it exists so the next engineer can explore.
[[nodiscard]] std::uint16_t presetPayloadWord(const PresetRecord& p, std::size_t wordIndex) noexcept;

}  // namespace proteus::sysex
