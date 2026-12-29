// Byte-level primitives for the E-MU "E5B0" container used by both .exb and .ebl.
//
// Layout, verified against all 17 banks in banks/exb (11,169 .ebl files, 12,508 samples):
//
//   FORM <be32 formSize> E5B0 <chunk stream>            formSize + 8 == fileSize, always.
//
// A chunk is  tag[4] <be32 size> <payload[size]>  and the next chunk begins at
// offset + 8 + size. There is no alignment padding anywhere in the format.
//
// Body chunks (E5P1, E5S1, E5SL, EXSL, EMS1) begin their payload with a be16 index
// that matches the TOC entry's index. Container chunks (LIST, E5V1) do not.
//
//   *** The two payload bases, and why they differ ***
//
//   Chunk::payload()  = offset + 8   -- the be16 index word. Sample-header FIELD offsets
//                                      (+74 ch1 start, +106 rate, ...) are measured here.
//   Chunk::body()     = offset + 10  -- past that index word. The byte offsets STORED IN
//                                      those fields are measured from here.
//
// Getting that two-byte distinction wrong puts every sample two bytes out of phase and is
// invisible until a loop point is checked against the EXLZ/MARK trailer. It is load-bearing:
// with body() as the base, sample data ends exactly on the payload end (or exactly 40 bytes
// short of it when an EXLZ trailer is present) for all 12,307 resolvable samples.
//
// Everything in the container is big-endian. The twelve fields of the .ebl sample header
// are the sole little-endian exception; see SamplePool.h.
//
// Nothing here allocates except the error strings and name conversions, which happen only
// at load. No type here is ever constructed on the audio thread.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace proteus {

// ---------------------------------------------------------------------------
// FourCC
// ---------------------------------------------------------------------------

using FourCC = std::uint32_t;

constexpr FourCC makeFourCC(char a, char b, char c, char d) noexcept {
    return (static_cast<FourCC>(static_cast<unsigned char>(a)) << 24)
         | (static_cast<FourCC>(static_cast<unsigned char>(b)) << 16)
         | (static_cast<FourCC>(static_cast<unsigned char>(c)) << 8)
         |  static_cast<FourCC>(static_cast<unsigned char>(d));
}

/// Human-readable form for diagnostics. Non-printable bytes become '.'.
std::string toString(FourCC tag);

namespace tags {
inline constexpr FourCC FORM = makeFourCC('F', 'O', 'R', 'M');
inline constexpr FourCC E5B0 = makeFourCC('E', '5', 'B', '0');
inline constexpr FourCC INFO = makeFourCC('I', 'N', 'F', 'O');
inline constexpr FourCC TOC2 = makeFourCC('T', 'O', 'C', '2');
inline constexpr FourCC LIST = makeFourCC('L', 'I', 'S', 'T');

inline constexpr FourCC E5P1 = makeFourCC('E', '5', 'P', '1');  // preset
inline constexpr FourCC E5SL = makeFourCC('E', '5', 'S', 'L');  // sample ref, one file per sample
inline constexpr FourCC EXSL = makeFourCC('E', 'X', 'S', 'L');  // sample ref, monolithic pool
inline constexpr FourCC E5S1 = makeFourCC('E', '5', 'S', '1');  // sample header + data
inline constexpr FourCC EMS1 = makeFourCC('E', 'M', 'S', '1');  // multisetup

inline constexpr FourCC E5VL = makeFourCC('E', '5', 'V', 'L');  // LIST type: layers
inline constexpr FourCC E5V1 = makeFourCC('E', '5', 'V', '1');  // layer (container, no index word)
inline constexpr FourCC E5ZL = makeFourCC('E', '5', 'Z', 'L');  // LIST type: zones
inline constexpr FourCC Zhdr = makeFourCC('Z', 'h', 'd', 'r');  // zone header
inline constexpr FourCC TWL  = makeFourCC('T', 'W', 'L', ' ');  // LIST type: transform windows
inline constexpr FourCC ETW  = makeFourCC('E', 'T', 'W', ' ');  // one range: low/lowFade/highFade/high

inline constexpr FourCC EXLZ = makeFourCC('E', 'X', 'L', 'Z');  // 40-byte sample trailer
inline constexpr FourCC MARK = makeFourCC('M', 'A', 'R', 'K');  // loop frames, inside EXLZ
}  // namespace tags

