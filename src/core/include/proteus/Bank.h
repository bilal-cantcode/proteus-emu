// One loaded E-MU bank: a mapped .exb plus its SamplePool, with every zone's sample
// pointer already resolved.
//
// Preset structure, verified across all 17 banks (7,331 presets, 104,329 layers,
// 235,545 zones, zero walk failures):
//
//   E5P1 (preset)
//     +-- ... Phdr, E5IC, E5CL, LIST[AEL ], LIST[RmpL], LIST[CrdL] ...   (another owner's job)
//     +-- LIST[E5VL]
//           +-- E5V1 (layer -- a CONTAINER: children start at offset + 8, there is no
//           |         index or version word to skip)
//                 +-- ... Vhdr, E5Vs, LIST[TWL ], LIST[CCWL], E5Oc, E5Am, E5Fl ...
//                 +-- LIST[E5ZL]
//                       +-- Zhdr  (version 1 -> 16-byte chunk, version 2 -> 28-byte)
//                       +-- LIST[TWL ] -> exactly 2 ETW chunks
//
//   Zhdr:  +0 be32 version | +4 be16 sampleId | +10 rootKey
//   ETW:   +0 be32 version | +4 low | +5 lowFade | +6 highFade | +7 high
//
// The key and velocity ranges are NOT in the zone header: they are the zone's two sibling
// ETW chunks, in that order. Every one of the 235,545 zones has exactly two.
//
// This class parses only as far as resolving zones. The DSP parameter blocks inside E5P1
// and E5V1 belong to another engineer and are deliberately left alone here.
//
// ---------------------------------------------------------------------------------
// What fails a load and what does not
// ---------------------------------------------------------------------------------
// Corruption fails the load, with a message, and leaves nothing half-built -- the caller
// keeps the bank it already had. That covers a bad FORM header, a chunk walk that misses
// the end, a TOC entry disagreeing with its body, and a truncated .ebl.
//
// Incomplete data does not fail the load. A sample file that is simply absent, or a zone
// naming an id the bank never declared, produces a diagnostic and a silent zone. Both are/// Renumbered pool files are recovered by name (see SamplePool); a genuinely
// normal in this corpus: Mo'Phatt ships 45 fewer .ebl files than it declares and Orbit-3
// 156 fewer, and SP-1200, Mo'Phatt and Composer all have zones pointing at ids that were
// never in their table of contents.

#pragma once

#include <cstddef>
#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "proteus/Chunk.h"
#include "proteus/LayerProgram.h"
#include "proteus/PresetEffects.h"
#include "proteus/SamplePool.h"

namespace proteus {

class DumpLibrary;   // DumpPreset.h

/// One value written by one thread and read by others. An atomic that can also be copied and moved,
/// so that the structs holding it stay ordinary; copying is for building the bank, before anything
/// else can see it. Writes are published (release) and reads observe them (acquire).
template <typename T>
class SharedCell {
public:
    SharedCell() = default;
    explicit SharedCell(T v) noexcept : v_(v) {}
    SharedCell(const SharedCell& o) noexcept : v_(o.load()) {}
    SharedCell& operator=(const SharedCell& o) noexcept { store(o.load()); return *this; }
    SharedCell& operator=(T v) noexcept { store(v); return *this; }

    T    load() const noexcept { return v_.load(std::memory_order_acquire); }
    void store(T v) noexcept { v_.store(v, std::memory_order_release); }
    operator T() const noexcept { return load(); }
    /// Takes the cell from `from` to `to`; false, and nothing changed, if it was not at `from`.
    bool claim(T from, T to) noexcept {
        return v_.compare_exchange_strong(from, to, std::memory_order_acq_rel);
    }

private:
    std::atomic<T> v_{};
    static_assert(std::atomic<T>::is_always_lock_free, "the audio thread reads these");
};


class Bank {
public:
    /// A key or velocity window, as stored in an ETW chunk.
    struct Range {
        std::uint8_t low{0};
        std::uint8_t lowFade{0};
        std::uint8_t highFade{0};
        std::uint8_t high{127};

        bool contains(std::uint8_t v) const noexcept { return v >= low && v <= high; }
    };

