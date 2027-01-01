// The parameter contract. This file is the single source of truth for every automatable
// value in the plugin: its string id, its range, its skew, its default, and whether it can be
// modulated continuously or is latched at note-on.
//
// `docs/01-parameters.md` is GENERATED from this file by `tools/paramdoc`. Never hand-edit the
// document; change the tables here and re-run:
//
//     cmake --build build --target paramdoc && ./build/tools/paramdoc/paramdoc > docs/01-parameters.md
//
// ---------------------------------------------------------------------------------------------
// Why ids are frozen
// ---------------------------------------------------------------------------------------------
// A host stores automation against the id string. Once a player has saved a set, renaming an id
// silently empties that automation lane and there is no way to tell them. Renaming a *label* is
// free. Renaming an *id* needs an ADR and a state migration (CLAUDE.md rule 4).
//
// Choice parameters are stored by index, so their option lists are APPEND-ONLY. Adding an option
// at the end is safe; inserting or reordering silently rewrites every saved preset. Where a list
// below is marked "append-only, incomplete" it is a documented subset and will grow at the end.
//
// ---------------------------------------------------------------------------------------------
// Value-space rule
// ---------------------------------------------------------------------------------------------
// Where the hardware has a field, the parameter uses the HARDWARE's own value space: Freq 0-255,
// Q 0-127, Pan -64..+63, cord amounts -100..+100. Where the parameter is ours and has no hardware
// counterpart (master volume, the 16-part mixer, the effects) it uses musical units: dB, %, ms,
// BPM.
//
// This is deliberate. The envelope rate-to-seconds ladder is E-MU's own printed table from the
// PREVIOUS generation's manual (Proteus/1 p.116), not a measurement of a Proteus 2000 -- see
// `docs/12-preset-parameters.md` §4. If envelope times were parameters in seconds, every saved
// session would shift the day a reference render refines that ladder. Pinned to the hardware's own space the
// contract cannot move: only the engine's mapping from the stored value to seconds changes.
//
// ENVELOPE RATES ARE THE ONE EXCEPTION, AND THEY ARE MEASURED (ADR 0003 part 2). The front panel
// shows 0..127 and the record stores 0..254 -- but over 282,758 non-zero stage rates in the
// factory banks only 41.8% land on the 1/127 grid and 63.2% on the 1/254 grid, so **36.8% of
// factory envelope timings cannot be represented by ANY integer range**. These are Proteus X
// banks, edited finer than the panel ever exposed, and the record stores a float. The rate
// parameters are therefore normalised floats in [0,1] -- which is exactly what the file holds --
// and the 0..127 integer is a DISPLAY convention, `envRateDisplay()` below. Display may round;
// storage must not. `kStateVersion` 2 migrates the old integers.
//
// ---------------------------------------------------------------------------------------------
// Note-on latching
// ---------------------------------------------------------------------------------------------
// `Latch::NoteOn` means the engine samples the value when a voice starts and holds it for that
// voice's life. It does NOT mean the host cannot automate it — a player changing Q between notes
// is a real and useful thing to do, and the hardware allows it. It means the value must not be
// smoothed or re-read per sample.
//
// Filter Q is latched because the hardware latches it, stated twice in both manuals and confirmed
// by the modulation destination list, where `FiltFreq` is live and `FiltRes` is marked note-on.
// See `docs/05-zplane-research.md`. If our Q were continuously modulatable we would be more
// modulatable than the machine, and wrong in a way nobody could diagnose from the sound.
//
// Filter type, LFO shape and the sample index are latched for a different and weaker reason: they
// re-initialise filter state, so changing them under a sounding voice is a discontinuity. That is
// our engineering decision where the manual is silent, not a documented hardware behaviour, and it
// is marked as such in the `notes` field.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace proteus::params {

// ---------------------------------------------------------------------------------------------
// Id composition
// ---------------------------------------------------------------------------------------------
// Naming is `<scope>_<section>_<control>`, lower snake case, as fixed in `docs/01-parameters.md`:
//
//   global_master_volume          Scope::Global
//   fx_reverb_mix                 Scope::Fx
//   seq_arp_mode                  Scope::Seq
//   part3_mix_level               Scope::Part   (N = 1..16)
//   part1_l2_filter_freq          Scope::Layer  (N = 1..16, M = 1..4)
//   part1_l2_cord07_amount        Scope::Cord   (K = 1..24)
//   rt_knob4_value                Scope::Macro  (K = 1..6)
//   rt_ampenv_attack              Scope::Performance
//
// The layer and cord infixes extend the original three-part scheme, which predates the decision
// to expose four layers per part. The extension is additive: no id that the document already
// published changes shape.
enum class Scope : std::uint8_t { Global, Fx, Seq, Part, Layer, Cord, Macro, Performance };

enum class Type : std::uint8_t { Float, Int, Bool, Choice };

enum class Latch : std::uint8_t {
    Smooth,  ///< continuous, smoothed per block by the engine
    Block,   ///< re-read once per control block, not interpolated
    NoteOn,  ///< sampled when a voice starts and held for that voice
};

/// Sentinel for `Spec::skewCentre`: the control is linear.
inline constexpr float kLinear = -1.0e30f;

enum class Unit : std::uint8_t {
    None, Raw, Decibels, Percent, Semitones, Cents, Milliseconds, Seconds, Hertz, Bpm, Pan, Index,
};

/// One row of the contract. Describes a parameter template; `Scope` and the instance indices turn
/// it into a concrete id.
struct Spec {
    const char* section;   ///< the `<section>` part of the id
    const char* control;   ///< the `<control>` part of the id
    const char* name;      ///< human label, shown by generic host UIs. Free to rename.
    Scope       scope;
    Type        type;
    float       minValue;
    float       maxValue;
    float       defaultValue;
    /// The value that should sit at the MIDDLE of the control's travel. A reader wants to know
    /// what is at 12 o'clock, not a dimensionless exponent. `skewCentre <= minValue` means linear,
    /// which is the common case; `kLinear` spells that out at the call site.
    float       skewCentre;
    Unit        unit;
    Latch       latch;
    const char* group;     ///< group label. Hosts show these as pages; see the grouping note.
    const char* notes;
};

// ---------------------------------------------------------------------------------------------
// Instance counts
// ---------------------------------------------------------------------------------------------
inline constexpr int kNumParts  = 16;  ///< 16-part multitimbral, one per MIDI channel
inline constexpr int kNumLayers = 4;   ///< up to 4 layers per note
inline constexpr int kNumCords  = 24;  ///< 24-slot patch-cord modulation matrix
inline constexpr int kNumMacros = 6;   ///< front-panel assignable macro knobs

/// How many parts currently expose the full per-layer deep edit.
///
/// All 16 parts have their mixer strip. Only part 1 has layer, filter, envelope, LFO and cord
/// parameters, which is 107 ids per layer. Giving all 16 parts the full set would be 6,848
/// parameters, which no host handles gracefully and which nobody can navigate on four encoders.
///
/// The ids are already written `part<N>_...`, so raising this number adds parameters and renames
/// nothing. That is the whole reason the part index is in the id of a part-1-only parameter.
inline constexpr int kDeepEditParts = 1;

