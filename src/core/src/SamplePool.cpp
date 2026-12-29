#include "proteus/SamplePool.h"

#include <dirent.h>

#include <algorithm>
#include <bit>
#include <map>
#include <set>
#include <utility>

namespace proteus {
namespace {

std::string decimal(std::size_t v) { return std::to_string(v); }

// Sample-header field offsets, from Chunk::payload().
constexpr std::size_t kOffVersion   = 4;
constexpr std::size_t kOffName      = 6;
constexpr std::size_t kOffCh1Start  = 74;
constexpr std::size_t kOffCh2Start  = 78;
constexpr std::size_t kOffCh1Last   = 82;
constexpr std::size_t kOffCh2Last   = 86;
constexpr std::size_t kOffCh1LoopS  = 90;
constexpr std::size_t kOffCh1LoopL  = 98;
constexpr std::size_t kOffRate      = 106;
constexpr std::size_t kOffFormat    = 114;
constexpr std::size_t kOffComment   = 118;
/// The header occupies P+0 .. P+182 (the comment ends there). The smallest ch1 data start
/// seen in the corpus is 182, measured from body() == payload() + 2, so the header always
/// fits below the data.
constexpr std::size_t kHeaderBytes  = kOffComment + 64;

/// Byte 2 of the format word. 1 = mono, 3 = split stereo; 2 is mono-shaped and anything
/// else is unknown. Only the split case changes how the data is read.
constexpr std::uint8_t kChannelSplitStereo = 3;

/// Upper bound on a believable sample rate. The corpus spans 2,001 .. 192,000 Hz; this is
/// only here so that a garbage value cannot propagate into pitch maths.
constexpr std::uint32_t kMaxSampleRate = 768000;

std::string padTo3(std::uint16_t id) {
    std::string s = std::to_string(id);
    while (s.size() < 3) s.insert(s.begin(), '0');
    return s;
}

/// The one-per-file layout's filename for an id. Three digits is a minimum, not a width:
/// ids run past 999 in most banks.
std::string perFileName(const std::string& stem, std::uint16_t id) {
    return stem + "SL" + padTo3(id) + ".ebl";
}

/// Parses the optional 40-byte EXLZ trailer that follows the sample data.
/// Little-endian sizes: EXLZ{32} -> INFO{8}, MARK{8}, MARK = two le32 loop frames.
/// Returns false if the bytes are not a well-formed trailer, which is not an error --
/// the caller simply treats the sample as having none.
bool readTrailer(const ByteView& view, std::size_t at, std::uint32_t& loopStart,
                 std::uint32_t& loopEnd) {
    FourCC tag = 0;
    std::uint32_t size = 0;
    if (!view.readFourCC(at, tag) || tag != tags::EXLZ) return false;
    if (!view.readLE32(at + 4, size) || size != 32) return false;

    std::size_t cursor = at + 8;
    const std::size_t end = at + 8 + size;
    bool haveMark = false;
    while (cursor + 8 <= end) {
        FourCC childTag = 0;
        std::uint32_t childSize = 0;
        if (!view.readFourCC(cursor, childTag) || !view.readLE32(cursor + 4, childSize)) {
            return false;
        }
        if (childSize > end - cursor - 8) return false;
        if (childTag == tags::MARK) {
            if (childSize < 8) return false;
            if (!view.readLE32(cursor + 8, loopStart) || !view.readLE32(cursor + 12, loopEnd)) {
                return false;
            }
            haveMark = true;
        }
        cursor += 8 + childSize;
    }
    return haveMark;
}

// ---------------------------------------------------------------------------
// The one-per-file recovery index
// ---------------------------------------------------------------------------

/// Every `*.ebl` in `dir`, sorted. Empty when the directory does not exist, which is not an
/// error: a pool with no directory at all is already handled as "everything is missing".
///
/// Sorted because readdir() order is filesystem-dependent and a bank must load identically
/// every time (doc 11, "same input, same output, every time"). Ambiguity is refused rather
/// than resolved by order, but the scan count, the diagnostics and their order must not
/// wobble between runs.
std::vector<std::string> listEblFiles(const std::string& dir) {
    std::vector<std::string> out;
    DIR* handle = ::opendir(dir.c_str());
    if (handle == nullptr) return out;
    while (const struct dirent* item = ::readdir(handle)) {
        const std::string name(item->d_name);
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".ebl") == 0) {
            out.push_back(name);
        }
    }
    ::closedir(handle);
    std::sort(out.begin(), out.end());
    return out;
}

