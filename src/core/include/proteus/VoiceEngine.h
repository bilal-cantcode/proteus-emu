// VoiceEngine.h — the bounded voice pool, note allocation and stealing.
//
// SHAPE. kMaxVoices voices, held as kNumGroups batches of kLanes (4), because
// docs/05 measured batched voices at ~4.6% of a Pi 4 core against ~25% one at a
// time. The engine allocates by *voice index* and translates to (group, lane); no
// caller ever sees a single-voice object, because there isn't one.
//
// WHAT THE AUDIO THREAD IS ALLOWED TO DO (docs/11):
//   * read one atomic pointer to a preset selection and dereference it;
//   * walk the already-resolved layers and zones of the bank that pointer names;
//   * copy a SampleRef (48 trivially-copyable bytes) and an EnvShape into a lane.
// It does not allocate, lock, open a file, throw, or look anything up by id. Every
// zone's `const SampleRef*` was resolved once at load, by Bank.
//
// PRESET PUBLICATION. `publishPreset()` runs on the loader thread. It fills one of
// kPublishSlots selection records that live inside this object and then stores a
// pointer to it with release semantics; the audio thread does one acquire load.
// The slots are members, so the pointer the audio thread holds is always valid
// memory — there is no lifetime race on the *selection*. Rotating through four
// slots means the audio thread would have to be stalled across four consecutive
// publishes before a record it is reading could be rewritten, and even then every
// field is bounds-checked against the bank's own vectors before it is used, so the
// worst case is a note that plays the wrong preset for one note-on, not a crash.
//
// BANK LIFETIME IS THE CALLER'S. The engine never owns, copies or frees a Bank, and
// never touches one on the audio thread beyond indexing its vectors. docs/11: "Old
// data is reclaimed later, never freed under the audio thread." A caller swapping
// banks must keep the outgoing Bank alive until no voice can still reference it —
// `allNotesOff()` followed by one render block is the handshake.
//
// VOICE STEALING, per docs/02 ("bounded voice pool, oldest-quietest-released first,
// with a short fade to avoid clicks. No allocation"): the victim is faded over
// kStealFadeSeconds rather than cut, and the note that stole it is parked in that
// voice's `pending` record and started the moment the fade finishes. The cost is
// that a stolen note's onset is late by the fade length; the alternative is a click,
// and docs/11 ranks clicks with dropouts.
#pragma once

#include <atomic>
#include <cstdint>

#include "proteus/Bank.h"
#include "proteus/Envelope.h"
#include "proteus/Voice.h"

namespace proteus {

class VoiceEngine {
public:
    static constexpr int kLanes     = 4;
    static constexpr int kMaxVoices = 64;                    // docs/00: 32-64
    static constexpr int kNumGroups = kMaxVoices / kLanes;
    /// Render granularity, and therefore how promptly a stolen voice's pending note
    /// can start once its fade has finished.
    static constexpr int kRenderChunk = VoiceGroup<kLanes>::kChunk;
    static constexpr int kPublishSlots = 4;

    /// A single note can match several zones (the hardware layers up to four deep).
    /// Capped so one key cannot swallow the pool and starve the rest of the keyboard.
    static constexpr int kMaxZonesPerNote = 8;

    /// Short enough not to be heard as a release, long enough that the level change
    /// per sample is far below a click at any buffer size.
    static constexpr float kStealFadeSeconds = 0.004f;

    /// Per-voice headroom so 64 voices of full-scale sample data cannot leave the
    /// bus clipped before a DCA or part volume exists to control it. Not a mix
    /// decision — those belong to the part/DCA pass.
    static constexpr float kVoiceHeadroom = 0.5f;

    VoiceEngine() = default;
    VoiceEngine(const VoiceEngine&) = delete;
    VoiceEngine& operator=(const VoiceEngine&) = delete;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    // ---------------- loader thread ----------------

    /// Points the engine at `presetIndex` of `bank`. Validates the index here, off
    /// the audio thread, and publishes atomically. Passing a null bank, or an index
    /// the bank does not have, selects nothing and returns false; the previously
    /// published selection is left alone in that case.
    bool publishPreset(const Bank* bank, std::uint16_t presetIndex) noexcept;
    /// Publishes "no preset". Running voices keep their already-copied SampleRefs
    /// and finish normally; no new note finds anything to play.
    void clearPreset() noexcept;

    /// The envelope a voice starts with WHEN ITS LAYER HAS NO COMPILED PROGRAM — a bank whose
    /// parameter chunks did not read, or a test that publishes a synthetic bank. Every layer that
    /// did parse brings its own six-stage volume envelope through `Bank::layerProgram`, so this
    /// is now the fallback and the player's own envelope page rather than the only envelope in
    /// the instrument.
    ///
    /// NOT SAFE TO CHANGE WHILE RENDERING. It is a 48-byte struct read by noteOn()
    /// on the audio thread, so writing it concurrently is a data race. Set it during
    /// setup, before the host starts calling render(). When real per-layer envelope
    /// data arrives it travels with the zone, through the same atomically-published
    /// preset pointer as everything else, and this setter goes away.
    void setDefaultEnvelope(const EnvShape& shape) noexcept { defaultEnv_ = shape; }
    const EnvShape& defaultEnvelope() const noexcept { return defaultEnv_; }

