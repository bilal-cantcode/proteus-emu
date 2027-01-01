#include "proteus/Bank.h"

#include "proteus/DumpPreset.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "proteus/FilterModel.h"
#include "proteus/FilterTypeCode.h"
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

/// What a cord is worth when the preset loads: its stored amount plus whatever the preset's own knobs
/// add to it. Many cords are stored at zero and brought up by a second cord that points at their
/// amount.
float amountAtLoad(const LayerProgram& program, std::size_t cord) noexcept {
    float amount = program.cords.cord[cord].amount01;
    for (std::size_t i = 0; i < program.cords.count; ++i) {
        const ModCord& on = program.cords.cord[i];
        if (cordAmountIndex(on.dest) != static_cast<int>(cord) + 1) continue;
        for (int k = 0; k < kNumRealtimeControllers; ++k)
            if (on.source == realtimeControllerSource(k))
                amount += on.amount01 * program.controller01[k];
    }
    return amount;
}

/// How far above its plain level a layer could be driven, at most, by its filter and by the cords
/// into its amplifier. For the level a preset has BEFORE it has been measured, which has to err
/// towards quiet: without this, one preset in 24 went over full scale on it, one of them by 16x.
float mostItCouldRise(const LayerProgram& program) noexcept {
    float resonance = program.filterQ01, lift = 0.0f;
    for (std::size_t i = 0; i < program.cords.count; ++i) {
        const ModCord& c = program.cords.cord[i];
        if (c.source == ModSource::Off) continue;
        if (c.dest != ModDest::FilterRes && c.dest != ModDest::AmpVolume) continue;
        float most = amountAtLoad(program, i);
        bool  knob = false;
        for (int k = 0; k < kNumRealtimeControllers; ++k)
            if (c.source == realtimeControllerSource(k)) { most *= program.controller01[k]; knob = true; }
        // The "<" forms only ever take away; every other source reaches 1.
        const bool lessOnly = c.source == ModSource::VelocityLess || c.source == ModSource::VolEnvLess
                           || c.source == ModSource::FilEnvLess   || c.source == ModSource::AuxEnvLess;
        // The wheels and pressure are at rest until someone moves them.
        const bool atRest = c.source == ModSource::ModWheel || c.source == ModSource::PitchWheel
                         || c.source == ModSource::Pressure;
        if (lessOnly) most = std::max(0.0f, -most);
        if (atRest || (!knob && most < 0.0f && c.source != ModSource::Lfo1Bipolar
                       && c.source != ModSource::Lfo2Bipolar))
            most = 0.0f;
        (c.dest == ModDest::FilterRes ? resonance : lift) += std::fabs(most) * (knob && most < 0.0f ? -1.0f : 1.0f);
    }
    resonance = std::min(1.0f, std::max(0.0f, resonance));

    float amp = std::min(modscale::kAmpVolumeGainCeiling, 1.0f + std::max(0.0f, lift));
    if (program.risesFromSilence)
        amp = std::pow(10.0f, 0.05f * std::min(10.0f, program.volumeDb + 96.0f * std::max(0.0f, lift)));

    const int model = filterTypeForCode(program.filterTypeCode).modelIndex;
    float filter = 1.0f;
    if (model > 0) {
        const FilterModel& m = filterModel(model);
        if (m.qIsGain)         filter = std::pow(10.0f, 0.05f * std::max(0.0f, 47.6f * resonance - 24.0f));
        else if (m.cls == FilterClass::VOW) filter = 5.0f + 4.0f * resonance;
        else if (m.qStops > 0) filter = 3.0f + 4.0f * resonance;      // the peaky ones
        else                   filter = 1.0f + 7.0f * resonance;
    }
    return amp * filter;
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

// ---------------------------------------------------------------------------
// Per-preset level trim
//
// WHAT A PLAYER HEARS WITHOUT THIS: a third of the library runs past full scale and clips, the
// loudest preset reaches 13.6x, and the quiet half -- the acoustic, sampled categories -- sits
// 100x below the synth ones, so moving through the library is a volume fight rather than a
// choice of sound. Measured, not supposed: `tools/hostrig sweep`, 7,331 presets, 17 ROMs, seven
// keys each.
//
// WHAT THE TRIM IS: the gain that puts the preset's loudest key at `kPresetPeakTarget`. The
// loudest key is found by walking all 128 of them, summing (sample peak x layer gain x pan) over
// the zones that key actually starts, in the order `VoiceEngine::noteOn` starts them and stopping
// at the same `kMaxZonesPerNote`. A stack of peaks, so it OVERSTATES a preset whose layers peak
// at different instants; `kPresetPeakTarget` carries the measured margin for that.
//
// WHAT IT DELIBERATELY DOES NOT DO: it does not touch any layer's own volume, envelope or
// velocity response, and it is one scalar for the whole preset. Everything `volumeDb` says about
// the balance inside a preset is preserved exactly. What it does flatten is the difference in
// loudness BETWEEN presets, which is the thing being complained about.
//
// COST: one pass over every sample of the bank, on the loader thread. Measured at 0.4 s for all
// 17 ROMs of the corpus together, because each sample is peaked once and cached across the
// presets that share it.
// ---------------------------------------------------------------------------
void Bank::computePresetTrims() noexcept {
    // Sample peaks, memoised: one ROM's 1,372 samples are shared across hundreds of presets.
    std::vector<std::pair<const SampleRef*, float>> peaks;
    peaks.reserve(sampleIds_.size() + 1);
    const auto peakOf = [&peaks](const SampleRef* s) -> float {
        if (s == nullptr || !s->valid()) return 0.0f;
        for (const auto& e : peaks)
            if (e.first == s) return e.second;
        int pk = 0;
        for (std::uint32_t i = 0; i < s->frames; ++i) {
            const int v = s->data[0][i] < 0 ? -static_cast<int>(s->data[0][i])
                                            : static_cast<int>(s->data[0][i]);
            if (v > pk) pk = v;
            if (s->channels >= 2 && s->data[1] != nullptr) {
                const int w = s->data[1][i] < 0 ? -static_cast<int>(s->data[1][i])
                                                : static_cast<int>(s->data[1][i]);
                if (w > pk) pk = w;
            }
        }
        const float r = static_cast<float>(pk) * (1.0f / 32768.0f);
        peaks.emplace_back(s, r);
        return r;
    };

    // Equal-power pan, scaled so centre is unity -- the same law and the same scaling
    // `VoiceGroup::panGains` applies, so a hard-panned layer is counted at the 1.414 it really
    // reaches on its own side rather than at the 1.0 a centred one does.
    const auto panBoost = [](int pan) {
        float p = static_cast<float>(pan);
        if (p < -64.0f) p = -64.0f;
        if (p > 63.0f) p = 63.0f;
        const float a = (p / 64.0f + 1.0f) * 0.78539816339f;
        const float l = std::cos(a), r = std::sin(a);
        return (l > r ? l : r) * 1.41421356f;
    };

    for (Preset& preset : presets_) {
        if (preset.firstLayer + preset.layerCount > layers_.size()) continue;

        float loudestKey = 0.0f;
        int   loudestKeyIndex = 60;
        bool  velocitySwitched = false;

        // Does velocity run BACKWARDS into this preset's amplifier? All three velocity polarities
        // rise with the key (`+` is v, `+-` is 2v-1, `<` is v-1: see `ModMatrix::
        // setPolarityGroup`), so the sign of the amount is the sign of the slope -- a `<` cord
        // with a positive amount is the ordinary louder-when-hit-harder wiring, which is why 61%
        // of the library has one. Only the summed slope going negative means the preset's peak is
        // somewhere below velocity 127. Checked once per preset, not once per key.
        for (std::uint32_t li = 0; li < preset.layerCount; ++li) {
            const LayerProgram* program = layerProgram(preset.firstLayer + li);
            if (program == nullptr || !program->valid) continue;
            float slope = 0.0f;
            for (std::size_t ci = 0; ci < program->cords.count; ++ci) {
                ModCord cord = program->cords.cord[ci];
                cord.amount01 = amountAtLoad(*program, ci);
                if (!cord.isActive()) continue;
                const bool fromVelocity = cord.source == ModSource::VelocityPlus
                                          || cord.source == ModSource::VelocityBipolar
                                          || cord.source == ModSource::VelocityLess;
                if (!fromVelocity) continue;

                // Velocity into ANYTHING ELSE is the third cause. Into the filter it moves the
                // morph, and a Z-plane model's gain is not flat along that; into the sample start
                // it skips the attack that a softer note plays; into an attack rate, a pitch or
                // another cord it does the same by other roads. `Proteus X Composer`'s
                // `Mute Gtr vsw` peaks at velocity 96 and is 1.4x quieter at 127.
                // Panning is left out: it moves the level by no more than it was already counted.
                if (cord.dest == ModDest::AmpPan) continue;
                if (cord.dest != ModDest::AmpVolume) {
                    velocitySwitched = true;
                    break;
                }
                slope += cord.source == ModSource::VelocityBipolar
                             ? 2.0f * cord.amount01   // spans -1..+1 over the same travel
                             : cord.amount01;
            }
            if (velocitySwitched || slope < 0.0f) { velocitySwitched = true; break; }
        }
        for (int key = 0; key < 128; ++key) {
            float sum = 0.0f;
            int started = 0;
            for (std::uint32_t li = 0; li < preset.layerCount && started < kMaxZonesPerNote; ++li) {
                const Layer& layer = layers_[preset.firstLayer + li];
                if (layer.firstZone + layer.zoneCount > zones_.size()) continue;

                const LayerProgram* program = layerProgram(preset.firstLayer + li);
                float gain = 1.0f, pan = 1.0f;
                if (program != nullptr && program->valid) {
                    // THE SAME KEY WINDOW `VoiceEngine::noteOn` APPLIES, and it has to be the
                    // same or this estimate predicts a stack the engine will not play. A drum
                    // layer's zone spans the whole keyboard and its window pins it to one key:
                    // summing it at all 128 keys predicts a far deeper stack than sounds, and
                    // the trim derived from that is wrong at every key.
                    //
                    // Velocity is deliberately NOT gated, here or below: a trim has to hold at
                    // every velocity, so the estimate takes the whole velocity-layered stack.
                    // (`noteOn` does not gate velocity either -- see the note there on
                    // `epo:Wurly`.)
                    if (key < program->keyLow || key > program->keyHigh) continue;

                    gain = program->volumeDb <= -96.0f
                               ? 0.0f
                               : std::pow(10.0f, program->volumeDb * 0.05f);
                    if (program->risesFromSilence) gain = 1.0f;     // all of it is in the next line
                    gain *= mostItCouldRise(*program);
                    pan = panBoost(program->pan);
                }
                for (std::uint32_t zi = 0; zi < layer.zoneCount && started < kMaxZonesPerNote; ++zi) {
                    const Zone& zone = zones_[layer.firstZone + zi];
                    if (!zone.velocity.contains(1) || !zone.velocity.contains(127))
                        velocitySwitched = true;
                    if (!zone.keys.contains(static_cast<std::uint8_t>(key))) continue;
                    // Velocity is not gated here: a trim has to hold at every velocity, so the
                    // estimate takes the whole velocity-layered stack.
                    sum += peakOf(zone.sample) * gain * pan;
                    ++started;
                }
            }
            // Ties are common -- most zones span the whole keyboard, so every key sums the same
            // -- and they are broken towards middle C. The sum says nothing about pitch, and a
            // zone played five octaves below its root is not the loudest thing the preset does.
            const bool nearer = sum == loudestKey
                                && std::abs(key - 60) < std::abs(loudestKeyIndex - 60);
            if (sum > loudestKey || nearer) { loudestKey = sum; loudestKeyIndex = key; }
        }

        // Nothing measurable -- every zone silent or missing -- leaves the preset alone. Scaling
        // a silence by anything is still silence, and 1.0 is the honest answer for a preset whose
        // samples did not turn up.
        preset.trimKey = static_cast<std::uint8_t>(loudestKeyIndex);
        preset.velocitySwitched = velocitySwitched;
        if (!(loudestKey > 0.0f)) { preset.trimGain = 1.0f; continue; }

        // `VoiceEngine::kVoiceHeadroom` multiplies every voice on top of this, so the estimate has
        // to carry it or the trim comes out 2x short and the whole library lands at a sixth of the
        // target. Velocity is taken at full: a trim has to hold for the hardest a key can be hit.
        float trim = kPresetPeakTarget / (loudestKey * kEngineVoiceHeadroom);
        if (trim > kPresetTrimCeiling) trim = kPresetTrimCeiling;
        preset.trimGain = trim;
    }
}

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
    levelsCalibrated_ = false;
    hasInfo_ = false;
    pool_.clear();
    map_.close();
    path_.clear();
    name_.clear();
}