// ---------------------------------------------------------------------------
// ByteView -- a bounds-checked, read-only window onto a mapping
// ---------------------------------------------------------------------------

/// Non-owning view over mapped bytes. Every read is bounds-checked and returns false
/// rather than reading out of range: this is the only thing standing between a corrupt
/// bank and a segfault on stage.
class ByteView {
public:
    ByteView() noexcept = default;
    ByteView(const std::uint8_t* data, std::size_t size) noexcept : data_(data), size_(size) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    /// True when [offset, offset + length) lies wholly inside the view.
    /// Written to be immune to overflow: offset + length can wrap on a hostile file.
    bool contains(std::size_t offset, std::size_t length) const noexcept {
        return offset <= size_ && length <= size_ - offset;
    }

    bool readU8(std::size_t offset, std::uint8_t& out) const noexcept;
    bool readBE16(std::size_t offset, std::uint16_t& out) const noexcept;
    bool readBE32(std::size_t offset, std::uint32_t& out) const noexcept;
    bool readLE16(std::size_t offset, std::uint16_t& out) const noexcept;
    bool readLE32(std::size_t offset, std::uint32_t& out) const noexcept;
    bool readFourCC(std::size_t offset, FourCC& out) const noexcept;

    /// Reads a fixed-width UTF-16LE name field of `units` code units and converts it to
    /// UTF-8. Stops at the first NUL; trailing spaces are trimmed (the format pads names
    /// with spaces and then NULs, and the padding is not part of the name).
    bool readName(std::size_t offset, std::size_t units, std::string& out) const;

    /// Raw pointer to `offset`, or nullptr when `length` bytes are not available.
    const std::uint8_t* pointer(std::size_t offset, std::size_t length) const noexcept {
        return contains(offset, length) ? data_ + offset : nullptr;
    }

private:
    const std::uint8_t* data_{nullptr};
    std::size_t size_{0};
};

// ---------------------------------------------------------------------------
// MappedFile -- RAII mmap
// ---------------------------------------------------------------------------

/// Read-only private mapping of a whole file. MAP_PRIVATE | MAP_NORESERVE, advised
/// MADV_RANDOM: samples are touched by voices in no predictable order, and a 126 MB
/// bank must never be read into the heap. The descriptor is closed immediately after
/// mmap, so mapping 1,899 pool files does not exhaust the fd table.
class MappedFile {
public:
    enum class Status {
        Ok,
        NotFound,    ///< The file does not exist. For a SamplePool member this is an
                     ///< incomplete download -- a diagnostic, not a corrupt bank.
        OpenFailed,  ///< Exists but could not be opened (permissions, directory, ...).
        Empty,       ///< Zero length. Cannot contain a FORM header.
        MapFailed
    };

    MappedFile() noexcept = default;
    ~MappedFile();

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;

    /// On anything but Ok, `error` carries a message naming the path and the reason.
    /// Moving a MappedFile does not move the mapping, so pointers into it stay valid.
    Status open(const std::string& path, std::string& error);
    void close() noexcept;

    bool isOpen() const noexcept { return data_ != nullptr; }
    ByteView view() const noexcept { return ByteView(data_, size_); }
    std::size_t size() const noexcept { return size_; }

private:
    const std::uint8_t* data_{nullptr};
    std::size_t size_{0};
};

// ---------------------------------------------------------------------------
// Chunk and ChunkWalker
// ---------------------------------------------------------------------------

struct Chunk {
    FourCC tag{};
    std::uint32_t size{};   ///< The chunk's size field: payload bytes, excluding the 8-byte header.
    std::size_t offset{};   ///< Offset of the tag within the view.

    /// Base for sample-header FIELD offsets. Starts at the be16 index word on body chunks.
    std::size_t payload() const noexcept { return offset + 8; }
    /// Base for the byte offsets STORED IN those fields. Past the index word.
    std::size_t body() const noexcept { return offset + 10; }
    /// One past the chunk's last byte.
    std::size_t end() const noexcept { return offset + 8 + static_cast<std::size_t>(size); }
};

