#include "proteus/Chunk.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>
#include <vector>

namespace proteus {
namespace {

std::string decimal(std::size_t v) { return std::to_string(v); }

/// Appends one UTF-8 encoded code point. Only used at load, for name fields.
void appendUtf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// FourCC
// ---------------------------------------------------------------------------

std::string toString(FourCC tag) {
    std::string s(4, '.');
    for (int i = 0; i < 4; ++i) {
        const auto byte = static_cast<unsigned char>((tag >> (24 - 8 * i)) & 0xFFu);
        s[static_cast<std::size_t>(i)] =
            (byte >= 0x20 && byte < 0x7F) ? static_cast<char>(byte) : '.';
    }
    return s;
}

// ---------------------------------------------------------------------------
// ByteView
// ---------------------------------------------------------------------------

bool ByteView::readU8(std::size_t offset, std::uint8_t& out) const noexcept {
    if (!contains(offset, 1)) return false;
    out = data_[offset];
    return true;
}

bool ByteView::readBE16(std::size_t offset, std::uint16_t& out) const noexcept {
    if (!contains(offset, 2)) return false;
    out = static_cast<std::uint16_t>((static_cast<std::uint16_t>(data_[offset]) << 8)
                                     | static_cast<std::uint16_t>(data_[offset + 1]));
    return true;
}

bool ByteView::readBE32(std::size_t offset, std::uint32_t& out) const noexcept {
    if (!contains(offset, 4)) return false;
    out = (static_cast<std::uint32_t>(data_[offset]) << 24)
        | (static_cast<std::uint32_t>(data_[offset + 1]) << 16)
        | (static_cast<std::uint32_t>(data_[offset + 2]) << 8)
        |  static_cast<std::uint32_t>(data_[offset + 3]);
    return true;
}

bool ByteView::readLE16(std::size_t offset, std::uint16_t& out) const noexcept {
    if (!contains(offset, 2)) return false;
    out = static_cast<std::uint16_t>((static_cast<std::uint16_t>(data_[offset + 1]) << 8)
                                     | static_cast<std::uint16_t>(data_[offset]));
    return true;
}

bool ByteView::readLE32(std::size_t offset, std::uint32_t& out) const noexcept {
    if (!contains(offset, 4)) return false;
    out = (static_cast<std::uint32_t>(data_[offset + 3]) << 24)
        | (static_cast<std::uint32_t>(data_[offset + 2]) << 16)
        | (static_cast<std::uint32_t>(data_[offset + 1]) << 8)
        |  static_cast<std::uint32_t>(data_[offset]);
    return true;
}

bool ByteView::readFourCC(std::size_t offset, FourCC& out) const noexcept {
    if (!contains(offset, 4)) return false;
    out = (static_cast<FourCC>(data_[offset]) << 24)
        | (static_cast<FourCC>(data_[offset + 1]) << 16)
        | (static_cast<FourCC>(data_[offset + 2]) << 8)
        |  static_cast<FourCC>(data_[offset + 3]);
    return true;
}

bool ByteView::readName(std::size_t offset, std::size_t units, std::string& out) const {
    if (!contains(offset, units * 2)) return false;
    out.clear();
    out.reserve(units);
    for (std::size_t i = 0; i < units; ++i) {
        std::uint16_t unit = 0;
        if (!readLE16(offset + i * 2, unit)) return false;
        if (unit == 0) break;
        if (unit >= 0xD800 && unit < 0xDC00 && i + 1 < units) {
            std::uint16_t low = 0;
            if (readLE16(offset + (i + 1) * 2, low) && low >= 0xDC00 && low < 0xE000) {
                const std::uint32_t cp = 0x10000u
                    + ((static_cast<std::uint32_t>(unit - 0xD800) << 10)
                       | static_cast<std::uint32_t>(low - 0xDC00));
                appendUtf8(out, cp);
                ++i;
                continue;
            }
        }
        appendUtf8(out, unit);
    }
    // Names are padded with spaces, then NULs. Neither is part of the name.
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return true;
}

// ---------------------------------------------------------------------------
// MappedFile
// ---------------------------------------------------------------------------

MappedFile::~MappedFile() { close(); }

MappedFile::MappedFile(MappedFile&& other) noexcept
    : data_(other.data_), size_(other.size_) {
    other.data_ = nullptr;
    other.size_ = 0;
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
    if (this != &other) {
        close();
        data_ = other.data_;
        size_ = other.size_;
        other.data_ = nullptr;
        other.size_ = 0;
    }
    return *this;
}

void MappedFile::close() noexcept {
    if (data_ != nullptr) {
        ::munmap(const_cast<void*>(static_cast<const void*>(data_)), size_);
        data_ = nullptr;
        size_ = 0;
    }
}

MappedFile::Status MappedFile::open(const std::string& path, std::string& error) {
    close();

    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        const int err = errno;
        if (err == ENOENT || err == ENOTDIR) {
            error = "file not found: " + path;
            return Status::NotFound;
        }
        error = "cannot open " + path + ": " + std::strerror(err);
        return Status::OpenFailed;
    }

    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        error = "cannot stat " + path + ": " + std::strerror(errno);
        ::close(fd);
        return Status::OpenFailed;
    }
    if (!S_ISREG(st.st_mode)) {
        error = "not a regular file: " + path;
        ::close(fd);
        return Status::OpenFailed;
    }
    if (st.st_size <= 0) {
        error = "empty file: " + path;
        ::close(fd);
        return Status::Empty;
    }

