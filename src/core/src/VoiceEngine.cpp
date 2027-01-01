#include "proteus/VoiceEngine.h"

#include <algorithm>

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
        played_[v] = 0;
        keyUp_[v]  = false;
        order_[v]  = 0;
        pending_[v] = Pending{};
    }
    for (int p = 0; p < kNumParts; ++p) {
        lastKey_[p] = -1;
        for (std::uint8_t& k : keyDown_[p]) k = 0;
    }
    // A pedal whose release was never delivered must not outlive a restart.
    for (auto& c : controllers_)
        for (float& f : c.foot) f = 0.0f;
    nextOrder_ = 1;
    beat_      = 0.0;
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
    slot.preset      = &p;
    slot.pedalWired  = false;
    for (std::uint32_t i = 0; i < p.layerCount && !slot.pedalWired; ++i) {
        const LayerProgram* lp = bank->layerProgram(p.firstLayer + i);
        for (std::size_t k = 0; lp != nullptr && lp->valid && k < lp->cords.count; ++k)
            slot.pedalWired = slot.pedalWired || (lp->cords.cord[k].dest == ModDest::KeySustain
                                                  && lp->cords.cord[k].source != ModSource::Off);
    }

    // The mirror goes up BEFORE the selection, and comes down AFTER it, so a reclaimer that sees
    // "not referenced" can never be looking at a part that is about to start using this bank.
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
        // A note only the pedal is holding goes before one under a finger.
        const bool voiceHeld = !group(v).released(lane) && !keyUp_[v];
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

void VoiceEngine::startVoice(int voice, const Pending& n) noexcept {
    const int lane = laneOf(voice);
    auto&     g    = group(voice);
    played_[voice]     = n.played;
    part_[voice]       = n.part;
    keyUp_[voice]      = n.keyUp;
    pedalWired_[voice] = n.pedalWired;
    voiceEdits_[voice] = n.edits;
    layer_[voice]      = n.layer;
    order_[voice]      = nextOrder_++;
    pending_[voice]    = Pending{};
    // Everything a lane has to be pointed at is set BEFORE the note starts, because startModulated()
    // reads it while it builds the voice. The bus and pan are those the part had when the note was
    // PLAYED, not when a stolen voice's fade happened to finish, and a part re-routed mid-note finishes
    // where it began, which is the rule the filter's type and Q already follow.
    g.setLaneBus(lane, n.bus);
    g.setLaneSends(lane, sendLevel_[n.part]);
    g.setLanePanTrim(lane, n.panTrim);
    g.setLaneMacroOffsets(lane, macroOffsets_[n.part]);
    g.setLaneContext(lane, n.edits, n.allEdits, &controllers_[n.part]);
    g.setLaneGlideFrom(lane, n.glideFrom);
    g.startModulated(lane, n.sample, n.rootKey, n.note, n.velocity, n.gain, n.program, n.env);
}

void VoiceEngine::launchPending() noexcept {
    for (int v = 0; v < kMaxVoices; ++v) {
        if (!pending_[v].valid) continue;
        if (group(v).active(laneOf(v))) continue;   // still fading
        const Pending p = pending_[v];
        startVoice(v, p);
    }
}

// ---------------------------------------------------------------------------
// Solo modes
// ---------------------------------------------------------------------------

int VoiceEngine::heldSoloKey(int part, const LayerProgram& lp, bool highest, int except) const noexcept {
    int found = -1;
    for (int k = 0; k < 128; ++k) {
        if (keyDown_[part][k] == 0 || k == except) continue;
        // The layer's window is tested against the key after the PART's transpose, as `noteOn` does.
        const int key = k + parts_[part].transpose;
        if (key < lp.keyLow || key > lp.keyHigh) continue;
        if (found < 0 || highest) found = k;
    }
    return found;
}

void VoiceEngine::soloCut(int part, const LayerProgram* lp) noexcept {
    for (int v = 0; v < kMaxVoices; ++v) {
        if (pending_[v].valid && pending_[v].part == part && pending_[v].program == lp) {
            pending_[v] = Pending{};
            ++dropped_;
        }
        if (part_[v] != part || !group(v).active(laneOf(v)) || group(v).program(laneOf(v)) != lp) continue;
        keyUp_[v] = false;
        group(v).fadeOut(laneOf(v), kStealFadeSeconds);
    }
}

