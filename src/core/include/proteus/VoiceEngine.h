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

// ---------------------------------------------------------------------------------------------
// THIS OBJECT DOES NOT GO ON THE STACK.
// ---------------------------------------------------------------------------------------------
// `sizeof(VoiceEngine)` is about 456 KB: 32 voice groups of ~13.8 KB each, nearly all of it the
// per-lane scratch that `renderChunk` works in. The plugin holds one as a member of its
// processor, which the host heap-allocates, so production has always been fine.
//
// A LOCAL is not. It was 228 KB while `kMaxVoices` was 64 and it doubled with the voice count,
// and the way that surfaced is worth recording: on Linux arm64, nine of the multitimbral tests
// died with SIGABRT or SIGSEGV while *skipping*. GCC reserves the whole frame on entry, so the
// 456 KB was already committed when Catch2's `SKIP` threw, and the throw had no stack left to
// unwind in -- "terminate called after throwing an instance of 'Catch::TestSkipException'". The
// same tests passed on macOS arm64 and on x86_64, which is exactly the shape of a latent crash
// that would have waited to happen on a Pi.
//
// So: `auto e = std::make_unique<VoiceEngine>();`, never `VoiceEngine e;`.
class VoiceEngine {
public:
    static constexpr int kLanes = 4;

    /// The manual's opening line: "128 voice polyphony... 128 different instrument lines can be
    /// played at once". This was 64, and docs/00 said 32-64, which was half the machine. Raised
    /// here rather than separately because ADR 0004 ties it to the shared pool: sixteen parts
    /// competing for 64 voices starves, and for 128 it mostly does not.
    ///
    /// NOTE the cost, which is why this did not happen earlier: the worst case doubles, and
    /// docs/02's CPU budget table is still TODO for every target. The Pi measurement is
    /// outstanding and this number is the reason it matters.
    static constexpr int kMaxVoices = 128;
    static constexpr int kNumGroups = kMaxVoices / kLanes;

    /// Sixteen parts, one per MIDI channel (ADR 0004: 32 channels declined deliberately).
    static constexpr int kNumParts = 16;
    /// Main, Sub 1, Sub 2 — the hardware's three programmable stereo pairs.
    static constexpr int kNumBuses = VoiceGroup<kLanes>::kNumBuses;
    /// Render granularity, and therefore how promptly a stolen voice's pending note
    /// can start once its fade has finished.
    static constexpr int kRenderChunk = VoiceGroup<kLanes>::kChunk;
    static constexpr int kPublishSlots = 4;

    /// A single note can match several zones (the hardware layers up to four deep).
    /// Capped so one key cannot swallow the pool and starve the rest of the keyboard.
    /// Defined by `Bank`, which has to predict the same stack to compute a preset's trim.
    static constexpr int kMaxZonesPerNote = Bank::kMaxZonesPerNote;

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
    bool publishPreset(int part, const Bank* bank, std::uint16_t presetIndex) noexcept;
    /// Publishes "no preset" for one part. Running voices keep their already-copied SampleRefs
    /// and finish normally; no new note on that part finds anything to play.
    void clearPreset(int part) noexcept;

    // --- the macro knobs ------------------------------------------------------------------
    //
    // Six knobs, each wired to one modulation destination for the WHOLE patch. They are not
    // patch cords: a cord belongs to one layer and a preset can have all 24 of its cords in use,
    // so routing a macro through one would reach a single layer and sometimes not even that.
    // These are summed into the matrix's own value inside `VoiceGroup::updateModulation`, which
    // runs once a control block, so a knob moves every sounding layer at once and does it under
    // a held note.
    //
    // ONLY DESTINATIONS THE ENGINE APPLIES PER BLOCK ARE OFFERED. Filter RESONANCE is not among
    // them and cannot be: the hardware latches it at note-on and `ZPlaneFilter` has no per-lane
    // Q setter at all -- Q is baked into the coefficient set when the note starts. A "resonance"
    // macro would be a knob that does nothing until the next note, which is the opposite of what
    // a macro is for.
    static constexpr int kNumMacros = 6;

