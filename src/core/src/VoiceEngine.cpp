#include "proteus/VoiceEngine.h"

#include "proteus/SvfSection.h"   // ScopedFlushDenormals

namespace proteus {

void VoiceEngine::prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    for (int g = 0; g < kNumGroups; ++g) {
        groups_[g].prepare(sampleRate_);
    }
    reset();
}

void VoiceEngine::setMacro(int index, float value0to127) noexcept {
    if (index < 0 || index >= kNumMacros) return;
    const float v = value0to127 < 0.0f ? 0.0f : (value0to127 > 127.0f ? 127.0f : value0to127);
    // The plugin pushes all six knobs every block whether or not they moved. Recomputing costs
    // `kNumParts * kNumModDests` writes now that a row exists per part, so a knob that has not
    // moved must cost nothing -- otherwise a still hand would be the most expensive case on the
    // Pi target. Exact float compare is right here: the value came from the same parameter.
    if (macroValue_[index] == v) return;
    macroValue_[index] = v;

    // 64 is the middle of 0..127 and the parameter's own default, so a patch loads with every
    // macro neutral. Either side of it is a full-scale swing, which is the unit the modulation
    // matrix works in: `modscale::k*AtFullScale` turns 1.0 into the manual's own range.
    //
    // Recomputed from scratch rather than adjusted, so two macros sharing a destination sum
    // exactly and clearing one cannot leave a residue behind.
    recomputeMacroOffsets();
}

void VoiceEngine::setMacroScope(int part) noexcept {
    const int wanted = (part < 0 || part >= kNumParts) ? -1 : part;
    if (wanted == macroScopePart_) return;   // same reason as `setMacro`: called every block
    macroScopePart_ = wanted;
    recomputeMacroOffsets();
}

void VoiceEngine::recomputeMacroOffsets() noexcept {
    // Every row cleared first: a part that has just gone OUT of scope must lose its offsets, or
    // the knobs would keep their last position on a part they no longer reach.
    for (int p = 0; p < kNumParts; ++p)
        for (std::size_t d = 0; d < kNumModDests; ++d) macroOffsets_[p][d] = 0.0f;

    for (int m = 0; m < kNumMacros; ++m) {
        const float c = (macroValue_[m] - 64.0f) / 63.0f;
        if (c == 0.0f) continue;
        const auto d = static_cast<std::size_t>(kMacroDest[m]);
        if (macroScopePart_ < 0)
            for (int p = 0; p < kNumParts; ++p) macroOffsets_[p][d] += c;
        else
            macroOffsets_[macroScopePart_][d] += c;
    }
}

void VoiceEngine::clearMacros() noexcept {
    for (int m = 0; m < kNumMacros; ++m) macroValue_[m] = 64.0f;
    recomputeMacroOffsets();
}

void VoiceEngine::reset() noexcept {
    for (int g = 0; g < kNumGroups; ++g) groups_[g].reset();
    for (int v = 0; v < kMaxVoices; ++v) {
        note_[v]  = 0;
        order_[v] = 0;
        pending_[v] = Pending{};
    }
    nextOrder_ = 1;
}

// ---------------------------------------------------------------------------
// The voice filter. Type and Q are mirrored into every group, which latches them at
// each note-on; Freq goes to every lane of every group now. All three are one store
// plus a walk over 16 groups — 64 lanes of pointer-free work, called once per block.
// ---------------------------------------------------------------------------

void VoiceEngine::setFilterType(int modelIndex) noexcept {
    filterType_ = (modelIndex < 0 || modelIndex > kNumFilterTypes) ? 0 : modelIndex;
    for (int g = 0; g < kNumGroups; ++g) groups_[g].setFilterType(filterType_);
}

void VoiceEngine::setFilterQ01(float q01) noexcept {
    if (!(q01 > 0.0f)) q01 = 0.0f;              // also catches NaN
    filterQ01_ = q01 > 1.0f ? 1.0f : q01;
    for (int g = 0; g < kNumGroups; ++g) groups_[g].setFilterQ01(filterQ01_);
}

