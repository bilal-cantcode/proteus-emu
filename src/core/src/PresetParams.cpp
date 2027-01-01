#include "proteus/PresetParams.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace proteus {
namespace {

// ---------------------------------------------------------------------------------
// Primitive reads.
//
// The container is big-endian throughout (Chunk.h), and so are the float32 parameters:
// a float is just the four bytes of its IEEE-754 bit pattern in that order. memcpy is
// the only way to reinterpret them without undefined behaviour, and every compiler we
// target folds it away.
// ---------------------------------------------------------------------------------

bool readBEFloat(const ByteView& v, std::size_t offset, float& out) noexcept
{
    std::uint32_t bits = 0;
    if (!v.readBE32(offset, bits)) return false;
    static_assert(sizeof(float) == sizeof(std::uint32_t));
    std::memcpy(&out, &bits, sizeof(out));
    return true;
}

bool readI8(const ByteView& v, std::size_t offset, std::int8_t& out) noexcept
{
    std::uint8_t raw = 0;
    if (!v.readU8(offset, raw)) return false;
    out = static_cast<std::int8_t>(raw);
    return true;
}

/// A float field that must land inside [lo, hi]. A corrupt or absent field, a NaN, an
/// infinity or an out-of-range value all become `fallback` -- never a value a voice
/// could divide by or index with. `clamped` records that something was wrong so the
/// caller can report it without the parser deciding how.
float readBounded(const ByteView& v, std::size_t offset, float lo, float hi,
                  float fallback, bool& clamped) noexcept
{
    float f = 0.0f;
    if (!readBEFloat(v, offset, f) || !std::isfinite(f)) { clamped = true; return fallback; }
    if (f < lo || f > hi) { clamped = true; return std::clamp(f, lo, hi); }
    return f;
}

std::uint8_t readU8Or(const ByteView& v, std::size_t offset, std::uint8_t fallback) noexcept
{
    std::uint8_t raw = fallback;
    return v.readU8(offset, raw) ? raw : fallback;
}

/// Collects the children of a chunk into `out`, up to `max`. Returns the number found,
/// or SIZE_MAX if the stream is malformed -- which is the only thing in this file that
/// is allowed to fail a load.
constexpr std::size_t kWalkFailed = static_cast<std::size_t>(-1);

std::size_t collect(const ByteView& view, std::size_t begin, std::size_t end,
                    Chunk* out, std::size_t max) noexcept
{
    ChunkWalker w(view, begin, end);
    Chunk c{};
    std::size_t n = 0;
    while (w.next(c)) {
        if (n < max) out[n] = c;
        ++n;
    }
    if (!w.landedExactly()) return kWalkFailed;
    return n;
}

void note(std::vector<std::string>& diag, const char* what)
{
    // Bounded: a pathological file must not turn one preset into a megabyte of strings.
    if (diag.size() < 32) diag.emplace_back(what);
}

// ---------------------------------------------------------------------------------
// Leaf decoders. Each takes the chunk's payload() base, which on these leaves is the
// be32 version word; the fields follow it.
//
// Offsets are quoted from docs/12-preset-parameters.md and are the same numbers the
// tests assert, so a change here fails loudly rather than drifting.
// ---------------------------------------------------------------------------------

void decodeWindow(const ByteView& v, const Chunk& c, ParamWindow& out) noexcept
{
    const std::size_t p = c.payload();
    out.low      = readU8Or(v, p + 4, 0);
    out.lowFade  = readU8Or(v, p + 5, 0);
    out.highFade = readU8Or(v, p + 6, 0);
    out.high     = readU8Or(v, p + 7, 127);
}

void decodeEnvelope(const ByteView& v, const Chunk& c, EnvelopeParams& out,
                    bool volumeSlot, std::vector<std::string>& diag)
{
    const std::size_t p = c.payload();
    if (c.size < 64) { note(diag, "E5Ev shorter than 64 bytes; envelope left at default"); return; }

    const std::uint8_t modeByte = readU8Or(v, p + 8, 1);
    out.mode   = (modeByte == 2) ? EnvelopeMode::TempoBased : EnvelopeMode::TimeBased;
    if (modeByte != 1 && modeByte != 2) note(diag, "E5Ev mode byte outside {1,2}");
    out.repeat = readU8Or(v, p + 9, 0) != 0;

    for (std::size_t s = 0; s < 6; ++s) {
        const std::size_t base = p + 10 + 9 * s;
        bool clamped = false;
        out.stage[s].rate01 = readBounded(v, base, 0.0f, 1.0f, 0.0f, clamped);
        // Volume-envelope levels are positive-only on the hardware. Clamping rather
        // than trusting the file is deliberate: a negative amp level would invert the
        // layer, which is audible and wrong, and the corpus has none.
        const float levelLo = volumeSlot ? 0.0f : -100.0f;
        out.stage[s].levelPct = readBounded(v, base + 4, levelLo, 100.0f, 0.0f, clamped);
        out.stage[s].reserved = readU8Or(v, base + 8, 0);
        if (clamped) note(diag, "E5Ev stage value out of range; clamped");
    }
}

void decodeLfo(const ByteView& v, const Chunk& c, LfoParams& out,
               std::vector<std::string>& diag)
{
    const std::size_t p = c.payload();
    if (c.size < 22) { note(diag, "E5LF shorter than 22 bytes; LFO left at default"); return; }

    bool clamped = false;
    out.delaySeconds = readBounded(v, p + 4,  0.0f, 64.0f,  0.0f,    clamped);
    // Rate is never zero in the corpus and a zero-rate LFO is a silent modulator, so a
    // zero or absent rate falls back to the hardware default rather than to 0 Hz.
    out.rateHz       = readBounded(v, p + 8,  0.0f, 32.0f,  4.0815f, clamped);
    if (out.rateHz <= 0.0f) { out.rateHz = 4.0815f; clamped = true; }

    const std::uint8_t division = readU8Or(v, p + 12, 0);
    out.rateTempoDivision = (division <= kLfoTempoDivisionCount) ? division : 0;

    const std::uint8_t shape = readU8Or(v, p + 13, 0);
    constexpr auto kRandom = static_cast<std::uint8_t>(LfoShape::Random);
    if (shape < kRandom)                     out.shapeIndex = shape;
    else if (shape == kLfoShapeStoredRandom) out.shapeIndex = kRandom;
    else { out.shapeIndex = 0; note(diag, "E5LF shape index out of range; defaulted"); }

    // Written as the percentage over 16, so 100% is 6.25. 86 of 208,658 records go past it.
    out.variation01 = readBounded(v, p + 14, 0.0f, 6.25f, 0.0f, clamped) / 6.25f;
    out.keySync     = readU8Or(v, p + 18, 0) == 0;
    out.rateIsTempoBased   = readU8Or(v, p + 19, 0) != 0;
    const std::uint8_t dd  = readU8Or(v, p + 20, 0);
    out.delayTempoDivision = (dd <= kLfoTempoDivisionCount) ? dd : 0;

    if (clamped) note(diag, "E5LF value out of range; clamped");
}

void decodeFilter(const ByteView& v, const Chunk& c, FilterParams& out,
                  std::vector<std::string>& diag)
{
    const std::size_t p = c.payload();
    if (c.size < 13) { note(diag, "E5Fl shorter than 13 bytes; filter left bypassed"); return; }
    out.typeCode = readU8Or(v, p + 4, FilterParams::kFilterBypassCode);
    bool clamped = false;
    // Default is wide open, not closed: an unreadable filter must not silence a layer.
    out.frequency01 = readBounded(v, p + 5, 0.0f, 1.0f, 1.0f, clamped);
    out.q01         = readBounded(v, p + 9, 0.0f, 1.0f, 0.0f, clamped);
    if (clamped) note(diag, "E5Fl frequency or Q out of range; clamped");
}

void decodeAmp(const ByteView& v, const Chunk& c, AmpParams& out,
               std::vector<std::string>& diag)
{
    const std::size_t p = c.payload();
    if (c.size < 12) { note(diag, "E5Am shorter than 12 bytes; amp left at default"); return; }
    bool clamped = false;
    out.volumeDb = readBounded(v, p + 4, -96.0f, 10.0f, 0.0f, clamped);
    std::int8_t pan = 0;
    if (readI8(v, p + 8, pan)) {
        if (pan < -64) { pan = -64; clamped = true; }
        out.pan = pan;
    }
    out.unknownMode = readU8Or(v, p + 9, 0);
    if (clamped) note(diag, "E5Am volume or pan out of range; clamped");
}

void decodeOscillator(const ByteView& v, const Chunk& c, OscillatorParams& out,
                      std::vector<std::string>& diag)
{
    const std::size_t p = c.payload();
    if (c.size < 40) { note(diag, "E5Oc shorter than 40 bytes; oscillator left at default"); return; }

    std::uint32_t version = 0;
    v.readBE32(p, version);
    out.version = version;

    std::int8_t t = 0;
    if (readI8(v, p + 14, t)) out.transposeSemis  = std::clamp<std::int8_t>(t, -36, 36);
    if (readI8(v, p + 15, t)) out.coarseTuneSemis = std::clamp<std::int8_t>(t, -36, 36);

    bool clamped = false;
    out.fineTuneCents         = readBounded(v, p + 16, -100.0f, 100.0f, 0.0f, clamped);
    out.glideSecondsPerOctave = readBounded(v, p + 20,    0.0f,  64.0f, 0.0f, clamped);
    out.basePercent           = readBounded(v, p + 27,    0.0f, 100.0f, 0.0f, clamped);
    out.gatedPercent          = readBounded(v, p + 31,    0.0f, 100.0f, 0.0f, clamped);
    out.startOffset01         = readBounded(v, p + 10,    0.0f, 100.0f, 0.0f, clamped) * 0.01f;
    out.startDelay            = static_cast<std::uint16_t>((readU8Or(v, p + 6, 0) << 8) | readU8Or(v, p + 7, 0));
    out.startDelayIsTempoBased = readU8Or(v, p + 38, 0) != 0;
    out.nonTranspose          = readU8Or(v, p + 24, 0) != 0;
    out.unknownEnum8b         = readU8Or(v, p + 25, 0);
    out.unknownEnum8a         = readU8Or(v, p + 37, 0);

    out.rawSize = std::min<std::size_t>(c.size, sizeof(out.raw));
    if (const std::uint8_t* src = v.pointer(p, out.rawSize))
        std::memcpy(out.raw, src, out.rawSize);
    else
        out.rawSize = 0;

    if (clamped) note(diag, "E5Oc value out of range; clamped");
}

void decodeFuncGen(const ByteView& v, const Chunk& c, FuncGenParams& out) noexcept
{
    const std::size_t p = c.payload();
    bool clamped = false;
    out.defaultRate = readBounded(v, p + 8, 0.0f, 1000.0f, 4.0815f, clamped);
    out.unknownByte = readU8Or(v, p + 19, 16);
    // "Default" means: every byte outside the two known fields is zero, which is true
    // of 245,498 of the 245,499 records in the corpus.
    out.isDefault = true;
    for (std::size_t i = 4; i < c.size && out.isDefault; ++i) {
        if (i >= 8 && i < 12) continue;  // defaultRate
        if (i == 19) continue;           // unknownByte
        if (readU8Or(v, p + i, 0) != 0) out.isDefault = false;
    }
}

void decodeCord(const ByteView& v, const Chunk& c, CordParams& out) noexcept
{
    const std::size_t p = c.payload();
    out.source      = readU8Or(v, p + 4, 0);
    out.destination = readU8Or(v, p + 5, 0);
    bool clamped = false;
    out.amount = readBounded(v, p + 6, -100.0f, 100.0f, 0.0f, clamped);
}

/// Fills `out` from a LIST of `expect` cords, in stored order.
std::size_t decodeCordList(const ByteView& view, const Chunk& list, CordParams* out,
                           std::size_t max, std::vector<std::string>& diag)
{
    Chunk kids[64]{};
    const std::size_t n = collect(view, ChunkWalker::listChildrenBegin(list), list.end(),
                                  kids, 64);
    if (n == kWalkFailed) { note(diag, "cord LIST did not walk cleanly"); return 0; }
    const std::size_t used = std::min(std::min(n, max), static_cast<std::size_t>(64));
    for (std::size_t i = 0; i < used; ++i) {
        if (kids[i].tag == tags::E5Cd && kids[i].size >= 10) decodeCord(view, kids[i], out[i]);
    }
    if (n > max) note(diag, "more cords in the LIST than the record holds; extra ignored");
    return used;
}

}  // namespace