    /// One zone. `sample` is resolved once, here, at load: the audio thread never looks
    /// anything up. A null `sample` is a zone whose id was missing or dangling -- play
    /// silence for it, which is what the hardware effectively does.
    struct Zone {
        const SampleRef* sample{nullptr};
        Range keys{};
        Range velocity{};
        std::uint16_t sampleId{0};
        std::uint8_t rootKey{60};
        std::uint32_t version{0};  ///< Zhdr version: 1 or 2
    };

    struct Layer {
        std::uint32_t firstZone{0};
        std::uint32_t zoneCount{0};
    };

    struct Preset {
        std::string name;
        /// The preset's CATEGORY, as the hardware itself stores it: a second name field in
        /// `Phdr` holding a word like "Raw", "Bass", "Keyboard" (`PresetParams::groupName`,
        /// PROVEN). It was parsed and then thrown away, which is why nothing could group a
        /// bank by anything but name. Empty where the ROM never set it.
        ///
        /// This is the only category source worth using. The three-letter prefixes in preset
        /// names (`bas:`, `pad:`, `arp:`) cover only 4,581 of the corpus's 7,331 presets --
        /// the other 2,750 are plain names like "Aquarius", and a few are not presets at all
        /// but a third-party bank's credits ("(C) 2005", "krc@gehenna.com"). Parsing names
        /// would therefore mis-file more than a third of the library.
        std::string groupName;
        std::uint16_t index{0};
        std::uint32_t firstLayer{0};
        std::uint32_t layerCount{0};

        /// The two effect processors and how much of the preset is sent to each.
        PresetEffects effects{};

        /// True when this preset's settings came from its original .syx dump (`DumpPreset.h`), and the
        /// folder that dump was in. False: everything is the .exb's converted copy.
        bool        fromDump{false};
        std::string dumpRom;

        /// THE PRESET'S OWN LEVEL TRIM, computed at load by `computePresetTrims()`.
        ///
        /// The library is not level-matched and never was: measured across 7,331 presets and
        /// 17 ROMs, a third of them ran past full scale and the median peak by category spanned
        /// 380x, with the loudest preset at 13.6x. The samples are not the cause -- 87% of one
        /// ROM's 1,372 samples peak at or above 0.90 -- and `volumeDb` is not misread either; it
        /// predicts output at log-log r = 0.971. The library simply stacks up to eight layers,
        /// each free to boost by up to +10 dB, onto one key.
        ///
        /// So the trim is computed from the preset's own structure rather than guessed: the
        /// loudest key's worth of (sample peak x layer gain x pan), and the gain that puts that
        /// figure at `kPresetPeakTarget`. One scalar for the whole preset, so every relationship
        /// `volumeDb` encodes WITHIN the preset -- which layer leads, how velocity opens it, how
        /// the layers balance -- survives untouched. 1.0 where nothing could be measured.
        ///
        /// Shared: a background thread may replace it with a measured value (PresetLevels.h) while
        /// another reads it, so it is a relaxed atomic. Either value is a good one.
        SharedCell<float> trimGain{1.0f};

        /// Where the measured stage has got to with this preset. See PresetLevels.h.
        enum class LevelState : std::uint8_t { Structural, Measuring, Measured };
        SharedCell<LevelState> levelState{LevelState::Structural};

        /// The key `computePresetTrims()` found the loudest. Kept so the measured stage in
        /// `PresetLevels.h` plays the key that actually decides the preset's level rather than
        /// middle C, which a bass or a drum map may not even answer.
        std::uint8_t trimKey{60};

        /// Set when the hardest a key can be hit is NOT the loudest the preset can be played, so
        /// one note at full velocity does not find its peak. Two causes, both detected at load:
        ///   * a zone that answers only part of the velocity range -- a velocity-switched guitar
        ///     swaps a muted sample in at the top (91 presets, 1.2%);
        ///   * an Amp Volume cord whose summed slope from velocity is negative, so the preset is
        ///     loudest somewhere below 127;
        ///   * a velocity cord into anything but the amplifier or the pan: the filter, the sample
        ///     start, an attack rate. `Proteus X Composer`'s `Mute Gtr vsw` peaks at velocity 96,
        ///     1.4x above its 127.
        /// The measured stage plays these at more velocities than the rest.
        bool velocitySwitched{false};
    };

    /// A zone naming a sample id the bank's own table of contents never declared.
    /// Normal data, kept as a list so it can be reported rather than hidden.
    struct DanglingReference {
        std::uint16_t sampleId{0};
        std::uint16_t presetIndex{0};
    };

