#include "proteus/PresetEffects.h"

#include <algorithm>
#include <initializer_list>
#include <cstring>

namespace proteus {
namespace {

constexpr float kMasterMix = 0.10f;  // EOS specification: MASTER_FX_A_AMT_0

// Payload offsets in a hardware dump.
constexpr std::size_t kKnobsAtoH = 16, kKnobsItoL = 34, kCords = 48, kKnobsMtoP = 120, kEffects = 166;

/// Patchcord source to knob index, or -1. MidiA/B are 20/21, C..H 32..37, I..P 40..47.
int knobFor(int source) noexcept
{
    if (source == 20 || source == 21) return source - 20;
    if (source >= 32 && source <= 37) return source - 30;
    if (source >= 40 && source <= 47) return source - 32;
    return -1;
}

void addCord(PresetEffects& out, int source, int processor, int bus, float amount) noexcept
{
    if (source == 0 || amount == 0.0f || out.cordCount >= kFxSendCordMax) return;
    out.cord[out.cordCount++] = { static_cast<std::uint8_t>(source), static_cast<std::uint8_t>(processor),
                                  static_cast<std::int8_t>(bus), std::clamp(amount / 100.0f, -1.0f, 1.0f) };
}

void readProcessor(const std::uint8_t* p, PresetEffectProcessor& out, int algorithms, bool isB) noexcept
{
    out.algorithm = p[4] <= algorithms ? p[4] : 0;
    out.param[0] = std::min<int>(p[5], isB ? 127 : 90);
    out.param[1] = std::min<int>(p[6], 127);
    // B's delay is signed: negative values are note lengths.
    out.param[2] = isB ? std::max<int>(static_cast<std::int8_t>(p[7]), -13) : std::min<int>(p[7], 127);
    for (int i = 0; i < kFxBusCount; ++i) out.mix[i] = std::min<int>(p[8 + i], 100);
}

}  // namespace

float PresetEffects::send(int processor, int bus, float modWheel, float pressure, float pitchWheel,
                          const float* liveKnobs) const noexcept
{
    const PresetEffectProcessor& fx = processor == 0 ? a : b;
    const int b4 = std::clamp(bus, 0, kFxBusCount - 1);
    float level = static_cast<float>(fx.mix[b4]) / 100.0f;
    bool patched = false;
    for (int i = 0; i < cordCount; ++i) {
        const FxSendCord& c = cord[i];
        if (c.processor != processor || (c.bus >= 0 && c.bus != b4)) continue;
        patched = true;
        float value = 0.0f;
        if (const int k = knobFor(c.source); k >= 0)
            value = liveKnobs != nullptr && liveKnobs[k] >= 0.0f ? std::min(liveKnobs[k], 1.0f)
                                                                : static_cast<float>(knob[k]) / 127.0f;
        else if (c.source == 16) value = pitchWheel;
        else if (c.source == 17) value = modWheel;
        else if (c.source == 18) value = pressure;
        else if (c.source == 160) value = 1.0f;
        level += value * c.amount;
    }
    // The player's B send starts at 0 and can only add, so a made-up B level could never be turned off.
    if (fx.algorithm == 0 && !patched) level = processor == 0 ? kMasterMix : 0.0f;
    return std::clamp(level, 0.0f, 1.0f);
}

EffectsSettings effectsSettings(const PresetEffects& preset, const EffectsSettings& master) noexcept
{
    EffectsSettings s = master;
    if (preset.a.algorithm != 0) {
        s.algorithmA = preset.a.algorithm;
        s.decay = preset.a.param[0];
        s.hfDamp = preset.a.param[1];
        s.bToA = preset.a.param[2];
    }
    if (preset.b.algorithm != 0) {
        s.algorithmB = preset.b.algorithm;
        s.feedback = preset.b.param[0];
        s.lfoRate = preset.b.param[1];
        s.delay = preset.b.param[2];
    }
    return s;
}

bool readPresetEffects(const ByteView& view, const Chunk& e5p1, PresetEffects& out) noexcept
{
    out = PresetEffects{};
    PresetEffects found{};

    ChunkWalker preset(view, e5p1.body(), e5p1.end());
    Chunk c{};
    while (preset.next(c)) {
        if (c.tag == makeFourCC('E', '5', 'I', 'C')) {
            if (c.size < 20) continue;
            if (const std::uint8_t* p = view.pointer(c.payload() + 4, 16))
                for (int i = 0; i < 16; ++i) found.knob[i] = p[i] <= 127 ? p[i] : 0;  // 255: unset
            continue;
        }
        FourCC type = 0;
        if (c.tag != tags::LIST || !ChunkWalker::listType(view, c, type)) continue;
        const bool effects = type == makeFourCC('A', 'E', 'L', ' ');
        if (!effects && type != makeFourCC('C', 'r', 'd', 'L')) continue;

        ChunkWalker list(view, ChunkWalker::listChildrenBegin(c), c.end());
        Chunk child{};
        int index = 0;
        while (list.next(child)) {
            if (effects && child.tag == makeFourCC('E', '5', 'E', '1') && child.size >= 12) {
                if (const std::uint8_t* p = view.pointer(child.payload(), 12)) {
                    if (index == 0) readProcessor(p, found.a, kFxAlgorithmCountA, false);
                    if (index == 1) readProcessor(p, found.b, kFxAlgorithmCountB, true);
                }
                ++index;
            } else if (!effects && child.tag == makeFourCC('E', '5', 'C', 'd') && child.size >= 10) {
                std::uint8_t source = 0, destination = 0;
                std::uint32_t bits = 0;
                if (!view.readU8(child.payload() + 4, source) || !view.readU8(child.payload() + 5, destination)
                    || !view.readBE32(child.payload() + 6, bits))
                    continue;
                if (destination != 69 && destination != 70) continue;
                float amount = 0.0f;
                std::memcpy(&amount, &bits, sizeof amount);
                if (!(amount >= -100.0f && amount <= 100.0f)) continue;  // rejects NaN too
                addCord(found, source, destination - 69, -1, amount);
            }
        }
        if (!list.landedExactly()) return false;
    }
    if (!preset.landedExactly()) return false;
    out = found;
    return true;
}

bool readPresetEffects(const sysex::PresetRecord& record, PresetEffects& out) noexcept
{
    out = PresetEffects{};
    const std::uint8_t* p = record.payload;
    auto word = [p](std::size_t at) { return static_cast<int>(sysex::read14signed(p + at)); };

    const int algorithmA = word(kEffects), algorithmB = word(kEffects + 14);
    if (algorithmA < 0 || algorithmA > kFxAlgorithmCountA || algorithmB < 0 || algorithmB > kFxAlgorithmCountB)
        return false;

    // The specification's order: A's seven, B's seven, then A Sub3 and B Sub3.
    PresetEffectProcessor* fx[2] = { &out.a, &out.b };
    for (int n = 0; n < 2; ++n) {
        const std::size_t base = kEffects + static_cast<std::size_t>(n) * 14;
        fx[n]->algorithm = word(base);
        for (int i = 0; i < 3; ++i) fx[n]->param[i] = word(base + 2 + 2 * static_cast<std::size_t>(i));
        for (int i = 0; i < 3; ++i) fx[n]->mix[i] = std::clamp(word(base + 8 + 2 * static_cast<std::size_t>(i)), 0, 100);
        fx[n]->mix[3] = std::clamp(word(kEffects + 28 + 2 * static_cast<std::size_t>(n)), 0, 100);
    }

    // Knob words: A..H, then keyboard tuning, then I..L. M..P (ids 967..970) follow the cords.
    for (int i = 0; i < 8; ++i) out.knob[i] = std::clamp(word(kKnobsAtoH + 2 * static_cast<std::size_t>(i)), 0, 127);
    for (int i = 0; i < 4; ++i) out.knob[8 + i] = std::clamp(word(kKnobsItoL + 2 * static_cast<std::size_t>(i)), 0, 127);
    for (int i = 0; i < 4; ++i) out.knob[12 + i] = std::clamp(word(kKnobsMtoP + 2 * static_cast<std::size_t>(i)), 0, 127);

    for (int i = 0; i < 12; ++i) {
        const std::size_t at = kCords + 6 * static_cast<std::size_t>(i);
        const int source = word(at), destination = word(at + 2), amount = word(at + 4);
        if (source < 0 || source > 255 || destination < 1 || destination > 8) continue;
        addCord(out, source, (destination - 1) / 4, (destination - 1) % 4,
                static_cast<float>(std::clamp(amount, -100, 100)));
    }
    return true;
}

void approximateEffects(PresetEffects& fx, std::string_view category, std::string_view name) noexcept
{
    if (fx.a.algorithm != 0) return;

    // The three-letter tag in front of most names, and the first three letters of the category word.
    char tag[2][4] = {};
    const auto lower3 = [](std::string_view from, char* to) {
        for (std::size_t i = 0; i < 3 && i < from.size(); ++i)
            to[i] = static_cast<char>(from[i] >= 'A' && from[i] <= 'Z' ? from[i] + 32 : from[i]);
    };
    if (name.size() > 3 && name[3] == ':') lower3(name, tag[0]);
    lower3(category, tag[1]);
    const auto is = [&](std::initializer_list<const char*> tags) {
        for (const char* t : tags)
            if (std::strcmp(tag[0], t) == 0 || (tag[0][0] == '\0' && std::strcmp(tag[1], t) == 0)) return true;
        return false;
    };

    // Algorithm, decay 0..90, HF damping 0..127, and the send a preset with no send cord gets.
    struct Room { int algorithm, decay, damp, percent; };
    Room r{ 14, 54, 64, 10 };                                                         // Warm Room, the Master
    if (is({ "kit", "prc", "dru", "per", "hit", "bts", "bpm", "bea", "lnk", "drm", "clp", "han", "tun" })) r = { 1, 36, 70, 7 };    // Room 1
    else if (is({ "bas", "sub", "sbs" }))                                                    r = { 1, 30, 90, 3 };
    else if (is({ "pad", "str", "vox", "voi", "cho", "orc", "sfx", "fx ", "amb", "win", "wnd", "brs", "bra", "air", "swp" }))
        r = { 18, 60, 60, 16 };                                                                         // Warm Hall
    else if (is({ "led", "lea", "syn", "arp", "pno", "pia", "key", "kbd", "org", "gtr", "gui", "bel", "mal", "epo", "apo", "plk", "git", "ele" }))
        r = { 14, 56, 60, 12 };

    bool patched = false;
    for (int i = 0; i < fx.cordCount; ++i) patched = patched || fx.cord[i].processor == 0;
    fx.a.algorithm = r.algorithm;
    fx.a.param[0]  = r.decay;
    fx.a.param[1]  = r.damp;
    fx.a.param[2]  = 0;
    for (int& mix : fx.a.mix) mix = patched ? 0 : r.percent;
}

}  // namespace proteus