    const auto length = static_cast<std::size_t>(st.st_size);
    int flags = MAP_PRIVATE;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE;
#endif
    void* addr = ::mmap(nullptr, length, PROT_READ, flags, fd, 0);
    // The mapping keeps the file alive; the descriptor is no longer needed. Closing it
    // here is what lets a 1,899-file pool map without exhausting the fd table.
    ::close(fd);

    if (addr == MAP_FAILED) {
        error = "cannot map " + path + " (" + decimal(length) + " bytes): "
              + std::strerror(errno);
        return Status::MapFailed;
    }

#ifdef MADV_RANDOM
    // Voices touch samples in no predictable order; read-ahead would only evict.
    ::madvise(addr, length, MADV_RANDOM);
#endif

    data_ = static_cast<const std::uint8_t*>(addr);
    size_ = length;
    return Status::Ok;
}

// ---------------------------------------------------------------------------
// ChunkWalker
// ---------------------------------------------------------------------------

ChunkWalker::ChunkWalker(const ByteView& view, std::size_t begin, std::size_t end) noexcept
    : view_(view), cursor_(begin), end_(end) {
    if (end_ > view_.size() || begin > end_) {
        failed_ = true;
        error_ = "chunk range [" + decimal(begin) + ", " + decimal(end)
               + ") is outside the mapping of " + decimal(view_.size()) + " bytes";
        cursor_ = end_;
    }
}

bool ChunkWalker::next(Chunk& out) noexcept {
    if (failed_ || cursor_ >= end_) return false;

    // A chunk needs at least its 8-byte header. Fewer bytes left than that means the
    // stream did not end on a chunk boundary, which is corruption, not a clean end.
    if (end_ - cursor_ < 8) {
        failed_ = true;
        error_ = "truncated chunk header at offset " + decimal(cursor_) + ": only "
               + decimal(end_ - cursor_) + " of 8 bytes remain";
        return false;
    }

    FourCC tag = 0;
    std::uint32_t size = 0;
    if (!view_.readFourCC(cursor_, tag) || !view_.readBE32(cursor_ + 4, size)) {
        failed_ = true;
        error_ = "cannot read chunk header at offset " + decimal(cursor_);
        return false;
    }

    const std::size_t available = end_ - cursor_ - 8;
    if (static_cast<std::size_t>(size) > available) {
        failed_ = true;
        error_ = "chunk " + toString(tag) + " at offset " + decimal(cursor_)
               + " declares " + decimal(size) + " payload bytes but only "
               + decimal(available) + " remain before the end of its range";
        return false;
    }

    out.tag = tag;
    out.size = size;
    out.offset = cursor_;
    cursor_ = cursor_ + 8 + static_cast<std::size_t>(size);
    return true;
}

bool ChunkWalker::listType(const ByteView& view, const Chunk& chunk, FourCC& type) noexcept {
    if (chunk.size < 4) return false;
    return view.readFourCC(chunk.offset + 8, type);
}

// ---------------------------------------------------------------------------
// FORM header
// ---------------------------------------------------------------------------

bool readFormHeader(const ByteView& view, const std::string& what,
                    FormHeader& out, std::string& error) {
    if (view.size() < 12) {
        error = what + ": too small to be an E5B0 container ("
              + decimal(view.size()) + " bytes, need at least 12)";
        return false;
    }

    FourCC form = 0;
    std::uint32_t formSize = 0;
    FourCC formType = 0;
    if (!view.readFourCC(0, form) || !view.readBE32(4, formSize)
        || !view.readFourCC(8, formType)) {
        error = what + ": cannot read FORM header";
        return false;
    }

    if (form != tags::FORM) {
        error = what + ": expected FORM, found " + toString(form);
        return false;
    }
    if (formType != tags::E5B0) {
        error = what + ": expected FORM type E5B0, found " + toString(formType);
        return false;
    }

    // The single cheapest truncation check in the format, and the one that catches a
    // half-downloaded or half-copied bank before any offset is trusted.
    if (static_cast<std::size_t>(formSize) + 8 != view.size()) {
        error = what + ": formSize + 8 == " + decimal(static_cast<std::size_t>(formSize) + 8)
              + " but the file is " + decimal(view.size())
              + " bytes (truncated or corrupt)";
        return false;
    }

    out.formType = formType;
    out.formSize = formSize;
    out.streamBegin = 12;
    out.streamEnd = view.size();
    return true;
}