/// Number of Z-plane filter types; see `docs/07-filter-types.md`. The names live in the plugin
/// tree for now (`src/plugin/FilterTypeNames.h`) and must be reconciled with the core filter model
/// when that lands. The contract here is the count, which is what fixes the choice range.
inline constexpr int kFilterTypeCount = 50;

// ---------------------------------------------------------------------------------------------
// Choice option lists. APPEND-ONLY — see the header note.
// ---------------------------------------------------------------------------------------------

/// Modulation sources: the manual's complete list, in the manual's order, and the SAME ORDER AS
/// `proteus::ModSource` so that a choice index IS the enumerator. `test_mod_matrix.cpp` asserts
/// that entry *i* equals `modSourceName(static_cast<ModSource>(i))`, because the two tables being
/// one edit apart is the only way this file can hold a choice list the engine also understands.
///
/// REPLACED, NOT APPENDED (ADR 0003 amendment). The previous list was a nineteen-entry generic
/// set with invented names ("RT Knob 1".."RT Knob 6") which no cord could ever route, because the
/// engine had no matrix to route it into. Appending the real list behind the invented one would
/// have left the invented entries selectable forever and put the hardware's own sources at
/// indices that match nothing. Nothing has shipped and there are no saved sessions, so this is
/// the last cheap moment; `kStateVersion` is 2 and a version 1 cord selection is migrated.
///
/// Where the manual writes one line for several polarities ("Velocity (+, +-, <)") or a range
/// ("MIDI A-L", and the XL-7's sixteen knobs "shown in the PatchCord menu as MIDI A through
/// MIDI P"), that line is expanded, because a cord selects exactly one.
inline constexpr const char* kModSources[] = {
    "Off", "Key +", "Key ±", "Vel +", "Vel ±", "Vel <", "RlsVel", "Gate", "Pressure", "PitchWhl",
    "ModWhl", "Pedal", "MIDI A", "MIDI B", "MIDI C", "MIDI D", "MIDI E", "MIDI F", "MIDI G",
    "MIDI H", "MIDI I", "MIDI J", "MIDI K", "MIDI L", "MIDI M", "MIDI N", "MIDI O", "MIDI P",
    "PLagOut", "PRampOut", "FootSw1", "FootSw2", "FootSw3", "FootFF1", "FootFF2", "FootFF3",
    "MIDI Vol", "MIDI Pan", "KeyGlide", "VolEnv +", "VolEnv ±", "VolEnv <", "FilEnv +",
    "FilEnv ±", "FilEnv <", "AuxEnv +", "AuxEnv ±", "AuxEnv <", "LFO 1 +", "LFO 1 ±", "LFO 2 +",
    "LFO 2 ±", "White", "Pink", "XfdRnd", "KeyRand1", "KeyRand2", "Lag0sum", "Lag1sum", "Lag0",
    "Lag1", "Clk Octal", "Clk Quad", "Clk Dbl Whole", "Clk Whole", "Clk Half", "Clk Qtr",
    "Clk 8th", "Clk 16th", "DC", "Sum Amp", "Switch", "Abs", "Diode", "FlipFlop", "Quantizer",
    "Gain 4x",
};
inline constexpr std::size_t kNumModSources = sizeof(kModSources) / sizeof(kModSources[0]);

/// Modulation destinations: the manual's complete list, in the manual's order, and the same order
/// as `proteus::ModDest`. Replaced rather than appended, for the reason given above.
///
/// The list ends with twenty-four "Cord nn Amt" entries because the hardware's own destination
/// list ends with "Cord 1-24 Amount" — a cord can modulate another cord's amount, which is what
/// makes a preset's front-panel knob able to scale a routing rather than only add to it.
inline constexpr const char* kModDests[] = {
    "Off", "KeySust", "FinePtch", "Pitch", "Glide", "ChrsAmt", "SStart", "SLoop", "SRetrig",
    "FiltFreq", "FiltRes", "AmpVol", "AmpPan", "RTXfade", "VEnvRts", "VEnvAtk", "VEnvDcy",
    "VEnvRls", "FEnvRts", "FEnvAtk", "FEnvDcy", "FEnvRls", "FEnvTrig", "AEnvRts", "AEnvAtk",
    "AEnvDcy", "AEnvRls", "AEnvTrig", "LFO 1 Rate", "LFO 2 Rate", "LFO 1 Trig", "LFO 2 Trig",
    "Lag In 0", "Lag In 1", "Sum", "Switch", "Abs", "Diode", "Quantize", "FlipFlop", "Gain 4x",
    "Cord 01 Amt", "Cord 02 Amt", "Cord 03 Amt", "Cord 04 Amt", "Cord 05 Amt", "Cord 06 Amt",
    "Cord 07 Amt", "Cord 08 Amt", "Cord 09 Amt", "Cord 10 Amt", "Cord 11 Amt", "Cord 12 Amt",
    "Cord 13 Amt", "Cord 14 Amt", "Cord 15 Amt", "Cord 16 Amt", "Cord 17 Amt", "Cord 18 Amt",
    "Cord 19 Amt", "Cord 20 Amt", "Cord 21 Amt", "Cord 22 Amt", "Cord 23 Amt", "Cord 24 Amt",
};
inline constexpr std::size_t kNumModDests = sizeof(kModDests) / sizeof(kModDests[0]);

/// Index of the destination that is latched at note-on, so the UI can mark those cord rows
/// without string-matching the label. `proteus::isLatchedDest` is the engine's own answer and
/// covers the other note-on destinations too (Sample Start, the envelope triggers); this constant
/// stays because Filter Resonance is the one the parameter contract itself is built around.
inline constexpr int kModDestFilterRes = 10;

/// LFO shapes. Append-only. The first eight came first and keep their places; the rest are the
/// hardware's remaining shapes, appended so that every shape a preset stores can be shown.
/// "Random Smooth" is ours and no preset stores it. `lfoShapeForChoice` turns one of these into the
/// engine's own shape index, which is a different order.
inline constexpr const char* kLfoShapes[] = {
    "Triangle", "Sine", "Sawtooth", "Square", "Pulse 33%", "Pulse 25%", "Random S&H",
    "Random Smooth", "Pulse 16%", "Pulse 12%", "Pat: Octaves", "Pat: Fifth+Oct", "Pat: Sus4 Trip",
    "Pat: Neener", "Sine 1,2", "Sine 1,3,5", "Sine + Noise", "Hemi-quaver",
};
inline constexpr std::size_t kNumLfoShapes = sizeof(kLfoShapes) / sizeof(kLfoShapes[0]);

/// Arpeggiator modes. From the XL-7 arpeggiator menu as described in `docs/06-arp-taxonomy.md`
/// and `ArpPattern.h`. `Pattern` is the one that plays a factory pattern's key offsets; the
/// others are the generated modes.
inline constexpr const char* kArpModes[] = {
    "Off", "Up", "Down", "Up/Down", "Forward Assign", "Backward Assign", "Random", "Pattern",
};
inline constexpr std::size_t kNumArpModes = sizeof(kArpModes) / sizeof(kArpModes[0]);

