// Synthetic E-MU container fixtures, built byte by byte in memory.
//
// WHY SYNTHETIC
// -------------
// `CLAUDE.md` rule 1: nothing from `banks/` or `reference/` is ever committed, in any form —
// and that includes a preset or sample name lifted into a test fixture. So every fixture here
// is generated from first principles against the format description in `proteus/Chunk.h` and
// `proteus/SamplePool.h`. No byte of it came off a real bank. The names it writes are
// "ZONE A", "QA SAMPLE" and the like.
//
// That is not only a licensing matter. A synthetic baseline is a *stated expectation*: if the
// readers ever stop accepting a file that the format documentation says is valid, these fail,
// and the documentation and the code have disagreed somewhere.
//
// A corrupt fixture derived from a real bank (truncate at 50%, and so on) is still worth having.
// `tests/unit/test_malformed.cpp` builds those at run time into a scratch directory from whatever
// `PROTEUS_TEST_BANKS` points at, and never writes one into the tree.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace proteus::qa {

using Bytes = std::vector<std::uint8_t>;

// ---------------------------------------------------------------------------------------------
// Primitive writers. Big-endian is the container's byte order; the twelve .ebl sample-header
// fields are the format's sole little-endian exception (see SamplePool.h).
// ---------------------------------------------------------------------------------------------
void putU8(Bytes& b, std::uint8_t v);
void putBE16(Bytes& b, std::uint16_t v);
void putBE32(Bytes& b, std::uint32_t v);
void putLE16(Bytes& b, std::uint16_t v);
void putLE32(Bytes& b, std::uint32_t v);
void putTag(Bytes& b, const char tag[5]);
/// 32 UTF-16LE units, space-padded, as every name field in the format is.
void putName32(Bytes& b, const std::string& name);

void pokeBE16(Bytes& b, std::size_t at, std::uint16_t v);
void pokeBE32(Bytes& b, std::size_t at, std::uint32_t v);
void pokeLE32(Bytes& b, std::size_t at, std::uint32_t v);

// ---------------------------------------------------------------------------------------------
// Containers
// ---------------------------------------------------------------------------------------------

/// One chunk to place in the stream, and whether the TOC should advertise it.
///
/// `body` is everything after the be16 index word. A chunk whose `inToc` is false still occupies
/// the stream (so the walk must land exactly on the end) but no TOC entry names it — which is
/// how LIST and E5V1 container chunks appear in a real bank.
struct ChunkSpec {
    std::string   tag;          ///< exactly 4 characters
    std::uint16_t index{0};
    std::string   name;         ///< goes in the TOC entry, not in the body
    Bytes         body;
    bool          withIndexWord{true};  ///< false for LIST / E5V1 containers
    bool          inToc{true};
};

/// Assembles `FORM <size> E5B0 [INFO] TOC2 <chunks...>` into a container that
/// `proteus::readContainer` accepts: formSize + 8 == fileSize, the walk lands exactly on the
/// end, exactly one TOC2, 78-byte entries, and every entry agreeing with its body.
Bytes buildContainer(const std::vector<ChunkSpec>& chunks, bool withInfo = false);

/// A LIST chunk: `LIST <size> <type> <children...>`. Children begin at offset + 12.
Bytes listChunkBody(const char type[5], const Bytes& children);

/// Raw `tag <be32 size> payload` with no index word — for hand-assembling nested streams.
Bytes rawChunk(const char tag[5], const Bytes& payload);

// ---------------------------------------------------------------------------------------------
// Whole files
// ---------------------------------------------------------------------------------------------

struct ZoneSpec {
    std::uint16_t sampleId{0};
    std::uint8_t  rootKey{60};
    std::uint32_t version{2};   ///< 1 => 16-byte Zhdr, 2 => 28-byte; anything else is a diagnostic
    std::uint8_t  keyLow{0}, keyHigh{127};
    std::uint8_t  velLow{0}, velHigh{127};
};

/// A valid `.exb`: `presets` presets, each with `layersPerPreset` layers, each with the given
/// zones. Declares no samples unless `declaredSamples` is non-empty, so it loads with no pool
/// on disk at all.
struct ExbSpec {
    int                        presets{1};
    int                        layersPerPreset{1};
    std::vector<ZoneSpec>      zones{ZoneSpec{}};
    /// Sample ids to advertise as E5SL (one-file-per-sample) TOC entries.
    std::vector<std::uint16_t> declaredSamplesPerFile{};
    /// Sample ids to advertise as EXSL (monolithic pool) TOC entries.
    std::vector<std::uint16_t> declaredSamplesMonolithic{};
    int                        multisetups{0};
    bool                       withInfo{false};
    /// TOC entry names, which is where `Bank::Preset::name` comes from. Shorter than `presets`
    /// is fine; the rest fall back to "QA PRESET <n>". Lets a fixture name a preset the same
    /// thing a `.syx` dump names it, which is how the two formats are bridged (PresetArp.h).
    std::vector<std::string>   presetNames{};
};
Bytes buildExb(const ExbSpec& spec);