bool Bank::load(const std::string& exbPath, std::string& error, const DumpLibrary* dumps) {
    clear();
    dumps_ = dumps;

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
    std::vector<std::string> presetNames;
    for (const TocEntry& entry : container.toc)
        if (entry.tag == tags::E5P1) presetNames.push_back(entry.name);
    presets_.reserve(presetNames.size());
    presetTotal_ = presetNames.size();
    dumpOrigin_.clear();
    if (dumps_ != nullptr) dumpOrigin_ = dumps_->originOf(presetNames);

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

    dumps_ = nullptr;
    computePresetTrims();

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
            readPresetEffects(view, chunk, preset.effects);

            // THE PRESET ITSELF, when we have it. Everything it is programmed with comes from the
            // original dump; what the converter folded in from the instrument stays. A layer with no
            // counterpart in the dump keeps its own settings.
            if (dumps_ != nullptr)
                if (const auto match = dumps_->find(preset.name, params.layers, dumpOrigin_);
                    // From a ROM this bank is made of. A name and an open filter can agree by chance.
                    match.preset != nullptr
                    && static_cast<std::size_t>(dumpOrigin_[match.preset->rom]) * 10 >= presetTotal_) {
                    for (std::size_t i = 0; i < params.layers.size(); ++i)
                        if (match.layerFor[i] >= 0)
                            applyDumpLayer(match.preset->layer[match.layerFor[i]], params.layers[i]);
                    for (std::size_t k = 0; k < 16; ++k) {
                        const int v = match.preset->controller[k];
                        params.initialController[k] = static_cast<std::uint8_t>(v < 0 ? 255 : v);
                    }
                    preset.effects  = match.preset->effects;
                    preset.fromDump = true;
                    preset.dumpRom  = match.preset->rom;
                }
            approximateEffects(preset.effects, preset.groupName, preset.name);
            const std::size_t n = params.layers.size() < count ? params.layers.size() : count;
            for (std::size_t i = 0; i < n; ++i) {
                LayerProgram& prog = layerPrograms_[first + i];
                compileLayerProgram(params.layers[i], prog);
                applyInitialControllers(params.initialController, prog);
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