// ---------------------------------------------------------------------------------
// Public helpers
// ---------------------------------------------------------------------------------

float noteValueBeats(int division) noexcept
{
    if (division < 1 || division > kLfoTempoDivisionCount) return 0.0f;
    const int step = division - 1;
    const float plain = 0.125f * static_cast<float>(1 << (step / 3));
    return step % 3 == 0 ? plain : (step % 3 == 1 ? plain * 4.0f / 3.0f : plain * 1.5f);
}

int FilterParams::frequencyHw() const noexcept
{
    return static_cast<int>(std::lround(frequency01 * 255.0f));
}

int FilterParams::qHw() const noexcept
{
    return static_cast<int>(std::lround(q01 * 127.0f));
}

std::size_t LayerParams::activeCordCount() const noexcept
{
    std::size_t n = 0;
    for (const CordParams& c : cord) if (c.isActive()) ++n;
    return n;
}

// ---------------------------------------------------------------------------------
// Layer
// ---------------------------------------------------------------------------------

bool readLayerParams(const ByteView& view, const Chunk& e5v1, LayerParams& out,
                     std::vector<std::string>& diagnostics)
{
    out = LayerParams{};

    // E5V1 is a CONTAINER: its children start at offset + 8. Reading from body()
    // (offset + 10) yields a garbage tag and a phantom multi-megabyte chunk -- the
    // same trap Bank.h documents.
    Chunk kids[32]{};
    const std::size_t n = collect(view, e5v1.offset + 8, e5v1.end(), kids, 32);
    if (n == kWalkFailed) return false;

    std::size_t envSeen = 0, lfoSeen = 0, fgSeen = 0, winSeen = 0;

    for (std::size_t i = 0; i < std::min<std::size_t>(n, 32); ++i) {
        const Chunk& c = kids[i];

        if (c.tag == tags::Vhdr) {
            out.zoneCount = readU8Or(view, c.payload() + 4, 0);
            bool clamped = false;
            out.pitchBendUpSemis   = readBounded(view, c.payload() + 7,  -1.0f, 24.0f, 2.0f, clamped);
            out.pitchBendDownSemis = readBounded(view, c.payload() + 11, -1.0f, 24.0f, 2.0f, clamped);
            if (clamped) note(diagnostics, "Vhdr pitch bend range out of [-1,24]; clamped");
            continue;
        }
        if (c.tag == tags::E5Oc) { decodeOscillator(view, c, out.oscillator, diagnostics); continue; }
        if (c.tag == tags::E5Am) { decodeAmp(view, c, out.amp, diagnostics); continue; }
        if (c.tag == tags::E5Fl) { decodeFilter(view, c, out.filter, diagnostics); continue; }

        if (c.tag != tags::LIST) continue;

        FourCC type = 0;
        if (!ChunkWalker::listType(view, c, type)) { note(diagnostics, "LIST too small"); continue; }

        if (type == tags::EvL) {
            Chunk ev[8]{};
            const std::size_t m = collect(view, ChunkWalker::listChildrenBegin(c), c.end(), ev, 8);
            if (m == kWalkFailed) return false;
            for (std::size_t k = 0; k < std::min<std::size_t>(m, 3); ++k) {
                if (ev[k].tag != tags::E5Ev) continue;
                decodeEnvelope(view, ev[k], out.envelope[k], k == 0, diagnostics);
                ++envSeen;
            }
            if (m != 3) note(diagnostics, "LIST[EvL ] does not hold exactly three envelopes");
        } else if (type == tags::LFOL) {
            Chunk lf[8]{};
            const std::size_t m = collect(view, ChunkWalker::listChildrenBegin(c), c.end(), lf, 8);
            if (m == kWalkFailed) return false;
            for (std::size_t k = 0; k < std::min<std::size_t>(m, 2); ++k) {
                if (lf[k].tag != tags::E5LF) continue;
                decodeLfo(view, lf[k], out.lfo[k], diagnostics);
                ++lfoSeen;
            }
            if (m != 2) note(diagnostics, "LIST[LFOL] does not hold exactly two LFOs");
        } else if (type == tags::FuGL) {
            Chunk fg[8]{};
            const std::size_t m = collect(view, ChunkWalker::listChildrenBegin(c), c.end(), fg, 8);
            if (m == kWalkFailed) return false;
            for (std::size_t k = 0; k < std::min<std::size_t>(m, 3); ++k) {
                if (fg[k].tag != tags::EFGn) continue;
                decodeFuncGen(view, fg[k], out.funcGen[k]);
                ++fgSeen;
            }
        } else if (type == tags::CrdL) {
            decodeCordList(view, c, out.cord, kLayerCordCount, diagnostics);
        } else if (type == tags::TWL) {
            Chunk tw[8]{};
            const std::size_t m = collect(view, ChunkWalker::listChildrenBegin(c), c.end(), tw, 8);
            if (m == kWalkFailed) return false;
            ParamWindow* dst[3] = { &out.keyWindow, &out.velocityWindow, &out.realtimeWindow };
            for (std::size_t k = 0; k < std::min<std::size_t>(m, 3); ++k) {
                if (tw[k].tag != tags::ETW || tw[k].size < 8) continue;
                decodeWindow(view, tw[k], *dst[k]);
                ++winSeen;
            }
            if (m != 3) note(diagnostics, "layer LIST[TWL ] does not hold exactly three windows");
        }
        // LIST[E5ZL] is Bank's job; LIST[CCWL] is unused in this corpus.
    }

    if (envSeen != 3) note(diagnostics, "layer is missing one or more envelopes");
    if (lfoSeen != 2) note(diagnostics, "layer is missing one or more LFOs");
    if (winSeen != 3) note(diagnostics, "layer is missing one or more key/velocity windows");
    (void) fgSeen;  // function generators are optional: absent on the older record.

    return true;
}