    /// What each macro drives, in knob order. Fixed for now; making it selectable means new
    /// parameter ids and so an ADR (docs/01 rule 4).
    static constexpr ModDest kMacroDest[kNumMacros] = {
        ModDest::FilterFreq,   ///< 1 MORPH   -- the Z-plane axis, the most expressive one here
        ModDest::Lfo1Rate,     ///< 2 LFO 1
        ModDest::Lfo2Rate,     ///< 3 LFO 2
        ModDest::FinePitch,    ///< 4 DETUNE  -- cents, so it thickens rather than transposes
        ModDest::AmpPan,       ///< 5 PAN
        ModDest::AmpVolume,    ///< 6 LEVEL
    };

    /// What each macro is CALLED, in the same order. The hardware prints no names on these --
    /// its real-time knobs are bare modulation sources whose meaning each preset decides, and
    /// the scribble strips are user text. Ours drive fixed destinations, so they get the
    /// destination's name: a knob labelled "Macro 4" tells a player nothing.
    static constexpr const char* kMacroName[kNumMacros] = {
        "MORPH", "LFO 1 RATE", "LFO 2 RATE", "DETUNE", "PAN", "LEVEL",
    };

    /// Sets one macro from the knob's own 0..127. CENTRE IS 64 AND MEANS NO CHANGE -- that is
    /// already the parameter's default, so a patch loads neutral and each knob moves the sound
    /// both ways from the middle. Out-of-range values are clamped, never wrapped.
    void setMacro(int index, float value0to127) noexcept;

    /// Which part the macro knobs reach: a part index, or -1 for all of them. ADR 0006 -- Classic
    /// passes the selected part, Modern passes -1. Recomputes the offsets, so it is safe to call
    /// every block with an unchanged value.
    void setMacroScope(int part) noexcept;

    /// Every macro back to neutral. Called when a macro should stop contributing at all.
    void clearMacros() noexcept;

    /// True when any part's live selection still names `bank`, so a note-on could walk into it.
    /// THE QUESTION A RECLAIMER HAS TO ASK: "no voice is sounding" says nothing about the NEXT
    /// note-on, which reads the selection and dereferences the bank it names. Callable from any
    /// thread. Null is never referenced, so `referencesBank(nullptr)` is false.
    [[nodiscard]] bool referencesBank(const Bank* bank) const noexcept;

    /// Part 0, for a single-part session and for tests written before parts existed.
    bool publishPreset(const Bank* bank, std::uint16_t presetIndex) noexcept {
        return publishPreset(0, bank, presetIndex);
    }
    void clearPreset() noexcept { clearPreset(0); }

    // ---------------- per-part mixer and gates ----------------
    //
    // ADR 0004 section 4 settled this set. These are plain values, read on the audio thread when
    // a note starts and written from the message thread, exactly like `setDefaultEnvelope` and
    // the filter page: each is a single aligned scalar, so a reader sees the old value or the new
    // one and never half of each. Nothing here allocates or locks.
    //
    // `fxaSend`/`fxbSend` are the part's own send faders, 0..100, over what the preset stores. See
    // `EffectsRack::playerSend` and `kNeutralSendA`.
    /// Where the two faders leave the preset's sends alone: their parameters' defaults.
    static constexpr float kNeutralSendA = 25.0f;
    static constexpr float kNeutralSendB = 0.0f;
    struct PartState {
        float        volume{1.0f};      ///< linear, applied as a note-on gain
        float        pan{0.0f};         ///< -64..+63, the hardware's units; added to the preset's
        bool         mute{false};
        bool         solo{false};
        int          transpose{0};      ///< semitones, -24..+24
        std::uint8_t keyLow{0}, keyHigh{127};
        std::uint8_t velLow{1}, velHigh{127};
        std::uint8_t outputBus{0};      ///< 0 Main, 1 Sub 1, 2 Sub 2
        float        fxaSend{kNeutralSendA};
        float        fxbSend{kNeutralSendB};
    };

