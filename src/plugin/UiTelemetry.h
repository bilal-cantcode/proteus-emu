// What the audio thread tells the UI.
//
// `docs/11-live-performance.md`: zero allocation, zero locks, zero file IO on the audio thread,
// "not nearly zero". So the audio thread's only contact with the UI is a relaxed atomic store
// into this struct, and the editor's `juce::Timer` reads it at 30-60 Hz. There is no queue to
// overflow, no lock to contend and nothing to free. A torn read costs one stale frame of a meter,
// which nobody can see.
//
// Everything here is `std::atomic` of a type that is lock-free on both targets we ship
// (arm64 macOS, arm64 Linux). The static_asserts below fail the build if that ever stops being
// true, rather than letting a mutex appear silently inside an atomic on some future platform.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "proteus/ParameterIds.h"

namespace proteus::ui {

inline constexpr int kMaxMeterParts = params::kNumParts;
inline constexpr int kNumEnvelopes  = 3;  ///< volume, filter, aux
inline constexpr int kNumLfos       = 2;

/// Written only by the audio thread, read only by the UI timer. Never the other way round.
struct Telemetry {
    // --- output metering -------------------------------------------------------------------
    std::atomic<float> peakLeft{0.0f};
    std::atomic<float> peakRight{0.0f};

    // --- voices ----------------------------------------------------------------------------
    std::atomic<int> activeVoices{0};
    std::atomic<int> voiceLimit{0};

    /// Per-part activity, 0..1. Decayed by the audio thread so the UI needs no state of its own.
    std::array<std::atomic<float>, kMaxMeterParts> partLevel{};

    // --- transport, for the sequencer playhead ------------------------------------------------
    //
    // The audio thread stores the host's position and nothing else. Turning a position into a
    // step index needs the pattern's duration table, so that happens on the UI thread, where a
    // branchy walk over 32 steps costs nothing and cannot hurt anybody. The audio thread does one
    // store; the UI does the thinking.
    std::atomic<double> ppqPosition{0.0};
    std::atomic<bool>   transportRunning{false};
    std::atomic<double> hostBpm{120.0};

    // --- modulator readouts ------------------------------------------------------------------
    //
    // Per layer. The engine does not write these yet, so they read zero and the UI draws no
    // live dot on the envelope and LFO panels. The panels still draw the shape, because the shape
    // comes from the parameters and is what the player is editing.
    std::array<std::array<std::atomic<float>, kNumEnvelopes>, params::kNumLayers> envLevel{};
    std::array<std::array<std::atomic<float>, kNumLfos>, params::kNumLayers> lfoValue{};

    /// Set true once the engine starts writing `envLevel` / `lfoValue`, so the UI can tell
    /// "idle" from "not implemented" and never draws a readout it cannot justify.
    std::atomic<bool> modulatorsLive{false};

    void reset() noexcept
    {
        peakLeft.store(0.0f, std::memory_order_relaxed);
        peakRight.store(0.0f, std::memory_order_relaxed);
        activeVoices.store(0, std::memory_order_relaxed);
        for (auto& p : partLevel) p.store(0.0f, std::memory_order_relaxed);
        for (auto& layer : envLevel)
            for (auto& e : layer) e.store(0.0f, std::memory_order_relaxed);
        for (auto& layer : lfoValue)
            for (auto& l : layer) l.store(0.0f, std::memory_order_relaxed);
        ppqPosition.store(0.0, std::memory_order_relaxed);
        transportRunning.store(false, std::memory_order_relaxed);
    }
};

static_assert(std::atomic<float>::is_always_lock_free,
              "UI telemetry must not take a lock on the audio thread");
static_assert(std::atomic<int>::is_always_lock_free,
              "UI telemetry must not take a lock on the audio thread");
static_assert(std::atomic<bool>::is_always_lock_free,
              "UI telemetry must not take a lock on the audio thread");
static_assert(std::atomic<double>::is_always_lock_free,
              "UI telemetry must not take a lock on the audio thread");

}  // namespace proteus::ui