void VoiceEngine::setFilterFreq01(float freq01) noexcept {
    if (!(freq01 > 0.0f)) freq01 = 0.0f;        // also catches NaN
    if (freq01 > 1.0f) freq01 = 1.0f;
    filterFreq01_ = freq01;
    for (int g = 0; g < kNumGroups; ++g) groups_[g].setFilterFreq01(freq01);
}

// ---------------------------------------------------------------------------
// Loader thread
// ---------------------------------------------------------------------------

bool VoiceEngine::publishPreset(int part, const Bank* bank, std::uint16_t presetIndex) noexcept {
    if (part < 0 || part >= kNumParts) return false;
    if (bank == nullptr || !bank->isLoaded()) return false;
    if (presetIndex >= bank->presets().size()) return false;

    const Bank::Preset& p = bank->presets()[presetIndex];
    if (p.firstLayer > bank->layers().size()
        || p.firstLayer + p.layerCount > bank->layers().size()) {
        return false;   // corrupt index: refuse rather than hand it to the audio thread
    }

    PresetSelection& slot = slots_[part][nextSlot_[part] % kPublishSlots];
    ++nextSlot_[part];
    slot.bank        = bank;
    slot.firstLayer  = p.firstLayer;
    slot.layerCount  = p.layerCount;
    slot.presetIndex = presetIndex;
    slot.trimGain    = p.trimGain > 0.0f ? p.trimGain : 1.0f;

    // The mirror goes up BEFORE the selection, and comes down AFTER it, so a reclaimer that sees
    // "not referenced" can never be looking at a part that is about to start using this bank.
    // A NEWLY LOADED PRESET OWNS ITS FILTER AGAIN. Whatever the player dialled in applied to the
    // preset they were playing, exactly as the hardware's filter page edits the loaded preset; it
    // must not follow them into the next one, or choosing a preset would stop changing the sound.
    for (int g = 0; g < kNumGroups; ++g) groups_[g].clearPlayerFilterOverride();

    partBank_[part].store(bank, std::memory_order_release);
    live_[part].store(&slot, std::memory_order_release);
    return true;
}

void VoiceEngine::clearPreset(int part) noexcept {
    if (part < 0 || part >= kNumParts) return;
    live_[part].store(nullptr, std::memory_order_release);
    partBank_[part].store(nullptr, std::memory_order_release);
}

bool VoiceEngine::referencesBank(const Bank* bank) const noexcept {
    if (bank == nullptr) return false;
    for (int part = 0; part < kNumParts; ++part)
        if (partBank_[part].load(std::memory_order_acquire) == bank) return true;
    return false;
}

std::uint16_t VoiceEngine::presetIndex(int part) const noexcept {
    if (part < 0 || part >= kNumParts) return 0;
    const PresetSelection* sel = live_[part].load(std::memory_order_acquire);
    return sel != nullptr ? sel->presetIndex : 0;
}

// ---------------------------------------------------------------------------
// Per-part mixer and gates
// ---------------------------------------------------------------------------

void VoiceEngine::setPart(int part, const PartState& state) noexcept {
    if (part < 0 || part >= kNumParts) return;
    parts_[part] = state;
}

const VoiceEngine::PartState& VoiceEngine::partState(int part) const noexcept {
    static const PartState fallback{};
    if (part < 0 || part >= kNumParts) return fallback;
    return parts_[part];
}

bool VoiceEngine::anySoloed() const noexcept {
    for (int p = 0; p < kNumParts; ++p)
        if (parts_[p].solo) return true;
    return false;
}

bool VoiceEngine::partAudible(int part) const noexcept {
    if (part < 0 || part >= kNumParts) return false;
    // Solo beats mute: a part that is both soloed and muted sounds, because the player just
    // pressed solo on it and that is the more recent intent.
    if (anySoloed()) return parts_[part].solo;
    return !parts_[part].mute;
}

// ---------------------------------------------------------------------------
// Allocation and stealing
// ---------------------------------------------------------------------------

int VoiceEngine::allocateVoice() noexcept {
    for (int v = 0; v < kMaxVoices; ++v)
        if (!group(v).active(laneOf(v)) && !pending_[v].valid) return v;
    return -1;
}

