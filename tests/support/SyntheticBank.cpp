#include "SyntheticBank.h"

#include <algorithm>
#include <cstring>

namespace proteus::qa {
namespace {

constexpr std::size_t kTocEntryBytes = 78;
constexpr std::size_t kSampleHeaderBytes = 182;  // SamplePool.cpp kHeaderBytes
constexpr std::size_t kSampleDataBase = kSampleHeaderBytes - 2;  // 180, measured from body()

constexpr std::size_t kArpFileBytes = 285;
constexpr std::size_t kPresetFileBytes = 1615;
constexpr std::size_t kPresetFrameHeaderBytes = 9;
constexpr std::uint32_t kPresetFrameSizes[8] = {36, 253, 253, 253, 253, 253, 253, 61};

void append(Bytes& dst, const Bytes& src) { dst.insert(dst.end(), src.begin(), src.end()); }

}  // namespace

// ---------------------------------------------------------------------------------------------
// Primitives
// ---------------------------------------------------------------------------------------------

void putU8(Bytes& b, std::uint8_t v) { b.push_back(v); }

void putBE16(Bytes& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v >> 8));
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}
void putBE32(Bytes& b, std::uint32_t v) {
    b.push_back(static_cast<std::uint8_t>(v >> 24));
    b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}
void putLE16(Bytes& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
    b.push_back(static_cast<std::uint8_t>(v >> 8));
}
void putLE32(Bytes& b, std::uint32_t v) {
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    b.push_back(static_cast<std::uint8_t>(v >> 24));
}
void putTag(Bytes& b, const char tag[5]) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>(tag[i]));
}
void putName32(Bytes& b, const std::string& name) {
    for (std::size_t i = 0; i < 32; ++i) {
        const char c = (i < name.size()) ? name[i] : ' ';
        putLE16(b, static_cast<std::uint16_t>(static_cast<unsigned char>(c)));
    }
}