/// Walks a half-open chunk range. Rejects, rather than clamps, any chunk whose declared
/// size would leave the range -- that is how a truncated or cyclic file is caught before
/// anything dereferences it.
///
///   ChunkWalker w(view, begin, end);
///   Chunk c;
///   while (w.next(c)) { ... }
///   if (!w.landedExactly()) -> reject the file
class ChunkWalker {
public:
    ChunkWalker(const ByteView& view, std::size_t begin, std::size_t end) noexcept;

    /// Reads the next chunk. Returns false at the clean end of the range and on the first
    /// malformed chunk; failed() distinguishes the two.
    bool next(Chunk& out) noexcept;

    /// True when the walk consumed the range exactly -- no trailing slack, no overrun.
    /// A chunk stream that stops short is as suspect as one that runs over.
    bool landedExactly() const noexcept { return !failed_ && cursor_ == end_; }
    bool failed() const noexcept { return failed_; }
    const std::string& error() const noexcept { return error_; }
    std::size_t cursor() const noexcept { return cursor_; }

    /// For a LIST chunk: its 4-byte list type, and the range of its children.
    /// Returns false if the chunk is too small to be a LIST.
    static bool listType(const ByteView& view, const Chunk& chunk, FourCC& type) noexcept;
    static std::size_t listChildrenBegin(const Chunk& chunk) noexcept { return chunk.offset + 12; }

private:
    ByteView view_{};
    std::size_t cursor_{0};
    std::size_t end_{0};
    bool failed_{false};
    std::string error_{};
};

// ---------------------------------------------------------------------------
// FORM header
// ---------------------------------------------------------------------------

struct FormHeader {
    FourCC formType{};      ///< E5B0 for every file in this family.
    std::size_t formSize{};
    std::size_t streamBegin{};  ///< First chunk: always 12.
    std::size_t streamEnd{};    ///< One past the last chunk: formSize + 8 == fileSize.
};

/// Validates `FORM <be32 size> E5B0` and that formSize + 8 == fileSize exactly.
/// Returns false with a message otherwise; `what` names the file in that message.
bool readFormHeader(const ByteView& view, const std::string& what,
                    FormHeader& out, std::string& error);

// ---------------------------------------------------------------------------
// TOC2 -- the table of contents, identical in .exb and .ebl
// ---------------------------------------------------------------------------

/// One 78-byte TOC2 entry.
///
///   +0   tag[4]        E5P1 preset | E5SL / EXSL sample ref | E5S1 sample | EMS1 multisetup
///   +4   be32          payload size == the body chunk's size field - 2
///   +8   be32          absolute file offset of that body chunk
///   +12  be16          index
///   +14  char16[32]    name, UTF-16LE, space- then NUL-padded
struct TocEntry {
    FourCC tag{};
    std::uint32_t payloadSize{};
    std::uint32_t fileOffset{};
    std::uint16_t index{};
    std::string name;
};

/// A fully validated container: both .exb and .ebl parse to this.
struct Container {
    FormHeader form{};
    std::vector<TocEntry> toc;
    bool hasInfo{false};  ///< An INFO chunk ("ROM1") precedes TOC2 in Beat Garden and TSCY only.
};

/// Reads and validates a whole container before any offset in it is trusted:
///
///   - FORM / E5B0 / formSize + 8 == fileSize
///   - the chunk walk lands exactly on the end of the file
///   - exactly one TOC2, and it is the first chunk (or the second, after INFO)
///   - TOC2's payload is a whole number of 78-byte entries
///   - every entry points at a real chunk boundary whose tag, size and index all agree
///     with the entry (size == payloadSize + 2)
///
/// That last check is the one that matters: it ties the index to the body and makes a
/// shuffled or partially rewritten file fail here rather than at a dereference later.
/// Returns false with a message on any of them. `what` names the file in that message.
bool readContainer(const ByteView& view, const std::string& what,
                   Container& out, std::string& error);

}  // namespace proteus
