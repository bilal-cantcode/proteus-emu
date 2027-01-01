// DumpPreset.h — a preset exactly as the hardware dumps it, every setting decoded.
//
// WHY THIS EXISTS. An .exb holds the samples and a converted copy of each preset. The .syx dump is the
// preset itself, as the instrument sends it. Choosing a preset should load all of that preset's own
// settings, so where a dump exists it is the source and the .exb supplies the sound.
//
// THE LAYOUT IS E-MU'S, from the "Proteus Family MIDI SysEx Specification" (Preset Dump Format): every
// parameter as a 14-bit word in order of its parameter id, with the counts given in the dump's own
// header. Each data packet ENDS IN A CHECKSUM byte. Older notes in this repository read those
// checksums as data, which shifts everything after each packet by one byte.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "proteus/PresetEffects.h"
#include "proteus/Sysex.h"

namespace proteus {

struct LayerParams;

struct DumpCord { std::int16_t source{0}, dest{0}, amount{0}; };

/// One layer, in the specification's own order and units.
struct DumpLayer {
    std::int16_t instrument{0}, volumeDb{0}, pan{0}, submix{0};
    std::int16_t keyLow{0}, keyLowFade{0}, keyHigh{127}, keyHighFade{0};
    std::int16_t velLow{0}, velLowFade{0}, velHigh{127}, velHighFade{0};
    std::int16_t rtLow{0}, rtLowFade{0}, rtHigh{127}, rtHighFade{0};
    std::int16_t coarseTune{0}, fineTune64{0};
    std::int16_t doubleDetune{0}, doubleDetuneWidth{0};
    std::int16_t transpose{0}, nonTranspose{0}, bendRange{-1};
    std::int16_t glideRate{0}, glideCurve{0};
    std::int16_t loop{1}, startDelay{0}, startOffset{0};
    std::int16_t solo{0}, assignGroup{0}, instrumentRom{0};
    std::int16_t filterType{127}, filterFreq{255}, filterQ{0};
    struct Lfo { std::int16_t rate{0}, shape{0}, delay{0}, variation{0}, freeRun{0}; } lfo[2];
    /// Stages in playing order A1, A2, D1, D2, R1, R2; the dump stores A1, D1, R1, A2, D2, R2.
    struct Env { std::int16_t mode{1}, rate[6]{}, level[6]{}, repeat{0}; } env[3];
    DumpCord cord[24];
};

struct DumpLink { std::int16_t preset{-1}, volumeDb{0}, pan{0}, transpose{0}, delay{0},
                               keyLow{0}, keyHigh{127}, velLow{0}, velHigh{127}, rom{0}; };

struct DumpPreset {
    std::string  name;             ///< sixteen characters, trailing spaces removed
    std::string  rom;              ///< the folder the dump came from, e.g. "VROM"
    std::int16_t controller[16]{}; ///< A..P, -1 == use the current value
    std::int16_t keyboardTuning{0}, tempoOffset{2};
    DumpCord     cord[12];
    std::int16_t arp[19]{};
    PresetEffects effects{};
    DumpLink     link[2];
    DumpLayer    layer[4];
};

/// Decodes one dump. False when a packet fails its checksum or the header's counts are not the ones
/// this layout is for; nothing is half-filled.
[[nodiscard]] bool readDumpPreset(const sysex::PresetRecord& record, DumpPreset& out);

/// Writes a dump layer's settings over a layer read from the .exb.
///
/// Everything the sound is PROGRAMMED with: filter, envelopes, LFOs, cords, glide, bend range and the
/// real-time window. NOT volume, pan, tuning or key and velocity windows: the converter folds the
/// instrument's own per-zone values into those, and a kit's single dump layer becomes dozens of .exb
/// layers that differ only there. Overwriting them would put every drum at one level on every key.
void applyDumpLayer(const DumpLayer& from, LayerParams& to) noexcept;

/// Every dump under a folder, found by preset name and confirmed by content.
class DumpLibrary {
public:
    /// Reads every preset dump under `root`. File IO and allocation: loader thread only.
    std::size_t scan(const std::string& root);
    [[nodiscard]] std::size_t size() const noexcept { return presets_.size(); }

    struct Match {
        const DumpPreset* preset{nullptr};
        /// For each .exb layer, the dump layer it was converted from, or -1.
        std::vector<int>  layerFor;
        /// Share of the .exb's layers whose filter type, cutoff and Q agree with a dump layer.
        float             agreement{0.0f};
    };
    /// A NAME IS NOT ENOUGH. ROM revisions reuse names for different sounds, so a dump counts only
    /// when at least three quarters of the layers carry the same filter settings.
    /// Two ROMs can hold the same preset or reuse its name; equal matches go to the ROM with the
    /// higher count in `origin`.
    [[nodiscard]] Match find(std::string_view presetName, const std::vector<LayerParams>& layers,
                             const std::map<std::string, int>& origin = {}) const;

    /// How many of these preset names each ROM's dumps hold: where a bank came from.
    [[nodiscard]] std::map<std::string, int> originOf(const std::vector<std::string>& names) const;

    static constexpr float kMinAgreement = 0.75f;

private:
    std::vector<DumpPreset> presets_;
    std::unordered_multimap<std::string, std::size_t> byName_;
};

}  // namespace proteus