/// Reads the name from a pool file that holds exactly one E5S1, having validated the whole
/// container first. Returns false -- with no error reported anywhere -- for anything that is
/// not that shape: an unreadable file, a corrupt one, a monolith, one with no sample at all.
///
/// This is deliberate. These are files nobody asked for; a stray or damaged one sitting in
/// the directory must not fail a bank that does not need it. A file that does get into the
/// index has passed readContainer in full, and decoding it later applies every remaining
/// check exactly as it would for a file found by id.
bool readSoleSampleName(const std::string& path, std::string& name) {
    MappedFile file;
    std::string ignored;
    if (file.open(path, ignored) != MappedFile::Status::Ok) return false;

    const ByteView view = file.view();
    Container container;
    if (!readContainer(view, path, container, ignored)) return false;

    const TocEntry* sole = nullptr;
    std::size_t samples = 0;
    for (const TocEntry& entry : container.toc) {
        if (entry.tag != tags::E5S1) continue;
        ++samples;
        if (sole == nullptr) sole = &entry;
    }
    if (samples != 1) return false;

    // Field offsets are from payload() == the body chunk's offset + 8.
    const std::size_t at = static_cast<std::size_t>(sole->fileOffset) + 8 + kOffName;
    return view.readName(at, 32, name);
}

/// Pool files that no requested id names, keyed by the name inside them. Built once per
/// pool, lazily: constructing one of these is the only thing in the loader that lists a
/// directory, and it happens only after a requested file has actually been found absent.
class NameIndex {
public:
    bool built() const noexcept { return built_; }
    std::size_t scanned() const noexcept { return scanned_; }

    void build(const std::string& poolDir, const std::string& stem,
               const std::vector<SampleRequest>& requests) {
        built_ = true;

        // "Unclaimed" is decided against what the .exb asked for, not against what turned
        // up: the file for a requested id belongs to that id whether or not it exists.
        std::set<std::string> claimed;
        for (const SampleRequest& r : requests) claimed.insert(perFileName(stem, r.id));
        claimed.insert(stem + ".ebl");  // a monolith is never a one-per-file candidate

        for (const std::string& file : listEblFiles(poolDir)) {
            if (claimed.count(file) != 0) continue;
            ++scanned_;
            std::string name;
            const std::string path = poolDir + "/" + file;
            if (!readSoleSampleName(path, name) || name.empty()) continue;
            byName_[name].push_back(path);
        }
    }

    /// Hands out the one unclaimed file named `name`, marking it used so it can never be
    /// given to a second id. Returns nullptr, with `why` set to a parenthesised reason, if
    /// there is no such file, if more than one carries that name, or if it is already gone.
    const std::string* claim(const std::string& name, std::string& why) {
        if (name.empty()) {
            why = " (absent, and its .exb entry carries no name to match on)";
            return nullptr;
        }
        const auto it = byName_.find(name);
        if (it == byName_.end()) {
            why = " (absent; no unclaimed pool file is named \"" + name + "\")";
            return nullptr;
        }
        if (it->second.size() > 1) {
            why = " (absent; the name \"" + name + "\" matches " + decimal(it->second.size())
                + " unclaimed pool files -- ambiguous, left missing rather than guessed)";
            return nullptr;
        }
        const std::string& path = it->second.front();
        if (!consumed_.insert(path).second) {
            why = " (absent; the only unclaimed pool file named \"" + name
                + "\" was already claimed by another id)";
            return nullptr;
        }
        return &path;
    }

private:
    bool built_{false};
    std::size_t scanned_{0};
    std::map<std::string, std::vector<std::string>> byName_;
    std::set<std::string> consumed_;
};

}  // namespace

// Sample data is read straight out of the mapping as little-endian 16-bit PCM. On a
// big-endian host every frame would come out byte-swapped, so fail the port loudly here
// rather than quietly on stage.
static_assert(std::endian::native == std::endian::little,
              "SampleRef::data aliases little-endian PCM in the mapping; a big-endian "
              "port needs a byte-swapping read path");

