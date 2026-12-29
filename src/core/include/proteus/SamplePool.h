// The sample pool: one interface over the two on-disk layouts.
//
//   EXSL  one monolithic SamplePool/<stem>.ebl holding every sample. The sample with id N
//         is the E5S1 whose TOC index == N.                      (Beat Garden, TSCY)
//   E5SL  one file per sample, SamplePool/<stem>SL<id>.ebl with id zero-padded to at least
//         three digits, holding exactly one E5S1.                (the other 15 banks)
//
// ---------------------------------------------------------------------------------
// The renumbered pool, and why the one-per-file loader falls back to the name
// ---------------------------------------------------------------------------------
// Two banks in this corpus -- Mo'Phatt and Orbit-3 -- ship pool files whose FILENAMES carry
// sequential low numbers instead of the sample ids their .exb asks for. Mo'Phatt declares
// ids 1591..2904 and 45 of them have no <stem>SL<id>.ebl; its SamplePool holds exactly 45
// files named Mo'PhattSL001.ebl .. SL045.ebl that no TOC entry asks for. Orbit-3 declares
// 1342..2668, is short 156, and ships exactly 156 orphans SL001.ebl .. SL156.ebl. The other
// 15 banks have no absent file and no orphan.
//
// Nothing was lost and nothing is corrupt: those files were renumbered, not truncated. The
// id cannot be recovered from inside the file -- every orphan's E5S1 header reports index 0,
// because in this layout the id lives only in the filename (see above) -- but the NAME can:
// each orphan carries the sample's name, and the .exb TOC carries a name for every id it
// asks for. Measured here over the whole corpus: 45 of 45 and 156 of 156 orphan names equal
// the TOC name of a wanted id, exactly, with no duplicate name on either side.
//
// So when <stem>SL<id>.ebl is absent, the loader looks the id's TOC name up among the pool
// directory's unclaimed files and uses that file. The rules it holds to:
//
//   - The directory listing and the name index are built ONCE per pool and only when a file
//     is actually found absent. The 15 complete banks never list their pool directory.
//   - A name matching more than one unclaimed file is ambiguous and is NOT guessed: that id
//     stays missing, and the diagnostic says why.
//   - One file is never claimed for two ids.
//   - Names are compared exactly. Both sides go through ByteView::readName, so the TOC name
//     and the header name are decoded identically, and the comparison is byte-for-byte on
//     the result -- no case folding, no extra trimming, no prefix matching.
//   - A file found by name is validated exactly as the file that should have been there:
//     the FORM header, the chunk walk landing exactly, the TOC/body agreement, the extent
//     bounds and the loop check all still apply. Recovery is not a validation discount.
//   - A genuinely absent sample is still a diagnostic and a silent zone, never a failure.
//
// The monolith is the general case and one-per-file is its degenerate form: both are
// "find the E5S1 for this id inside this mapping", differing only in which mapping and
// how the id is matched. A reader that special-cases one of them returns 1 sample for
// Beat Garden instead of 767 and says nothing about it.
//
// ---------------------------------------------------------------------------------
// .ebl sample header, verified against 12,307 resolvable samples in 17 banks
// ---------------------------------------------------------------------------------
// Field offsets below are from P = Chunk::payload() = chunkOffset + 8.
// The byte offsets these fields CONTAIN are from B = Chunk::body() = chunkOffset + 10.
// These twelve fields are LITTLE-endian; the rest of the container is big-endian.
//
//   P+0    be16  index (matches the TOC entry)
//   P+4    le16  version: 1 or 2        (version 2 always has ch1 data start 188)
//   P+6          char16 name[32], UTF-16LE
//   P+74   le32  ch1 data start         observed 182 / 184 / 188 -- read it, never assume
//   P+78   le32  ch2 data start         == ch1 when mono
//   P+82   le32  ch1 last sample word, INCLUSIVE
//   P+86   le32  ch2 last sample word, INCLUSIVE
//   P+90   le32  ch1 loop start
//   P+94   le32  ch2 loop start
//   P+98   le32  ch1 loop last word, INCLUSIVE
//   P+102  le32  ch2 loop last word, INCLUSIVE
//   P+106  le32  sample rate in Hz      per sample; observed 2001 .. 192000
//   P+114  le32  format word; byte 2 is the channel code
//   P+118        char16 comment[32], UTF-16LE
//
//   frames    = (last - start) / 2 + 1
//   loopStart = (loopStart - start) / 2
//   loopEnd   = (loopLast  - start) / 2 + 1        exclusive
//   loop is enabled iff loopLast > loopStart
//
// Channel code (byte 2 of the format word):
//   1  mono          11,934 samples
//   3  split stereo     199 samples -- ch1 = [start1, last1], ch2 = [start2, last2];
//                       the two blocks are consecutive, never interleaved
//   2                   174 samples -- Proteus X Composer (136) and Vintage Pro (38).
//                       In every one of them start2 == start1 and last2 == last1, i.e.
//                       they are shaped exactly like mono. Treated as mono, as is any
//                       unknown code: an unrecognised channel layout must not fail a load.
//
// 4,630 samples carry a 40-byte EXLZ trailer immediately after the data (so the data ends
// 40 bytes short of the payload end instead of exactly on it). It is a little-endian chunk
// stream: EXLZ{32} -> INFO{8}, MARK{8}, where MARK is two le32 loop frames. MARK is an
// independent record of the loop and is cross-checked against the arithmetic above on
// every load; it agrees on all 4,630.
//
// PROcussion's 191 samples carry placeholder values in the ch2 and loop fields
// (ch2 start == chunk size - 2, loop start == loop last == data start). No special case is
// needed: the channel code is 1 so ch2 is never read, and loopLast == loopStart already
// means "no loop". Their ch1 extent is sound and the general path yields the right data.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