// ---------------------------------------------------------------------------
// Container / TOC2
// ---------------------------------------------------------------------------

bool readContainer(const ByteView& view, const std::string& what,
                   Container& out, std::string& error) {
    out.toc.clear();
    out.hasInfo = false;

    if (!readFormHeader(view, what, out.form, error)) return false;

    // Walk the whole stream first. Every body chunk the TOC claims must land on one of
    // these boundaries, so a cyclic or overlapping offset cannot be followed.
    struct Entry {
        std::size_t offset;
        FourCC tag;
        std::uint32_t size;
    };
    std::vector<Entry> chunks;
    chunks.reserve(64);

    ChunkWalker walker(view, out.form.streamBegin, out.form.streamEnd);
    Chunk chunk{};
    Chunk toc{};
    bool haveToc = false;
    std::size_t index = 0;
    std::size_t tocCount = 0;

    while (walker.next(chunk)) {
        if (chunk.tag == tags::INFO && index == 0) {
            out.hasInfo = true;
        } else if (chunk.tag == tags::TOC2) {
            ++tocCount;
            if (tocCount == 1) {
                const std::size_t expected = out.hasInfo ? 1u : 0u;
                if (index != expected) {
                    error = what + ": TOC2 is chunk " + decimal(index)
                          + " of the stream, expected " + decimal(expected);
                    return false;
                }
                toc = chunk;
                haveToc = true;
            }
        }
        chunks.push_back(Entry{chunk.offset, chunk.tag, chunk.size});
        ++index;
    }

    if (walker.failed()) {
        error = what + ": " + walker.error();
        return false;
    }
    if (!walker.landedExactly()) {
        error = what + ": chunk walk stopped at offset " + decimal(walker.cursor())
              + " but the stream ends at " + decimal(out.form.streamEnd)
              + " (trailing bytes are not a chunk)";
        return false;
    }
    if (!haveToc) {
        error = what + ": no TOC2 chunk";
        return false;
    }
    if (tocCount != 1) {
        error = what + ": " + decimal(tocCount) + " TOC2 chunks, expected exactly 1";
        return false;
    }

    constexpr std::size_t kEntrySize = 78;
    if (toc.size % kEntrySize != 0) {
        error = what + ": TOC2 payload is " + decimal(toc.size)
              + " bytes, not a whole number of " + decimal(kEntrySize) + "-byte entries";
        return false;
    }

    const std::size_t count = toc.size / kEntrySize;
    out.toc.reserve(count);

    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t base = toc.payload() + i * kEntrySize;
        TocEntry entry{};
        if (!view.readFourCC(base, entry.tag)
            || !view.readBE32(base + 4, entry.payloadSize)
            || !view.readBE32(base + 8, entry.fileOffset)
            || !view.readBE16(base + 12, entry.index)
            || !view.readName(base + 14, 32, entry.name)) {
            error = what + ": TOC2 entry " + decimal(i) + " runs past the end of the chunk";
            return false;
        }

        // The body must sit on a real chunk boundary and describe itself identically.
        const auto it = std::lower_bound(
            chunks.begin(), chunks.end(), static_cast<std::size_t>(entry.fileOffset),
            [](const Entry& e, std::size_t off) { return e.offset < off; });
        if (it == chunks.end() || it->offset != static_cast<std::size_t>(entry.fileOffset)) {
            error = what + ": TOC2 entry " + decimal(i) + " (" + toString(entry.tag)
                  + " \"" + entry.name + "\") points at offset "
                  + decimal(entry.fileOffset) + ", which is not a chunk boundary";
            return false;
        }
        if (it->tag != entry.tag) {
            error = what + ": TOC2 entry " + decimal(i) + " says " + toString(entry.tag)
                  + " but the chunk at offset " + decimal(entry.fileOffset) + " is "
                  + toString(it->tag);
            return false;
        }
        if (static_cast<std::size_t>(it->size) != static_cast<std::size_t>(entry.payloadSize) + 2) {
            error = what + ": TOC2 entry " + decimal(i) + " (" + toString(entry.tag)
                  + ") declares payload " + decimal(entry.payloadSize) + " but the chunk is "
                  + decimal(it->size) + " bytes (expected payloadSize + 2)";
            return false;
        }
        std::uint16_t bodyIndex = 0;
        if (!view.readBE16(static_cast<std::size_t>(entry.fileOffset) + 8, bodyIndex)) {
            error = what + ": TOC2 entry " + decimal(i) + " body has no index word";
            return false;
        }
        if (bodyIndex != entry.index) {
            error = what + ": TOC2 entry " + decimal(i) + " has index "
                  + decimal(entry.index) + " but its body carries index "
                  + decimal(bodyIndex);
            return false;
        }

        out.toc.push_back(std::move(entry));
    }

    return true;
}

}  // namespace proteus