// ---------------------------------------------------------------------------------
// Preset
// ---------------------------------------------------------------------------------

bool readPresetParams(const ByteView& view, const Chunk& e5p1, PresetParams& out,
                      std::string& error)
{
    out = PresetParams{};

    // E5P1 is a body chunk: it carries the be16 index word, so children start past it.
    Chunk kids[32]{};
    const std::size_t n = collect(view, e5p1.body(), e5p1.end(), kids, 32);
    if (n == kWalkFailed) {
        error = "preset chunk stream did not walk cleanly";
        return false;
    }

    for (std::size_t i = 0; i < std::min<std::size_t>(n, 32); ++i) {
        const Chunk& c = kids[i];

        if (c.tag == tags::Phdr) {
            // +4 name, +68 group: two 32-code-unit UTF-16LE fields. The older 148-byte
            // record holds both; only the six trailing bytes differ between versions.
            if (!view.readName(c.payload() + 4, 32, out.name))
                note(out.diagnostics, "Phdr name unreadable");
            if (!view.readName(c.payload() + 68, 32, out.groupName))
                out.groupName.clear();
            continue;
        }
        if (c.tag == tags::E5IC) {
            if (c.size < 20) { note(out.diagnostics, "E5IC short"); continue; }
            for (std::size_t k = 0; k < kControllerCount; ++k)
                out.initialController[k] = readU8Or(view, c.payload() + 4 + k, 0);
            continue;
        }
        if (c.tag == tags::E5CL) {
            if (c.size < 516) { note(out.diagnostics, "E5CL short"); continue; }
            for (std::size_t k = 0; k < kControllerCount; ++k)
                view.readName(c.payload() + 4 + 32 * k, 16, out.controllerLabel[k]);
            continue;
        }

        if (c.tag != tags::LIST) continue;

        FourCC type = 0;
        if (!ChunkWalker::listType(view, c, type)) continue;

        if (type == tags::CrdL) {
            out.cordCount = decodeCordList(view, c, out.cord, kPresetCordCountMax,
                                           out.diagnostics);
        } else if (type == tags::E5VL) {
            ChunkWalker w(view, ChunkWalker::listChildrenBegin(c), c.end());
            Chunk layer{};
            while (w.next(layer)) {
                if (layer.tag != tags::E5V1) continue;
                LayerParams lp{};
                if (!readLayerParams(view, layer, lp, out.diagnostics)) {
                    error = "layer chunk stream did not walk cleanly";
                    out = PresetParams{};
                    return false;
                }
                out.layers.push_back(lp);
            }
            if (!w.landedExactly()) {
                error = "LIST[E5VL] did not walk cleanly";
                out = PresetParams{};
                return false;
            }
        }
    }

    return true;
}

}  // namespace proteus
