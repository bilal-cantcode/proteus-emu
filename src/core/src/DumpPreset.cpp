#include "proteus/DumpPreset.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <span>

#include "proteus/LayerProgram.h"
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
    w.p += 2 * kEffectsWords;                  // read by PresetEffects, from the same record
    if (!readPresetEffects(record, out.effects)) return false;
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
        constexpr int kRandom = static_cast<int>(LfoShape::Random);
        o.shapeIndex  = static_cast<std::uint8_t>(f.shape < 0 || f.shape >= kRandom ? kRandom : f.shape);
        o.variation01 = static_cast<float>(std::clamp<int>(f.variation, 0, 100)) / 100.0f;
        o.keySync     = f.freeRun == 0;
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

    if (d.bendRange >= 0) e.pitchBendUpSemis = e.pitchBendDownSemis = static_cast<float>(std::min<int>(d.bendRange, 24));
    else                  e.pitchBendUpSemis = e.pitchBendDownSemis = -1.0f;
    OscillatorParams& osc     = e.oscillator;
    osc.glideSecondsPerOctave = glideSecondsFromRate(static_cast<float>(d.glideRate));
    osc.unknownEnum8a         = static_cast<std::uint8_t>(std::clamp<int>(d.glideCurve, 0, 8));
    osc.unknownEnum8b         = static_cast<std::uint8_t>(std::clamp<int>(d.solo, 0, 8));
    osc.startOffset01         = static_cast<float>(std::clamp<int>(d.startOffset, 0, 127)) / 127.0f;
    osc.nonTranspose          = d.nonTranspose != 0;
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
                                     const std::vector<LayerParams>& layers,
                                     const std::map<std::string, int>& origin) const {
    const auto weight = [&](const DumpPreset& d) {
        const auto it = origin.find(d.rom);
        return it == origin.end() ? 0 : it->second;
    };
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
        const int mine = weight(d), theirs = best.preset != nullptr ? weight(*best.preset) : -1;
        if (m.agreement > best.agreement
            || (m.agreement == best.agreement && (mine > theirs || (mine == theirs && it->second < bestIndex)))) {
            bestIndex = it->second;
            best = std::move(m);
        }
    }
    if (best.agreement < kMinAgreement) return {};
    return best;
}

std::map<std::string, int> DumpLibrary::originOf(const std::vector<std::string>& names) const {
    std::map<std::string, int> count;
    for (const std::string& name : names) {
        const auto [from, to] = byName_.equal_range(nameKey(name));
        for (auto it = from; it != to; ++it) ++count[presets_[it->second].rom];
    }
    return count;
}

}  // namespace proteus
