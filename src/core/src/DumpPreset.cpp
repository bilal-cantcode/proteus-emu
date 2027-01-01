#include "proteus/DumpPreset.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <span>

#include "proteus/Lfo.h"
#include "proteus/PresetParams.h"

namespace proteus {
namespace {

// Word counts, in the order the dump's header states them and the data holds them.
constexpr int kNameBytes    = 16;
constexpr int kGeneralWords = 56;
constexpr int kArpWords     = 19;
constexpr int kEffectsWords = 16;
constexpr int kLinkWords    = 20;
constexpr int kLayers       = 4;
constexpr int kLayerWords[] = { 31, 3, 10, 42, 72 };   // general, filter, LFOs, envelopes, cords
constexpr int kWordsPerLayer = 31 + 3 + 10 + 42 + 72;
constexpr int kPackets      = 7;
constexpr std::size_t kDataBytes =
    kNameBytes + 2 * (kGeneralWords + kArpWords + kEffectsWords + kLinkWords + kLayers * kWordsPerLayer);
static_assert(kDataBytes == 1502, "what every dump's header says it holds");
// The packets' payloads as `parsePreset` keeps them: the data plus one checksum byte per packet.
static_assert(kDataBytes + kPackets == sysex::kPresetPayloadBytes);
constexpr std::size_t kFullPacket = 243;               // 242 data bytes and a checksum

/// Reads consecutive signed 14-bit words.
struct Words {
    const std::uint8_t* p;
    std::int16_t next() noexcept {
        const std::int16_t v = sysex::read14signed(p);
        p += 2;
        return v;
    }
    template <typename... T> void into(T&... out) noexcept { ((out = next()), ...); }
};

std::string nameKey(std::string_view name) {
    // The converter drops the "bas:" style prefix on some ROMs, and pads or respaces names on others.
    if (name.size() > 4 && name[3] == ':') name.remove_prefix(4);
    std::string key;
    for (const char c : name)
        if (std::isalnum(static_cast<unsigned char>(c)))
            key += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return key;
}

bool sameFilter(const DumpLayer& d, const LayerParams& e) noexcept {
    return d.filterType == e.filter.typeCode
        && std::abs(static_cast<float>(d.filterFreq) - e.filter.frequency01 * 255.0f) <= 1.01f
        && std::abs(static_cast<float>(d.filterQ) - e.filter.q01 * 127.0f) <= 1.01f;
}

}  // namespace

bool readDumpPreset(const sysex::PresetRecord& record, DumpPreset& out) {
    out = DumpPreset{};

    const std::uint8_t* h = record.headerPayload;
    const int expected[] = { kGeneralWords, kArpWords, kEffectsWords, kLinkWords, kLayers,
                             kLayerWords[0], kLayerWords[1], kLayerWords[2], kLayerWords[3],
                             kLayerWords[4] };
    if (sysex::read14(h) != kDataBytes) return false;
    for (int i = 0; i < 10; ++i)
        if (sysex::read14(h + 4 + 2 * i) != expected[i]) return false;

    std::array<std::uint8_t, kDataBytes> data{};
    std::size_t at = 0, written = 0;
    while (at < sysex::kPresetPayloadBytes) {
        const std::size_t n = std::min(kFullPacket, sysex::kPresetPayloadBytes - at);
        unsigned sum = 0;
        for (std::size_t i = 0; i + 1 < n; ++i) {
            sum += record.payload[at + i];
            data[written++] = record.payload[at + i];
        }
        if (((~sum) & 0x7Fu) != record.payload[at + n - 1]) return false;
        at += n;
    }

    out.name.assign(reinterpret_cast<const char*>(data.data()), kNameBytes);
    while (!out.name.empty() && out.name.back() == ' ') out.name.pop_back();

    Words w{ data.data() + kNameBytes };
    for (int k = 0; k < 8; ++k) out.controller[k] = w.next();
    out.keyboardTuning = w.next();
    for (int k = 8; k < 12; ++k) out.controller[k] = w.next();
    std::int16_t riff = 0, riffRom = 0;
    w.into(riff, riffRom, out.tempoOffset);
    for (auto& c : out.cord) w.into(c.source, c.dest, c.amount);
    for (int k = 12; k < 16; ++k) out.controller[k] = w.next();
    for (auto& v : out.arp) v = w.next();
    for (auto& v : out.effects) v = w.next();
    for (auto& l : out.link)
        w.into(l.preset, l.volumeDb, l.pan, l.transpose, l.delay, l.keyLow, l.keyHigh, l.velLow, l.velHigh);
    w.into(out.link[0].rom, out.link[1].rom);

    for (auto& l : out.layer) {
        w.into(l.instrument, l.volumeDb, l.pan, l.submix, l.keyLow, l.keyLowFade, l.keyHigh,
               l.keyHighFade, l.velLow, l.velLowFade, l.velHigh, l.velHighFade, l.rtLow, l.rtLowFade,
               l.rtHigh, l.rtHighFade, l.coarseTune, l.fineTune64, l.doubleDetune, l.doubleDetuneWidth,
               l.transpose, l.nonTranspose, l.bendRange, l.glideRate, l.glideCurve, l.loop, l.startDelay,
               l.startOffset, l.solo, l.assignGroup, l.instrumentRom);
        w.into(l.filterType, l.filterFreq, l.filterQ);
        for (auto& f : l.lfo) w.into(f.rate, f.shape, f.delay, f.variation, f.freeRun);
        static constexpr int kStage[6] = { 0, 2, 4, 1, 3, 5 };   // A1 D1 R1 A2 D2 R2
        for (auto& e : l.env) {
            e.mode = w.next();
            for (const int s : kStage) w.into(e.rate[s], e.level[s]);
        }
        for (auto& e : l.env) e.repeat = w.next();
        for (auto& c : l.cord) w.into(c.source, c.dest, c.amount);
    }
    return true;
}

float glideSecondsPerOctave(int rate) noexcept {
    // cnv_glide_rate: msec = (units1 * 1000 + units2 * 10) / 5
    static constexpr std::uint8_t u1[128] = {
        0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
        0,0,0,0,0,0,0,0, 1,1,1,1,1,1,1,1, 1,1,1,1,2,2,2,2, 2,2,2,3,3,3,3,3, 4,4,4,4,5,5,5,5,
        6,6,7,7,7,8,8,9, 9,10,11,11,12,13,13,14, 15,16,17,18,19,20,22,23, 24,26,28,30,32,34,36,38,
        41,44,47,51,55,59,64,70, 76,83,91,100,112,125,142,163 };
    static constexpr std::uint8_t u2[128] = {
        0,1,2,3,4,5,6,7, 8,9,10,11,12,13,14,15, 16,17,18,19,20,21,22,23, 25,26,28,29,32,34,36,38,
        41,43,46,49,52,55,58,62, 65,70,74,79,83,88,93,98, 4,10,17,24,31,39,47,56, 65,74,84,95,6,18,31,44,
        59,73,89,6,23,42,62,82, 4,28,52,78,5,34,64,97, 32,67,6,46,90,35,83,34, 87,45,6,70,38,11,88,70,
        56,49,48,53,65,85,13,50, 97,54,24,6,2,15,44,93, 64,60,84,41,34,70,56,3, 22,28,40,87,9,65,36,69 };
    const int i = std::clamp(rate, 0, 127);
    return static_cast<float>(u1[i] * 1000 + u2[i] * 10) / 5.0f / 1000.0f;
}

void applyDumpLayer(const DumpLayer& d, LayerParams& e) noexcept {
    e.filter.typeCode    = static_cast<std::uint8_t>(std::clamp<int>(d.filterType, 0, 255));
    e.filter.frequency01 = static_cast<float>(std::clamp<int>(d.filterFreq, 0, 255)) / 255.0f;
    e.filter.q01         = static_cast<float>(std::clamp<int>(d.filterQ, 0, 127)) / 127.0f;

    for (int i = 0; i < 2; ++i) {
        const auto& f = d.lfo[i];
        LfoParams& o  = e.lfo[i];
        o.rateIsTempoBased = f.rate < 0;
        if (f.rate < 0)
            o.rateTempoDivision = static_cast<std::uint8_t>(std::min(-f.rate, 25));   // 1/32 .. 8/1
        else
            o.rateHz = lfoRateFromIndex(static_cast<float>(std::min<int>(f.rate, 127)));
        o.shapeIndex = static_cast<std::uint8_t>(f.shape < 0 ? 255 : f.shape);
        o.keySync    = f.freeRun == 0;
        // Delay is left as the .exb has it, in seconds: the specification prints no table for it.
    }

    for (int s = 0; s < 3; ++s) {
        EnvelopeParams& o = e.envelope[s];
        // "Factory" volume envelope: the preset asks for the INSTRUMENT'S own, which the dump does not
        // hold and the converted layer does.
        if (s == 0 && d.env[0].mode == 0) continue;
        o.repeat = d.env[s].repeat != 0;
        for (int k = 0; k < 6; ++k) {
            o.stage[k].rate01   = static_cast<float>(std::clamp<int>(d.env[s].rate[k], 0, 127)) / 127.0f;
            o.stage[k].levelPct = static_cast<float>(std::clamp<int>(d.env[s].level[k], -100, 100));
        }
    }

    for (int i = 0; i < 24; ++i)
        e.cord[i] = CordParams{ static_cast<std::uint8_t>(d.cord[i].source & 0xFF),
                                static_cast<std::uint8_t>(d.cord[i].dest & 0xFF),
                                static_cast<float>(std::clamp<int>(d.cord[i].amount, -100, 100)) };

    if (d.bendRange >= 0) e.pitchBendUpSemis = e.pitchBendDownSemis = d.bendRange;
    else                  e.pitchBendUpSemis = e.pitchBendDownSemis = -1.0f;
    e.oscillator.glideSecondsPerOctave = glideSecondsPerOctave(d.glideRate);
    e.realtimeWindow = ParamWindow{ static_cast<std::uint8_t>(d.rtLow), static_cast<std::uint8_t>(d.rtLowFade),
                                    static_cast<std::uint8_t>(d.rtHighFade), static_cast<std::uint8_t>(d.rtHigh) };
}

std::size_t DumpLibrary::scan(const std::string& root) {
    presets_.clear();
    byName_.clear();
    namespace fs = std::filesystem;
    std::error_code ec;
    for (fs::recursive_directory_iterator it{ root, fs::directory_options::skip_permission_denied, ec }, end;
         !ec && it != end; it.increment(ec)) {
        std::error_code fe;
        if (!it->is_regular_file(fe) || it->file_size(fe) != sysex::kPresetFileSize) continue;
        std::array<std::uint8_t, sysex::kPresetFileSize> bytes{};
        std::ifstream in(it->path(), std::ios::binary);
        if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) continue;
        sysex::PresetRecord record{};
        DumpPreset p;
        if (sysex::parsePreset(bytes, record) != sysex::Status::Ok || !readDumpPreset(record, p)) continue;
        p.rom = it->path().parent_path().parent_path().filename().string();
        presets_.push_back(std::move(p));
    }
    // File order differs between systems; a tie between two dumps must not.
    std::sort(presets_.begin(), presets_.end(), [](const DumpPreset& a, const DumpPreset& b) {
        return a.rom != b.rom ? a.rom < b.rom : a.name < b.name;
    });
    for (std::size_t i = 0; i < presets_.size(); ++i) byName_.emplace(nameKey(presets_[i].name), i);
    return presets_.size();
}