#include "proteus/Chunk.h"

namespace proteus {

/// What a voice is handed. Owns nothing: `data` points straight into a mapping that the
/// SamplePool keeps alive, so starting a voice copies 48 bytes and allocates nothing.
/// Deliberately trivially copyable -- no std::string, no vector, nothing with a destructor.
struct SampleRef {
    /// Little-endian 16-bit PCM, `frames` long. data[1] == data[0] when mono, so a voice
    /// can read both channels unconditionally without a branch per sample.
    const std::int16_t* data[2]{nullptr, nullptr};

    std::uint32_t frames{0};
    std::uint32_t loopStart{0};   ///< frames, inclusive
    std::uint32_t loopEnd{0};     ///< frames, EXCLUSIVE
    std::uint32_t sampleRate{0};  ///< Hz, per sample
    std::uint16_t id{0};
    std::uint8_t channels{1};     ///< 1 or 2
    bool loopEnabled{false};

    bool valid() const noexcept { return data[0] != nullptr && frames > 0; }
};

static_assert(std::is_trivially_copyable_v<SampleRef>,
              "SampleRef is handed to voices; it must stay trivially copyable");

/// Which layout a given sample id resolves through. Taken from the .exb TOC tag, not
/// guessed from the directory, so a bank is read the way it says it is laid out.
enum class PoolLayout : std::uint8_t {
    OnePerFile,   ///< E5SL -> <stem>SL<id>.ebl
    Monolithic    ///< EXSL -> <stem>.ebl, matched on TOC index
};

/// One sample the .exb asked for.
struct SampleRequest {
    std::uint16_t id{0};
    PoolLayout layout{PoolLayout::OnePerFile};

    /// The name this id carries in the .exb's TOC. Load-time only: it is the key the
    /// one-per-file loader falls back to when <stem>SL<id>.ebl is not on disk. Empty is
    /// legal and simply means that id can never be recovered by name.
    std::string name;
};

class SamplePool {
public:
    /// A resolved sample plus the load-time facts the audio thread does not need.
    struct Entry {
        std::uint16_t id{0};
        SampleRef ref{};
        std::string name;             ///< from the .ebl header, not the .exb TOC
        std::uint16_t version{0};     ///< 1 or 2
        std::uint8_t channelCode{0};  ///< raw byte 2 of the format word
        std::uint32_t dataStart{0};   ///< ch1 data start as stored (182 / 184 / 188)
        bool hasTrailer{false};       ///< a 40-byte EXLZ trailer follows the data
        std::uint32_t markLoopStart{0};  ///< MARK's own loop frames; only if hasTrailer
        std::uint32_t markLoopEnd{0};
    };

    /// A sample the .exb referenced that could not be resolved: no <stem>SL<id>.ebl, and
    /// no unclaimed pool file that unambiguously carries its name either. Empty for every
    /// bank in this corpus. Zones pointing at these are silent; the bank still loads.
    ///
    /// `path` is the path the loader looked for, with the reason appended when the file was
    /// absent but something else stood in the way of recovering it (an ambiguous name, a
    /// name already claimed, a monolith holding no E5S1 with that index).
    struct MissingSample {
        std::uint16_t id{0};
        std::string path;
    };