/// Arp resolution, and the per-step DUR field, share the hardware's 19-entry note-value table.
/// The authoritative table with its tick values and its one open question at index 14 is
/// `kArpDurationNames` in `proteus/ArpPattern.h`. Do not duplicate it here.
inline constexpr int kArpResolutionCount = 19;

inline constexpr const char* kSyncSources[] = { "Host", "Internal" };
inline constexpr std::size_t kNumSyncSources = sizeof(kSyncSources) / sizeof(kSyncSources[0]);

/// Where an arp track's notes go. `docs/03-midi-spec.md` asks for this to be decided and
/// documented: both, selectable, is the answer, and `Internal + MIDI` is the default because a
/// player who has not configured anything expects to hear the plugin.
inline constexpr const char* kArpRoutes[] = { "Internal", "MIDI Out", "Internal + MIDI" };
inline constexpr std::size_t kNumArpRoutes = sizeof(kArpRoutes) / sizeof(kArpRoutes[0]);

/// The hardware's three programmable stereo output pairs. ADR 0004 decision 1: copy the
/// hardware rather than inventing 16 individual outs, because the preset data already carries a
/// Main/Sub1/Sub2 assignment and this gives that field somewhere real to go.
inline constexpr const char* kOutputBuses[] = { "Main", "Sub 1", "Sub 2" };
inline constexpr std::size_t kNumOutputBuses = sizeof(kOutputBuses) / sizeof(kOutputBuses[0]);

inline constexpr const char* kMidiModes[] = { "Omni", "Single", "Multi" };
inline constexpr std::size_t kNumMidiModes = sizeof(kMidiModes) / sizeof(kMidiModes[0]);

/// Classic reproduces the hardware. Modern allows this plugin's documented deviations from it.
/// ADR 0006 lists every behaviour the switch governs; nothing may deviate outside that list.
/// Classic is index 0 so that it is the default for a fresh instance AND for any session saved
/// before this parameter existed, which is the migration (see `setStateInformation`).
inline constexpr const char* kEngineModes[] = { "Classic", "Modern" };
inline constexpr std::size_t kNumEngineModes = sizeof(kEngineModes) / sizeof(kEngineModes[0]);

inline constexpr const char* kVelocityCurves[] = { "Linear", "Soft", "Hard", "Compress", "Expand" };
inline constexpr std::size_t kNumVelocityCurves = sizeof(kVelocityCurves) / sizeof(kVelocityCurves[0]);

/// MIDI channel choices: "Off" then 1..16, so index 0 is off and index n is channel n.
inline constexpr std::size_t kNumMidiChannelChoices = 17;

// ---------------------------------------------------------------------------------------------
// The tables
// ---------------------------------------------------------------------------------------------
// Grouping: hosts render `AudioProcessorParameterGroup` as pages, and that is what makes a
// generic Linux/Pi host usable with no plugin window open at all. Groups are kept to FOUR
// parameters so one group is one page of four rotary encoders.
//
// The AHDSR envelopes are the deliberate exception in spirit: an envelope is one object to a
// player, so it is split A/H/D/S + R rather than being cut at an arbitrary boundary. That gives a
// page of four and a page of one or two, and never splits attack from decay.

inline constexpr Spec kGlobalSpecs[] = {
    { "master", "volume",    "Master Volume",   Scope::Global, Type::Float,  -60.0f,   6.0f,   0.0f, -12.0f, Unit::Decibels, Latch::Smooth, "Master", "Skewed so 0 dB sits near the middle of the travel." },
    { "master", "tune",      "Master Tune",     Scope::Global, Type::Float, -100.0f, 100.0f,   0.0f, kLinear, Unit::Cents,    Latch::Block,  "Master", "" },
    { "master", "transpose", "Master Transpose",Scope::Global, Type::Int,    -24.0f,  24.0f,   0.0f, kLinear, Unit::Semitones,Latch::NoteOn, "Master", "Applied at note-on; held notes keep their pitch." },

    { "engine", "voice_limit",    "Voice Limit",    Scope::Global, Type::Int,    16.0f,  64.0f,  32.0f, kLinear, Unit::None,  Latch::Block,  "Engine", "Bounded pool. Lowering it steals voices; it never glitches." },
    { "engine", "midi_mode",      "MIDI Mode",      Scope::Global, Type::Choice,  0.0f,   2.0f,   0.0f, kLinear, Unit::Index, Latch::Block,  "Engine", "kMidiModes" },
    { "engine", "velocity_curve", "Velocity Curve", Scope::Global, Type::Choice,  0.0f,   4.0f,   0.0f, kLinear, Unit::Index, Latch::NoteOn, "Engine", "kVelocityCurves" },
    // Added after the contract was frozen, under CLAUDE.md rule 4: see docs/adr/0006. Appended
    // at the END of this array deliberately — the ids are what rule 4 freezes, but a host stores
    // automation against parameter ORDER, so a new parameter goes last and shifts nothing.
    { "engine", "mode",           "Mode",           Scope::Global, Type::Choice,  0.0f,   1.0f,   0.0f, kLinear, Unit::Index, Latch::Block,  "Engine", "kEngineModes" },
};
inline constexpr std::size_t kNumGlobalSpecs = sizeof(kGlobalSpecs) / sizeof(kGlobalSpecs[0]);

inline constexpr Spec kFxSpecs[] = {
    { "reverb", "mix",      "Reverb Mix",      Scope::Fx, Type::Float, 0.0f, 100.0f,  18.0f, kLinear, Unit::Percent,      Latch::Smooth, "Reverb", "" },
    { "reverb", "time",     "Reverb Time",     Scope::Fx, Type::Float, 0.2f,  20.0f,   2.2f, 2.0f, Unit::Seconds,      Latch::Block,  "Reverb", "" },
    { "reverb", "damping",  "Reverb Damping",  Scope::Fx, Type::Float, 0.0f, 100.0f,  40.0f, kLinear, Unit::Percent,      Latch::Block,  "Reverb", "" },
    { "reverb", "predelay", "Reverb Pre-Delay",Scope::Fx, Type::Float, 0.0f, 250.0f,  18.0f, 40.0f, Unit::Milliseconds, Latch::Block,  "Reverb", "" },

    { "delay",  "mix",      "Delay Mix",       Scope::Fx, Type::Float, 0.0f, 100.0f,   0.0f, kLinear, Unit::Percent,      Latch::Smooth, "Delay",  "" },
    { "delay",  "time",     "Delay Time",      Scope::Fx, Type::Float, 1.0f,2000.0f, 375.0f, 300.0f, Unit::Milliseconds, Latch::Block,  "Delay",  "" },
    { "delay",  "feedback", "Delay Feedback",  Scope::Fx, Type::Float, 0.0f,  95.0f,  28.0f, kLinear, Unit::Percent,      Latch::Smooth, "Delay",  "Capped below unity so it cannot run away mid-set." },
    { "delay",  "hf_damp",  "Delay HF Damp",   Scope::Fx, Type::Float, 0.0f, 100.0f,  30.0f, kLinear, Unit::Percent,      Latch::Block,  "Delay",  "" },

    { "chorus", "mix",      "Chorus Mix",      Scope::Fx, Type::Float, 0.0f, 100.0f,   0.0f, kLinear, Unit::Percent,      Latch::Smooth, "Chorus", "" },
    { "chorus", "rate",     "Chorus Rate",     Scope::Fx, Type::Float, 0.02f, 10.0f,  0.45f, 0.5f, Unit::Hertz,        Latch::Smooth, "Chorus", "" },
    { "chorus", "depth",    "Chorus Depth",    Scope::Fx, Type::Float, 0.0f, 100.0f,  35.0f, kLinear, Unit::Percent,      Latch::Smooth, "Chorus", "" },
    { "chorus", "feedback", "Chorus Feedback", Scope::Fx, Type::Float,-95.0f, 95.0f,   0.0f, kLinear, Unit::Percent,      Latch::Smooth, "Chorus", "Bipolar; negative inverts." },
};
inline constexpr std::size_t kNumFxSpecs = sizeof(kFxSpecs) / sizeof(kFxSpecs[0]);