    Bank() = default;
    Bank(const Bank&) = delete;
    Bank& operator=(const Bank&) = delete;
    Bank(Bank&&) = default;
    Bank& operator=(Bank&&) = default;

    /// Loads `exbPath` and the SamplePool beside it (`<dir>/SamplePool`, stem taken from
    /// the .exb filename). Returns false with a message on corruption, having changed
    /// nothing a caller can observe except that this object is empty.
    ///
    /// WITH `dumps`, a preset whose original dump is found there takes its settings from it: the .exb
    /// is the sound, the dump is the preset. Not kept; needed only while loading.
    bool load(const std::string& exbPath, std::string& error, const DumpLibrary* dumps = nullptr);

    /// How many zones one key may start. Lives here because `computePresetTrims()` has to
    /// estimate exactly what a key starts and `VoiceEngine::kMaxZonesPerNote` is this same
    /// number; two copies of it would drift and the trim would be computed for a stack the
    /// engine never plays.
    static constexpr int kMaxZonesPerNote = 8;

    /// The peak a trimmed preset is aimed at, and the most a trim may lift a quiet one.
    ///
    /// 0.55 and not 1.0 because the estimate is a stack of sample peaks, and a real render beats
    /// it: measured over the corpus the true peak reaches 1.78x the estimate at worst (cubic
    /// interpolation overshoots a resampled peak, the Z-plane models have passband gain, and the
    /// per-block amp modulation lands between the estimate's assumptions). 0.55 x 1.78 = 0.98,
    /// so the whole library fits under full scale with the worst case included rather than the
    /// typical one. The ceiling stops a preset whose first 0.3 s is near-silent -- a reversed
    /// cymbal, a slow pad -- from being lifted 500x into its own noise floor.
    /// `VoiceEngine::kVoiceHeadroom`, mirrored because `VoiceEngine.h` includes this header and
    /// cannot be included back. `PresetLevels.cpp` sees both and static_asserts they agree, so
    /// the two can never drift apart silently.
    static constexpr float kEngineVoiceHeadroom = 0.5f;

    static constexpr float kPresetPeakTarget = 0.55f;
    static constexpr float kPresetTrimCeiling = 4.0f;    ///< +12 dB

    /// The target the MEASURED stage aims at (`calibrateBankLevels`, PresetLevels.h). It can sit
    /// close to full scale because it is dividing by a peak that was actually rendered at full
    /// velocity, not by an estimate of one: 0.90 leaves 0.9 dB for the difference between the
    /// calibration key and a neighbouring one.
    static constexpr float kCalibratedPeakTarget = 0.90f;

    /// True once `calibrateBankLevels()` has replaced the structural trims with measured ones.
    /// Reported so a host can say which it is rather than imply the levels are guesses.
    bool levelsCalibrated() const noexcept { return levelsCalibrated_; }

    /// For PresetLevels.cpp, which is the only thing that moves a preset through its states.
    Preset* presetForCalibration(std::size_t i) noexcept {
        return i < presets_.size() ? &presets_[i] : nullptr;
    }

    /// Writes one preset's trim. Safe while the bank is playing. Bounds-checked, and a non-finite or negative trim is refused
    /// rather than handed to the audio thread.
    void setPresetTrim(std::size_t presetIndex, float trim) noexcept {
        if (presetIndex >= presets_.size()) return;
        if (!(trim > 0.0f) || !(trim < 1.0e6f)) return;
        presets_[presetIndex].trimGain = trim;
    }
    void markLevelsCalibrated() noexcept { levelsCalibrated_ = true; }

    void clear() noexcept;
    bool isLoaded() const noexcept { return loaded_; }

    const std::string& name() const noexcept { return name_; }   ///< the .exb stem
    const std::string& path() const noexcept { return path_; }
    bool hasInfoChunk() const noexcept { return hasInfo_; }
    PoolLayout layout() const noexcept { return layout_; }

    const std::vector<Preset>& presets() const noexcept { return presets_; }
    const std::vector<Layer>& layers() const noexcept { return layers_; }