    /// A sample whose <stem>SL<id>.ebl was absent and that was resolved instead through an
    /// unclaimed pool file carrying the same name. 45 in Mo'Phatt, 156 in Orbit-3, none
    /// anywhere else. Reported rather than hidden: the pool is not laid out as its .exb
    /// says it is, and a user re-downloading the bank should be told.
    struct RecoveredSample {
        std::uint16_t id{0};
        std::string name;   ///< the TOC name both sides agreed on
        std::string path;   ///< the file actually used
    };

    SamplePool() = default;
    SamplePool(const SamplePool&) = delete;
    SamplePool& operator=(const SamplePool&) = delete;
    SamplePool(SamplePool&&) = default;
    SamplePool& operator=(SamplePool&&) = default;

    /// Maps and decodes every requested sample.
    ///
    /// Returns false, with `error` set, only for corruption: a bad FORM header, a chunk
    /// walk that does not land exactly on the end, a declared extent outside the mapping,
    /// a zero sample rate. Nothing is left half-built -- on failure the pool is cleared.
    ///
    /// Returns true when every request either resolved -- by id, or by name through the
    /// fallback described at the top of this header -- or could not be resolved at all;
    /// the unresolved ones land in missing() and the name-resolved ones in
    /// recoveredByName(). Ids are deduplicated; id 0 is the "no sample" sentinel and is
    /// skipped rather than reported.
    bool load(const std::string& poolDir, const std::string& stem,
              const std::vector<SampleRequest>& requests, std::string& error);

    void clear() noexcept;

    /// O(log n). Resolve once at load; never call this from the audio thread.
    /// The returned pointer is stable for the pool's lifetime: entries are reserved
    /// exactly once and the vector never grows afterwards.
    const SampleRef* find(std::uint16_t id) const noexcept;
    const Entry* findEntry(std::uint16_t id) const noexcept;

    std::size_t size() const noexcept { return entries_.size(); }
    const Entry& at(std::size_t i) const { return entries_[i]; }
    const std::vector<Entry>& entries() const noexcept { return entries_; }
    const std::vector<MissingSample>& missing() const noexcept { return missing_; }

    /// Samples resolved through the name fallback rather than through their own filename.
    const std::vector<RecoveredSample>& recoveredByName() const noexcept { return recovered_; }

    /// True once this pool has listed its directory and indexed the unclaimed files by
    /// name. False unless a requested file was actually found absent -- a complete bank
    /// never pays for the scan, and a test can assert that it did not.
    bool nameIndexBuilt() const noexcept { return nameIndexBuilt_; }

    /// How many unclaimed .ebl files the scan considered. 0 while nameIndexBuilt() is false.
    std::size_t nameIndexSize() const noexcept { return nameIndexSize_; }

    /// Samples whose loop fields did not survive validation and were disabled. Empty for
    /// every bank in this corpus; a non-empty list means the file is odd but playable.
    const std::vector<std::uint16_t>& disabledLoops() const noexcept { return disabledLoops_; }

    /// Path this pool would use for `id` under `layout`. Exposed for diagnostics and tests.
    static std::string pathFor(const std::string& poolDir, const std::string& stem,
                               std::uint16_t id, PoolLayout layout);

private:
    bool loadMonolith(const std::string& poolDir, const std::string& stem,
                      const std::vector<SampleRequest>& requests, std::string& error);
    bool loadOnePerFile(const std::string& poolDir, const std::string& stem,
                        const std::vector<SampleRequest>& requests, std::string& error);

    std::vector<MappedFile> maps_;
    std::vector<Entry> entries_;          ///< sorted by id; never resized after load
    std::vector<MissingSample> missing_;
    std::vector<RecoveredSample> recovered_;
    std::vector<std::uint16_t> disabledLoops_;

    /// Set when the one-per-file loader had to list the pool directory. The index itself
    /// is a local of loadOnePerFile -- it is scaffolding for one load and nothing outside
    /// needs its shape -- so only these two facts about it are kept.
    bool nameIndexBuilt_{false};
    std::size_t nameIndexSize_{0};
};

/// Decodes one E5S1 chunk into a SampleRef. `what` names the file for messages.
/// Separated out so both layouts share it byte for byte.
bool decodeSampleChunk(const ByteView& view, const Chunk& chunk, std::uint16_t id,
                       const std::string& what, SamplePool::Entry& out,
                       bool& loopWasDisabled, std::string& error);

}  // namespace proteus