struct SampleSpec {
    std::uint16_t id{1};
    std::uint32_t frames{64};
    std::uint32_t sampleRate{44100};
    std::uint8_t  channelCode{1};   ///< 1 mono, 3 split stereo
    bool          loopEnabled{false};
    std::string   name{"QA SAMPLE"};
};

/// A one-file-per-sample `.ebl`: one E5S1 chunk, TOC index 0 (the id lives in the filename).
Bytes buildEblSplitFile(const SampleSpec& spec);

/// A monolithic `.ebl` pool: one E5S1 per sample, TOC index == sample id.
Bytes buildEblMonolith(const std::vector<SampleSpec>& samples);

// ---------------------------------------------------------------------------------------------
// SysEx
// ---------------------------------------------------------------------------------------------

/// A structurally valid preset dump: eight concatenated F0..F7 frames, E-MU/Proteus header,
/// every data byte 7-bit clean. Payload content is a deterministic ramp, not E-MU data.
Bytes buildSyxPreset(std::uint16_t presetNumber = 0, std::uint8_t deviceId = 0);

/// The same, with a chosen name and a chosen arpeggiator block.
///
/// The block is sixteen 14-bit words at payload word 64 (`proteus::kPresetArpFirstWord`); the
/// field order and ranges are documented in `src/core/include/proteus/PresetArp.h`. Written here
/// from that description, with values of this fixture's own choosing -- no byte of any E-MU
/// preset is reproduced, per CLAUDE.md rule 1.
struct SyxPresetSpec {
    std::uint16_t presetNumber{0};
    std::uint8_t  deviceId{0};
    std::string   name{"arp:QA STOCK"};   ///< 16 characters max, space padded on the way out

    bool          arpEnabled{true};
    std::uint8_t  arpMode{7};             ///< 7 = Pattern
    std::uint16_t arpPattern{0};          ///< pattern slot this preset names
    std::uint8_t  arpNoteValue{16};       ///< 1..19; 16 is the manual's 16th note
    std::uint8_t  arpVelocity{0};         ///< 0 = "played"
    std::uint8_t  arpGatePercent{100};    ///< 1..100
    std::uint8_t  arpExtensionCount{0};   ///< 0..15
    std::uint8_t  arpExtensionInterval{1};///< 1..16
    std::uint8_t  arpSync{0};             ///< 0 key sync, 1 quantized
    std::uint8_t  arpPreDelay{0};
    std::uint8_t  arpDuration{0};
    std::uint8_t  arpRecycle{0};
    std::uint8_t  arpKeyboardThru{0};
    std::uint8_t  arpLatch{0};
    std::uint8_t  arpKeyRangeLow{0};
    std::uint8_t  arpKeyRangeHigh{127};
};
Bytes buildSyxPresetWithArp(const SyxPresetSpec& spec);

/// A structurally valid arpeggiator-pattern dump.
Bytes buildSyxArp(std::uint16_t patternNumber = 0, std::uint8_t deviceId = 0);

/// The same, with a chosen slot, name and step shape, so two fixtures can be told apart by ear
/// and by name.
struct SyxArpSpec {
    std::uint16_t slot{0};
    std::uint16_t bankId{0};
    std::uint8_t  deviceId{0};
    std::string   name{"QA PATTERN"};   ///< 12 characters max
    int           steps{8};             ///< sounding steps before the End marker
    std::int8_t   keyStride{2};         ///< semitones added per step
    std::uint8_t  duration{4};          ///< 1..19, index into kArpDurationTicks
};
Bytes buildSyxArpShaped(const SyxArpSpec& spec);

// ---------------------------------------------------------------------------------------------
// Mutators — the hostile half of the suite.
// ---------------------------------------------------------------------------------------------

/// Keeps the first `fraction` of the bytes. `truncateAt(b, 0.5)` is the half-copied download.
Bytes truncateAt(const Bytes& in, double fraction);

/// Overwrite the FORM size field. 0xFFFFFFFF is "absurd size"; a small value is a liar.
Bytes withFormSize(const Bytes& in, std::uint32_t formSize);

/// Point TOC entry `entry` at `offset`. Used for cyclic (points at itself / at the TOC) and
/// out-of-stream offsets.
Bytes withTocOffset(const Bytes& in, std::size_t entry, std::uint32_t offset);

/// Overwrite TOC entry `entry`'s declared payload size.
Bytes withTocPayloadSize(const Bytes& in, std::size_t entry, std::uint32_t size);

/// Overwrite TOC entry `entry`'s index without touching the body's index word.
Bytes withTocIndex(const Bytes& in, std::size_t entry, std::uint16_t index);

/// Replace the 4-byte tag at a byte offset, e.g. to break FORM or E5B0.
Bytes withTagAt(const Bytes& in, std::size_t at, const char tag[5]);

/// `depth` LIST chunks nested one inside the next, wrapped in a valid container. The reader
/// walks nested LISTs recursively, so this is the stack-depth probe.
Bytes buildNestedListExb(int depth);

/// Offset of the first TOC2 entry in a container built by buildContainer(). Lets a test aim a
/// mutation without re-deriving the layout.
std::size_t tocEntryOffset(const Bytes& in, std::size_t entry);

}  // namespace proteus::qa