// ---------------------------------------------------------------------------
// decodeSampleChunk
// ---------------------------------------------------------------------------

bool decodeSampleChunk(const ByteView& view, const Chunk& chunk, std::uint16_t id,
                       const std::string& what, SamplePool::Entry& out,
                       bool& loopWasDisabled, std::string& error) {
    loopWasDisabled = false;
    out = SamplePool::Entry{};
    out.id = id;

    const std::size_t P = chunk.payload();  // field offsets are measured from here
    const std::size_t B = chunk.body();     // the offsets in those fields are measured from here

    if (chunk.size < kHeaderBytes || !view.contains(P, kHeaderBytes)) {
        error = what + ": sample " + decimal(id) + " chunk is " + decimal(chunk.size)
              + " bytes, too small for a " + decimal(kHeaderBytes) + "-byte header";
        return false;
    }

    std::uint32_t ch1Start = 0, ch2Start = 0, ch1Last = 0, ch2Last = 0;
    std::uint32_t loopStartWord = 0, loopLastWord = 0, rate = 0, formatWord = 0;
    std::uint16_t version = 0;
    if (!view.readLE16(P + kOffVersion, version)
        || !view.readName(P + kOffName, 32, out.name)
        || !view.readLE32(P + kOffCh1Start, ch1Start)
        || !view.readLE32(P + kOffCh2Start, ch2Start)
        || !view.readLE32(P + kOffCh1Last, ch1Last)
        || !view.readLE32(P + kOffCh2Last, ch2Last)
        || !view.readLE32(P + kOffCh1LoopS, loopStartWord)
        || !view.readLE32(P + kOffCh1LoopL, loopLastWord)
        || !view.readLE32(P + kOffRate, rate)
        || !view.readLE32(P + kOffFormat, formatWord)) {
        error = what + ": sample " + decimal(id) + " header runs past the end of its chunk";
        return false;
    }

    // Byte 2 of the format word. 1 = mono, 3 = split stereo, 2 = mono-shaped (Composer and
    // Vintage Pro). Anything else is unknown data, not a reason to refuse the bank: fall
    // back to mono so the sample still plays.
    const auto channelCode = static_cast<std::uint8_t>((formatWord >> 16) & 0xFFu);
    const bool splitStereo = (channelCode == kChannelSplitStereo);

    out.version = version;
    out.channelCode = channelCode;
    out.dataStart = ch1Start;
    out.ref.id = id;
    out.ref.sampleRate = rate;
    out.ref.channels = splitStereo ? std::uint8_t{2} : std::uint8_t{1};

    if (rate == 0 || rate > kMaxSampleRate) {
        error = what + ": sample " + decimal(id) + " (\"" + out.name + "\") has sample rate "
              + decimal(rate) + " Hz";
        return false;
    }

    // Channel extents. Each channel is [start, last] in bytes from B, `last` inclusive and
    // naming the first byte of the final 16-bit word -- so the block ends at last + 2.
    const std::size_t channelCount = splitStereo ? 2u : 1u;
    const std::uint32_t starts[2] = {ch1Start, ch2Start};
    const std::uint32_t lasts[2]  = {ch1Last, ch2Last};
    std::uint32_t frames[2] = {0, 0};

    for (std::size_t c = 0; c < channelCount; ++c) {
        const std::uint32_t start = starts[c];
        const std::uint32_t last = lasts[c];

        if (last < start) {
            error = what + ": sample " + decimal(id) + " (\"" + out.name + "\") channel "
                  + decimal(c + 1) + " ends (" + decimal(last) + ") before it starts ("
                  + decimal(start) + ")";
            return false;
        }
        if (((last - start) % 2u) != 0u) {
            error = what + ": sample " + decimal(id) + " (\"" + out.name + "\") channel "
                  + decimal(c + 1) + " spans an odd number of bytes ("
                  + decimal(last - start) + ")";
            return false;
        }
        if (start < kHeaderBytes - 2) {
            // Data must begin below the header, not inside it. The -2 is the body()/payload()
            // shift: header byte P+182 is body byte 180.
            error = what + ": sample " + decimal(id) + " (\"" + out.name + "\") channel "
                  + decimal(c + 1) + " starts at " + decimal(start)
                  + ", inside the header";
            return false;
        }

        const std::size_t blockEnd = static_cast<std::size_t>(last) + 2;
        // Must sit inside the chunk's own payload, not merely inside the file: a sample
        // may not reach into the next sample of a monolith.
        if (B + blockEnd > chunk.end() || !view.contains(B + start, blockEnd - start)) {
            error = what + ": sample " + decimal(id) + " (\"" + out.name + "\") channel "
                  + decimal(c + 1) + " data [" + decimal(start) + ", " + decimal(blockEnd)
                  + ") leaves its chunk (payload is " + decimal(chunk.size - 2) + " bytes)";
            return false;
        }
        // Verified across the whole corpus: body() and every start are even. Checked rather
        // than assumed, because the int16 alias below depends on it.
        if (((B + start) % 2u) != 0u) {
            error = what + ": sample " + decimal(id) + " (\"" + out.name + "\") channel "
                  + decimal(c + 1) + " data is not 2-byte aligned";
            return false;
        }

        frames[c] = (last - start) / 2u + 1u;
        const std::uint8_t* raw = view.pointer(B + start, blockEnd - start);
        if (raw == nullptr) {
            error = what + ": sample " + decimal(id) + " channel " + decimal(c + 1)
                  + " data is outside the mapping";
            return false;
        }
        out.ref.data[c] = reinterpret_cast<const std::int16_t*>(raw);
    }

    if (splitStereo && frames[0] != frames[1]) {
        error = what + ": sample " + decimal(id) + " (\"" + out.name
              + "\") is split stereo but its channels are " + decimal(frames[0]) + " and "
              + decimal(frames[1]) + " frames";
        return false;
    }

    out.ref.frames = frames[0];
    if (!splitStereo) {
        // One buffer, addressed as both channels, so a voice needs no mono/stereo branch.
        out.ref.data[1] = out.ref.data[0];
    }

    // Loop. Disabled sentinels put loopLast at or below loopStart (PROcussion parks both
    // at the data start; elsewhere loopLast == loopStart - 2).
    out.ref.loopEnabled = loopLastWord > loopStartWord;
    if (out.ref.loopEnabled) {
        const bool sane = loopStartWord >= ch1Start && loopLastWord <= ch1Last
                       && ((loopStartWord - ch1Start) % 2u) == 0u
                       && ((loopLastWord - ch1Start) % 2u) == 0u;
        if (sane) {
            out.ref.loopStart = (loopStartWord - ch1Start) / 2u;
            out.ref.loopEnd = (loopLastWord - ch1Start) / 2u + 1u;
        }
        // A loop outside the data would read past the buffer on every cycle. There are
        // none in this corpus; if one appears, drop the loop and keep the sample rather
        // than refusing the bank -- a one-shot is recoverable on stage, a crash is not.
        if (!sane || out.ref.loopEnd > out.ref.frames
            || out.ref.loopEnd <= out.ref.loopStart) {
            out.ref.loopEnabled = false;
            out.ref.loopStart = 0;
            out.ref.loopEnd = 0;
            loopWasDisabled = true;
        }
    }

    // The EXLZ trailer, when present, begins immediately after the data and runs to the
    // end of the payload. Its MARK sub-chunk is an independent record of the loop, so it
    // is a free check on the arithmetic above.
    const std::uint32_t lastOfData = splitStereo ? ch2Last : ch1Last;
    const std::size_t dataEnd = static_cast<std::size_t>(lastOfData) + 2;
    const std::size_t payloadBytes = static_cast<std::size_t>(chunk.size) - 2;
    if (payloadBytes >= dataEnd + 40) {
        std::uint32_t markStart = 0, markEnd = 0;
        if (readTrailer(view, B + dataEnd, markStart, markEnd)) {
            out.hasTrailer = true;
            out.markLoopStart = markStart;
            out.markLoopEnd = markEnd;
        }
    }

    return true;
}