    /// Not safe to call while rendering for anything but these scalars; see the note above.
    void setPart(int part, const PartState& state) noexcept;
    [[nodiscard]] const PartState& partState(int part) const noexcept;

    /// True when any part is soloed, which mutes every part that is not.
    [[nodiscard]] bool anySoloed() const noexcept;
    /// Whether `part` would sound right now, accounting for its own mute and anyone's solo.
    [[nodiscard]] bool partAudible(int part) const noexcept;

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
    /// THESE THREE ARE FOR VOICES WITH NO LAYER PROGRAM ONLY. A preset's layers bring their own
    /// filter and the player's changes to it arrive through `setPlayerEdits`.
    ///
    /// `modelIndex` is 1..50 as docs/07 numbers the types; 0 is no filter.
    ///
    /// Freq is routed per block — the filter recomputes coefficients once per
    /// 32-sample control block — so call it once per render block, not per sample.
    void setFilterType(int modelIndex) noexcept;
    void setFilterQ01(float q01) noexcept;
    void setFilterFreq01(float freq01) noexcept;

    /// What the player has changed about part 1's preset. Audio thread, once per block. Neutral by
    /// default, and then presets play exactly as stored.
    void setPlayerEdits(const PlayerEdits& edits) noexcept { edits_[editSlot_] = edits; }
    /// A new preset has arrived: notes from here on start with no edits, and notes still sounding
    /// from the last one keep the edits they have instead of jumping back to their preset.
    void beginPlayerEdits() noexcept {
        editSlot_ = (editSlot_ + 1) % kEditSlots;
        edits_[editSlot_] = PlayerEdits{};
    }
    [[nodiscard]] const PlayerEdits& playerEdits() const noexcept { return edits_[editSlot_]; }
    /// One part's wheels, pedals and pressure. Audio thread; a held note follows them.
    ///
    /// THE SUSTAIN PEDAL IS IN HERE, as foot switch 1. While a voice's layer is sustained its key-up is
    /// remembered instead of acted on, and the call that lifts the pedal releases every such voice.
    void setPartControllers(int part, const PartControllers& c) noexcept;
    [[nodiscard]] PartControllers partControllers(int part) const noexcept {
        return part >= 0 && part < kNumParts ? controllers_[part] : PartControllers{};
    }

    /// The tempo that note-value delays and LFO rates follow. Audio thread, once per block.
    void setTempo(double bpm) noexcept {
        if (!(bpm >= 10.0 && bpm <= 1000.0) || bpm == bpm_) return;
        bpm_ = bpm;
        for (auto& g : groups_) g.setBeatSeconds(60.0 / bpm);
    }

    /// Where the host's song is, in quarter notes, at the start of the next render. Without one the clock
    /// runs on from where it was, so the clock sources move whether or not anything is playing.
    void setSongPosition(double beats) noexcept { beat_ = beats; }

    int   filterType() const noexcept { return filterType_; }
    float filterQ01() const noexcept { return filterQ01_; }
    float filterFreq01() const noexcept { return filterFreq01_; }

    /// Plays on `part`, 0..kNumParts-1. Out-of-range parts are ignored rather than clamped to
    /// part 0 — a note arriving on a channel the instrument does not have should be silent, not
    /// land somewhere surprising.
    ///
    /// The part's gates are applied HERE and in this order: solo, mute, key range, velocity
    /// range, then transpose. Range is tested against the note as PLAYED and transpose applied
    /// after, because that is what makes a keyboard split behave — the split point is where the
    /// player's fingers are, not where the part has been shifted to.
    void noteOn(int part, std::uint8_t note, std::uint8_t velocity) noexcept;
    void noteOff(int part, std::uint8_t note) noexcept;
    /// Every voice of one part silent immediately; other parts keep playing.
    void allNotesOff(int part) noexcept;