int VoiceEngine::voicesHeldBy(int part) const noexcept {
    int n = 0;
    for (int v = 0; v < kMaxVoices; ++v)
        if (part_[v] == part && (group(v).active(laneOf(v)) || pending_[v].valid)) ++n;
    return n;
}

int VoiceEngine::chooseVictim(int preferPart) const noexcept {
    // docs/02: oldest-quietest-released first. Ranked lexicographically on
    // (not protected, not own part, not released, envelope level, note-on order), smallest wins.
    // A voice already fading with a pending note is the last resort — stealing it drops a note
    // that has not sounded yet, which is worse than stealing one that has.
    //
    // Two part-aware terms sit above the old ranking, and ONLY above it, so the behaviour within
    // a part is exactly what it was:
    //
    //   `protected` — the voice belongs to a part at or below kPartVoiceFloor. ADR 0004's bar is
    //   that "a busy drum part cannot silence a held lead"; a floor is the cheapest thing that
    //   guarantees it. A part asking for a voice never protects itself, or a part sitting on its
    //   floor could not play its own next note.
    //
    //   `foreign` — prefer the asking part's own voices. A part stealing from itself is a player
    //   holding too many of their own notes, which is what the hardware did and what a player
    //   expects; robbing a different part is the thing to avoid.
    int best = 0;
    bool bestProtected = true;
    bool bestForeign = true;
    bool bestHeld = true;
    float bestLevel = 2.0f;
    std::uint64_t bestOrder = ~0ull;
    bool bestParked = true;

    int held[kNumParts] = {};
    for (int p = 0; p < kNumParts; ++p) held[p] = voicesHeldBy(p);

    for (int v = 0; v < kMaxVoices; ++v) {
        const int lane = laneOf(v);
        const int owner = part_[v];
        const bool prot = (owner != preferPart) && (held[owner] <= kPartVoiceFloor);
        const bool foreign = owner != preferPart;
        const bool voiceHeld = !group(v).released(lane);
        const float level = group(v).level(lane);
        const bool parked = pending_[v].valid;

        bool better = false;
        if (parked != bestParked)          better = !parked;
        else if (prot != bestProtected)    better = !prot;
        else if (foreign != bestForeign)   better = !foreign;
        else if (voiceHeld != bestHeld)    better = !voiceHeld;
        else if (level != bestLevel)       better = level < bestLevel;
        else                               better = order_[v] < bestOrder;

        if (better) {
            best = v;
            bestProtected = prot;
            bestForeign = foreign;
            bestHeld = voiceHeld;
            bestLevel = level;
            bestOrder = order_[v];
            bestParked = parked;
        }
    }
    return best;
}

void VoiceEngine::startVoice(int voice, int part, const SampleRef* sample, std::uint8_t rootKey,
                             std::uint8_t note, std::uint8_t velocity, float gain,
                             const LayerProgram* program) noexcept {
    note_[voice]  = note;
    part_[voice]  = static_cast<std::uint8_t>(part);
    order_[voice] = nextOrder_++;
    pending_[voice] = Pending{};
    // Routing and pan are latched into the lane BEFORE the note starts, because startModulated()
    // reads both while it builds the voice. A part re-routed mid-note therefore finishes where it
    // began rather than jumping bus under the player, which is the same rule the filter's type
    // and Q already follow.
    group(voice).setLaneBus(laneOf(voice), parts_[part].outputBus);
    group(voice).setLanePanTrim(laneOf(voice), parts_[part].pan);
    group(voice).startModulated(laneOf(voice), sample, rootKey, note, velocity, gain, program,
                                defaultEnv_);
}

void VoiceEngine::launchPending() noexcept {
    for (int v = 0; v < kMaxVoices; ++v) {
        if (!pending_[v].valid) continue;
        if (group(v).active(laneOf(v))) continue;   // still fading

        const Pending p = pending_[v];
        pending_[v] = Pending{};
        note_[v]  = p.note;
        part_[v]  = p.part;
        order_[v] = nextOrder_++;
        // The bus and pan the part had WHEN THE NOTE WAS PLAYED, not when its fade happened to
        // finish. Re-reading parts_[] here would let a part re-routed during the 4 ms steal fade
        // move a note the player has already committed to.
        group(v).setLaneBus(laneOf(v), p.bus);
        group(v).setLanePanTrim(laneOf(v), p.panTrim);
        // The macro row for the part this note belongs to. Pointed, not copied: the row is
        // rewritten in place when a knob moves, so a held note follows the knob.
        group(v).setLaneMacroOffsets(laneOf(v), macroOffsets_[p.part]);
        group(v).startModulated(laneOf(v), p.sample, p.rootKey, p.note, p.velocity, p.gain,
                                p.program, p.env);
    }
}

