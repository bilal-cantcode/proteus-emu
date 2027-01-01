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
// This stage removes the guess. It plays the preset's own notes through a real engine and sets the
// trim from the peak that comes back.
//
// WHEN IT RUNS. Playing a whole ROM takes seconds and a player opening one will not wait for that.
// So the bank is published as soon as it has parsed, with the structural trims standing in, and the
// measuring is done around it:
//
//   restoreLevels(...)                    last time's answers, if this is the same file
//   calibratePreset(bank, selected)       tens of milliseconds, BEFORE that preset is published
//   ... publish the bank ...
//   calibrateBankLevels(bank, state, run) everything else, on a background thread
//   saveLevels(...)                       when it returns true
//
// A selected preset takes its trim when it is published, so `calibratePreset` comes before
// `publishPreset` every time a preset is chosen. It returns at once for one already measured.
//
// WHAT IT DOES NOT TOUCH: anything inside a preset. One scalar per preset, as before.
//
// WHAT IT ASSUMES: the filter page where it ships. A player who opens the filter page and raises
// Q changes the level, which is what a filter is for; the trims are matched for the default
// position and nothing can match them for all fifty models at once.
// ---------------------------------------------------------------------------

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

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

/// Measures presets one at a time. Holds the engines that do it, which are large and take a moment to
/// set up, so keep one for a run of presets. One thread at a time may use one calibrator; any number
/// of calibrators may work on one bank. NEVER on the audio thread: it allocates and renders.
class PresetCalibrator {
public:
    explicit PresetCalibrator(const CalibrationState& state = {});
    ~PresetCalibrator();
    PresetCalibrator(const PresetCalibrator&) = delete;
    PresetCalibrator& operator=(const PresetCalibrator&) = delete;

    /// Measures one preset and sets its trim. True when the preset is measured on return, whether
    /// this call did it, an earlier one did, or another thread was in the middle of it (this waits).
    /// False if `index` is out of range or `stop` was raised first, and then the trim is as it was.
    /// The bank may be playing throughout: the trim goes straight from the old value to the new.
    bool calibrate(Bank& bank, std::size_t index, const std::atomic<bool>* stop = nullptr) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// One preset, for a caller without a calibrator to hand.
bool calibratePreset(Bank& bank, std::size_t index, const CalibrationState& state = {},
                     const std::atomic<bool>* stop = nullptr);

/// How a whole-bank run behaves.
struct CalibrationRun {
    /// Raise this to make the run return within a few milliseconds. Do so, and WAIT for the run to
    /// return, before freeing the bank.
    const std::atomic<bool>* stop = nullptr;
    /// Threads to use. 0 is one per core up to eight, for when nothing else is happening; use 1 or 2
    /// while the bank is being played, so the audio thread keeps its core.
    int workers = 0;
};

/// Measures every preset not yet measured. True when all of them are, false if it was stopped.
bool calibrateBankLevels(Bank& bank, CalibrationState state = {}, CalibrationRun run = {}) noexcept;

// ---------------------------------------------------------------------------
// Keeping the answers
// ---------------------------------------------------------------------------

/// RAISE THIS whenever a change to the engine, the filters or the calibration can move a level.
/// Saved levels from another version are refused, and the bank is measured afresh.
inline constexpr std::uint32_t kCalibrationVersion = 1;

/// Identifies what a set of saved levels belongs to: this file, as it was, under this version and
/// this calibration state. Times in any unit, as long as it is always the same one.
std::uint64_t calibrationKey(std::uint64_t fileSizeBytes, std::int64_t modifiedTime,
                             const CalibrationState& state = {}) noexcept;

/// The measured levels as bytes: 24 and four per preset. Presets not measured yet are marked as
/// such, so the result of a run that was stopped is worth keeping too.
std::vector<std::uint8_t> saveLevels(const Bank& bank, std::uint64_t key);

/// Puts saved levels back. False, with the bank untouched, if the bytes are damaged or belong to
/// another file, version or state. Presets that were saved unmeasured stay unmeasured.
bool restoreLevels(Bank& bank, std::uint64_t key, const std::uint8_t* data, std::size_t size) noexcept;

}  // namespace proteus