    /// Part 0, for a single-part session and for every test written before parts existed.
    void noteOn(std::uint8_t note, std::uint8_t velocity) noexcept { noteOn(0, note, velocity); }
    void noteOff(std::uint8_t note) noexcept { noteOff(0, note); }

    /// MIDI panic. Every voice of every part silent immediately, every pending note dropped.
    /// docs/11: "A stuck note is a bug of the same severity as a crash."
    void allNotesOff() noexcept;

    /// Where the effect sends go for the renders that follow: processor A's stereo pair, then B's. Each
    /// render overwrites as many samples as it makes. All four null (the default) means no effects.
    /// Only voices on the Main bus are sent, as on the hardware.
    void setSendBuffers(float* const (&buffers)[4]) noexcept {
        for (int i = 0; i < 4; ++i) sendOut_[i] = buffers[i];
    }
    /// The effect settings of the preset a part is on, or null. Audio thread.
    [[nodiscard]] const PresetEffects* effectsOf(int part) const noexcept;

    /// Clears `left`/`right` and renders every part into them, whatever each part's output
    /// assignment. This is the stereo-only host layout, and ADR 0004 requires it to keep working:
    /// "it never forces a 17-bus setup on someone who only wants to play."
    void render(float* left, float* right, int numSamples) noexcept;

    /// Clears `numBuses` stereo pairs and renders each part into the bus it is assigned to.
    /// `numBuses` is clamped to kNumBuses; passing 1 is exactly `render`.
    void renderBuses(float* const* busL, float* const* busR, int numBuses,
                     int numSamples) noexcept;

    // ---------------- diagnostics, not on the audio path ----------------
    int activeVoiceCount() const noexcept;
    /// Voices not yet released: under a key, or under the pedal. Parked notes count.
    int heldVoiceCount() const noexcept;
    /// The key holding voice `v`, when it is a held voice of this layer, else -1. For tests.
    int heldKeyForTest(int v, const LayerProgram* lp) const noexcept {
        return group(v).held(laneOf(v)) && group(v).program(laneOf(v)) == lp ? played_[v] : -1;
    }
    int pendingVoiceCount() const noexcept;
    unsigned long long stealCount() const noexcept { return steals_; }
    unsigned long long droppedNoteCount() const noexcept { return dropped_; }
    /// Chunks in which the filter produced a non-finite sample, over the whole pool.
    /// Expected to be zero; see VoiceGroup::filterFaults().
    unsigned long long filterFaultCount() const noexcept;
    void clearCounters() noexcept;
    bool hasPreset(int part) const noexcept {
        return (part >= 0 && part < kNumParts)
            && live_[part].load(std::memory_order_acquire) != nullptr;
    }
    std::uint16_t presetIndex(int part) const noexcept;
    bool hasPreset() const noexcept { return hasPreset(0); }
    std::uint16_t presetIndex() const noexcept { return presetIndex(0); }
    /// Voices currently sounding for one part, for the per-part meter.
    int activeVoiceCount(int part) const noexcept;

private:
    struct PresetSelection {
        const Bank*   bank{nullptr};
        std::uint32_t firstLayer{0};
        std::uint32_t layerCount{0};
        std::uint16_t presetIndex{0};
        /// The preset in the bank. Its `trimGain` is read at every note-on and not copied here: a
        /// background thread replaces the estimate with a measured level while the bank plays, and a
        /// copy would leave the preset at the wrong loudness until it was chosen again.
        const Bank::Preset* preset{nullptr};
        /// Some layer of this preset has a cord to Key Sustain. See `sustained`.
        bool          pedalWired{false};
    };