// ---------------------------------------------------------------------------
// SamplePool
// ---------------------------------------------------------------------------

std::string SamplePool::pathFor(const std::string& poolDir, const std::string& stem,
                                std::uint16_t id, PoolLayout layout) {
    if (layout == PoolLayout::Monolithic) return poolDir + "/" + stem + ".ebl";
    return poolDir + "/" + perFileName(stem, id);
}

void SamplePool::clear() noexcept {
    entries_.clear();
    missing_.clear();
    recovered_.clear();
    disabledLoops_.clear();
    maps_.clear();
    nameIndexBuilt_ = false;
    nameIndexSize_ = 0;
}

const SamplePool::Entry* SamplePool::findEntry(std::uint16_t id) const noexcept {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), id,
                                    [](const Entry& e, std::uint16_t v) { return e.id < v; });
    if (it == entries_.end() || it->id != id) return nullptr;
    return &(*it);
}

const SampleRef* SamplePool::find(std::uint16_t id) const noexcept {
    const Entry* entry = findEntry(id);
    return entry != nullptr ? &entry->ref : nullptr;
}

bool SamplePool::load(const std::string& poolDir, const std::string& stem,
                      const std::vector<SampleRequest>& requests, std::string& error) {
    clear();

    // Deduplicate and sort. Id 0 is the "no sample" sentinel and never names a file.
    std::vector<SampleRequest> wanted;
    wanted.reserve(requests.size());
    for (const SampleRequest& r : requests) {
        if (r.id != 0) wanted.push_back(r);
    }
    std::sort(wanted.begin(), wanted.end(),
              [](const SampleRequest& a, const SampleRequest& b) { return a.id < b.id; });
    wanted.erase(std::unique(wanted.begin(), wanted.end(),
                             [](const SampleRequest& a, const SampleRequest& b) {
                                 return a.id == b.id;
                             }),
                 wanted.end());

    std::vector<SampleRequest> monolithic, perFile;
    for (const SampleRequest& r : wanted) {
        (r.layout == PoolLayout::Monolithic ? monolithic : perFile).push_back(r);
    }

    // Reserve exactly once. Entry pointers handed out by find() must stay valid for the
    // pool's lifetime, so the vector must never reallocate after this point.
    entries_.reserve(wanted.size());
    maps_.reserve(perFile.size() + (monolithic.empty() ? 0u : 1u));

    if (!monolithic.empty() && !loadMonolith(poolDir, stem, monolithic, error)) {
        clear();
        return false;
    }
    if (!perFile.empty() && !loadOnePerFile(poolDir, stem, perFile, error)) {
        clear();
        return false;
    }

    std::sort(entries_.begin(), entries_.end(),
              [](const Entry& a, const Entry& b) { return a.id < b.id; });
    std::sort(missing_.begin(), missing_.end(),
              [](const MissingSample& a, const MissingSample& b) { return a.id < b.id; });
    std::sort(recovered_.begin(), recovered_.end(),
              [](const RecoveredSample& a, const RecoveredSample& b) { return a.id < b.id; });
    return true;
}