// ---------------------------------------------------------------------------
// Audio thread
// ---------------------------------------------------------------------------

void VoiceEngine::noteOn(int part, std::uint8_t note, std::uint8_t velocity) noexcept {
    if (part < 0 || part >= kNumParts) return;
    if (velocity == 0) { noteOff(part, note); return; }   // running-status note-off

    const PartState& ps = parts_[part];

    // The gates, in the order the header sets out. Range is tested against the note AS PLAYED and
    // transpose applied after, so a split point stays where the player's fingers are.
    if (!partAudible(part)) return;
    if (note < ps.keyLow || note > ps.keyHigh) return;
    if (velocity < ps.velLow || velocity > ps.velHigh) return;

    int shifted = static_cast<int>(note) + ps.transpose;
    if (shifted < 0 || shifted > 127) return;   // transposed off the keyboard: no voice, no note
    note = static_cast<std::uint8_t>(shifted);

    const PresetSelection* sel = live_[part].load(std::memory_order_acquire);
    if (sel == nullptr || sel->bank == nullptr) return;

    const Bank& bank = *sel->bank;
    const std::vector<Bank::Layer>& layers = bank.layers();
    const std::vector<Bank::Zone>&  zones  = bank.zones();

    // Re-checked on the audio thread as well as at publish time: the publish may
    // have raced a bank swap, and indexing a vector past its end is a crash.
    if (sel->firstLayer + sel->layerCount > layers.size()) return;

    // The part's volume is a note-on gain: it multiplies the velocity gain for a preset that has
    // no amp-volume cord, and the headroom for one that does, so a part fader works either way.
    // The preset's own trim rides with the part fader: `Bank::computePresetTrims` worked out at
    // load what this preset has to be scaled by to sit at the same level as its neighbours, and
    // this is the one place that figure is spent. It multiplies the WHOLE preset, so every
    // relationship between its layers is untouched.
    const float partGain = (ps.volume < 0.0f ? 0.0f : ps.volume) * sel->trimGain;
    const float gain = (static_cast<float>(velocity) * (1.0f / 127.0f)) * kVoiceHeadroom * partGain;

    int started = 0;
    for (std::uint32_t li = 0; li < sel->layerCount && started < kMaxZonesPerNote; ++li) {
        const Bank::Layer& layer = layers[sel->firstLayer + li];
        if (layer.firstZone + layer.zoneCount > zones.size()) continue;


        for (std::uint32_t zi = 0; zi < layer.zoneCount && started < kMaxZonesPerNote; ++zi) {
            const Bank::Zone& zone = zones[layer.firstZone + zi];
            if (!zone.keys.contains(note) || !zone.velocity.contains(velocity)) continue;

            // zone.sample may be null — a dangling or missing id. That is normal
            // data in this corpus and still takes a voice, so the note-off has
            // something to release (docs/11, Bank.h).
            // The layer's compiled program: its three envelopes, two LFOs, filter, amplifier
            // and patch cords. Resolved once at load by `Bank`; the audio thread copies the
            // pointer and nothing else. Null when the preset's parameter chunks did not read,
            // which `startModulated` handles by playing the zone the old way.
            const LayerProgram* program = bank.layerProgram(sel->firstLayer + li);
            if (program != nullptr && !program->valid) program = nullptr;

            // THE LAYER'S OWN KEY WINDOW, which nothing used to test.
            //
            // Reported as "I hit a key and it plays a drum and synth together", and that is
            // exactly what it was. 95.4% of the corpus's layers carry a NARROWED key window and
            // 94.9% of those have zones WIDER than the window -- a drum layer's zone spans the
            // whole keyboard and the window is what pins it to one key. With the window ignored,
            // every drum in a kit fired on every key, underneath the synth layer next to it.
            // `Proteus X Composer`'s `Steel Real` is the clean case: eight layers of a
            // multisampled guitar at 0..42, 43..47, 48..52, 53..57, 58..61, 62..66, 67..94 and
            // 95..108, each ONE zone spanning the whole keyboard. The window IS the key mapping.
            //
            // The part's own window (checked at the top of this function) is a second gate on
            // top of this one, per ADR 0004; this is the preset's own mapping and has to come
            // first. Skipped WITHOUT counting a zone slot, for the same reason the -96 dB skip
            // below does not count one: eight layers that cannot sound on this key must not
            // spend the eight-slot cap before a layer that does is reached.
            //
            // THE VELOCITY WINDOW IS DELIBERATELY NOT GATED HERE. `program->velLow/velHigh`
            // parse just as cleanly -- zero degenerate values across the corpus -- and the one
            // line that would gate them is the commented-out condition below. It is out because
            // it silences patches a player can hear today. `epo:Wurly` in Vintage Pro is a
            // three-way velocity split: layer 0 at velocity 0..80 and 0 dB, layers 1 and 2 at
            // 81..119 and 120..127 and BOTH stored at -96 dB, which the skip below treats as
            // "turned off". Today layer 0 sounds at every velocity so the Wurly plays; gate on
            // velocity and a hard keystroke finds only the two layers at the floor and the patch
            // goes silent. Six real Vintage Pro patches do this. Either -96 dB is not really
            // "off" on these layers or the velocity decode is wrong, and nobody has settled
            // which -- one measurement does it. Until then the velocity half stays out, because
            // a velocity split is not what was reported and key ranges are.
            //
            //     || velocity < program->velLow || velocity > program->velHigh
            //
            if (program != nullptr && (note < program->keyLow || note > program->keyHigh))
                continue;

            // A LAYER TURNED OFF DOES NOT SPEND A ZONE SLOT. -96 dB is the floor `dbToGain`
            // answers with exactly 0, and the amp cords can lift it by at most +10 dB, so such a
            // layer cannot make a sound however it is played -- but it was still taking one of the
            // eight slots a key is allowed and one of the 128 voices. `PX-7`'s `kit:Hip Hop 6` has
            // 140 zones on key 36 and 91 of them audible, yet played nothing at all: its first
            // eight layers are the turned-off ones, so the cap spent every slot before reaching a
            // layer that sounds. Skipped WITHOUT counting, which is the whole point.
            if (program != nullptr && program->volumeDb <= -96.0f) continue;

            // Velocity reaches the amplifier through the preset's own cord when the preset has
            // one; see `LayerProgram::modulatesAmpVolume`. Applying it here as well would square
            // it.
            const float voiceGain = (program != nullptr && program->modulatesAmpVolume)
                                        ? kVoiceHeadroom * partGain
                                        : gain;

            int voice = allocateVoice();
            if (voice >= 0) {
                startVoice(voice, part, zone.sample, zone.rootKey, note, velocity, voiceGain,
                           program);
            } else {
                voice = chooseVictim(part);
                if (pending_[voice].valid) ++dropped_;
                ++steals_;
                // Fade the victim, park the new note, start it when the fade ends.
                group(voice).fadeOut(laneOf(voice), kStealFadeSeconds);
                Pending& p = pending_[voice];
                p.sample   = zone.sample;
                p.env      = defaultEnv_;
                p.rootKey  = zone.rootKey;
                p.note     = note;
                p.velocity = velocity;
                p.part     = static_cast<std::uint8_t>(part);
                p.bus      = ps.outputBus;
                p.panTrim  = ps.pan;
                p.gain     = voiceGain;
                p.program  = program;
                p.valid    = true;
            }
            ++started;
        }
    }
}

