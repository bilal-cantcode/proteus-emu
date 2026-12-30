#include "proteus/Bank.h"

#include <algorithm>
#include <utility>

#include "proteus/PresetParams.h"

namespace proteus {
namespace {

std::string decimal(std::size_t v) { return std::to_string(v); }

// Zhdr field offsets, from Chunk::payload().
constexpr std::size_t kZoneVersion  = 0;
constexpr std::size_t kZoneSampleId = 4;
constexpr std::size_t kZoneRootKey  = 10;
constexpr std::size_t kZoneMinBytes = kZoneRootKey + 1;

// ETW field offsets, from Chunk::payload().
constexpr std::size_t kEtwVersion = 0;
constexpr std::size_t kEtwLow     = 4;
constexpr std::size_t kEtwMinBytes = 8;

/// Walks a chunk stream looking for LIST chunks of `wantType`, descending through LISTs of
/// any other type. Non-LIST chunks are never descended into: their payloads are parameter
/// blocks, not chunk streams.
///
/// `onFound(childrenBegin, childrenEnd)` is called for each match. Returns false, with
/// `error` set, if any stream in the subtree is malformed.
///
/// `depth` is not a tidiness limit, it is a safety one. Bank files come from outside and are
/// not ours; this function descends into every LIST it meets, so a file whose LISTs nest
/// arbitrarily deep recursed until the stack ran out and KILLED THE PROCESS. Measured at
/// 220 KB of input, but on a 512 KB worker stack a ~13 KB file is enough, which puts it within
/// reach of a malformed download rather than only of malice. docs/11 requires a clean rejection
/// that leaves the previously loaded bank intact, so exceeding the limit is an ordinary parse
/// error. Real banks nest about four deep; 64 is far beyond anything legitimate.
constexpr int kMaxListDepth = 64;

template <typename Fn>
bool forEachList(const ByteView& view, std::size_t begin, std::size_t end, FourCC wantType,
                 const std::string& what, Fn&& onFound, std::string& error, int depth = 0) {
    if (depth > kMaxListDepth) {
        error = what + ": LIST nesting deeper than " + decimal(kMaxListDepth)
              + "; refusing to descend further";
        return false;
    }
    ChunkWalker walker(view, begin, end);
    Chunk chunk{};
    while (walker.next(chunk)) {
        if (chunk.tag != tags::LIST) continue;

        FourCC listType = 0;
        if (!ChunkWalker::listType(view, chunk, listType)) {
            error = what + ": LIST at offset " + decimal(chunk.offset) + " is only "
                  + decimal(chunk.size) + " bytes, too small to carry a list type";
            return false;
        }
        const std::size_t childrenBegin = ChunkWalker::listChildrenBegin(chunk);
        if (childrenBegin > chunk.end()) {
            error = what + ": LIST " + toString(listType) + " at offset "
                  + decimal(chunk.offset) + " has no room for children";
            return false;
        }
        if (listType == wantType) {
            if (!onFound(childrenBegin, chunk.end())) return false;
        } else if (!forEachList(view, childrenBegin, chunk.end(), wantType, what,
                                onFound, error, depth + 1)) {
            return false;
        }
    }
    if (walker.failed()) {
        error = what + ": " + walker.error();
        return false;
    }
    if (!walker.landedExactly()) {
        error = what + ": chunk stream [" + decimal(begin) + ", " + decimal(end)
              + ") stopped at " + decimal(walker.cursor()) + " instead of its end";
        return false;
    }
    return true;
}

bool readRange(const ByteView& view, const Chunk& chunk, Bank::Range& out) {
    if (chunk.size < kEtwMinBytes) return false;
    std::uint32_t version = 0;
    if (!view.readBE32(chunk.payload() + kEtwVersion, version)) return false;
    (void)version;  // present in every ETW seen; carried for future format revisions
    return view.readU8(chunk.payload() + kEtwLow + 0, out.low)
        && view.readU8(chunk.payload() + kEtwLow + 1, out.lowFade)
        && view.readU8(chunk.payload() + kEtwLow + 2, out.highFade)
        && view.readU8(chunk.payload() + kEtwLow + 3, out.high);
}

}  // namespace

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

std::string Bank::stemFor(const std::string& exbPath) {
    const std::size_t slash = exbPath.find_last_of('/');
    const std::string file = (slash == std::string::npos) ? exbPath : exbPath.substr(slash + 1);
    const std::size_t dot = file.find_last_of('.');
    return (dot == std::string::npos) ? file : file.substr(0, dot);
}

std::string Bank::poolDirFor(const std::string& exbPath) {
    const std::size_t slash = exbPath.find_last_of('/');
    const std::string dir = (slash == std::string::npos) ? std::string(".")
                                                         : exbPath.substr(0, slash);
    return dir + "/SamplePool";
}

// ---------------------------------------------------------------------------
// load
// ---------------------------------------------------------------------------

void Bank::clear() noexcept {
    presets_.clear();
    layers_.clear();
    layerPrograms_.clear();
    unresolvedCords_ = 0;
    routedCords_ = 0;
    zones_.clear();
    sampleIds_.clear();
    dangling_.clear();
    diagnostics_.clear();
    silentZones_ = 0;
    multisetups_ = 0;
    loaded_ = false;
    hasInfo_ = false;
    pool_.clear();
    map_.close();
    path_.clear();
    name_.clear();
}

bool Bank::load(const std::string& exbPath, std::string& error) {
    clear();

    const MappedFile::Status status = map_.open(exbPath, error);
    if (status != MappedFile::Status::Ok) {
        clear();
        return false;
    }

    const ByteView view = map_.view();
    Container container;
    if (!readContainer(view, exbPath, container, error)) {
        clear();
        return false;
    }

    path_ = exbPath;
    name_ = stemFor(exbPath);
    hasInfo_ = container.hasInfo;

    // ---- the sample census, straight from the TOC -------------------------------
    std::vector<SampleRequest> requests;
    requests.reserve(container.toc.size());
    std::size_t perFile = 0, monolithic = 0;
    for (const TocEntry& entry : container.toc) {
        if (entry.tag == tags::EMS1) {
            ++multisetups_;
            continue;
        }
        if (entry.tag != tags::E5SL && entry.tag != tags::EXSL) continue;

        const PoolLayout layout = (entry.tag == tags::EXSL) ? PoolLayout::Monolithic
                                                            : PoolLayout::OnePerFile;
        (layout == PoolLayout::Monolithic ? monolithic : perFile) += 1;
        sampleIds_.push_back(entry.index);
        // The TOC name travels with the request. In the one-per-file layout it is the only
        // thing that can still identify a sample whose pool file was renumbered: the file's
        // own E5S1 index is 0 in that layout, so the id survives nowhere else. See
        // SamplePool.h.
        requests.push_back(SampleRequest{entry.index, layout, entry.name});
    }
    layout_ = (monolithic > perFile) ? PoolLayout::Monolithic : PoolLayout::OnePerFile;

    std::sort(sampleIds_.begin(), sampleIds_.end());
    sampleIds_.erase(std::unique(sampleIds_.begin(), sampleIds_.end()), sampleIds_.end());

    // ---- the pool, mapped and decoded once --------------------------------------
    if (!pool_.load(poolDirFor(exbPath), name_, requests, error)) {
        clear();
        return false;
    }
    if (!pool_.missing().empty()) {
        diagnostics_.push_back(
            name_ + ": " + decimal(pool_.missing().size()) + " of "
            + decimal(requests.size())
            + " samples could not be resolved (incomplete bank); zones using them are "
              "silent. First: " + pool_.missing().front().path);
    }
    if (!pool_.recoveredByName().empty()) {
        // Not a failure and not silence: these samples are present and playable, but the
        // pool is not laid out the way its .exb says it is. Say so, every load, so nobody
        // concludes from a clean census that the bank is well-formed.
        diagnostics_.push_back(
            name_ + ": " + decimal(pool_.recoveredByName().size()) + " of "
            + decimal(requests.size())
            + " sample files carry renumbered filenames and were matched to their ids by "
              "name instead (" + decimal(pool_.nameIndexSize())
            + " unclaimed pool file(s) scanned). First: id "
            + decimal(pool_.recoveredByName().front().id) + " (\""
            + pool_.recoveredByName().front().name + "\") from "
            + pool_.recoveredByName().front().path);
    }
    if (!pool_.disabledLoops().empty()) {
        diagnostics_.push_back(name_ + ": " + decimal(pool_.disabledLoops().size())
                               + " sample(s) had an out-of-range loop; played as one-shots");
    }

    // ---- presets, layers, zones ---------------------------------------------------
    std::size_t presetCount = 0;
    for (const TocEntry& entry : container.toc) {
        if (entry.tag == tags::E5P1) ++presetCount;
    }
    presets_.reserve(presetCount);

    for (const TocEntry& entry : container.toc) {
        if (entry.tag != tags::E5P1) continue;

        Chunk chunk{};
        chunk.tag = entry.tag;
        chunk.size = entry.payloadSize + 2;
        chunk.offset = entry.fileOffset;
        if (!parsePreset(view, chunk, entry, error)) {
            clear();
            return false;
        }
    }

    // ---- resolve every zone's sample pointer, once --------------------------------
    // After this the audio thread never looks a sample up: a voice copies the pointer.
    std::vector<std::uint16_t> danglingIds;
    for (std::size_t p = 0; p < presets_.size(); ++p) {
        const Preset& preset = presets_[p];
        for (std::uint32_t l = 0; l < preset.layerCount; ++l) {
            const Layer& layer = layers_[preset.firstLayer + l];
            for (std::uint32_t z = 0; z < layer.zoneCount; ++z) {
                Zone& zone = zones_[layer.firstZone + z];
                if (zone.sampleId == 0) {
                    ++silentZones_;
                    continue;
                }
                zone.sample = pool_.find(zone.sampleId);
                if (zone.sample != nullptr) continue;

                const bool declared = std::binary_search(sampleIds_.begin(), sampleIds_.end(),
                                                         zone.sampleId);
                if (!declared
                    && std::find(danglingIds.begin(), danglingIds.end(), zone.sampleId)
                           == danglingIds.end()) {
                    danglingIds.push_back(zone.sampleId);
                    dangling_.push_back(DanglingReference{zone.sampleId, preset.index});
                }
            }
        }
    }

    if (!dangling_.empty()) {
        std::sort(dangling_.begin(), dangling_.end(),
                  [](const DanglingReference& a, const DanglingReference& b) {
                      return a.sampleId < b.sampleId;
                  });
        std::string ids;
        for (const DanglingReference& d : dangling_) {
            if (!ids.empty()) ids += ", ";
            ids += decimal(d.sampleId);
        }
        diagnostics_.push_back(name_ + ": zones reference sample id(s) the bank never "
                                       "declared: " + ids + " (silent, as on the hardware)");
    }

    loaded_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// Preset / layer / zone
// ---------------------------------------------------------------------------

bool Bank::parsePreset(const ByteView& view, const Chunk& chunk, const TocEntry& entry,
                       std::string& error) {
    Preset preset;
    preset.name = entry.name;
    preset.index = entry.index;
    preset.firstLayer = static_cast<std::uint32_t>(layers_.size());

    const std::string what = name_ + " preset " + decimal(entry.index) + " (\""
                           + entry.name + "\")";

    // E5P1 is a body chunk: its children begin past the be16 index word.
    bool ok = forEachList(
        view, chunk.body(), chunk.end(), tags::E5VL, what,
        [&](std::size_t begin, std::size_t end) {
            ChunkWalker walker(view, begin, end);
            Chunk layerChunk{};
            while (walker.next(layerChunk)) {
                if (layerChunk.tag != tags::E5V1) continue;
                if (!parseLayer(view, layerChunk, error)) return false;
            }
            if (walker.failed()) {
                error = what + ": layer list: " + walker.error();
                return false;
            }
            if (!walker.landedExactly()) {
                error = what + ": layer list stopped at " + decimal(walker.cursor())
                      + " instead of " + decimal(end);
                return false;
            }
            return true;
        },
        error);
    if (!ok) return false;

    preset.layerCount = static_cast<std::uint32_t>(layers_.size()) - preset.firstLayer;

    // ---- the parameter payloads, compiled -------------------------------------------------
    //
    // `Bank` deliberately walked past these until now: it resolves structure (presets, layers,
    // zones, samples) and `PresetParams` reads the DSP values inside. The voice engine needs
    // both, and it must not do the reading itself — eighteen `pow()` calls per layer for the
    // envelope stages alone, on the audio thread, is not a thing docs/11 allows. So the compile
    // happens here, once, at load.
    //
    // THIS IS NOT A LOAD FAILURE PATH. A preset whose parameter chunks are short, missing or odd
    // yields default-constructed programs and a diagnostic, and the engine then plays its zones
    // with the default envelope. The same rule `readPresetParams` follows: "a preset that is odd
    // in one corner must still play on stage."
    {
        PresetParams params;
        std::string paramError;
        const std::size_t first = preset.firstLayer;
        const std::size_t count = preset.layerCount;
        layerPrograms_.resize(layers_.size());

        if (readPresetParams(view, chunk, params, paramError)) {
            // The category the hardware stores. Read since the parser was written and dropped
            // on the floor ever since; a picker cannot group a bank without it.
            preset.groupName = params.groupName;
            const std::size_t n = params.layers.size() < count ? params.layers.size() : count;
            for (std::size_t i = 0; i < n; ++i) {
                LayerProgram& prog = layerPrograms_[first + i];
                compileLayerProgram(params.layers[i], prog);
                unresolvedCords_ += prog.cords.unresolved;
                for (std::size_t c = 0; c < prog.cords.count; ++c)
                    if (prog.cords.cord[c].source != ModSource::Off) ++routedCords_;
            }
            if (params.layers.size() != count)
                diagnostics_.push_back(what + ": parameter reader found "
                                       + decimal(params.layers.size())
                                       + " layers, the chunk walk found " + decimal(count));
            for (const auto& d : params.diagnostics) diagnostics_.push_back(what + ": " + d);
        } else {
            diagnostics_.push_back(what + ": parameters not read (" + paramError
                                   + "); layers play with the default envelope");
        }
    }

    presets_.push_back(std::move(preset));
    return true;
}

bool Bank::parseLayer(const ByteView& view, const Chunk& layerChunk, std::string& error) {
    Layer layer;
    layer.firstZone = static_cast<std::uint32_t>(zones_.size());

    // E5V1 is a CONTAINER, not a body chunk: no index word, children start at offset + 8.
    // Reading them from offset + 10 instead yields a garbage tag and a 1 MB phantom chunk.
    const std::string what = name_ + " layer at offset " + decimal(layerChunk.offset);
    const bool ok = forEachList(
        view, layerChunk.payload(), layerChunk.end(), tags::E5ZL, what,
        [&](std::size_t begin, std::size_t end) {
            return parseZoneList(view, begin, end, error);
        },
        error);
    if (!ok) return false;

    layer.zoneCount = static_cast<std::uint32_t>(zones_.size()) - layer.firstZone;
    layers_.push_back(layer);
    return true;
}

bool Bank::parseZoneList(const ByteView& view, std::size_t begin, std::size_t end,
                         std::string& error) {
    const std::string what = name_ + " zone list at offset " + decimal(begin);

    ChunkWalker walker(view, begin, end);
    Chunk chunk{};
    // Zones are laid out as Zhdr, LIST[TWL ], Zhdr, LIST[TWL ], ... The ranges live in the
    // TWL list that follows each header, not in the header itself.
    // Held as an index, never a pointer: zones_ grows as this loop runs.
    constexpr std::size_t kNoZone = static_cast<std::size_t>(-1);
    std::size_t current = kNoZone;

    while (walker.next(chunk)) {
        if (chunk.tag == tags::Zhdr) {
            if (chunk.size < kZoneMinBytes) {
                error = what + ": Zhdr at offset " + decimal(chunk.offset) + " is "
                      + decimal(chunk.size) + " bytes, need at least "
                      + decimal(kZoneMinBytes);
                return false;
            }
            Zone zone;
            if (!view.readBE32(chunk.payload() + kZoneVersion, zone.version)
                || !view.readBE16(chunk.payload() + kZoneSampleId, zone.sampleId)
                || !view.readU8(chunk.payload() + kZoneRootKey, zone.rootKey)) {
                error = what + ": Zhdr at offset " + decimal(chunk.offset)
                      + " runs past the end of its chunk";
                return false;
            }
            // Version 1 is a 16-byte chunk and version 2 a 28-byte one. An unfamiliar
            // version is recorded, never fatal: an unknown field must not abort a load.
            if ((zone.version == 1 && chunk.size != 16)
                || (zone.version == 2 && chunk.size != 28)
                || (zone.version != 1 && zone.version != 2)) {
                diagnostics_.push_back(what + ": Zhdr version " + decimal(zone.version)
                                       + " with size " + decimal(chunk.size)
                                       + " (expected 1/16 or 2/28); read conservatively");
            }
            zones_.push_back(zone);
            current = zones_.size() - 1;
            continue;
        }

        if (chunk.tag != tags::LIST) continue;
        FourCC listType = 0;
        if (!ChunkWalker::listType(view, chunk, listType)) {
            error = what + ": LIST at offset " + decimal(chunk.offset)
                  + " is too small to carry a list type";
            return false;
        }
        if (listType != tags::TWL || current == kNoZone) continue;

        // Exactly two ETW chunks in every one of the 235,545 zones: key range, then
        // velocity range, in that order.
        ChunkWalker inner(view, ChunkWalker::listChildrenBegin(chunk), chunk.end());
        Chunk etw{};
        std::size_t found = 0;
        while (inner.next(etw)) {
            if (etw.tag != tags::ETW) continue;
            Range range;
            if (!readRange(view, etw, range)) {
                error = what + ": ETW at offset " + decimal(etw.offset) + " is "
                      + decimal(etw.size) + " bytes, need at least "
                      + decimal(kEtwMinBytes);
                return false;
            }
            if (found == 0) {
                zones_[current].keys = range;
            } else if (found == 1) {
                zones_[current].velocity = range;
            }
            ++found;
        }
        if (inner.failed()) {
            error = what + ": transform window list: " + inner.error();
            return false;
        }
        if (!inner.landedExactly()) {
            error = what + ": transform window list stopped at " + decimal(inner.cursor())
                  + " instead of " + decimal(chunk.end());
            return false;
        }
        if (found < 2) {
            error = what + ": zone has " + decimal(found)
                  + " ETW range chunk(s), expected 2 (key and velocity)";
            return false;
        }
        current = kNoZone;
    }

    if (walker.failed()) {
        error = what + ": " + walker.error();
        return false;
    }
    if (!walker.landedExactly()) {
        error = what + ": zone list stopped at " + decimal(walker.cursor()) + " instead of "
              + decimal(end);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Lookups (load-time / tooling only)
// ---------------------------------------------------------------------------

const Bank::Preset* Bank::findPreset(std::string_view presetName) const noexcept {
    for (const Preset& p : presets_) {
        if (p.name == presetName) return &p;
    }
    return nullptr;
}

const SamplePool::Entry* Bank::findSampleByName(std::string_view sampleName) const noexcept {
    for (const SamplePool::Entry& e : pool_.entries()) {
        if (e.name == sampleName) return &e;
    }
    return nullptr;
}

}  // namespace proteus