bool SamplePool::loadMonolith(const std::string& poolDir, const std::string& stem,
                              const std::vector<SampleRequest>& requests, std::string& error) {
    const std::string path = pathFor(poolDir, stem, 0, PoolLayout::Monolithic);

    MappedFile file;
    const MappedFile::Status status = file.open(path, error);
    if (status == MappedFile::Status::NotFound) {
        // The whole pool is absent. Every sample is missing, but the bank still loads.
        for (const SampleRequest& r : requests) missing_.push_back(MissingSample{r.id, path});
        return true;
    }
    if (status != MappedFile::Status::Ok) return false;

    maps_.push_back(std::move(file));
    const ByteView view = maps_.back().view();

    Container container;
    if (!readContainer(view, path, container, error)) return false;

    // Index the monolith's own TOC by index: that index is the sample id.
    std::vector<const TocEntry*> byIndex;
    byIndex.reserve(container.toc.size());
    for (const TocEntry& e : container.toc) {
        if (e.tag == tags::E5S1) byIndex.push_back(&e);
    }
    std::sort(byIndex.begin(), byIndex.end(),
              [](const TocEntry* a, const TocEntry* b) { return a->index < b->index; });

    for (const SampleRequest& r : requests) {
        const auto it = std::lower_bound(byIndex.begin(), byIndex.end(), r.id,
                                         [](const TocEntry* e, std::uint16_t v) {
                                             return e->index < v;
                                         });
        if (it == byIndex.end() || (*it)->index != r.id) {
            // The pool is intact but holds no sample with this id. Same shape of problem
            // as a missing file: a silent zone, not a failed load.
            missing_.push_back(MissingSample{r.id, path + " (no E5S1 with index "
                                                        + decimal(r.id) + ")"});
            continue;
        }

        Chunk chunk{};
        chunk.tag = (*it)->tag;
        chunk.size = (*it)->payloadSize + 2;
        chunk.offset = (*it)->fileOffset;

        Entry entry;
        bool loopDisabled = false;
        if (!decodeSampleChunk(view, chunk, r.id, path, entry, loopDisabled, error)) {
            return false;
        }
        if (loopDisabled) disabledLoops_.push_back(r.id);
        entries_.push_back(std::move(entry));
    }
    return true;
}