    // ---------------- audio thread ----------------

    /// The voice filter, for every voice in the pool.
    ///
    /// THE LATCH IS THE HARDWARE'S, NOT A SIMPLIFICATION. Type and Q are latched into
    /// a voice at its note-on and never move under it; Freq is the single live axis
    /// and drives both the morph position and the frequency shift (docs/05, and
    /// `ZPlaneFilter.h` has no setQ() so nothing can get this wrong quietly). Calling
    /// the first two mid-note is correct and does nothing audible until the next key.
    ///
    /// `modelIndex` is 1..50 as docs/07 numbers the types; 0 is no filter, which is a
    /// real state and the pool's default. WHAT IT IS NOT: it is not the code a preset
    /// stores. ADR 0003 measured 54 distinct stored codes running to 163, half of them
    /// the bypass code, and deliberately left the code-to-type mapping open until it
    /// can be closed against Proteus VX. Nothing here invents one.
    ///
    /// Freq is routed per block — the filter recomputes coefficients once per
    /// 32-sample control block — so call it once per render block, not per sample.
    void setFilterType(int modelIndex) noexcept;
    void setFilterQ01(float q01) noexcept;
    void setFilterFreq01(float freq01) noexcept;

    int   filterType() const noexcept { return filterType_; }
    float filterQ01() const noexcept { return filterQ01_; }
    float filterFreq01() const noexcept { return filterFreq01_; }

    /// Mono-timbral for this pass: one preset, no channel routing. 16 parts are a
    /// later pass and will own 16 of these, which is why nothing here is static.
    void noteOn(std::uint8_t note, std::uint8_t velocity) noexcept;
    void noteOff(std::uint8_t note) noexcept;
    /// MIDI panic. Every voice silent immediately, every pending note dropped.
    /// docs/11: "A stuck note is a bug of the same severity as a crash."
    void allNotesOff() noexcept;

    /// Clears `left`/`right` and renders into them.
    void render(float* left, float* right, int numSamples) noexcept;

    // ---------------- diagnostics, not on the audio path ----------------
    int activeVoiceCount() const noexcept;
    int pendingVoiceCount() const noexcept;
    unsigned long long stealCount() const noexcept { return steals_; }
    unsigned long long droppedNoteCount() const noexcept { return dropped_; }
    /// Chunks in which the filter produced a non-finite sample, over the whole pool.
    /// Expected to be zero; see VoiceGroup::filterFaults().
    unsigned long long filterFaultCount() const noexcept;
    void clearCounters() noexcept;
    bool hasPreset() const noexcept { return live_.load(std::memory_order_acquire) != nullptr; }
    std::uint16_t presetIndex() const noexcept;

private:
    struct PresetSelection {
        const Bank*   bank{nullptr};
        std::uint32_t firstLayer{0};
        std::uint32_t layerCount{0};
        std::uint16_t presetIndex{0};
    };

    /// A note waiting for the voice it stole to finish fading.
    struct Pending {
        const SampleRef* sample{nullptr};
        /// The layer's compiled parameters, or null to play it with `defaultEnv_`. A pointer
        /// into the Bank, like `sample`, and covered by the same retire-don't-free handshake.
        const LayerProgram* program{nullptr};
        EnvShape env{};
        std::uint8_t rootKey{60};
        std::uint8_t note{0};
        std::uint8_t velocity{0};
        float gain{0.0f};
        bool valid{false};
    };

    int  allocateVoice() noexcept;            ///< free slot, else -1
    int  chooseVictim() const noexcept;       ///< oldest-quietest-released first
    void startVoice(int voice, const SampleRef* sample, std::uint8_t rootKey,
                    std::uint8_t note, std::uint8_t velocity, float gain,
                    const LayerProgram* program) noexcept;
    void launchPending() noexcept;

    VoiceGroup<kLanes>& group(int voice) noexcept { return groups_[voice / kLanes]; }
    const VoiceGroup<kLanes>& group(int voice) const noexcept { return groups_[voice / kLanes]; }
    static constexpr int laneOf(int voice) noexcept { return voice % kLanes; }

    double sampleRate_ = 48000.0;

    VoiceGroup<kLanes> groups_[kNumGroups]{};

    std::uint8_t  note_[kMaxVoices]{};
    std::uint64_t order_[kMaxVoices]{};     ///< note-on sequence number; 0 == never used
    Pending       pending_[kMaxVoices]{};

    std::uint64_t nextOrder_ = 1;

    EnvShape defaultEnv_ = EnvShape::ahdsr(0.003f, 0.0f, 0.0f, 1.0f, 0.120f);

    PresetSelection slots_[kPublishSlots]{};
    unsigned nextSlot_ = 0;                             ///< loader thread only
    std::atomic<const PresetSelection*> live_{nullptr};

    // Filter selection, mirrored into every group. Held here as well so the engine can
    // answer what it is set to without reaching into a group.
    int   filterType_   = 0;
    float filterQ01_    = 0.0f;
    float filterFreq01_ = 1.0f;

    unsigned long long steals_ = 0;
    unsigned long long dropped_ = 0;
};

}  // namespace proteus