DumpLibrary::Match DumpLibrary::find(std::string_view presetName,
                                     const std::vector<LayerParams>& layers) const {
    Match best;
    if (layers.empty()) return best;
    std::size_t bestIndex = presets_.size();
    const auto [from, to] = byName_.equal_range(nameKey(presetName));
    for (auto it = from; it != to; ++it) {
        const DumpPreset& d = presets_[it->second];
        Match m;
        m.preset = &d;
        int agreed = 0;
        for (std::size_t i = 0; i < layers.size(); ++i) {
            int found = -1;
            // The same position first: two dump layers often share a filter and differ elsewhere.
            if (i < 4 && layers.size() <= 4 && sameFilter(d.layer[i], layers[i])) found = static_cast<int>(i);
            float closest = 1.0e9f;
            if (found < 0)
                for (int k = 0; k < 4; ++k)
                    if (sameFilter(d.layer[k], layers[i])) {
                        const float off = std::abs(d.layer[k].volumeDb - layers[i].amp.volumeDb)
                                        + 0.1f * static_cast<float>(std::abs(d.layer[k].pan - layers[i].amp.pan));
                        if (off < closest) { closest = off; found = k; }
                    }
            m.layerFor.push_back(found);
            agreed += found >= 0;
        }
        m.agreement = static_cast<float>(agreed) / static_cast<float>(layers.size());
        if (m.agreement > best.agreement || (m.agreement == best.agreement && it->second < bestIndex)) {
            bestIndex = it->second;
            best = std::move(m);
        }
    }
    if (best.agreement < kMinAgreement) return {};
    return best;
}

}  // namespace proteus
