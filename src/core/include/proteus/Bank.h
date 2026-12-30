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
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "proteus/Chunk.h"
#include "proteus/LayerProgram.h"
#include "proteus/SamplePool.h"

namespace proteus {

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
    bool load(const std::string& exbPath, std::string& error);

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
    std::vector<LayerProgram> layerPrograms_;   ///< parallel to layers_
    std::size_t unresolvedCords_{0};
    std::size_t routedCords_{0};
    std::vector<Zone> zones_;
    std::vector<std::uint16_t> sampleIds_;  ///< sorted
    std::vector<DanglingReference> dangling_;
    std::vector<std::string> diagnostics_;
    std::size_t silentZones_{0};
    std::size_t multisetups_{0};
};

}  // namespace proteus