void VoiceEngine::noteOff(int part, std::uint8_t note) noexcept {
    if (part < 0 || part >= kNumParts) return;

    // Transpose again, the same way noteOn() did, so the key-up finds the note the key-down
    // actually started. Without this a part with a non-zero transpose holds every note forever,
    // which docs/11 grades with a crash.
    const int shifted = static_cast<int>(note) + parts_[part].transpose;
    if (shifted < 0 || shifted > 127) return;
    note = static_cast<std::uint8_t>(shifted);

    for (int v = 0; v < kMaxVoices; ++v) {
        const int lane = laneOf(v);
        if (part_[v] != part) continue;
        if (pending_[v].valid && pending_[v].note == note) {
            // Released before its fade finished: it never sounds. Dropping it is the
            // only alternative to a note that starts after its own key is up.
            pending_[v] = Pending{};
            ++dropped_;
        }
        if (group(v).active(lane) && note_[v] == note && !group(v).released(lane))
            group(v).release(lane);
    }
}

void VoiceEngine::allNotesOff() noexcept {
    for (int v = 0; v < kMaxVoices; ++v) {
        group(v).kill(laneOf(v));
        pending_[v] = Pending{};
        note_[v] = 0;
    }
}

void VoiceEngine::allNotesOff(int part) noexcept {
    if (part < 0 || part >= kNumParts) return;
    for (int v = 0; v < kMaxVoices; ++v) {
        if (part_[v] != part) continue;
        group(v).kill(laneOf(v));
        pending_[v] = Pending{};
        note_[v] = 0;
    }
}