// The arpeggiator's MASTER state. Every one of these applies to the whole pattern, not to a step.
//
// This matters for the UI as much as for the engine. The on-disk arp record holds exactly four
// editable fields per step — KEY, VEL, DUR, RPT — and `ArpPattern.h` says in as many words that
// "Gate, Mode, Resolution, Octave, Sync and Pre-Delay are master arpeggiator parameters and are
// deliberately absent from this record". Presenting any of them per step would misrepresent the
// format to the player. They live here, once.
inline constexpr Spec kSeqSpecs[] = {
    { "arp", "mode",         "Arp Mode",       Scope::Seq, Type::Choice, 0.0f,   7.0f, 7.0f, kLinear, Unit::Index, Latch::Block, "Arp",      "kArpModes. Master, not per step." },
    { "arp", "pattern",      "Arp Pattern",    Scope::Seq, Type::Int,    0.0f, 603.0f, 0.0f, kLinear, Unit::Index, Latch::Block, "Arp",      "Index into the de-duplicated pattern index: 604 distinct, 603 non-empty. Master, not per step." },
    { "arp", "octave_range", "Octave Range",   Scope::Seq, Type::Int,    0.0f,   3.0f, 0.0f, kLinear, Unit::None,  Latch::Block, "Arp",      "Master, not per step." },
    { "arp", "resolution",   "Resolution",     Scope::Seq, Type::Choice, 0.0f,  18.0f, 6.0f, kLinear, Unit::Index, Latch::Block, "Arp",      "kArpDurationNames in ArpPattern.h, indices 1..19 offset by one. Default 1/8. Master, not per step." },

    { "feel", "gate",        "Note Length",    Scope::Seq, Type::Float,  1.0f, 200.0f,50.0f, kLinear, Unit::Percent, Latch::Block, "Arp Feel", "Gate as a percentage of the step. Master, not per step: the step's own DUR is length, not gate." },
    { "feel", "swing",       "Swing",          Scope::Seq, Type::Float, 50.0f,  75.0f,50.0f, kLinear, Unit::Percent, Latch::Block, "Arp Feel", "Master, not per step." },
    { "feel", "hold",        "Hold",           Scope::Seq, Type::Bool,   0.0f,   1.0f, 0.0f, kLinear, Unit::None,  Latch::Block, "Arp Feel", "Latches the held keys. Master, not per step." },

    { "sync", "source",      "Sync Source",    Scope::Seq, Type::Choice, 0.0f,   1.0f, 0.0f, kLinear, Unit::Index, Latch::Block, "Arp Sync", "kSyncSources" },
    { "sync", "tempo",       "Internal Tempo", Scope::Seq, Type::Float, 20.0f, 300.0f,120.0f,1.0f, Unit::Bpm,   Latch::Block, "Arp Sync", "Ignored while Sync Source is Host." },
    { "sync", "midi_channel","MIDI Out Channel",Scope::Seq,Type::Choice, 0.0f,  16.0f, 1.0f, kLinear, Unit::Index, Latch::Block, "Arp Sync", "0 is Off, then channels 1..16." },
    { "sync", "route",       "Arp Route",      Scope::Seq, Type::Choice, 0.0f,   2.0f, 2.0f, kLinear, Unit::Index, Latch::Block, "Arp Sync", "kArpRoutes" },
};
inline constexpr std::size_t kNumSeqSpecs = sizeof(kSeqSpecs) / sizeof(kSeqSpecs[0]);

// Per part, all 16. This is the mixer strip and the channel setup: what a player reaches for
// mid-set, which is why every part has it even though only part 1 has the deep edit.
inline constexpr Spec kPartSpecs[] = {
    { "mix",   "level",      "Level",       Scope::Part, Type::Float, -60.0f,   6.0f,  0.0f, 3.0f, Unit::Decibels, Latch::Smooth, "Mix",   "" },
    { "mix",   "pan",        "Pan",         Scope::Part, Type::Int,   -64.0f,  63.0f,  0.0f, kLinear, Unit::Pan,      Latch::Smooth, "Mix",   "Hardware range." },
    { "mix",   "send",       "FX Send",     Scope::Part, Type::Float,   0.0f, 100.0f, 25.0f, kLinear, Unit::Percent,  Latch::Smooth, "Mix",   "" },
    { "mix",   "mute",       "Mute",        Scope::Part, Type::Bool,    0.0f,   1.0f,  0.0f, kLinear, Unit::None,     Latch::Smooth, "Mix",   "Ramped, not switched: a hard mute clicks." },

    { "setup", "solo",       "Solo",        Scope::Part, Type::Bool,    0.0f,   1.0f,  0.0f, kLinear, Unit::None,     Latch::Smooth, "Setup", "Ramped, as Mute." },
    { "setup", "channel",    "MIDI Channel",Scope::Part, Type::Choice,  0.0f,  16.0f,  0.0f, kLinear, Unit::Index,    Latch::Block,  "Setup", "0 is Off, then 1..16. Defaults to the part number." },
    { "setup", "bend_range", "Bend Range",  Scope::Part, Type::Int,     0.0f,  24.0f,  2.0f, kLinear, Unit::Semitones,Latch::Block,  "Setup", "" },
    { "setup", "transpose",  "Transpose",   Scope::Part, Type::Int,   -24.0f,  24.0f,  0.0f, kLinear, Unit::Semitones,Latch::NoteOn, "Setup", "Applied at note-on." },

    // ADR 0004 section 4 settled the rest of the per-part set. They are split across two NEW
    // groups rather than added to Mix and Setup because a group is one host page of four rotary
    // encoders -- the thing that makes a headless Pi host usable with no plugin window -- and
    // both of those groups were already full at four. Range holds exactly four; Routing holds
    // two and has room for whatever the FX bus needs. Added here rather than later
    // because a per-part id added to a frozen contract afterwards costs an ADR and a state
    // migration under CLAUDE.md rule 4, and adding them now costs nothing.
    //
    // Key and velocity range are tested against the note AS PLAYED, before `transpose` shifts it,
    // so a split point stays where the player's fingers are. They sit ALONGSIDE the preset's own
    // key and velocity windows rather than replacing them: the hardware has those per preset and
    // they still load and still apply, and this is a second gate on top, so a split can be built
    // across the sixteen parts without editing any preset.
    { "setup", "key_low",    "Key Low",     Scope::Part, Type::Int,     0.0f, 127.0f,   0.0f, kLinear, Unit::Index,    Latch::NoteOn, "Range", "Split point, tested before Transpose." },
    { "setup", "key_high",   "Key High",    Scope::Part, Type::Int,     0.0f, 127.0f, 127.0f, kLinear, Unit::Index,    Latch::NoteOn, "Range", "Split point, tested before Transpose." },
    { "setup", "vel_low",    "Vel Low",     Scope::Part, Type::Int,     1.0f, 127.0f,   1.0f, kLinear, Unit::Index,    Latch::NoteOn, "Range", "For velocity-layered parts." },
    { "setup", "vel_high",   "Vel High",    Scope::Part, Type::Int,     1.0f, 127.0f, 127.0f, kLinear, Unit::Index,    Latch::NoteOn, "Range", "For velocity-layered parts." },

    // The hardware's three programmable stereo pairs (ADR 0004 decision 1). This is where the
    // preset data's own Main/Sub1/Sub2 field finally has somewhere to go.
    { "mix",   "output",     "Output",      Scope::Part, Type::Choice,  0.0f,   2.0f,   0.0f, kLinear, Unit::Index,    Latch::NoteOn, "Routing", "kOutputBuses. Latched at note-on." },

    // The hardware has TWO effects processors, FXA and FXB with FXB feeding FXA. `mix_send` was
    // already in the frozen contract as a single send and is kept, meaning FXA; this adds the
    // second. Renaming the first to `mix_send_a` would break every saved state for no gain.
    //
    // BOTH ARE INERT. There is no FX bus yet. They are declared now for the rule 4 reason above.
    { "mix",   "send_b",     "FX Send B",   Scope::Part, Type::Float,   0.0f, 100.0f,   0.0f, kLinear, Unit::Percent,  Latch::Smooth, "Routing", "FXB. Inert until the FX bus exists." },
};
inline constexpr std::size_t kNumPartSpecs = sizeof(kPartSpecs) / sizeof(kPartSpecs[0]);

