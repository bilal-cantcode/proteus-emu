// PresetEffects.h -- the effect settings a preset stores, and its effects send levels.
//
// TWO SOURCES, checked against each other:
//
//   .exb  Each E5P1 holds LIST[AEL ] with two 12-byte E5E1 chunks, A then B:
//           +0  00 00 00 01
//           +4  A: algorithm, decay, HF damping, B>A      B: algorithm, feedback, LFO rate, delay
//           +8  Main, Sub1, Sub2 mix
//           +11 Sub3 mix
//   .syx  16 14-bit values at payload offset 166, in the order of the SysEx specification's
//         Preset Common Effects ids 1153..1168. In range on all 11,904 dumps.
//
// AGREEMENT, on the 1,023 Proteus X Composer presets whose names match a dump:
//   algorithm, decay, HF damping, B>A, algorithm, feedback, LFO rate, delay: 1,023 of 1,023.
//   The eight mix bytes: UNCONFIRMED. They are zero in every matched pair, so their position is
//   only the specification's order.
//
// THE CONVERTED ROM BANKS LOST THEIR EFFECTS. Vintage Pro, Xtreme Lead-1, Mo'Phatt and the other
// hardware ROM .exb files store algorithm 0 ("Master") for every preset, while the dumps of the
// same presets name real algorithms. Read the dump when you have it; from the .exb alone those
// presets get the Master effect.
//
// SENDS. Preset patchcords set them: in .exb, MIDI K (source 42) to destination 69 and MIDI L
// (43) to 70; in .syx, destinations 1..4 are processor A's Send1..4 and 5..8 processor B's. The
// knobs' stored positions give the level at load.
#pragma once

#include <cstdint>
#include <string_view>

#include "proteus/Chunk.h"
#include "proteus/Effects.h"
#include "proteus/Sysex.h"

namespace proteus {

inline constexpr int kFxBusCount = 4;  ///< Main, Sub1, Sub2, Sub3
inline constexpr int kFxSendCordMax = 12;

struct PresetEffectProcessor {
    int algorithm{0};  ///< 0 = Master
    int param[3]{};    ///< A: decay, HF damping, B>A.  B: feedback, LFO rate, delay (may be negative).
    int mix[kFxBusCount]{};  ///< 0..100 percent per bus
};

struct FxSendCord {
    std::uint8_t source{0};     ///< patchcord source code; 16 pitch wheel, 17 mod wheel, 160 DC...
    std::uint8_t processor{0};  ///< 0 = A, 1 = B
    std::int8_t  bus{-1};       ///< 0..3, or -1 for every bus (.exb)
    float        amount{0.0f};  ///< -1..1
};

struct PresetEffects {
    PresetEffectProcessor a{}, b{};
    FxSendCord cord[kFxSendCordMax]{};
    int cordCount{0};
    int knob[16]{};  ///< initial positions A..P, 0..127; 0 where the preset leaves it to the player

    /// The send level, 0..1, for one processor and bus: the stored mix plus every send cord.
    /// A Master processor A with no cord of its own gets the Master's 10 percent. Processor B gets
    /// nothing: a preset is only sent to B if it has a cord (or a stored mix on a named algorithm).
    /// The wheel arguments are live values (0..1, pitch wheel -1..1). `liveKnobs` is sixteen live
    /// positions A..P, 0..1; a negative entry, or a null pointer, means the preset's stored one.
    [[nodiscard]] float send(int processor, int bus = 0, float modWheel = 0.0f, float pressure = 0.0f,
                             float pitchWheel = 0.0f, const float* liveKnobs = nullptr) const noexcept;
};

/// What the rack should be set to: Master processors take their values from `master`.
[[nodiscard]] EffectsSettings effectsSettings(const PresetEffects& preset,
                                              const EffectsSettings& master = {}) noexcept;

/// From a bank. False only when the chunk stream is malformed, leaving `out` at its defaults
/// (both processors Master, no cords). Load time only.
bool readPresetEffects(const ByteView& view, const Chunk& e5p1, PresetEffects& out) noexcept;

/// From a hardware preset dump.
bool readPresetEffects(const sysex::PresetRecord& record, PresetEffects& out) noexcept;

/// For a preset whose own effect was lost: the converter wrote "Master" into every preset of most
/// ROMs, and not all of them have a dump. APPROXIMATED from what kind of sound it is, which is all
/// there is to go on: a small room for drums, next to nothing on a bass, a hall on pads and strings.
/// Sends the preset does store are kept. `category` is the hardware's category word, `name` the
/// preset's. Does nothing to a preset that names its own effect.
void approximateEffects(PresetEffects& fx, std::string_view category, std::string_view name) noexcept;

}  // namespace proteus