void pokeBE16(Bytes& b, std::size_t at, std::uint16_t v) {
    if (at + 2 > b.size()) return;
    b[at] = static_cast<std::uint8_t>(v >> 8);
    b[at + 1] = static_cast<std::uint8_t>(v & 0xFF);
}
void pokeBE32(Bytes& b, std::size_t at, std::uint32_t v) {
    if (at + 4 > b.size()) return;
    b[at] = static_cast<std::uint8_t>(v >> 24);
    b[at + 1] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    b[at + 2] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    b[at + 3] = static_cast<std::uint8_t>(v & 0xFF);
}
void pokeLE32(Bytes& b, std::size_t at, std::uint32_t v) {
    if (at + 4 > b.size()) return;
    b[at] = static_cast<std::uint8_t>(v & 0xFF);
    b[at + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    b[at + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    b[at + 3] = static_cast<std::uint8_t>(v >> 24);
}

// ---------------------------------------------------------------------------------------------
// Containers
// ---------------------------------------------------------------------------------------------

Bytes rawChunk(const char tag[5], const Bytes& payload) {
    Bytes out;
    putTag(out, tag);
    putBE32(out, static_cast<std::uint32_t>(payload.size()));
    append(out, payload);
    return out;
}

Bytes listChunkBody(const char type[5], const Bytes& children) {
    Bytes payload;
    putTag(payload, type);
    append(payload, children);
    return rawChunk("LIST", payload);
}

Bytes buildContainer(const std::vector<ChunkSpec>& chunks, bool withInfo) {
    // Lay the stream out twice: once to learn every chunk's offset, once to write it.
    std::size_t tocEntries = 0;
    for (const ChunkSpec& c : chunks) {
        if (c.inToc) ++tocEntries;
    }

    const Bytes infoPayload = withInfo ? Bytes{'R', 'O', 'M', '1'} : Bytes{};
    const std::size_t infoBytes = withInfo ? 8 + infoPayload.size() : 0;
    const std::size_t tocChunkBytes = 8 + tocEntries * kTocEntryBytes;
    const std::size_t streamStart = 12;
    const std::size_t bodiesStart = streamStart + infoBytes + tocChunkBytes;

    std::vector<std::size_t> offsets(chunks.size(), 0);
    {
        std::size_t cursor = bodiesStart;
        for (std::size_t i = 0; i < chunks.size(); ++i) {
            offsets[i] = cursor;
            cursor += 8 + (chunks[i].withIndexWord ? 2 : 0) + chunks[i].body.size();
        }
    }

    Bytes out;
    putTag(out, "FORM");
    putBE32(out, 0);  // patched at the end
    putTag(out, "E5B0");

    if (withInfo) {
        append(out, rawChunk("INFO", infoPayload));
    }

    // TOC2. Its payload is the entries directly: readContainer reads them from payload(),
    // i.e. offset + 8, with no index word.
    putTag(out, "TOC2");
    putBE32(out, static_cast<std::uint32_t>(tocEntries * kTocEntryBytes));
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        const ChunkSpec& c = chunks[i];
        if (!c.inToc) continue;
        char tag[5] = {' ', ' ', ' ', ' ', '\0'};
        for (std::size_t k = 0; k < 4 && k < c.tag.size(); ++k) tag[k] = c.tag[k];
        const std::size_t chunkSize = (c.withIndexWord ? 2 : 0) + c.body.size();
        putTag(out, tag);
        putBE32(out, static_cast<std::uint32_t>(chunkSize - 2));  // payloadSize == size - 2
        putBE32(out, static_cast<std::uint32_t>(offsets[i]));
        putBE16(out, c.index);
        putName32(out, c.name);
    }

    for (std::size_t i = 0; i < chunks.size(); ++i) {
        const ChunkSpec& c = chunks[i];
        char tag[5] = {' ', ' ', ' ', ' ', '\0'};
        for (std::size_t k = 0; k < 4 && k < c.tag.size(); ++k) tag[k] = c.tag[k];
        putTag(out, tag);
        putBE32(out, static_cast<std::uint32_t>((c.withIndexWord ? 2 : 0) + c.body.size()));
        if (c.withIndexWord) putBE16(out, c.index);
        append(out, c.body);
    }

    pokeBE32(out, 4, static_cast<std::uint32_t>(out.size() - 8));
    return out;
}

std::size_t tocEntryOffset(const Bytes& in, std::size_t entry) {
    // Walk the stream for the TOC2 chunk rather than assuming whether INFO is present.
    std::size_t cursor = 12;
    while (cursor + 8 <= in.size()) {
        const bool isToc = in[cursor] == 'T' && in[cursor + 1] == 'O'
                        && in[cursor + 2] == 'C' && in[cursor + 3] == '2';
        const std::uint32_t size = (static_cast<std::uint32_t>(in[cursor + 4]) << 24)
                                 | (static_cast<std::uint32_t>(in[cursor + 5]) << 16)
                                 | (static_cast<std::uint32_t>(in[cursor + 6]) << 8)
                                 | static_cast<std::uint32_t>(in[cursor + 7]);
        if (isToc) return cursor + 8 + entry * kTocEntryBytes;
        cursor += 8 + size;
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------
// .exb
// ---------------------------------------------------------------------------------------------
namespace {

Bytes zhdrChunk(const ZoneSpec& z) {
    // Zhdr field offsets are measured from payload() == offset + 8: version at +0,
    // sampleId at +4, rootKey at +10. Version 1 is a 16-byte chunk, version 2 a 28-byte one.
    const std::size_t size = (z.version == 1) ? 16u : 28u;
    Bytes payload(size, 0);
    payload[0] = static_cast<std::uint8_t>(z.version >> 24);
    payload[1] = static_cast<std::uint8_t>((z.version >> 16) & 0xFF);
    payload[2] = static_cast<std::uint8_t>((z.version >> 8) & 0xFF);
    payload[3] = static_cast<std::uint8_t>(z.version & 0xFF);
    payload[4] = static_cast<std::uint8_t>(z.sampleId >> 8);
    payload[5] = static_cast<std::uint8_t>(z.sampleId & 0xFF);
    payload[10] = z.rootKey;
    return rawChunk("Zhdr", payload);
}

Bytes etwChunk(std::uint8_t low, std::uint8_t lowFade, std::uint8_t highFade, std::uint8_t high) {
    // ETW: be32 version at +0, then low / lowFade / highFade / high at +4..+7.
    Bytes payload;
    putBE32(payload, 1);
    putU8(payload, low);
    putU8(payload, lowFade);
    putU8(payload, highFade);
    putU8(payload, high);
    return rawChunk("ETW ", payload);
}

/// One zone: Zhdr followed by LIST[TWL ] holding exactly two ETW ranges, key then velocity.
Bytes zoneBytes(const ZoneSpec& z) {
    Bytes out = zhdrChunk(z);
    Bytes twlChildren;
    append(twlChildren, etwChunk(z.keyLow, z.keyLow, z.keyHigh, z.keyHigh));
    append(twlChildren, etwChunk(z.velLow, z.velLow, z.velHigh, z.velHigh));
    append(out, listChunkBody("TWL ", twlChildren));
    return out;
}

/// E5P1 body: LIST[E5VL] { E5V1 { LIST[E5ZL] { zones... } } ... }
Bytes presetBody(int layers, const std::vector<ZoneSpec>& zones) {
    Bytes layerChunks;
    for (int l = 0; l < layers; ++l) {
        Bytes zoneStream;
        for (const ZoneSpec& z : zones) append(zoneStream, zoneBytes(z));
        // E5V1 is a container: children start at offset + 8, so its payload is the zone list.
        Bytes v1Payload = listChunkBody("E5ZL", zoneStream);
        append(layerChunks, rawChunk("E5V1", v1Payload));
    }
    return listChunkBody("E5VL", layerChunks);
}

/// A minimal E5SL / EXSL body. The reader takes the id from the TOC entry's index and never
/// looks inside, so the body only has to exist.
Bytes sampleRefBody() { return Bytes(16, 0); }

}  // namespace

Bytes buildExb(const ExbSpec& spec) {
    std::vector<ChunkSpec> chunks;
    std::uint16_t index = 0;

    for (int p = 0; p < spec.presets; ++p) {
        ChunkSpec c;
        c.tag = "E5P1";
        c.index = index++;
        c.name = (static_cast<std::size_t>(p) < spec.presetNames.size())
                     ? spec.presetNames[static_cast<std::size_t>(p)]
                     : "QA PRESET " + std::to_string(p);
        c.body = presetBody(spec.layersPerPreset, spec.zones);
        chunks.push_back(std::move(c));
    }
    for (std::uint16_t id : spec.declaredSamplesPerFile) {
        ChunkSpec c;
        c.tag = "E5SL";
        c.index = id;
        c.name = "QA SAMPLE " + std::to_string(id);
        c.body = sampleRefBody();
        chunks.push_back(std::move(c));
    }
    for (std::uint16_t id : spec.declaredSamplesMonolithic) {
        ChunkSpec c;
        c.tag = "EXSL";
        c.index = id;
        c.name = "QA SAMPLE " + std::to_string(id);
        c.body = sampleRefBody();
        chunks.push_back(std::move(c));
    }
    for (int m = 0; m < spec.multisetups; ++m) {
        ChunkSpec c;
        c.tag = "EMS1";
        c.index = static_cast<std::uint16_t>(m);
        c.name = "QA SETUP " + std::to_string(m);
        c.body = Bytes(8, 0);
        chunks.push_back(std::move(c));
    }

    return buildContainer(chunks, spec.withInfo);
}

Bytes buildNestedListExb(int depth) {
    // Each LIST carries a type the reader does not recognise, so forEachList recurses into it
    // looking for E5VL and never finds one.
    //
    // Emitted in one pass, outermost first. The obvious version — build the innermost chunk and
    // wrap it `depth` times — copies the whole growing buffer on every wrap, which is quadratic:
    // at the depths this is used for (hundreds of thousands, to find where the stack gives out)
    // it never finishes. Each LIST is 12 bytes of header, and the i-th from the inside has a
    // size field of 4 (its own type) + 12 * i (everything nested inside it).
    Bytes inner;
    inner.reserve(static_cast<std::size_t>(depth) * 12u);
    for (int i = depth - 1; i >= 0; --i) {
        putTag(inner, "LIST");
        putBE32(inner, static_cast<std::uint32_t>(4 + 12 * i));
        putTag(inner, "QAnl");
    }
    ChunkSpec preset;
    preset.tag = "E5P1";
    preset.index = 0;
    preset.name = "QA NESTED";
    preset.body = inner;
    return buildContainer({preset}, false);
}

// ---------------------------------------------------------------------------------------------
// .ebl
// ---------------------------------------------------------------------------------------------
namespace {

/// One E5S1 chunk body (everything after the be16 index word).
///
/// Field offsets are measured from payload() = offset + 8; the offsets *stored in* those fields
/// are measured from body() = offset + 10. Hence data at body-offset 180 == payload-offset 182,
/// one byte past the 182-byte header. Getting this wrong puts every sample two bytes out of
/// phase, which is exactly the trap Chunk.h warns about.
Bytes sampleChunkBody(const SampleSpec& s) {
    const bool stereo = (s.channelCode == 3);
    const std::uint32_t frames = std::max<std::uint32_t>(s.frames, 2);
    const std::uint32_t chBytes = frames * 2;

    const std::uint32_t ch1Start = static_cast<std::uint32_t>(kSampleDataBase);
    const std::uint32_t ch1Last = ch1Start + (frames - 1) * 2;
    const std::uint32_t ch2Start = stereo ? (ch1Last + 2) : 0;
    const std::uint32_t ch2Last = stereo ? (ch2Start + (frames - 1) * 2) : 0;

    Bytes header(kSampleHeaderBytes, 0);
    // The body begins at payload + 2, so a payload-relative offset P maps to header[P].
    auto le16 = [&](std::size_t at, std::uint16_t v) {
        header[at] = static_cast<std::uint8_t>(v & 0xFF);
        header[at + 1] = static_cast<std::uint8_t>(v >> 8);
    };
    auto le32 = [&](std::size_t at, std::uint32_t v) {
        header[at] = static_cast<std::uint8_t>(v & 0xFF);
        header[at + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
        header[at + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
        header[at + 3] = static_cast<std::uint8_t>(v >> 24);
    };

    le16(4, 2);  // version
    for (std::size_t i = 0; i < 32; ++i) {
        const char c = (i < s.name.size()) ? s.name[i] : ' ';
        le16(6 + i * 2, static_cast<std::uint16_t>(static_cast<unsigned char>(c)));
    }
    le32(74, ch1Start);
    le32(78, ch2Start);
    le32(82, ch1Last);
    le32(86, ch2Last);
    if (s.loopEnabled) {
        le32(90, ch1Start);
        le32(98, ch1Last);
    } else {
        // Disabled sentinel: loopLast at or below loopStart.
        le32(90, ch1Start + 2);
        le32(98, ch1Start);
    }
    le32(106, s.sampleRate);
    le32(114, static_cast<std::uint32_t>(s.channelCode) << 16);

    // header[] is payload-relative and includes the 2-byte index word at [0..1], which the
    // caller writes. Drop those two bytes to get the body.
    Bytes body(header.begin() + 2, header.end());

    const std::uint32_t dataBytes = stereo ? chBytes * 2 : chBytes;
    const std::size_t before = body.size();
    body.resize(before + dataBytes, 0);
    // A deterministic ramp, so a mis-decoded sample is visible rather than silent.
    for (std::uint32_t i = 0; i < dataBytes; i += 2) {
        const std::int16_t v = static_cast<std::int16_t>((i * 37) & 0x7FFF);
        body[before + i] = static_cast<std::uint8_t>(v & 0xFF);
        body[before + i + 1] = static_cast<std::uint8_t>(v >> 8);
    }
    return body;
}

}  // namespace

Bytes buildEblSplitFile(const SampleSpec& spec) {
    ChunkSpec c;
    c.tag = "E5S1";
    c.index = 0;  // the degenerate monolith: one sample, index 0, id from the filename
    c.name = spec.name;
    c.body = sampleChunkBody(spec);
    return buildContainer({c}, false);
}

Bytes buildEblMonolith(const std::vector<SampleSpec>& samples) {
    std::vector<ChunkSpec> chunks;
    chunks.reserve(samples.size());
    for (const SampleSpec& s : samples) {
        ChunkSpec c;
        c.tag = "E5S1";
        c.index = s.id;  // in a monolith the TOC index IS the sample id
        c.name = s.name;
        c.body = sampleChunkBody(s);
        chunks.push_back(std::move(c));
    }
    return buildContainer(chunks, false);
}

// ---------------------------------------------------------------------------------------------
// SysEx
// ---------------------------------------------------------------------------------------------

Bytes buildSyxPreset(std::uint16_t presetNumber, std::uint8_t deviceId) {
    Bytes out;
    out.reserve(kPresetFileBytes);
    for (std::size_t f = 0; f < 8; ++f) {
        const std::uint32_t size = kPresetFrameSizes[f];
        const std::size_t payloadBytes = size - kPresetFrameHeaderBytes - 1;
        const std::uint16_t index = (f == 0) ? presetNumber : static_cast<std::uint16_t>(f);
        out.push_back(0xF0);
        out.push_back(0x18);
        out.push_back(0x0F);
        out.push_back(static_cast<std::uint8_t>(deviceId & 0x7F));
        out.push_back(0x55);
        out.push_back(0x10);
        out.push_back(static_cast<std::uint8_t>(f == 0 ? 0x01 : 0x02));
        out.push_back(static_cast<std::uint8_t>(index & 0x7F));
        out.push_back(static_cast<std::uint8_t>((index >> 7) & 0x7F));

        for (std::size_t i = 0; i < payloadBytes; ++i) {
            std::uint8_t v = static_cast<std::uint8_t>((i * 7 + f * 13) & 0x7F);
            if (f == 1 && i < 16) {
                // The first 16 payload bytes of frame 1 are the preset name: "qa :QA PRESET".
                static const char kName[17] = "qa :QA PRESET   ";
                v = static_cast<std::uint8_t>(kName[i]);
            }
            out.push_back(v);
        }
        out.push_back(0xF7);
    }
    return out;
}

Bytes buildSyxArp(std::uint16_t patternNumber, std::uint8_t deviceId) {
    Bytes out(kArpFileBytes, 0);
    out[0] = 0xF0;
    out[1] = 0x18;
    out[2] = 0x0F;
    out[3] = static_cast<std::uint8_t>(deviceId & 0x7F);
    out[4] = 0x55;
    out[5] = 0x18;

    auto w14 = [&](std::size_t at, std::uint16_t v) {
        out[at] = static_cast<std::uint8_t>(v & 0x7F);
        out[at + 1] = static_cast<std::uint8_t>((v >> 7) & 0x7F);
    };
    w14(0x06, static_cast<std::uint16_t>(patternNumber % 400));  // slot, max 399
    w14(0x08, 32);  // step-array size
    w14(0x0A, 4);   // fields per step
    w14(0x0C, 8);   // declared length (documented as unreliable; the reader derives its own)

    static const char kName[13] = "QA PATTERN  ";
    for (std::size_t i = 0; i < 12; ++i) out[0x0E + i] = static_cast<std::uint8_t>(kName[i]);

    for (std::size_t s = 0; s < 32; ++s) {
        const std::size_t p = 0x1A + s * 8;
        // Eight sounding steps, then the end marker; the rest stay at the marker too.
        const std::int16_t key = (s < 8) ? static_cast<std::int16_t>(s * 2) : std::int16_t{-52};
        w14(p + 0, static_cast<std::uint16_t>(static_cast<std::uint32_t>(key) & 0x3FFF));
        w14(p + 2, 100);  // velocity
        w14(p + 4, 8);    // duration index, inside [1, 19]
        w14(p + 6, 0);    // repeats, stored as plays - 1
    }
    w14(0x11A, 0);  // bank id
    out[kArpFileBytes - 1] = 0xF7;
    return out;
}

Bytes buildSyxArpShaped(const SyxArpSpec& spec) {
    Bytes out(kArpFileBytes, 0);
    out[0] = 0xF0;
    out[1] = 0x18;
    out[2] = 0x0F;
    out[3] = static_cast<std::uint8_t>(spec.deviceId & 0x7F);
    out[4] = 0x55;
    out[5] = 0x18;

    auto w14 = [&](std::size_t at, std::uint16_t v) {
        out[at] = static_cast<std::uint8_t>(v & 0x7F);
        out[at + 1] = static_cast<std::uint8_t>((v >> 7) & 0x7F);
    };
    w14(0x06, static_cast<std::uint16_t>(spec.slot % 400));
    w14(0x08, 32);
    w14(0x0A, 4);
    w14(0x0C, static_cast<std::uint16_t>(spec.steps));

    for (std::size_t i = 0; i < 12; ++i)
        out[0x0E + i] = static_cast<std::uint8_t>(i < spec.name.size() ? spec.name[i] : ' ');

    for (int s = 0; s < 32; ++s) {
        const std::size_t p = 0x1A + static_cast<std::size_t>(s) * 8;
        const std::int16_t key = (s < spec.steps)
                                     ? static_cast<std::int16_t>((s * spec.keyStride) % 25)
                                     : std::int16_t{-52};   // End
        w14(p + 0, static_cast<std::uint16_t>(static_cast<std::uint32_t>(key) & 0x3FFF));
        w14(p + 2, 100);
        w14(p + 4, spec.duration);
        w14(p + 6, 0);
    }
    w14(0x11A, spec.bankId);
    out[kArpFileBytes - 1] = 0xF7;
    return out;
}

Bytes buildSyxPresetWithArp(const SyxPresetSpec& spec) {
    // Payload word index -> value, for the sixteen-word arpeggiator block. See PresetArp.h.
    constexpr std::size_t kArpFirstWord = 64;
    const std::uint16_t arp[16] = {
        static_cast<std::uint16_t>(spec.arpEnabled ? 1 : 0),
        spec.arpMode,
        spec.arpPattern,
        spec.arpNoteValue,
        spec.arpVelocity,
        spec.arpGatePercent,
        spec.arpExtensionCount,
        spec.arpExtensionInterval,
        spec.arpSync,
        spec.arpPreDelay,
        spec.arpDuration,
        spec.arpRecycle,
        spec.arpKeyboardThru,
        spec.arpLatch,
        spec.arpKeyRangeLow,
        spec.arpKeyRangeHigh,
    };

    // Build the 1509-byte payload first, then cut it into the seven data frames: the block spans
    // payload bytes 128..159, which lands inside frame 1's 244 bytes, but writing it through the
    // payload rather than into a frame means this fixture cannot drift if the framing changes.
    Bytes payload(1509, 0);
    for (std::size_t i = 0; i < 16; ++i) {
        const std::size_t at = (kArpFirstWord + i) * 2;
        payload[at]     = static_cast<std::uint8_t>(arp[i] & 0x7F);
        payload[at + 1] = static_cast<std::uint8_t>((arp[i] >> 7) & 0x7F);
    }
    for (std::size_t i = 0; i < 16; ++i)
        payload[i] = static_cast<std::uint8_t>(i < spec.name.size()
                                                   ? (spec.name[i] & 0x7F) : ' ');

    Bytes out;
    out.reserve(kPresetFileBytes);
    std::size_t taken = 0;
    for (std::size_t f = 0; f < 8; ++f) {
        const std::uint32_t size = kPresetFrameSizes[f];
        const std::size_t payloadBytes = size - kPresetFrameHeaderBytes - 1;
        const std::uint16_t index = (f == 0) ? spec.presetNumber : static_cast<std::uint16_t>(f);
        out.push_back(0xF0);
        out.push_back(0x18);
        out.push_back(0x0F);
        out.push_back(static_cast<std::uint8_t>(spec.deviceId & 0x7F));
        out.push_back(0x55);
        out.push_back(0x10);
        out.push_back(static_cast<std::uint8_t>(f == 0 ? 0x01 : 0x02));
        out.push_back(static_cast<std::uint8_t>(index & 0x7F));
        out.push_back(static_cast<std::uint8_t>((index >> 7) & 0x7F));

        for (std::size_t i = 0; i < payloadBytes; ++i)
            out.push_back(f == 0 ? std::uint8_t{0} : payload[taken++]);
        out.push_back(0xF7);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// Mutators
// ---------------------------------------------------------------------------------------------

Bytes truncateAt(const Bytes& in, double fraction) {
    if (fraction <= 0.0) return Bytes{};
    if (fraction >= 1.0) return in;
    const auto keep = static_cast<std::size_t>(static_cast<double>(in.size()) * fraction);
    return Bytes(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(keep));
}

Bytes withFormSize(const Bytes& in, std::uint32_t formSize) {
    Bytes out = in;
    pokeBE32(out, 4, formSize);
    return out;
}

Bytes withTocOffset(const Bytes& in, std::size_t entry, std::uint32_t offset) {
    Bytes out = in;
    const std::size_t base = tocEntryOffset(out, entry);
    if (base != 0) pokeBE32(out, base + 8, offset);
    return out;
}

Bytes withTocPayloadSize(const Bytes& in, std::size_t entry, std::uint32_t size) {
    Bytes out = in;
    const std::size_t base = tocEntryOffset(out, entry);
    if (base != 0) pokeBE32(out, base + 4, size);
    return out;
}

Bytes withTocIndex(const Bytes& in, std::size_t entry, std::uint16_t index) {
    Bytes out = in;
    const std::size_t base = tocEntryOffset(out, entry);
    if (base != 0) pokeBE16(out, base + 12, index);
    return out;
}

Bytes withTagAt(const Bytes& in, std::size_t at, const char tag[5]) {
    Bytes out = in;
    for (std::size_t i = 0; i < 4 && at + i < out.size(); ++i) {
        out[at + i] = static_cast<std::uint8_t>(tag[i]);
    }
    return out;
}

}  // namespace proteus::qa