// Per layer, for the parts that expose deep edit. 35 ids per layer plus the 72 cord ids below.
inline constexpr Spec kLayerSpecs[] = {
    { "sample", "index",  "Sample",       Scope::Layer, Type::Int,      0.0f, 4095.0f,  0.0f, kLinear, Unit::Index,     Latch::NoteOn, "Sample",    "Index into the loaded bank. Latched: changing it mid-voice would restart playback. Our decision, not a documented hardware behaviour." },
    { "sample", "coarse", "Coarse Tune",  Scope::Layer, Type::Int,    -36.0f,   36.0f,  0.0f, kLinear, Unit::Semitones, Latch::NoteOn, "Sample",    "" },
    { "sample", "fine",   "Fine Tune",    Scope::Layer, Type::Int,    -50.0f,   50.0f,  0.0f, kLinear, Unit::Cents,     Latch::Block,  "Sample",    "" },
    { "sample", "delay",  "Start Delay",  Scope::Layer, Type::Float,    0.0f, 2000.0f,  0.0f, 100.0f, Unit::Milliseconds, Latch::NoteOn, "Sample", "" },

    { "layer",  "level",  "Layer Level",  Scope::Layer, Type::Int,      0.0f,  127.0f,127.0f, kLinear, Unit::Raw,       Latch::Smooth, "Layer Mix", "Trim under the preset's own layer volume: 127 is as stored." },
    { "layer",  "pan",    "Layer Pan",    Scope::Layer, Type::Int,    -64.0f,   63.0f,  0.0f, kLinear, Unit::Pan,       Latch::Smooth, "Layer Mix", "Hardware range." },
    { "layer",  "enable", "Layer On",     Scope::Layer, Type::Bool,     0.0f,    1.0f,  1.0f, kLinear, Unit::None,      Latch::Smooth, "Layer Mix", "Ramped. Layer 1 defaults on, 2-4 off." },

    // The filter page, which on the hardware is exactly two controls plus the type.
    { "filter", "type",   "Filter Type",  Scope::Layer, Type::Choice,   0.0f,   49.0f,  1.0f, kLinear, Unit::Index,     Latch::NoteOn, "Filter",    "50 Z-plane types; see docs/07-filter-types.md. Latched because a type change re-initialises the sections. Our decision." },
    { "filter", "freq",   "Filter Freq",  Scope::Layer, Type::Float,    0.0f,  255.0f,255.0f, kLinear, Unit::Raw,       Latch::Smooth, "Filter",    "THE MORPH AXIS. The hardware has no separate morph control: Freq drives both the morph position and the frequency shift, differently per type. Verified in both manuals; see docs/05-zplane-research.md." },
    { "filter", "q",      "Filter Q (note-on)", Scope::Layer, Type::Float, 0.0f, 127.0f, 0.0f, kLinear, Unit::Raw,     Latch::NoteOn, "Filter",    "LATCHED AT NOTE-ON, as the hardware does. Stated twice in both manuals and confirmed by the modulation destination list. Automate it freely between notes; it takes effect at the next note-on and is never smoothed. The label carries the warning because a generic host UI shows nothing else." },

    { "volenv",  "attack",  "Vol Attack",  Scope::Layer, Type::Float, 0.0f, 1.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Volume Env AHDS",  "Normalised stage rate, as the record stores it; shown as 0..127. ADR 0003: no integer range holds 36.8% of factory rates. The rate-to-seconds ladder is E-MU's printed table from the Proteus/1 manual p.116, not a Proteus 2000 measurement; see docs/12 §4." },
    { "volenv",  "hold",    "Vol Hold",    Scope::Layer, Type::Float, 0.0f, 1.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Volume Env AHDS",  "" },
    { "volenv",  "decay",   "Vol Decay",   Scope::Layer, Type::Float, 0.0f, 1.0f, 0.503937f, kLinear, Unit::Raw, Latch::NoteOn, "Volume Env AHDS",  "" },
    { "volenv",  "sustain", "Vol Sustain", Scope::Layer, Type::Int, 0.0f, 127.0f, 127.0f, kLinear, Unit::Raw, Latch::NoteOn, "Volume Env AHDS",  "A level, not a rate." },
    { "volenv",  "release", "Vol Release", Scope::Layer, Type::Float, 0.0f, 1.0f, 0.251969f, kLinear, Unit::Raw, Latch::NoteOn, "Volume Env R",     "" },

    { "filtenv", "attack",  "Filt Attack", Scope::Layer, Type::Float, 0.0f, 1.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env AHDS",  "" },
    { "filtenv", "hold",    "Filt Hold",   Scope::Layer, Type::Float, 0.0f, 1.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env AHDS",  "" },
    { "filtenv", "decay",   "Filt Decay",  Scope::Layer, Type::Float, 0.0f, 1.0f, 0.503937f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env AHDS",  "" },
    { "filtenv", "sustain", "Filt Sustain",Scope::Layer, Type::Int, 0.0f, 127.0f,  64.0f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env AHDS",  "" },
    { "filtenv", "release", "Filt Release",Scope::Layer, Type::Float, 0.0f, 1.0f, 0.251969f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env R",     "" },
    { "filtenv", "amount",  "Filt Env Amt",Scope::Layer, Type::Int,-100.0f,100.0f,  0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env R",     "Cord amount, +-100 (ADR 0003 part 3: measured max |amount| is exactly 100.0000 over 3,864,764 corpus cords, and the manual's PatchCord screen shows +-100). Drives Filter Freq, which is the morph axis, so a large amount sweeps the morph." },

    { "auxenv",  "attack",  "Aux Attack",  Scope::Layer, Type::Float, 0.0f, 1.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Aux Env AHDS",     "" },
    { "auxenv",  "hold",    "Aux Hold",    Scope::Layer, Type::Float, 0.0f, 1.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Aux Env AHDS",     "" },
    { "auxenv",  "decay",   "Aux Decay",   Scope::Layer, Type::Float, 0.0f, 1.0f, 0.503937f, kLinear, Unit::Raw, Latch::NoteOn, "Aux Env AHDS",     "" },
    { "auxenv",  "sustain", "Aux Sustain", Scope::Layer, Type::Int, 0.0f, 127.0f,  64.0f, kLinear, Unit::Raw, Latch::NoteOn, "Aux Env AHDS",     "" },
    { "auxenv",  "release", "Aux Release", Scope::Layer, Type::Float, 0.0f, 1.0f, 0.251969f, kLinear, Unit::Raw, Latch::NoteOn, "Aux Env R",        "" },
    { "auxenv",  "amount",  "Aux Env Amt", Scope::Layer, Type::Int,-100.0f,100.0f,  0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Aux Env R",        "How much of this envelope the layer's patch cords receive: 0 as stored, -100 none, +100 double. Routed through the matrix, not hard-wired, so it does nothing until a cord uses AuxEnv." },

    { "lfo1", "rate",      "LFO 1 Rate",      Scope::Layer, Type::Int,    0.0f, 127.0f, 64.0f, kLinear, Unit::Raw,   Latch::Block,  "LFO 1", "" },
    { "lfo1", "shape",     "LFO 1 Shape",     Scope::Layer, Type::Choice, 0.0f,  17.0f,  0.0f, kLinear, Unit::Index, Latch::NoteOn, "LFO 1", "kLfoShapes. Latched because a shape change mid-cycle steps the output. Our decision." },
    { "lfo1", "delay",     "LFO 1 Delay",     Scope::Layer, Type::Int,    0.0f, 127.0f,  0.0f, kLinear, Unit::Raw,   Latch::NoteOn, "LFO 1", "" },
    { "lfo1", "variation", "LFO 1 Variation", Scope::Layer, Type::Int,    0.0f, 127.0f,  0.0f, kLinear, Unit::Raw,   Latch::NoteOn, "LFO 1", "How much the rate differs from one note to the next." },

    { "lfo2", "rate",      "LFO 2 Rate",      Scope::Layer, Type::Int,    0.0f, 127.0f, 64.0f, kLinear, Unit::Raw,   Latch::Block,  "LFO 2", "" },
    { "lfo2", "shape",     "LFO 2 Shape",     Scope::Layer, Type::Choice, 0.0f,  17.0f,  0.0f, kLinear, Unit::Index, Latch::NoteOn, "LFO 2", "kLfoShapes" },
    { "lfo2", "delay",     "LFO 2 Delay",     Scope::Layer, Type::Int,    0.0f, 127.0f,  0.0f, kLinear, Unit::Raw,   Latch::NoteOn, "LFO 2", "" },
    { "lfo2", "variation", "LFO 2 Variation", Scope::Layer, Type::Int,    0.0f, 127.0f,  0.0f, kLinear, Unit::Raw,   Latch::NoteOn, "LFO 2", "" },
};
inline constexpr std::size_t kNumLayerSpecs = sizeof(kLayerSpecs) / sizeof(kLayerSpecs[0]);

// One patch cord. Repeated kNumCords times per layer. Three parameters, so one cord is one page
// of encoders with a spare.
inline constexpr Spec kCordSpecs[] = {
    { "cord", "source", "Source", Scope::Cord, Type::Choice,  0.0f,  76.0f,  0.0f, kLinear, Unit::Index, Latch::NoteOn, "Cord", "kModSources, which is proteus::ModSource. Latched: re-routing under a sounding voice jumps." },
    { "cord", "dest",   "Dest",   Scope::Cord, Type::Choice,  0.0f,  64.0f,  0.0f, kLinear, Unit::Index, Latch::NoteOn, "Cord", "kModDests, which is proteus::ModDest. A cord whose destination is Filter Res only takes effect at note-on, whatever the source does." },
    { "cord", "amount", "Amount", Scope::Cord, Type::Int,  -100.0f, 100.0f,  0.0f, kLinear, Unit::Raw,   Latch::Smooth, "Cord", "Hardware amount range, +-100 (ADR 0003 part 3). Every one of 3,755,844 layer cords and 108,920 preset cords in the corpus is inside it; the annotated -128..+127 was unreachable and cost knob resolution." },
};
inline constexpr std::size_t kNumCordSpecs = sizeof(kCordSpecs) / sizeof(kCordSpecs[0]);

// The front-panel macros. The hardware has four real-time controllers; macros 5 and 6 are ours.
// A macro has no destination of its own: it appears in the modulation source list, and the player
// routes it in the matrix. That is how the hardware does it and it keeps the macro count out of
// the routing logic.
inline constexpr Spec kMacroSpecs[] = {
    { "knob", "value", "Value", Scope::Macro, Type::Float, 0.0f, 127.0f, 64.0f, kLinear, Unit::Raw,   Latch::Smooth, "Macro", "Appears in kModSources as RT Knob N." },
    { "knob", "cc",    "CC",    Scope::Macro, Type::Int,   0.0f, 127.0f,  0.0f, kLinear, Unit::Index, Latch::Block,  "Macro", "Incoming CC number that drives this macro. Defaults from the hardware's real-time controllers for 1-4; 5 and 6 default to 0 (unassigned)." },
};
inline constexpr std::size_t kNumMacroSpecs = sizeof(kMacroSpecs) / sizeof(kMacroSpecs[0]);

// The performance strip's two envelope pages (ADR 0007). Each is an OFFSET that moves every layer of
// part 1's preset alike, in the panel's own 0..127 steps, and 0 is "as the preset stores it". They go
// back to 0 when a preset is loaded. The Synth page's envelope knobs are the other kind: one layer,
// and the preset's own number.
inline constexpr Spec kPerformanceSpecs[] = {
    { "ampenv",  "attack",  "Amp Env Attack",   Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Amp Env AHDS",    "Moves the whole preset. 0 is as stored." },
    { "ampenv",  "hold",    "Amp Env Hold",     Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Amp Env AHDS",    "Moves the whole preset. 0 is as stored." },
    { "ampenv",  "decay",   "Amp Env Decay",    Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Amp Env AHDS",    "Moves the whole preset. 0 is as stored." },
    { "ampenv",  "sustain", "Amp Env Sustain",  Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Amp Env AHDS",    "Moves the whole preset. 0 is as stored." },
    { "ampenv",  "release", "Amp Env Release",  Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Amp Env R",       "Moves the whole preset. 0 is as stored." },
    { "filtenv", "attack",  "Filter Env Attack", Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env AHDS", "Moves the whole preset. 0 is as stored." },
    { "filtenv", "hold",    "Filter Env Hold",  Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env AHDS", "Moves the whole preset. 0 is as stored." },
    { "filtenv", "decay",   "Filter Env Decay", Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env AHDS", "Moves the whole preset. 0 is as stored." },
    { "filtenv", "sustain", "Filter Env Sustain", Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env AHDS", "Moves the whole preset. 0 is as stored." },
    { "filtenv", "release", "Filter Env Release", Scope::Performance, Type::Int, -127.0f, 127.0f, 0.0f, kLinear, Unit::Raw, Latch::NoteOn, "Filter Env R",  "Moves the whole preset. 0 is as stored." },
    { "filtenv", "amount",  "Filter Env Amount", Scope::Performance, Type::Int, -100.0f, 100.0f, 0.0f, kLinear, Unit::Raw, Latch::Smooth, "Filter Env R",   "Extra filter envelope into every layer's cutoff." },
};
inline constexpr std::size_t kNumPerformanceSpecs = sizeof(kPerformanceSpecs) / sizeof(kPerformanceSpecs[0]);

/// Default CC numbers for the six macros. 1-4 are the hardware's four real-time controllers as
/// they arrive over MIDI; `docs/03-midi-spec.md` lists the CC map as an open question, so these
/// are the general-purpose controllers and are user-remappable, which is what that document asks
/// for.
///
/// 5 AND 6 ARE OURS, AND THAT IS A DELIBERATE DEVIATION. They used to default to 0, meaning
/// unassigned, because the hardware has no fifth or sixth real-time controller to copy. But a
/// macro nothing can reach is not a macro: a player with six knobs on their keyboard expects six
/// to work out of the box, and 25 and 26 continue the same undefined general-purpose block as
/// 21-24, so nothing standard is displaced. Still remappable, like the other four.
inline constexpr int kMacroDefaultCc[kNumMacros] = { 21, 22, 23, 24, 25, 26 };

// ---------------------------------------------------------------------------------------------
// Id composition. Not called on the audio thread.
// ---------------------------------------------------------------------------------------------

/// Builds the concrete id for one instance of a spec.
///
/// `part` and `layer` are 1-based, matching the ids a player sees. `index` is the 1-based cord or
/// macro number. Indices the scope does not use are ignored.
[[nodiscard]] inline std::string makeId(const Spec& spec, int part = 0, int layer = 0, int index = 0)
{
    std::string id;
    id.reserve(40);

    switch (spec.scope) {
        case Scope::Global: id += "global_"; break;
        case Scope::Fx:     id += "fx_";     break;
        case Scope::Seq:    id += "seq_";    break;
        case Scope::Part:
            id += "part" + std::to_string(part) + "_";
            break;
        case Scope::Layer:
            id += "part" + std::to_string(part) + "_l" + std::to_string(layer) + "_";
            break;
        case Scope::Cord:
            id += "part" + std::to_string(part) + "_l" + std::to_string(layer) + "_";
            break;
        case Scope::Macro:
        case Scope::Performance:
            id += "rt_";
            break;
    }

    id += spec.section;

    if (spec.scope == Scope::Cord) {
        // Two digits so cord ids sort in play order in a host's alphabetical parameter list.
        id += (index < 10 ? "0" : "") + std::to_string(index);
    } else if (spec.scope == Scope::Macro) {
        id += std::to_string(index);
    }

    id += "_";
    id += spec.control;
    return id;
}

/// Total parameter count, so a test can assert it and notice an accidental change.
[[nodiscard]] inline constexpr int totalParameterCount()
{
    const int perLayer = static_cast<int>(kNumLayerSpecs)
                       + kNumCords * static_cast<int>(kNumCordSpecs);
    return static_cast<int>(kNumGlobalSpecs)
         + static_cast<int>(kNumFxSpecs)
         + static_cast<int>(kNumSeqSpecs)
         + kNumParts * static_cast<int>(kNumPartSpecs)
         + kDeepEditParts * kNumLayers * perLayer
         + kNumMacros * static_cast<int>(kNumMacroSpecs)
         + static_cast<int>(kNumPerformanceSpecs);
}

/// True when the control's travel is non-linear, i.e. `skewCentre` names a real value.
[[nodiscard]] inline constexpr bool hasSkew(const Spec& spec)
{
    return spec.type == Type::Float && spec.skewCentre > spec.minValue;
}

/// Finds a spec by its section and control, so callers never index these tables by a magic number
/// that silently points at the wrong row when a parameter is inserted.
[[nodiscard]] inline const Spec* findSpec(const Spec* specs, std::size_t count,
                                          std::string_view section, std::string_view control)
{
    for (std::size_t i = 0; i < count; ++i)
        if (section == specs[i].section && control == specs[i].control) return &specs[i];
    return nullptr;
}

/// The row of a table a control sits in, for code that keeps one value per row. A control that is
/// not in the table is a compile error rather than a wrong row.
[[nodiscard]] consteval std::size_t layerSpecIndex(std::string_view section, std::string_view control)
{
    for (std::size_t i = 0; i < kNumLayerSpecs; ++i)
        if (section == kLayerSpecs[i].section && control == kLayerSpecs[i].control) return i;
    throw "no such layer control";
}

/// True when the engine must sample this value at note-on and hold it, rather than smoothing it.
[[nodiscard]] inline constexpr bool isNoteOnLatched(const Spec& spec)
{
    return spec.latch == Latch::NoteOn;
}

[[nodiscard]] inline constexpr const char* unitSuffix(Unit u)
{
    switch (u) {
        case Unit::Decibels:     return " dB";
        case Unit::Percent:      return " %";
        case Unit::Semitones:    return " st";
        case Unit::Cents:        return " ct";
        case Unit::Milliseconds: return " ms";
        case Unit::Seconds:      return " s";
        case Unit::Hertz:        return " Hz";
        case Unit::Bpm:          return " BPM";
        case Unit::Pan:
        case Unit::Raw:
        case Unit::Index:
        case Unit::None:         break;
    }
    return "";
}

[[nodiscard]] inline constexpr const char* latchName(Latch l)
{
    switch (l) {
        case Latch::Smooth: return "smooth";
        case Latch::Block:  return "block";
        case Latch::NoteOn: return "note-on";
    }
    return "?";
}

[[nodiscard]] inline constexpr const char* typeName(Type t)
{
    switch (t) {
        case Type::Float:  return "float";
        case Type::Int:    return "int";
        case Type::Bool:   return "bool";
        case Type::Choice: return "choice";
    }
    return "?";
}

/// Plugin state schema version, written into `getStateInformation`. Bump on any schema change;
/// `setStateInformation` must keep loading every older value (docs/11-live-performance.md: a
/// session that will not reload is a set that does not happen).
inline constexpr int kStateVersion = 4;

/// State schema history, so a migration can be written against something other than memory.
///   1  the original frozen contract (PR #2).
///   2  ADR 0003: envelope rate parameters became normalised floats in [0,1] (were Int 0..127),
///      and every cord-amount parameter became +-100 (was -128..+127). The cord source and
///      destination choice lists were also replaced with the manual's own (19 generic entries
///      became 77 and 65), because the previous lists named sources the engine had no way to
///      route and there was no matrix to route them into. Version 1 values are converted on
///      load; see `migrateEnvRateFromV1`, `migrateCordAmountFromV1`, `migrateModSourceFromV1`
///      and `migrateModDestFromV1`.
inline constexpr int kStateVersionEnvRateFloat = 2;

/// Version 3 added `global_engine_mode` (ADR 0006). A session written before it must come back as
/// CLASSIC, and it is not enough to rely on the parameter's default: `replaceState` leaves a
/// parameter absent from the incoming tree at whatever it currently holds, so an old session
/// loaded while the player has Modern selected would keep Modern and silently re-time its arps.
/// `setStateInformation` therefore writes Classic into the tree explicitly below this version.
inline constexpr int kStateVersionEngineMode = 3;

/// Version 4 (ADR 0007): the Synth page edits layers 1..4 one at a time, and the performance strip
/// gained its own eleven parameters. Before it, layer 1's filter and envelope knobs moved EVERY layer
/// and no other layer control was read at all, so an older session's other values mean nothing and
/// must not come back as edits. See `ProteusEmuProcessor::adoptRestoredKnobs`.
inline constexpr int kStateVersionLayerEdits = 4;

/// The envelope-rate display convention: the integer the hardware's front panel shows for a
/// normalised stage rate. The panel shows 0..127, the record stores twice that resolution, and
/// a third of factory values sit between even those steps -- so this ROUNDS and is for display
/// only. Never store what this returns. (ADR 0003 part 2.)
[[nodiscard]] inline constexpr int envRateDisplay(float rate01)
{
    const float clamped = rate01 < 0.0f ? 0.0f : (rate01 > 1.0f ? 1.0f : rate01);
    return static_cast<int>(clamped * 127.0f + 0.5f);
}

/// Inverse of `envRateDisplay`, for a UI that edits the panel integer.
[[nodiscard]] inline constexpr float envRateFromDisplay(int rate0to127)
{
    const int clamped = rate0to127 < 0 ? 0 : (rate0to127 > 127 ? 127 : rate0to127);
    return static_cast<float>(clamped) / 127.0f;
}

/// Version 1 stored envelope rates as the panel integer 0..127. Reading one as a [0,1] float
/// would clamp every value above 1 to "slowest", turning every saved attack into a 160-second
/// ramp -- silent on stage, which is why this conversion exists rather than a tolerated
/// mismatch. Values already inside [0,1] are passed through, so a v1 file whose rate happened
/// to be 0 or 1 survives either reading.
[[nodiscard]] inline constexpr float migrateEnvRateFromV1(float stored)
{
    if (stored <= 1.0f) return stored < 0.0f ? 0.0f : stored;
    return envRateFromDisplay(static_cast<int>(stored + 0.5f));
}

/// Version 1 allowed cord amounts in -128..+127. Nothing in the corpus ever used the extra
/// travel, but a player could have dialled it by hand, so it is clamped rather than rescaled:
/// rescaling would move every amount they ever set, clamping moves only the unreachable ends.
[[nodiscard]] inline constexpr float migrateCordAmountFromV1(float stored)
{
    return stored < -100.0f ? -100.0f : (stored > 100.0f ? 100.0f : stored);
}

/// Version 1's nineteen modulation sources, mapped onto the manual's list by NAME, not by index.
///
/// A choice parameter stores an index, so replacing a list silently rewrites every saved cord
/// unless the indices are translated. The v1 list was
/// `Off, Velocity, Key Number, Mod Wheel, Pitch Wheel, Channel Pressure, Poly Pressure,
///  RT Knob 1..6, LFO 1, LFO 2, Volume Env, Filter Env, Aux Env, Note-On Random`
/// and each entry maps to the nearest thing the hardware actually has. Two cases are not
/// one-to-one and both are resolved towards the hardware:
///   * `Channel Pressure` and `Poly Pressure` both become `Pressure`, because the manual's source
///     list has exactly one pressure source;
///   * a bare `Velocity` becomes `Vel +`, the manual's "(Normal)" polarity, since the v1 name
///     carried no polarity marker.
[[nodiscard]] inline constexpr int migrateModSourceFromV1(int storedIndex)
{
    constexpr int kMap[] = {
        0,   // Off              -> Off
        3,   // Velocity         -> Vel +
        1,   // Key Number       -> Key +
        10,  // Mod Wheel        -> ModWhl
        9,   // Pitch Wheel      -> PitchWhl
        8,   // Channel Pressure -> Pressure
        8,   // Poly Pressure    -> Pressure
        12, 13, 14, 15, 16, 17,   // RT Knob 1..6 -> MIDI A..F
        48,  // LFO 1            -> LFO 1 +
        50,  // LFO 2            -> LFO 2 +
        39,  // Volume Env       -> VolEnv +
        42,  // Filter Env       -> FilEnv +
        45,  // Aux Env          -> AuxEnv +
        55,  // Note-On Random   -> KeyRand1
    };
    constexpr int kCount = static_cast<int>(sizeof(kMap) / sizeof(kMap[0]));
    if (storedIndex < 0 || storedIndex >= kCount) return 0;   // unknown -> Off, never a crash
    return kMap[storedIndex];
}

/// The same for version 1's nineteen destinations. One entry has no counterpart: `FX Send` is not
/// a modulation destination on this hardware at all — the send is the layer's Mix Output page —
/// so a cord that pointed at it becomes `Off` rather than being aimed at something else.
[[nodiscard]] inline constexpr int migrateModDestFromV1(int storedIndex)
{
    constexpr int kMap[] = {
        0,   // Off               -> Off
        3,   // Pitch             -> Pitch
        11,  // Volume            -> AmpVol
        12,  // Pan               -> AmpPan
        9,   // Filter Freq       -> FiltFreq
        10,  // Filter Res        -> FiltRes
        15, 16, 17,   // Vol Env Attack / Decay / Release
        19, 20, 21,   // Filt Env Attack / Decay / Release
        24, 25, 26,   // Aux Env Attack / Decay / Release
        28,  // LFO 1 Rate        -> LFO 1 Rate
        29,  // LFO 2 Rate        -> LFO 2 Rate
        6,   // Sample Start      -> SStart
        0,   // FX Send           -> Off (no such destination; see above)
    };
    constexpr int kCount = static_cast<int>(sizeof(kMap) / sizeof(kMap[0]));
    if (storedIndex < 0 || storedIndex >= kCount) return 0;
    return kMap[storedIndex];
}

}  // namespace proteus::params