bool SamplePool::loadOnePerFile(const std::string& poolDir, const std::string& stem,
                                const std::vector<SampleRequest>& requests, std::string& error) {
    // Scaffolding for this one load. Nothing touches the directory until the first absent
    // file asks it to, so a complete bank never lists its pool -- see SamplePool.h.
    NameIndex index;

    for (const SampleRequest& r : requests) {
        const std::string byId = pathFor(poolDir, stem, r.id, PoolLayout::OnePerFile);
        std::string path = byId;
        bool recovered = false;

        MappedFile file;
        std::string openError;
        MappedFile::Status status = file.open(path, openError);

        if (status == MappedFile::Status::NotFound) {
            // The id's own file is not there. Mo'Phatt and Orbit-3 renumbered their pool
            // filenames; the name is the only surviving link back to the id.
            if (!index.built()) {
                index.build(poolDir, stem, requests);
                nameIndexBuilt_ = true;
                nameIndexSize_ = index.scanned();
            }

            std::string why;
            const std::string* candidate = index.claim(r.name, why);
            if (candidate == nullptr) {
                missing_.push_back(MissingSample{r.id, byId + why});
                continue;
            }

            path = *candidate;
            status = file.open(path, openError);
            if (status != MappedFile::Status::Ok) {
                // It was readable moments ago during the scan. Something changed under us;
                // that is a missing sample, not a corrupt bank.
                missing_.push_back(MissingSample{
                    r.id, byId + " (absent; the file matching \"" + r.name + "\" ("
                        + path + ") could no longer be read)"});
                continue;
            }
            recovered = true;
        }

        if (status != MappedFile::Status::Ok) {
            error = openError;
            return false;
        }

        maps_.push_back(std::move(file));
        const ByteView view = maps_.back().view();

        // From here a file found by name is treated exactly like one found by id: the same
        // container validation, the same single-E5S1 requirement, the same decode, and the
        // same consequence if any of it fails.
        Container container;
        if (!readContainer(view, path, container, error)) return false;

        // The degenerate monolith: exactly one sample, so the TOC index is 0 rather than
        // the id -- the id lives in the filename, and in a renumbered pool it does not even
        // live there. Take the single E5S1 entry and trust the caller's id, never the index.
        const TocEntry* found = nullptr;
        std::size_t sampleEntries = 0;
        for (const TocEntry& e : container.toc) {
            if (e.tag != tags::E5S1) continue;
            ++sampleEntries;
            if (found == nullptr) found = &e;
        }
        if (sampleEntries != 1) {
            error = path + ": expected exactly 1 E5S1 entry, found " + decimal(sampleEntries);
            return false;
        }

        Chunk chunk{};
        chunk.tag = found->tag;
        chunk.size = found->payloadSize + 2;
        chunk.offset = found->fileOffset;

        Entry entry;
        bool loopDisabled = false;
        if (!decodeSampleChunk(view, chunk, r.id, path, entry, loopDisabled, error)) {
            return false;
        }
        if (loopDisabled) disabledLoops_.push_back(r.id);
        if (recovered) recovered_.push_back(RecoveredSample{r.id, entry.name, path});
        entries_.push_back(std::move(entry));
    }
    return true;
}

}  // namespace proteus