bool VoiceEngine::soloLegato(int part, const PresetSelection& sel, std::uint32_t layer, int played,
                             std::uint8_t velocity) noexcept {
    const Bank& bank = *sel.bank;
    const LayerProgram* lp = bank.layerProgram(sel.firstLayer + layer);
    if (lp == nullptr || !lp->valid) return false;
    const int note    = played + parts_[part].transpose;
    const int zoneKey = std::clamp(note + lp->transposeSemis, 0, 127);
    if (note < 0 || note > 127) return false;
    if (velocity < lp->velLow || velocity > lp->velHigh) return false;

    const Bank::Layer& l = bank.layers()[sel.firstLayer + layer];
    if (l.firstZone + l.zoneCount > bank.zones().size()) return false;
    const Bank::Zone* zone[kMaxZonesPerNote];
    int zones = 0;
    for (std::uint32_t z = 0; z < l.zoneCount && zones < kMaxZonesPerNote; ++z) {
        const Bank::Zone& candidate = bank.zones()[l.firstZone + z];
        if (candidate.keys.contains(static_cast<std::uint8_t>(zoneKey)) && candidate.velocity.contains(velocity))
            zone[zones++] = &candidate;
    }
    if (zones == 0) return false;

    int moved = 0;
    for (int v = 0; v < kMaxVoices; ++v) {
        const int lane = laneOf(v);
        if (part_[v] != part || group(v).program(lane) != lp || !group(v).held(lane)) continue;
        if (moved < zones) {
            group(v).legato(lane, zone[moved]->sample, zone[moved]->rootKey, static_cast<std::uint8_t>(note),
                            true);
            played_[v] = static_cast<std::uint8_t>(played);
            keyUp_[v]  = false;
            order_[v]  = nextOrder_++;
            ++moved;
        } else {
            group(v).fadeOut(lane, kStealFadeSeconds);   // this key has fewer samples than the last
        }
    }
    return moved > 0;
}

// ---------------------------------------------------------------------------
// The sustain pedal
// ---------------------------------------------------------------------------

bool VoiceEngine::sustained(int part, const LayerProgram* program, const LayerEdits* edits,
                            bool pedalWired) const noexcept {
    const PartControllers& c = controllers_[part];
    if (program == nullptr || !pedalWired) return c.foot[0] >= 0.5f;

    float sum = 0.0f;
    for (std::size_t i = 0; i < kMaxCords; ++i) {
        ModCord cord = i < program->cords.count ? program->cords.cord[i] : ModCord{};
        if (edits != nullptr && edits->anyCord && i < static_cast<std::size_t>(kUserCordCount))
            cord = editedCord(cord, edits->cord[i]);
        if (cord.dest != ModDest::KeySustain) continue;
        const int src = static_cast<int>(cord.source);
        float v = 0.0f;
        if (src >= static_cast<int>(ModSource::FootSwitch1) && src <= static_cast<int>(ModSource::FootSwitch3))
            v = c.foot[src - static_cast<int>(ModSource::FootSwitch1)];
        else if (src >= static_cast<int>(ModSource::FootSwitchFlipFlop1)
                 && src <= static_cast<int>(ModSource::FootSwitchFlipFlop3))
            v = c.footFlip[src - static_cast<int>(ModSource::FootSwitchFlipFlop1)];
        else if (cord.source == ModSource::ModWheel) v = c.modWheel;
        else if (cord.source == ModSource::Pedal)    v = c.pedal;
        else if (cord.source == ModSource::Pressure) v = c.pressure;
        // No other source can hold a key. A constant one would hold it for ever, and a stuck note is
        // graded with a crash (docs/11).
        sum += v * cord.amount01;
    }
    return sum > 0.0f;
}