void VoiceEngine::render(float* left, float* right, int numSamples) noexcept {
    // docs/11: "Denormals flushed per block. One denormal storm mid-set is
    // indistinguishable from a crash." Restored on scope exit, so the host's mode
    // is never changed behind its back.
    ScopedFlushDenormals flush;

    for (int n = 0; n < numSamples; ++n) { left[n] = 0.0f; right[n] = 0.0f; }

    int done = 0;
    while (done < numSamples) {
        const int len = (numSamples - done) < kRenderChunk ? (numSamples - done)
                                                           : kRenderChunk;
        for (int g = 0; g < kNumGroups; ++g)
            groups_[g].addToBus(left + done, right + done, len);
        done += len;
        launchPending();
    }
}

// ---------------------------------------------------------------------------

void VoiceEngine::renderBuses(float* const* busL, float* const* busR, int numBuses,
                             int numSamples) noexcept {
    if (busL == nullptr || busR == nullptr || numBuses <= 0) return;
    if (numBuses > kNumBuses) numBuses = kNumBuses;

    ScopedFlushDenormals flush;

    for (int b = 0; b < numBuses; ++b)
        for (int n = 0; n < numSamples; ++n) { busL[b][n] = 0.0f; busR[b][n] = 0.0f; }

    int done = 0;
    while (done < numSamples) {
        const int len = (numSamples - done) < kRenderChunk ? (numSamples - done)
                                                           : kRenderChunk;
        // Offset views of each bus for this chunk. kNumBuses is 3, so this is a 3-pointer
        // array on the stack and not an allocation.
        float* l[kNumBuses];
        float* r[kNumBuses];
        for (int b = 0; b < numBuses; ++b) { l[b] = busL[b] + done; r[b] = busR[b] + done; }

        for (int g = 0; g < kNumGroups; ++g)
            groups_[g].addToBuses(l, r, numBuses, len);
        done += len;
        launchPending();
    }
}

int VoiceEngine::activeVoiceCount() const noexcept {
    int n = 0;
    for (int v = 0; v < kMaxVoices; ++v)
        if (group(v).active(laneOf(v))) ++n;
    return n;
}

int VoiceEngine::activeVoiceCount(int part) const noexcept {
    if (part < 0 || part >= kNumParts) return 0;
    int n = 0;
    for (int v = 0; v < kMaxVoices; ++v)
        if (part_[v] == part && group(v).active(laneOf(v))) ++n;
    return n;
}

int VoiceEngine::pendingVoiceCount() const noexcept {
    int n = 0;
    for (int v = 0; v < kMaxVoices; ++v)
        if (pending_[v].valid) ++n;
    return n;
}

unsigned long long VoiceEngine::filterFaultCount() const noexcept {
    unsigned long long n = 0;
    for (int g = 0; g < kNumGroups; ++g) n += groups_[g].filterFaults();
    return n;
}

void VoiceEngine::clearCounters() noexcept {
    steals_ = 0;
    dropped_ = 0;
    for (int g = 0; g < kNumGroups; ++g) groups_[g].clearFilterFaults();
}

}  // namespace proteus
