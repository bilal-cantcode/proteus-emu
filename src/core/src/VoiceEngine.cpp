#include "proteus/VoiceEngine.h"

#include "proteus/SvfSection.h"   // ScopedFlushDenormals

namespace proteus {

void VoiceEngine::prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    for (int g = 0; g < kNumGroups; ++g) groups_[g].prepare(sampleRate_);
    reset();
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

bool VoiceEngine::publishPreset(const Bank* bank, std::uint16_t presetIndex) noexcept {
    if (bank == nullptr || !bank->isLoaded()) return false;
    if (presetIndex >= bank->presets().size()) return false;

    const Bank::Preset& p = bank->presets()[presetIndex];
    if (p.firstLayer > bank->layers().size()
        || p.firstLayer + p.layerCount > bank->layers().size()) {
        return false;   // corrupt index: refuse rather than hand it to the audio thread
    }

    PresetSelection& slot = slots_[nextSlot_ % kPublishSlots];
    ++nextSlot_;
    slot.bank        = bank;
    slot.firstLayer  = p.firstLayer;
    slot.layerCount  = p.layerCount;
    slot.presetIndex = presetIndex;

    live_.store(&slot, std::memory_order_release);
    return true;
}

void VoiceEngine::clearPreset() noexcept {
    live_.store(nullptr, std::memory_order_release);
}

std::uint16_t VoiceEngine::presetIndex() const noexcept {
    const PresetSelection* sel = live_.load(std::memory_order_acquire);
    return sel != nullptr ? sel->presetIndex : 0;
}

// ---------------------------------------------------------------------------
// Allocation and stealing
// ---------------------------------------------------------------------------

int VoiceEngine::allocateVoice() noexcept {
    for (int v = 0; v < kMaxVoices; ++v)
        if (!group(v).active(laneOf(v)) && !pending_[v].valid) return v;
    return -1;
}

int VoiceEngine::chooseVictim() const noexcept {
    // docs/02: oldest-quietest-released first. Ranked lexicographically on
    // (not released, envelope level, note-on order), smallest wins. A voice already
    // fading with a pending note is the last resort — stealing it drops a note that
    // has not sounded yet, which is worse than stealing one that has.
    int best = 0;
    bool bestHeld = true;
    float bestLevel = 2.0f;
    std::uint64_t bestOrder = ~0ull;
    bool bestParked = true;

    for (int v = 0; v < kMaxVoices; ++v) {
        const int lane = laneOf(v);
        const bool held   = !group(v).released(lane);
        const float level = group(v).level(lane);
        const bool parked = pending_[v].valid;

        bool better = false;
        if (parked != bestParked)      better = !parked;
        else if (held != bestHeld)     better = !held;
        else if (level != bestLevel)   better = level < bestLevel;
        else                           better = order_[v] < bestOrder;

        if (better) {
            best = v;
            bestHeld = held;
            bestLevel = level;
            bestOrder = order_[v];
            bestParked = parked;
        }
    }
    return best;
}

void VoiceEngine::startVoice(int voice, const SampleRef* sample, std::uint8_t rootKey,
                             std::uint8_t note, std::uint8_t velocity, float gain,
                             const LayerProgram* program) noexcept {
    note_[voice]  = note;
    order_[voice] = nextOrder_++;
    pending_[voice] = Pending{};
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
        order_[v] = nextOrder_++;
        group(v).startModulated(laneOf(v), p.sample, p.rootKey, p.note, p.velocity, p.gain,
                                p.program, p.env);
    }
}

// ---------------------------------------------------------------------------
// Audio thread
// ---------------------------------------------------------------------------

void VoiceEngine::noteOn(std::uint8_t note, std::uint8_t velocity) noexcept {
    if (velocity == 0) { noteOff(note); return; }   // running-status note-off

    const PresetSelection* sel = live_.load(std::memory_order_acquire);
    if (sel == nullptr || sel->bank == nullptr) return;

    const Bank& bank = *sel->bank;
    const std::vector<Bank::Layer>& layers = bank.layers();
    const std::vector<Bank::Zone>&  zones  = bank.zones();

    // Re-checked on the audio thread as well as at publish time: the publish may
    // have raced a bank swap, and indexing a vector past its end is a crash.
    if (sel->firstLayer + sel->layerCount > layers.size()) return;

    const float gain = (static_cast<float>(velocity) * (1.0f / 127.0f)) * kVoiceHeadroom;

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

            // Velocity reaches the amplifier through the preset's own cord when the preset has
            // one; see `LayerProgram::modulatesAmpVolume`. Applying it here as well would square
            // it.
            const float voiceGain = (program != nullptr && program->modulatesAmpVolume)
                                        ? kVoiceHeadroom
                                        : gain;

            int voice = allocateVoice();
            if (voice >= 0) {
                startVoice(voice, zone.sample, zone.rootKey, note, velocity, voiceGain, program);
            } else {
                voice = chooseVictim();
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
                p.gain     = voiceGain;
                p.program  = program;
                p.valid    = true;
            }
            ++started;
        }
    }
}

void VoiceEngine::noteOff(std::uint8_t note) noexcept {
    for (int v = 0; v < kMaxVoices; ++v) {
        const int lane = laneOf(v);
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

int VoiceEngine::activeVoiceCount() const noexcept {
    int n = 0;
    for (int v = 0; v < kMaxVoices; ++v)
        if (group(v).active(laneOf(v))) ++n;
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