void VoiceEngine::setPartControllers(int part, const PartControllers& c) noexcept {
    if (part < 0 || part >= kNumParts) return;
    controllers_[part] = c;
    for (int v = 0; v < kMaxVoices; ++v) {
        const int lane = laneOf(v);
        Pending& p = pending_[v];
        if (p.valid && p.keyUp && p.part == part && !sustained(part, p.program, p.edits, p.pedalWired)) {
            p = Pending{};
            ++dropped_;
        }
        if (!keyUp_[v] || part_[v] != part || !group(v).active(lane)) continue;
        if (sustained(part, group(v).program(lane), voiceEdits_[v], pedalWired_[v])) continue;
        keyUp_[v] = false;
        if (!group(v).released(lane)) group(v).release(lane);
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

    const std::uint8_t played = note;
    const int shifted = static_cast<int>(note) + ps.transpose;
    if (shifted < 0 || shifted > 127) return;   // transposed off the keyboard: no voice, no note
    note = static_cast<std::uint8_t>(shifted);

    keyDown_[part][played] = velocity;
    const int lastKey = lastKey_[part];
    lastKey_[part] = note;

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
    const float trim = sel->preset != nullptr && sel->preset->trimGain > 0.0f ? sel->preset->trimGain : 1.0f;
    const float partGain = (ps.volume < 0.0f ? 0.0f : ps.volume) * trim;
    const float gain = (static_cast<float>(velocity) * (1.0f / 127.0f)) * kVoiceHeadroom * partGain;

    int started = 0;
    for (std::uint32_t li = 0; li < sel->layerCount && started < kMaxZonesPerNote; ++li) {
        const Bank::Layer& layer = layers[sel->firstLayer + li];
        if (layer.firstZone + layer.zoneCount > zones.size()) continue;

        // The Synth page's On switch. Off costs no voice and no zone slot.
        const LayerEdits* const edits = layerEditsFor(part, li);
        const int enable = edits != nullptr ? edits->enable : 0;
        if (enable < 0) continue;

        // The layer's Transpose slides the keyboard under its instrument, so it chooses which zone is
        // played. The layer's own window, below, is tested against the key that was pressed.
        const LayerProgram* const lp = bank.layerProgram(sel->firstLayer + li);
        // Past the end of the keyboard it stays on the last zone: a few kits are built that way, and
        // dropping the note made those drums silent.
        const int zoneKey = std::clamp(static_cast<int>(note)
                                       + (lp != nullptr && lp->valid ? static_cast<int>(lp->transposeSemis) : 0),
                                       0, 127);

        // One note at a time, if that is what the layer asks for. A key outside its window or its
        // velocity range is not this layer's business and must not disturb what it is playing.
        float glideFrom = lastKey >= 0 ? static_cast<float>(lastKey - static_cast<int>(note)) : 0.0f;
        if (lp != nullptr && lp->valid && lp->soloMode != SoloMode::Off
            && note >= lp->keyLow && note <= lp->keyHigh
            && velocity >= lp->velLow && velocity <= lp->velHigh) {
            const SoloMode mode = lp->soloMode;
            const int lowest  = heldSoloKey(part, *lp, false, played);
            const int highest = heldSoloKey(part, *lp, true, played);
            const bool low  = mode == SoloMode::MelodyLow  || mode == SoloMode::SynthLow;
            const bool high = mode == SoloMode::MelodyHigh || mode == SoloMode::SynthHigh;
            if ((low && lowest >= 0 && lowest < played) || (high && highest > played)) continue;
            if (highest >= 0 && mode != SoloMode::MultipleTrigger
                && soloLegato(part, *sel, li, played, velocity)) {
                ++started;
                continue;
            }
            if (mode == SoloMode::FingeredGlide) glideFrom = 0.0f;   // it was not legato
            soloCut(part, lp);
        }

        for (std::uint32_t zi = 0; zi < layer.zoneCount && started < kMaxZonesPerNote; ++zi) {
            const Bank::Zone& zone = zones[layer.firstZone + zi];
            if (!zone.keys.contains(static_cast<std::uint8_t>(zoneKey))
                || !zone.velocity.contains(velocity)) continue;

            // zone.sample may be null — a dangling or missing id. That is normal
            // data in this corpus and still takes a voice, so the note-off has
            // something to release (docs/11, Bank.h).
            // The layer's compiled program: its three envelopes, two LFOs, filter, amplifier
            // and patch cords. Resolved once at load by `Bank`; the audio thread copies the
            // pointer and nothing else. Null when the preset's parameter chunks did not read,
            // which `startModulated` handles by playing the zone the old way.
            const LayerProgram* program = lp != nullptr && lp->valid ? lp : nullptr;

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
            // The velocity window gates the same way. It was held back while -96 dB was read as
            // "off", because presets that split by velocity keep some of those layers at the floor
            // and raise them with a cord; gating without `risesFromSilence` made them go silent.
            if (program != nullptr
                && (note < program->keyLow || note > program->keyHigh
                    || velocity < program->velLow || velocity > program->velHigh))
                continue;

            // A LAYER TURNED OFF DOES NOT SPEND A ZONE SLOT. -96 dB is the floor `dbToGain`
            // answers with exactly 0, and the amp cords can lift it by at most +10 dB, so such a
            // layer cannot make a sound however it is played -- but it was still taking one of the
            // eight slots a key is allowed and one of the 128 voices. `PX-7`'s `kit:Hip Hop 6` has
            // 140 zones on key 36 and 91 of them audible, yet played nothing at all: its first
            // eight layers are the turned-off ones, so the cap spent every slot before reaching a
            // layer that sounds. Skipped WITHOUT counting, which is the whole point.
            if (program != nullptr && program->volumeDb <= -96.0f && !program->risesFromSilence
                && enable <= 0)
                continue;

            // Velocity reaches the amplifier through the preset's own cord when the preset has
            // one; see `LayerProgram::modulatesAmpVolume`. Applying it here as well would square
            // it.
            const float voiceGain = (program != nullptr && program->modulatesAmpVolume)
                                        ? kVoiceHeadroom * partGain
                                        : gain;

            Pending p{};
            p.sample   = zone.sample;
            p.program  = program;
            p.env      = defaultEnv_;
            p.rootKey  = zone.rootKey;
            p.note     = note;
            p.played   = played;
            p.velocity = velocity;
            p.part     = static_cast<std::uint8_t>(part);
            p.bus      = ps.outputBus;
            p.panTrim  = ps.pan;
            p.gain     = voiceGain;
            p.layer    = li;
            p.glideFrom = glideFrom;
            p.edits    = edits;
            p.allEdits = part == 0 ? &edits_[editSlot_].all : nullptr;
            p.pedalWired = sel->pedalWired;
            p.valid    = true;

            int voice = allocateVoice();
            if (voice >= 0) {
                startVoice(voice, p);
            } else {
                voice = chooseVictim(part);
                if (pending_[voice].valid) ++dropped_;
                ++steals_;
                // Fade the victim, park the new note, start it when the fade ends.
                group(voice).fadeOut(laneOf(voice), kStealFadeSeconds);
                keyUp_[voice]   = false;
                pending_[voice] = p;
            }
            ++started;
        }
    }
}

void VoiceEngine::noteOff(int part, std::uint8_t note) noexcept {
    if (part < 0 || part >= kNumParts) return;

    if (note > 127) return;
    keyDown_[part][note] = 0;

    // Matched on the key as it was PLAYED, so a part whose transpose moved while the key was down still
    // releases the note that key started.
    for (int v = 0; v < kMaxVoices; ++v) {
        const int lane = laneOf(v);
        Pending& p = pending_[v];
        if (p.valid && p.part == part && p.played == note && !p.keyUp) {
            // Released before its fade finished. Unless the pedal has it, it never sounds: the only
            // alternative is a note that starts after its own key is up.
            if (sustained(part, p.program, p.edits, p.pedalWired)) p.keyUp = true;
            else { p = Pending{}; ++dropped_; }
        }
        if (part_[v] != part || played_[v] != note || keyUp_[v]) continue;
        if (!group(v).active(lane) || group(v).released(lane)) continue;
        const LayerProgram* lp = group(v).program(lane);
        if (sustained(part, lp, voiceEdits_[v], pedalWired_[v])) { keyUp_[v] = true; continue; }

        // The synth solo modes go back to a key that is still down: the lowest for SynthLow, and the
        // highest for the others, which is what the manual says of SynthLast too. Only while the preset
        // the voice came from is still the part's.
        if (lp != nullptr && lp->soloMode >= SoloMode::SynthLast) {
            const int back = heldSoloKey(part, *lp, lp->soloMode != SoloMode::SynthLow, -1);
            const PresetSelection* sel = live_[part].load(std::memory_order_acquire);
            if (back >= 0 && sel != nullptr && sel->bank != nullptr && layer_[v] < sel->layerCount
                && sel->bank->layerProgram(sel->firstLayer + layer_[v]) == lp
                && soloLegato(part, *sel, layer_[v], back, keyDown_[part][back])) {
                lastKey_[part] = back + parts_[part].transpose;
                continue;
            }
        }
        group(v).release(lane);
    }
}

void VoiceEngine::allNotesOff() noexcept {
    for (int part = 0; part < kNumParts; ++part) allNotesOff(part);
}

void VoiceEngine::allNotesOff(int part) noexcept {
    if (part < 0 || part >= kNumParts) return;
    lastKey_[part] = -1;
    for (std::uint8_t& k : keyDown_[part]) k = 0;
    for (int v = 0; v < kMaxVoices; ++v) {
        // Two questions, not one: a parked note and the voice it stole can belong to different parts.
        if (pending_[v].valid && pending_[v].part == part) pending_[v] = Pending{};
        if (part_[v] != part) continue;
        group(v).kill(laneOf(v));
        keyUp_[v]  = false;
        played_[v] = 0;
    }
}

const PresetEffects* VoiceEngine::effectsOf(int part) const noexcept {
    if (part < 0 || part >= kNumParts) return nullptr;
    const PresetSelection* sel = live_[part].load(std::memory_order_acquire);
    return sel != nullptr && sel->preset != nullptr ? &sel->preset->effects : nullptr;
}

void VoiceEngine::updateSends(int samples) noexcept {
    if (sendOut_[3] == nullptr) return;
    // Ten milliseconds from nothing to full, whatever the host's block size.
    const float step = static_cast<float>(static_cast<double>(samples) / (0.01 * sampleRate_));
    for (int p = 0; p < kNumParts; ++p) {
        const PresetEffects* fx = effectsOf(p);
        const PartControllers& c = controllers_[p];
        for (int i = 0; i < 2; ++i) {
            const float stored = fx != nullptr ? fx->send(i, 0, c.modWheel, c.pressure, c.pitchWheel) : 0.0f;
            const float target = i == 0 ? EffectsRack::playerSend(stored, parts_[p].fxaSend, kNeutralSendA)
                                        : EffectsRack::playerSend(stored, parts_[p].fxbSend, kNeutralSendB);
            float& now = sendLevel_[p][i];
            if (!sendsPrimed_)     now = target;
            else if (now < target) now = std::min(target, now + step);
            else                   now = std::max(target, now - step);
        }
    }
    sendsPrimed_ = true;
}

void VoiceEngine::render(float* left, float* right, int numSamples) noexcept {
    // docs/11: "Denormals flushed per block. One denormal storm mid-set is
    // indistinguishable from a crash." Restored on scope exit, so the host's mode
    // is never changed behind its back.
    ScopedFlushDenormals flush;

    for (int n = 0; n < numSamples; ++n) { left[n] = 0.0f; right[n] = 0.0f; }
    for (float* out : sendOut_)
        if (out != nullptr) for (int n = 0; n < numSamples; ++n) out[n] = 0.0f;

    int done = 0;
    while (done < numSamples) {
        const int len = (numSamples - done) < kRenderChunk ? (numSamples - done)
                                                           : kRenderChunk;
        advanceClock(len);
        updateSends(len);
        float* sends[4];
        for (int i = 0; i < 4; ++i) sends[i] = sendOut_[i] != nullptr ? sendOut_[i] + done : nullptr;
        for (int g = 0; g < kNumGroups; ++g)
            groups_[g].addToBus(left + done, right + done, len, sends[3] != nullptr ? sends : nullptr);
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
    for (float* out : sendOut_)
        if (out != nullptr) for (int n = 0; n < numSamples; ++n) out[n] = 0.0f;

    int done = 0;
    while (done < numSamples) {
        const int len = (numSamples - done) < kRenderChunk ? (numSamples - done)
                                                           : kRenderChunk;
        // Offset views of each bus for this chunk. kNumBuses is 3, so this is a 3-pointer
        // array on the stack and not an allocation.
        float* l[kNumBuses];
        float* r[kNumBuses];
        for (int b = 0; b < numBuses; ++b) { l[b] = busL[b] + done; r[b] = busR[b] + done; }

        advanceClock(len);
        updateSends(len);
        float* sends[4];
        for (int i = 0; i < 4; ++i) sends[i] = sendOut_[i] != nullptr ? sendOut_[i] + done : nullptr;
        for (int g = 0; g < kNumGroups; ++g)
            groups_[g].addToBuses(l, r, numBuses, len, sends[3] != nullptr ? sends : nullptr);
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

int VoiceEngine::heldVoiceCount() const noexcept {
    int n = 0;
    for (int v = 0; v < kMaxVoices; ++v)
        if (pending_[v].valid || group(v).held(laneOf(v))) ++n;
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