    /// WHICH BANK EACH PART NAMES, readable from another thread without touching `slots_`.
    ///
    /// `live_` points INTO `slots_`, and a publish rewrites a slot's fields one at a time, so a
    /// reclaimer that chased `live_[part]->bank` would be reading a non-atomic pointer while the
    /// message thread writes it. This mirrors the same answer atomically and is the only thing
    /// `referencesBank` reads. Written beside the `live_` store, cleared by `clearPreset`.
    std::atomic<const Bank*> partBank_[kNumParts]{};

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
        std::uint8_t part{0};
        std::uint8_t bus{0};
        std::uint8_t played{0};   ///< the key as it arrived, before the part's transpose
        bool keyUp{false};        ///< the key came up during the fade, and the pedal is holding the note
        bool pedalWired{false};
        std::uint32_t layer{0};   ///< which of the preset's layers, 0-based
        float glideFrom{0.0f};    ///< semitones away from the note, 0 for no glide
        const LayerEdits*       edits{nullptr};
        const PerformanceEdits* allEdits{nullptr};
        float panTrim{0.0f};
        float gain{0.0f};
        bool valid{false};
    };

    int  allocateVoice() noexcept;            ///< free slot, else -1

    /// Oldest-quietest-released first, with ADR 0004's one modern concession: a part at or below
    /// its FLOOR is not robbed while any other part is above its own. The floor exists so a busy
    /// drum part with an arpeggiator running cannot silence a held lead, which is the bar the ADR
    /// sets. The manuals document no scheme at all, so there is nothing here being unfaithful to.
    ///
    /// `preferPart` is the part asking for the voice; its own voices are fair game first, because
    /// a part stealing from itself is a player holding too many of their own notes and is exactly
    /// what the hardware did.
    int  chooseVictim(int preferPart) const noexcept;
    /// Voices currently sounding or fading for `part`.
    int  voicesHeldBy(int part) const noexcept;

    void startVoice(int voice, const Pending& note) noexcept;

    // --- solo modes: one note at a time, per layer ------------------------------------------------
    //
    // A layer's Solo Mode decides which of the held keys it plays, whether a new one takes the sounding
    // voice over or starts another, and what letting go does. The keys are the part's, as played.

    /// The lowest or highest key held in the layer's window, other than `except`; -1 when there is none.
    [[nodiscard]] int heldSoloKey(int part, const LayerProgram& lp, bool highest, int except) const noexcept;
    /// Moves the layer's sounding voices to `played` without restarting them. False when it has none
    /// that are still held, or nothing to play on that key.
    bool soloLegato(int part, const PresetSelection& sel, std::uint32_t layer, int played,
                    std::uint8_t velocity) noexcept;
    /// Ends whatever the layer is sounding, quickly and without a click, to make way for a new note.
    void soloCut(int part, const LayerProgram* lp) noexcept;

    /// Is the pedal holding this layer's notes right now?
    ///
    /// On the instrument the pedal is a patch cord, foot switch 1 to Key Sustain, and 92,176 of the
    /// library's 104,329 layers carry it at +100. So a layer with the cord sustains, and a layer without
    /// it in a preset where others have it was left out on purpose. A preset with no such cord anywhere
    /// sustains on controller 64 directly, because a pedal that does nothing reads as a broken pedal.
    [[nodiscard]] bool sustained(int part, const LayerProgram* program, const LayerEdits* edits,
                                 bool pedalWired) const noexcept;
    void launchPending() noexcept;

    VoiceGroup<kLanes>& group(int voice) noexcept { return groups_[voice / kLanes]; }
    const VoiceGroup<kLanes>& group(int voice) const noexcept { return groups_[voice / kLanes]; }
    static constexpr int laneOf(int voice) noexcept { return voice % kLanes; }

    double sampleRate_ = 48000.0;
    double bpm_        = 120.0;
    double beat_       = 0.0;
    /// Hands every group the song position and moves it on by what is about to be rendered.
    void advanceClock(int samples) noexcept {
        for (auto& g : groups_) g.setBeat(beat_);
        beat_ += samples * bpm_ / (60.0 * sampleRate_);
    }

    VoiceGroup<kLanes> groups_[kNumGroups]{};

    /// One offset per modulation destination PER PART: the summed contribution of every macro
    /// routed there, for the parts the macros are currently aimed at. A voice is pointed at its
    /// own part's row when the note starts, so the knobs cost the audio thread nothing beyond
    /// the load they already did -- no branch per lane, no per-voice scope test.
    ///
    /// ADR 0006. Classic aims the knobs at ONE part, as the hardware does: "The Quick Edit knobs
    /// are only active on the Basic Channel" (XL-7 manual). Modern aims them at every part, which
    /// the hardware cannot do because its knobs work by sending a controller on one channel.
    /// Scope lives entirely in which rows get written -- every row that is not aimed at stays
    /// zero -- so nothing downstream of here knows the mode exists.
    /// Rebuilds every row from `macroValue_` and the current scope. Called whenever a knob or the
    /// scope moves; cheap enough to call unconditionally rather than guard with a dirty flag.
    void recomputeMacroOffsets() noexcept;

    float macroOffsets_[kNumParts][kNumModDests]{};
    static constexpr int kEditSlots = 4;
    PlayerEdits     edits_[kEditSlots]{};
    int             editSlot_ = 0;
    PartControllers controllers_[kNumParts]{};
    float* sendOut_[4]{};
    /// How much of each part goes to A and B now, moving to where the preset and the faders put it.
    float  sendLevel_[kNumParts][2]{};
    bool   sendsPrimed_{false};
    void   updateSends(int samples) noexcept;
    /// The Synth page's four tabs are the preset's first four layers. Layers past the fourth, which
    /// only kits have, answer the performance strip and have no page of their own.
    [[nodiscard]] const LayerEdits* layerEditsFor(int part, std::uint32_t layer) const noexcept {
        return part == 0 && layer < static_cast<std::uint32_t>(kEditLayers)
                   ? &edits_[editSlot_].layer[layer] : nullptr;
    }
    float macroValue_[kNumMacros]{};
    /// The part the knobs reach, or -1 for every part. Defaults to part 0, which is the only
    /// part a session without an editor can be playing on its own.
    int   macroScopePart_ = 0;

    std::uint8_t  played_[kMaxVoices]{};    ///< the key that started it, which its key-up will name
    bool          keyUp_[kMaxVoices]{};     ///< key up, held by the pedal
    bool          pedalWired_[kMaxVoices]{};
    std::uint32_t layer_[kMaxVoices]{};     ///< the preset layer it came from
    /// The velocity of every key that is down, 0 when it is up. What a solo layer goes back to.
    std::uint8_t  keyDown_[kNumParts][128]{};
    /// The last note each part played, which is where the next one glides from. -1 before the first.
    int           lastKey_[kNumParts] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    const LayerEdits* voiceEdits_[kMaxVoices]{};
    std::uint8_t  part_[kMaxVoices]{};      ///< which part owns the voice in this slot
    std::uint64_t order_[kMaxVoices]{};     ///< note-on sequence number; 0 == never used
    Pending       pending_[kMaxVoices]{};

    PartState     parts_[kNumParts]{};

    /// Voices a part keeps before anyone may rob it. 128 voices over 16 parts is 8 each; a floor
    /// of 4 leaves half the pool genuinely shared and still guarantees every part a chord.
    static constexpr int kPartVoiceFloor = 4;

    std::uint64_t nextOrder_ = 1;

    EnvShape defaultEnv_ = EnvShape::ahdsr(0.003f, 0.0f, 0.0f, 1.0f, 0.120f);

    /// One published selection per part. The retire-don't-free handshake is per part as well:
    /// a part re-pointed at a new preset cannot disturb another part's running voices.
    PresetSelection slots_[kNumParts][kPublishSlots]{};
    unsigned nextSlot_[kNumParts]{};                    ///< loader thread only
    std::atomic<const PresetSelection*> live_[kNumParts]{};

    // Filter selection, mirrored into every group. Held here as well so the engine can
    // answer what it is set to without reaching into a group.
    int   filterType_   = 0;
    float filterQ01_    = 0.0f;
    float filterFreq01_ = 1.0f;

    unsigned long long steals_ = 0;
    unsigned long long dropped_ = 0;
};

}  // namespace proteus