    /// One compiled `LayerProgram` per entry of `layers()`, same index. Built at LOAD TIME from
    /// the layer's `E5Ev`/`E5LF`/`E5Fl`/`E5Am`/`E5Oc`/`E5Cd` chunks, so the audio thread copies a
    /// POD and never reads the file's own shape. Empty when the preset's parameter chunks could
    /// not be read, in which case the engine falls back to playing the zone with its default
    /// envelope — a bank that parses structurally but not parametrically still plays.
    const std::vector<LayerProgram>& layerPrograms() const noexcept { return layerPrograms_; }

    /// The program for `layers()[i]`, or null when there is none. Bounds-checked: the audio
    /// thread calls this.
    const LayerProgram* layerProgram(std::size_t i) const noexcept {
        return i < layerPrograms_.size() ? &layerPrograms_[i] : nullptr;
    }

    /// Stored cords whose source or destination byte has no established meaning and which are
    /// therefore not routed (see `CordMap.h`). Reported so the plugin can say how much of a bank
    /// is not yet modulating instead of implying that flat is how it sounds.
    std::size_t unresolvedCordCount() const noexcept { return unresolvedCords_; }
    std::size_t routedCordCount() const noexcept { return routedCords_; }
    const std::vector<Zone>& zones() const noexcept { return zones_; }
    const SamplePool& pool() const noexcept { return pool_; }

    /// Sample ids the .exb's TOC declares (E5SL or EXSL entries). This is the bank's
    /// sample census: it counts what the bank says it has, whether or not the backing
    /// file turned up.
    const std::vector<std::uint16_t>& declaredSampleIds() const noexcept { return sampleIds_; }
    std::size_t declaredSampleCount() const noexcept { return sampleIds_.size(); }
    std::size_t resolvedSampleCount() const noexcept { return pool_.size(); }

    const std::vector<DanglingReference>& danglingReferences() const noexcept {
        return dangling_;
    }
    /// Zones whose sampleId is 0 -- the format's "no sample" sentinel, not an error.
    std::size_t silentZoneCount() const noexcept { return silentZones_; }
    /// Number of multisetup (EMS1) entries declared. Not parsed here.
    std::size_t multisetupCount() const noexcept { return multisetups_; }

    /// Human-readable load diagnostics: missing files, dangling ids, disabled loops.
    /// Empty when the bank was complete. Never a reason to refuse to play.
    const std::vector<std::string>& diagnostics() const noexcept { return diagnostics_; }

    /// Convenience for tests and the inspector.
    const Preset* findPreset(std::string_view presetName) const noexcept;
    const SamplePool::Entry* findSampleByName(std::string_view sampleName) const noexcept;

    /// Directory the pool was looked for in.
    static std::string poolDirFor(const std::string& exbPath);
    static std::string stemFor(const std::string& exbPath);

private:
    bool parsePreset(const ByteView& view, const Chunk& chunk, const TocEntry& entry,
                     std::string& error);
    bool parseLayer(const ByteView& view, const Chunk& layerChunk, std::string& error);
    bool parseZoneList(const ByteView& view, std::size_t begin, std::size_t end,
                       std::string& error);

    MappedFile map_;
    SamplePool pool_;
    std::string path_;
    std::string name_;
    bool loaded_{false};
    bool hasInfo_{false};
    PoolLayout layout_{PoolLayout::OnePerFile};

    std::vector<Preset> presets_;
    std::vector<Layer> layers_;
    /// Fills every preset's `trimGain`. Runs at the end of `load()`, on the loader thread: it
    /// walks every sample of the bank once and nothing else ever does, so the audio thread reads
    /// a float that was finished before the bank was ever published.
    void computePresetTrims() noexcept;

    std::vector<LayerProgram> layerPrograms_;   ///< parallel to layers_
    std::size_t unresolvedCords_{0};
    std::size_t routedCords_{0};
    std::vector<Zone> zones_;
    std::vector<std::uint16_t> sampleIds_;  ///< sorted
    std::vector<DanglingReference> dangling_;
    std::vector<std::string> diagnostics_;
    const DumpLibrary* dumps_{nullptr};         ///< valid only inside load()
    std::map<std::string, int> dumpOrigin_;     ///< ditto: which ROMs this bank's presets came from
    std::size_t presetTotal_{0};   ///< presets the file says it has, known before they are read
    std::size_t silentZones_{0};
    std::size_t multisetups_{0};
    SharedCell<bool> levelsCalibrated_{false};
};

}  // namespace proteus
