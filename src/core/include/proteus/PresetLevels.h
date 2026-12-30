#pragma once

// ---------------------------------------------------------------------------
// LEVEL MATCHING, SECOND STAGE.
//
// `Bank::computePresetTrims()` sets every preset a trim from its own structure -- a stack of
// sample peaks and layer gains. That is cheap, needs no engine, and is always right about which
// key is the loud one, but it has to be conservative: a stack of peaks overstates a preset whose
// layers peak at different instants, by as much as 7x and as little as nothing, so aiming it at
// full scale would clip and aiming it low leaves the library 9 dB quieter than it needs to be.
//
// This stage removes the guess. It plays each preset's own loudest key at full velocity through a
// real engine, on the loader thread, and sets the trim from the peak that comes back. Measured
// over the corpus: 7,331 presets in about 5 s, roughly 0.7 s for an average ROM, because the
// engine renders a single voice some 600x faster than real time.
//
// WHAT IT DOES NOT TOUCH: anything inside a preset. One scalar per preset, as before.
//
// WHAT IT ASSUMES: the filter page where it ships. A player who opens the filter page and raises
// Q changes the level, which is what a filter is for; the trims are matched for the default
// position and nothing can match them for all fifty models at once.
// ---------------------------------------------------------------------------

#include "proteus/Bank.h"
#include "proteus/Envelope.h"

namespace proteus {

/// The engine state the trims are matched FOR. Defaults describe the plugin's own parameter
/// defaults: `part1_l1_filter_type` at choice 1 (engine model 2), `filter_freq` at 255 of 255,
/// `filter_q` at 0 of 127.
struct CalibrationState {
    int   modelIndex = 2;
    float freq01     = 1.0f;
    float q01        = 0.0f;

    /// The envelope a layer is played with when its own volume envelope was not usable -- 99
    /// layers of the corpus. It MATTERS to the trim, and the caller has to pass its own: a
    /// default-constructed `EnvShape` is the engine's own stock envelope, but the plugin builds
    /// its default from the volume-envelope page, and the two are not the same shape.
    /// `Beat Garden / Xylophone` peaks at 0.900 under one and 1.228 under the other, which is a
    /// preset over full scale for no reason visible in its own data.
    EnvShape defaultEnvelope{};
};

/// Overwrites every preset's `trimGain` with a measured one. Loader thread only: it builds an
/// engine, allocates, and renders. Safe to call on a bank nothing is playing yet -- which is the
/// only moment it is correct, because it is the moment `Bank::load` returns.
void calibrateBankLevels(Bank& bank, CalibrationState state = {}) noexcept;

}  // namespace proteus
