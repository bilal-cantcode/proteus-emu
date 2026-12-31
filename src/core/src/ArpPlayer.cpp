#include "proteus/ArpPlayer.h"

#include <algorithm>
#include <cmath>

namespace proteus {
namespace {

[[nodiscard]] constexpr int clampInt(int v, int lo, int hi) noexcept
{
    return v < lo ? lo : (v > hi ? hi : v);
}

[[nodiscard]] constexpr float clampFloat(float v, float lo, float hi) noexcept
{
    return v < lo ? lo : (v > hi ? hi : v);
}

// Floor division and modulus that behave for negative ticks. A host can report a negative
// ppqPosition when it pre-rolls before bar one, and `%` in C++ truncates towards zero, which
// would make the pattern jump at the origin.
[[nodiscard]] std::int64_t floorDiv(std::int64_t a, std::int64_t b) noexcept
{
    const std::int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

[[nodiscard]] std::int64_t floorMod(std::int64_t a, std::int64_t b) noexcept
{
    return a - floorDiv(a, b) * b;
}

// Insertion sort, not std::sort. Two reasons, both about the audio thread: it is stable, so a
// note-off and a note-on that arrive at the same sample offset keep the order the host sent them
// in (reordering those is a stuck note), and `std::stable_sort`, which would also be stable,
// allocates. Input is almost always already sorted, which makes this a single comparison pass.
template <typename T, typename Less>
void insertionSort(T* first, int count, Less less) noexcept
{
    for (int i = 1; i < count; ++i) {
        T v = first[i];
        int j = i - 1;
        while (j >= 0 && less(v, first[j])) {
            first[j + 1] = first[j];
            --j;
        }
        first[j + 1] = v;
    }
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Construction and lifetime
// ---------------------------------------------------------------------------------------------
ArpPlayer::ArpPlayer() noexcept
{
    for (std::size_t i = 0; i < kNumFlatBuffers; ++i)
        bufferFree_[i] = true;

    for (int n = 0; n < kArpNumNotes; ++n) {
        pendingOffTick_[n] = kNoTick;
        pendingOffDest_[n] = ArpDest::None;
    }
}

void ArpPlayer::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    reset();
}

void ArpPlayer::reset() noexcept
{
    heldCount_     = 0;
    pressCounter_  = 0;
    keyQueueCount_ = 0;
    poolCount_     = 0;
    poolDirty_     = true;

    for (int n = 0; n < kArpNumNotes; ++n) {
        pendingOffTick_[n] = kNoTick;
        pendingOffDest_[n] = ArpDest::None;
    }
    nextOffTick_ = kNoTick;
    soundingCount_.store(0, std::memory_order_relaxed);

    freeTick_       = 0.0;
    expectedTick_   = 0.0;
    haveExpected_   = false;
    loopBaseTick_   = 0.0;
    cursor_         = 0;
    genStep_        = 0;
    phaseOffset_    = 0.0;
    startAtTick_    = kNoTick;
    wasPlaying_     = false;
    lastCycleTicks_ = 0;
    lastStepTicks_  = 0;
    lastPatternTicks_ = 0;
    lastWasPattern_ = true;
    haveGrid_       = false;
    playheadTicks_.store(0, std::memory_order_relaxed);
}

std::size_t ArpPlayer::indexOf(const ArpFlat* p) const noexcept
{
    for (std::size_t i = 0; i < kNumFlatBuffers; ++i)
        if (&buffers_[i] == p)
            return i;
    return kNumFlatBuffers;
}

// ---------------------------------------------------------------------------------------------
// Publishing (message thread)
// ---------------------------------------------------------------------------------------------
bool ArpPlayer::setPattern(const ArpPattern& p) noexcept
{
    collectRetired();

    // Anything parked in `pending_` has not been taken up yet; take it back and overwrite it,
    // so a burst of pattern changes cannot exhaust the pool.
    if (ArpFlat* stale = pending_.exchange(nullptr, std::memory_order_acq_rel)) {
        const std::size_t idx = indexOf(stale);
        if (idx < kNumFlatBuffers)
            bufferFree_[idx] = true;
    }

    std::size_t slot = kNumFlatBuffers;
    for (std::size_t i = 0; i < kNumFlatBuffers; ++i) {
        if (bufferFree_[i]) {
            slot = i;
            break;
        }
    }
    if (slot == kNumFlatBuffers)
        return false;  // the audio thread still holds everything; retry on the next tick

    ArpFlat& f = buffers_[slot];
    flatten(p, f.arp);
    f.contentHash = arpContentHash(p);

    bufferFree_[slot] = false;
    pending_.store(&f, std::memory_order_release);
    return true;
}

void ArpPlayer::collectRetired() noexcept
{
    if (ArpFlat* old = retired_.exchange(nullptr, std::memory_order_acq_rel)) {
        const std::size_t idx = indexOf(old);
        if (idx < kNumFlatBuffers)
            bufferFree_[idx] = true;
    }
}

void ArpPlayer::setSettings(const ArpSettings& s) noexcept
{
    sMode_.store(static_cast<std::uint8_t>(s.mode), std::memory_order_relaxed);
    sClock_.store(static_cast<std::uint8_t>(s.clock), std::memory_order_relaxed);
    sKeyStart_.store(static_cast<std::uint8_t>(s.keyStart), std::memory_order_relaxed);
    sRoute_.store(static_cast<std::uint8_t>(s.route), std::memory_order_relaxed);
    sEnabled_.store(s.enabled, std::memory_order_relaxed);
    sHold_.store(s.hold, std::memory_order_relaxed);
    sMidiChannel_.store(clampInt(s.midiChannel, 0, 16), std::memory_order_relaxed);
    sOctaveRange_.store(clampInt(s.octaveRange, 0, kArpMaxOctaves - 1), std::memory_order_relaxed);
    sResolution_.store(clampInt(s.resolution, 0, 18), std::memory_order_relaxed);
    sTempo_.store(clampFloat(s.internalTempo, 20.0f, 300.0f), std::memory_order_relaxed);
    sGate_.store(clampFloat(s.gatePercent, kArpGateMin, kArpGateMax), std::memory_order_relaxed);
    sSwing_.store(clampFloat(s.swingPercent, 50.0f, 75.0f), std::memory_order_relaxed);
    sModernMode_.store(s.modernMode, std::memory_order_relaxed);
}

ArpSettings ArpPlayer::settings() const noexcept
{
    ArpSettings s;
    s.mode          = static_cast<ArpMode>(sMode_.load(std::memory_order_relaxed));
    s.clock         = static_cast<ArpClock>(sClock_.load(std::memory_order_relaxed));
    s.keyStart      = static_cast<ArpKeyStart>(sKeyStart_.load(std::memory_order_relaxed));
    s.route         = static_cast<ArpDest>(sRoute_.load(std::memory_order_relaxed));
    s.enabled       = sEnabled_.load(std::memory_order_relaxed);
    s.hold          = sHold_.load(std::memory_order_relaxed);
    s.midiChannel   = sMidiChannel_.load(std::memory_order_relaxed);
    s.octaveRange   = sOctaveRange_.load(std::memory_order_relaxed);
    s.resolution    = sResolution_.load(std::memory_order_relaxed);
    s.internalTempo = sTempo_.load(std::memory_order_relaxed);
    s.gatePercent   = sGate_.load(std::memory_order_relaxed);
    s.swingPercent  = sSwing_.load(std::memory_order_relaxed);
    s.modernMode    = sModernMode_.load(std::memory_order_relaxed);
    return s;
}

// ---------------------------------------------------------------------------------------------
// Note input (audio thread) — queued with its sample offset, applied inside processBlock
// ---------------------------------------------------------------------------------------------
void ArpPlayer::noteOn(int note, int velocity, int sampleOffset) noexcept
{
    if (note < 0 || note >= kArpNumNotes)
        return;
    if (velocity <= 0) {  // running-status note-on with velocity 0 is a note-off
        noteOff(note, sampleOffset);
        return;
    }
    if (keyQueueCount_ >= static_cast<int>(kArpMaxKeyEvents))
        return;  // see kArpMaxKeyEvents: the surplus is handled at the head of the next block

    KeyEvent& e    = keyQueue_[keyQueueCount_++];
    e.sampleOffset = sampleOffset < 0 ? 0 : sampleOffset;
    e.note         = static_cast<std::uint8_t>(note);
    e.vel          = static_cast<std::uint8_t>(clampInt(velocity, 1, 127));
    e.on           = true;
}

void ArpPlayer::noteOff(int note, int sampleOffset) noexcept
{
    if (note < 0 || note >= kArpNumNotes)
        return;
    if (keyQueueCount_ >= static_cast<int>(kArpMaxKeyEvents))
        return;

    KeyEvent& e    = keyQueue_[keyQueueCount_++];
    e.sampleOffset = sampleOffset < 0 ? 0 : sampleOffset;
    e.note         = static_cast<std::uint8_t>(note);
    e.vel          = 0;
    e.on           = false;
}

// ---------------------------------------------------------------------------------------------
// The one place a note is emitted
// ---------------------------------------------------------------------------------------------
void ArpPlayer::emitNoteOn(int sampleOffset, int note, int velocity, ArpDest dest,
                           double offTick, ArpSink& sink) noexcept
{
    if (note < 0 || note >= kArpNumNotes || dest == ArpDest::None)
        return;

    // Already sounding: release it first, at this very offset, and take the slot over. This is
    // what makes a stuck note unrepresentable — two held keys an octave apart, or a gate over
    // 100%, can and do ask for the same note twice.
    if (pendingOffTick_[note] != kNoTick)
        emitNoteOff(sampleOffset, note, sink);

    pendingOffTick_[note] = offTick;
    pendingOffDest_[note] = dest;
    nextOffTick_          = std::min(nextOffTick_, offTick);
    soundingCount_.fetch_add(1, std::memory_order_relaxed);

    sink.arpNoteOn(sampleOffset, note, clampInt(velocity, 1, 127), dest);
}

void ArpPlayer::emitNoteOff(int sampleOffset, int note, ArpSink& sink) noexcept
{
    if (note < 0 || note >= kArpNumNotes)
        return;
    if (pendingOffTick_[note] == kNoTick)
        return;

    const ArpDest dest    = pendingOffDest_[note];
    pendingOffTick_[note] = kNoTick;
    pendingOffDest_[note] = ArpDest::None;
    soundingCount_.fetch_sub(1, std::memory_order_relaxed);

    sink.arpNoteOff(sampleOffset, note, dest);
}

void ArpPlayer::recomputeNextOff() noexcept
{
    double m = kNoTick;
    for (int n = 0; n < kArpNumNotes; ++n)
        m = std::min(m, pendingOffTick_[n]);
    nextOffTick_ = m;
}

void ArpPlayer::flushSounding(int sampleOffset, ArpSink& sink) noexcept
{
    for (int n = 0; n < kArpNumNotes; ++n)
        if (pendingOffTick_[n] != kNoTick)
            emitNoteOff(sampleOffset, n, sink);
    nextOffTick_ = kNoTick;
}

void ArpPlayer::allNotesOff(int sampleOffset, ArpSink& sink) noexcept
{
    const int off = sampleOffset < 0 ? 0 : sampleOffset;
    flushSounding(off, sink);

    heldCount_     = 0;
    keyQueueCount_ = 0;
    poolCount_     = 0;
    poolDirty_     = true;
    startAtTick_   = kNoTick;
    soundingCount_.store(0, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------------------
// Held keys and the generated-mode note pool
// ---------------------------------------------------------------------------------------------
void ArpPlayer::rebuildPool(const ArpSettings& s) noexcept
{
    poolCount_ = 0;
    if (heldCount_ <= 0) {
        poolDirty_ = false;
        return;
    }

    // Order the held keys for the mode. Up/Down/Up-Down walk by pitch; the Assign modes walk by
    // the order the keys were pressed (p230). Random draws from the pitch-ordered pool.
    int order[kArpMaxHeldKeys];
    for (int i = 0; i < heldCount_; ++i)
        order[i] = i;

    const bool byPressOrder =
        s.mode == ArpMode::FwdAssign || s.mode == ArpMode::BkwdAssign;

    insertionSort(order, heldCount_, [&](int a, int b) {
        if (byPressOrder)
            return held_[a].order < held_[b].order;
        return held_[a].note < held_[b].note;
    });

    if (s.mode == ArpMode::Down || s.mode == ArpMode::BkwdAssign)
        std::reverse(order, order + heldCount_);

    const int octaves = clampInt(s.octaveRange, 0, kArpMaxOctaves - 1) + 1;
    for (int o = 0; o < octaves; ++o) {
        for (int i = 0; i < heldCount_; ++i) {
            const int note = held_[order[i]].note + 12 * o;
            if (note > 127 || poolCount_ >= static_cast<int>(kArpMaxPool))
                continue;  // extensions that run off the top are dropped, never wrapped
            poolNote_[poolCount_] = static_cast<std::uint8_t>(note);
            poolVel_[poolCount_]  = held_[order[i]].vel;
            ++poolCount_;
        }
    }
    poolDirty_ = false;
}

void ArpPlayer::applyKeyEvent(const KeyEvent& e, const ArpSettings& s, ArpSink& sink) noexcept
{
    if (e.on) {
        if (s.hold) {
            // Latch: "any notes you play remain on until you press them again" (p236).
            for (int i = 0; i < heldCount_; ++i) {
                if (held_[i].note == e.note) {
                    held_[i] = held_[heldCount_ - 1];
                    --heldCount_;
                    poolDirty_ = true;
                    if (heldCount_ == 0)
                        flushSounding(e.sampleOffset, sink);
                    return;
                }
            }
        } else {
            for (int i = 0; i < heldCount_; ++i) {
                if (held_[i].note == e.note) {
                    held_[i].vel = e.vel;  // retrigger of a key already down
                    return;
                }
            }
        }

        if (heldCount_ < static_cast<int>(kArpMaxHeldKeys)) {
            held_[heldCount_].note  = e.note;
            held_[heldCount_].vel   = e.vel;
            held_[heldCount_].order = pressCounter_++;
            ++heldCount_;
            poolDirty_ = true;
        }
        return;
    }

    if (s.hold)
        return;  // releases do nothing while latched

    for (int i = 0; i < heldCount_; ++i) {
        if (held_[i].note == e.note) {
            held_[i] = held_[heldCount_ - 1];
            --heldCount_;
            poolDirty_ = true;
            break;
        }
    }

    // Every key released: the arpeggiator stops, and it stops at this sample, not at the start of
    // the next block. This is the stuck-note case that matters most on stage.
    if (heldCount_ == 0)
        flushSounding(e.sampleOffset, sink);
}

// ---------------------------------------------------------------------------------------------
// The grid
// ---------------------------------------------------------------------------------------------
ArpPlayer::Grid ArpPlayer::makeGrid(const ArpSettings& s) const noexcept
{
    Grid g;
    g.swing     = clampFloat(s.swingPercent, 50.0f, 75.0f);
    g.swingGrid = arpResolutionTicks(s.resolution);
    g.pattern   = (s.mode == ArpMode::Pattern);

    if (g.pattern) {
        g.stepTicks  = 0;
        g.seqLength  = active_ != nullptr ? static_cast<int>(active_->arp.count) : 0;
        // DEVIATION 2 (see the top of ArpPlayer.h): the hardware ignores Note Value in Pattern
        // mode — "Note value has no effect when the mode is set to pattern", XL-7 manual p231 —
        // and this plugin deliberately does not, because the control sits on the master page next
        // to Swing and Gate and a player turning it expects the riff to re-time. Resolution
        // therefore STRETCHES the pattern's clock rather than being inert, with 1/8
        // (`kArpPatternReferenceTicks`) as the identity so an untouched control plays the phrase
        // with the lengths E-MU wrote. Only the scale changes: the rests, ties and mixed step
        // lengths that make up the riff keep their proportions exactly.
        // Classic reproduces the hardware exactly: Resolution is inert here and the reference
        // is the identity, so the riff plays with the lengths E-MU wrote whatever the control
        // says. Modern is where this plugin deliberately differs. ADR 0006.
        g.patternTicks = s.modernMode ? arpResolutionTicks(s.resolution)
                                      : kArpPatternReferenceTicks;
        g.cycleTicks   = active_ != nullptr
            ? static_cast<std::int32_t>(std::max<std::int64_t>(
                  1, arpScalePatternTicks(active_->arp.totalTicks, g.patternTicks)))
            : 0;

        // SWING KEYS TO THE PATTERN'S OWN GRID, NOT TO THE MASTER RESOLUTION -- in both modes.
        // This is a defect fix rather than a deviation: neither manual says the hardware swung
        // against an unrelated grid, and doing so is what made swing unrecognisable on a riff
        // finer than the Resolution setting (alternate PAIRS of notes delayed instead of
        // alternate notes). See the comment on `FlatArp::gridTicks`. Scaled by `patternTicks`
        // so that in Modern the swing cell stretches with the riff it is swinging; in Classic
        // that scaling is the identity. Falls back to Resolution if the pattern has no grid to
        // speak of, so a degenerate pattern still swings rather than silently stopping.
        if (active_ != nullptr && active_->arp.gridTicks > 0) {
            const std::int64_t scaled =
                arpScalePatternTicks(active_->arp.gridTicks, g.patternTicks);
            if (scaled > 0)
                g.swingGrid = static_cast<std::int32_t>(scaled);
        }
    } else {
        g.stepTicks  = arpResolutionTicks(s.resolution);
        g.seqLength  = poolCount_;
        if (s.mode == ArpMode::UpDown && poolCount_ > 1)
            g.seqLength = poolCount_ * 2;  // up then down, both endpoints repeated (p230)
        g.cycleTicks = g.stepTicks * g.seqLength;
    }
    return g;
}

std::int64_t ArpPlayer::stepTickFor(const Grid& g, std::int64_t index) const noexcept
{
    // In Pattern mode the authored tick is scaled by the master Resolution before anything else
    // touches it (DEVIATION 2). `g.cycleTicks` is already in scaled ticks, so the past-the-end
    // case must NOT be scaled again. The scaling is monotonic, so the order of events, the
    // binary search in `seekTo` and the swing nudge below all still hold.
    const std::int64_t raw = g.pattern
        ? (active_ != nullptr && index < static_cast<std::int64_t>(active_->arp.count)
               ? arpScalePatternTicks(static_cast<std::int64_t>(active_->arp.events[index].tick),
                                      g.patternTicks)
               : static_cast<std::int64_t>(g.cycleTicks))
        : index * static_cast<std::int64_t>(g.stepTicks);

    // Swing is applied here, at read time, so the control stays live: it is never baked into the
    // flattened pattern. The second half of each swing pair is pushed later by up to half a grid
    // step, which keeps the order of events monotonic because the delay is the same for every
    // event in the same half.
    if (g.swingGrid > 0 && g.swing > 50.0f) {
        const std::int64_t half = floorDiv(raw, g.swingGrid);
        if (floorMod(half, 2) == 1) {
            const double amount = static_cast<double>(2 * g.swingGrid) *
                                  static_cast<double>(g.swing - 50.0f) / 100.0;
            return raw + static_cast<std::int64_t>(amount);
        }
    }
    return raw;
}

int ArpPlayer::poolIndexFor(const Grid& g, ArpMode mode, std::int64_t absoluteStep) const noexcept
{
    if (poolCount_ <= 0)
        return -1;

    switch (mode) {
        case ArpMode::Random:
            return static_cast<int>(randomAt(static_cast<std::uint64_t>(absoluteStep)) %
                                    static_cast<std::uint32_t>(poolCount_));

        case ArpMode::UpDown: {
            if (poolCount_ == 1)
                return 0;
            const int i = static_cast<int>(floorMod(absoluteStep, g.seqLength));
            return i < poolCount_ ? i : (g.seqLength - 1 - i);
        }

        default:  // Up, Down, Fwd Assign, Bkwd Assign — the pool is already in playing order
            return static_cast<int>(floorMod(absoluteStep, poolCount_));
    }
}

std::uint32_t ArpPlayer::randomAt(std::uint64_t step) noexcept
{
    // A hash of the step index, not a running generator: the same bar must play the same notes
    // every time the host loops over it. `docs/11-live-performance.md`: same input, same output.
    std::uint64_t x = step + 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    x =  x ^ (x >> 31);
    return static_cast<std::uint32_t>(x >> 32);
}

void ArpPlayer::seekTo(const Grid& g, double absTick) noexcept
{
    // A generated mode has no repetition to find: the step index is absolute, and the note is a
    // function of it. One division, and adding or dropping a key cannot disturb it.
    if (!g.pattern) {
        if (g.stepTicks > 0) {
            const double rel = (absTick - phaseOffset_) / static_cast<double>(g.stepTicks);
            genStep_ = static_cast<std::int64_t>(std::ceil(rel - 1e-9));
        } else {
            genStep_ = 0;
        }
        return;
    }

    if (g.cycleTicks <= 0 || g.seqLength <= 0) {
        loopBaseTick_ = absTick;
        cursor_       = 0;
        return;
    }

    const double relD = absTick - phaseOffset_;
    const std::int64_t cycles =
        static_cast<std::int64_t>(std::floor(relD / static_cast<double>(g.cycleTicks)));
    loopBaseTick_ = phaseOffset_ + static_cast<double>(cycles * g.cycleTicks);
    const std::int64_t within =
        static_cast<std::int64_t>(std::ceil(absTick - loopBaseTick_ - 1e-9));

    // Binary search on the raw tick, then nudge for swing. Swung ticks are monotonic, so the
    // correction is at most a step or two.
    int lo = 0;
    int hi = g.seqLength;
    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;
        if (stepTickFor(g, mid) < within)
            lo = mid + 1;
        else
            hi = mid;
    }
    while (lo > 0 && stepTickFor(g, lo - 1) >= within)
        --lo;
    while (lo < g.seqLength && stepTickFor(g, lo) < within)
        ++lo;

    cursor_ = lo;
    if (cursor_ >= g.seqLength) {
        cursor_ = 0;
        loopBaseTick_ += static_cast<double>(g.cycleTicks);
    }
}

// ---------------------------------------------------------------------------------------------
// The block
// ---------------------------------------------------------------------------------------------
void ArpPlayer::processBlock(const ArpTransport& transport, int numSamples, ArpSink& sink) noexcept
{
    if (numSamples <= 0) {
        keyQueueCount_ = 0;
        return;
    }

    const ArpSettings s = settings();

    // --- take up a newly published pattern ----------------------------------------------------
    bool patternChanged = false;
    if (ArpFlat* fresh = pending_.exchange(nullptr, std::memory_order_acq_rel)) {
        ArpFlat* old = active_;
        active_      = fresh;
        patternChanged = true;
        // Park the displaced buffer for the message thread. If it cannot be parked (the message
        // thread has not collected the previous one yet) it is simply dropped from circulation
        // until the next collect, which is why there are three buffers and not two.
        if (old != nullptr) {
            ArpFlat* expected = nullptr;
            if (!retired_.compare_exchange_strong(expected, old, std::memory_order_acq_rel,
                                                  std::memory_order_relaxed)) {
                // Rare: a second swap before the message thread collected. Keep the newer one
                // parked and let the older fall out until collectRetired runs.
                retired_.store(old, std::memory_order_release);
            }
        }
    }

    // --- tempo and the block's tick span ------------------------------------------------------
    const bool hostSynced = (s.clock == ArpClock::Host) && transport.valid && transport.playing;
    const double bpm = (s.clock == ArpClock::Host && transport.valid && transport.bpm > 1.0)
                           ? transport.bpm
                           : static_cast<double>(s.internalTempo);

    const double ticksPerSample = bpm / 60.0 * static_cast<double>(kArpPPQN) / sampleRate_;
    const double tps            = ticksPerSample > 0.0 ? ticksPerSample : 1.0;

    const double tickStart = hostSynced
                                 ? transport.ppqPosition * static_cast<double>(kArpPPQN)
                                 : freeTick_;
    const double tickEnd = tickStart + tps * static_cast<double>(numSamples);

    // Tick -> sample offset. The epsilon is not slop: a tick computed as
    // `tickStart + tps * k` and then converted back must give exactly k, and binary floating
    // point does not guarantee that to the last bit. 1e-6 ticks is about 2.5e-5 of a sample at
    // 120 BPM, which cannot move an event that genuinely belongs on another sample.
    const auto offsetOf = [&](double absTick) noexcept {
        return static_cast<long long>(std::floor((absTick - tickStart) / tps + 1e-6));
    };

    // --- transport edges ------------------------------------------------------------------------
    const bool playingNow = hostSynced || (s.clock == ArpClock::Internal);
    if (wasPlaying_ && !playingNow) {
        // Transport stopped. Nothing may be left sounding, and nothing is owed.
        flushSounding(0, sink);
        haveExpected_ = false;
    }
    wasPlaying_ = playingNow;

    const bool enabledNow = s.enabled && s.mode != ArpMode::Off;
    if (wasEnabled_ && !enabledNow)
        flushSounding(0, sink);
    wasEnabled_ = enabledNow;

    // --- key events -----------------------------------------------------------------------------
    // Applied inside the walk, at their own sample offsets. Anything at or before the first
    // scheduling point is applied up front.
    int keyIdx = 0;
    insertionSort(keyQueue_, keyQueueCount_,
                  [](const KeyEvent& a, const KeyEvent& b) {
                      return a.sampleOffset < b.sampleOffset;
                  });

    const auto keyTick = [&](int i) noexcept {
        return tickStart + tps * static_cast<double>(keyQueue_[i].sampleOffset);
    };

    bool phaseMoved = false;

    const auto applyKeysUpTo = [&](double limitTick) noexcept {
        while (keyIdx < keyQueueCount_ && keyTick(keyIdx) <= limitTick) {
            const bool wasEmpty = (heldCount_ == 0);
            applyKeyEvent(keyQueue_[keyIdx], s, sink);

            if (wasEmpty && heldCount_ > 0 && keyQueue_[keyIdx].on) {
                // The first key of a new chord. This is where the manual's Sync parameter decides
                // whether the pattern starts now or on the next boundary (p234).
                const double at = keyTick(keyIdx);
                if (s.keyStart == ArpKeyStart::KeySync) {
                    phaseOffset_ = at;
                    startAtTick_ = kNoTick;
                    phaseMoved   = true;
                } else if (s.keyStart == ArpKeyStart::Quantize) {
                    const double grid = static_cast<double>(arpResolutionTicks(s.resolution));
                    startAtTick_ = grid > 0.0 ? std::ceil(at / grid - 1e-9) * grid : at;
                    phaseOffset_ = startAtTick_;
                    phaseMoved   = true;
                }
            }
            ++keyIdx;
        }
    };

    applyKeysUpTo(tickStart);

    if (poolDirty_)
        rebuildPool(s);

    Grid grid = makeGrid(s);

    // --- re-seek when the timeline, the grid or the pattern moved under us -----------------------
    // Only a change to the TICK GRID invalidates the cursor. The number of held keys changes which
    // notes sound, not when they sound, so it deliberately does not appear here.
    bool needSeek = patternChanged || phaseMoved || !haveGrid_ ||
                    grid.pattern != lastWasPattern_ ||
                    grid.stepTicks != lastStepTicks_ ||
                    (grid.pattern && (grid.cycleTicks != lastCycleTicks_ ||
                                      grid.patternTicks != lastPatternTicks_));

    // A discontinuity in the host's position — a loop, a seek, a jump.
    //
    // The tolerance is two samples, NOT a fraction of a step. Under continuous playback this
    // block begins exactly where the last one ended, so anything else is a jump, however small:
    // a loop of a quarter-note pattern that rewinds after an eighth moves the position by only
    // half a step, and treating that as continuous leaves the cursor pointing a whole repetition
    // into the future and the pending note-off at a tick the timeline will not reach again.
    // Two samples is slop for a host that rounds its reported position, nothing more.
    const double seekTolerance = std::max(1.0, tps * 2.0);
    if (!needSeek && haveExpected_ && std::abs(tickStart - expectedTick_) > seekTolerance)
        needSeek = true;

    if (needSeek) {
        // Everything sounding belonged to the old position or the old pattern, and its note-off
        // was scheduled at a tick the timeline may never reach again — which is exactly how a loop
        // point strands a note. Release it now rather than trusting the schedule.
        flushSounding(0, sink);
        seekTo(grid, tickStart);
        lastCycleTicks_ = grid.cycleTicks;
        lastStepTicks_  = grid.stepTicks;
        lastPatternTicks_ = grid.patternTicks;
        lastWasPattern_ = grid.pattern;
        haveGrid_       = true;
    }

    // --- the walk: key events, note-offs and note-ons, merged by tick -----------------------------
    const ArpDest route = s.route;

    const auto canSound = [&]() noexcept {
        if (!enabledNow || !playingNow || heldCount_ <= 0)
            return false;
        if (grid.pattern)
            return active_ != nullptr && grid.seqLength > 0 && grid.cycleTicks > 0;
        return poolCount_ > 0 && grid.stepTicks > 0;
    };

    const auto nextOnTick = [&]() noexcept {
        if (!canSound())
            return kNoTick;
        if (grid.pattern) {
            if (cursor_ >= grid.seqLength) {
                cursor_ = 0;
                loopBaseTick_ += static_cast<double>(grid.cycleTicks);
            }
            return loopBaseTick_ + static_cast<double>(stepTickFor(grid, cursor_));
        }
        return phaseOffset_ + static_cast<double>(stepTickFor(grid, genStep_));
    };

    for (;;) {
        const double onTick  = nextOnTick();
        const double offTick = nextOffTick_;
        const double keyAt   = (keyIdx < keyQueueCount_) ? keyTick(keyIdx) : kNoTick;

        const double next = std::min(std::min(onTick, offTick), keyAt);
        if (next >= kNoTick)
            break;

        // Does it land in THIS block? Asking in sample space rather than tick space is what makes
        // the boundary exact: an event one tick past the end of the block must be scheduled by the
        // next block, at its sample, not squeezed onto this block's last sample.
        const long long off = offsetOf(next);
        if (off >= static_cast<long long>(numSamples))
            break;
        const int sampleOff = static_cast<int>(off < 0 ? 0 : off);

        // Keys win a tie: a release at the same instant as a note-on must take effect first, or
        // the arp sounds a note after the last key has gone.
        if (keyAt <= next) {
            applyKeysUpTo(keyAt);
            if (poolDirty_)
                rebuildPool(s);

            const Grid g2 = makeGrid(s);
            const bool gridMoved = g2.pattern != grid.pattern ||
                                   g2.stepTicks != grid.stepTicks ||
                                   (g2.pattern && (g2.cycleTicks != grid.cycleTicks ||
                                                   g2.patternTicks != grid.patternTicks)) ||
                                   phaseMoved;
            grid = g2;
            if (gridMoved) {
                // Key Sync re-anchors the pattern to the sample the key arrived on, so the
                // position has to be found again from the new anchor, inside this same block.
                seekTo(grid, next);
                lastCycleTicks_ = grid.cycleTicks;
                lastStepTicks_  = grid.stepTicks;
                lastPatternTicks_ = grid.patternTicks;
                lastWasPattern_ = grid.pattern;
                haveGrid_       = true;
                phaseMoved      = false;
            }
            continue;
        }

        if (offTick <= next) {
            // Release everything due at this tick.
            const double due = nextOffTick_;
            for (int n = 0; n < kArpNumNotes; ++n)
                if (pendingOffTick_[n] == due)
                    emitNoteOff(sampleOff, n, sink);
            recomputeNextOff();
            continue;
        }

        // A note-on. Everything below happens at ONE sample offset, for both destinations.
        if (startAtTick_ != kNoTick && next < startAtTick_) {
            // Quantize: the pattern is running, but nothing sounds until the boundary.
            if (grid.pattern)
                ++cursor_;
            else
                ++genStep_;
            continue;
        }
        startAtTick_ = kNoTick;

        const double gate = static_cast<double>(s.gatePercent) / 100.0;

        if (grid.pattern) {
            const ArpEvent& ev = active_->arp.events[cursor_];
            // The step's own length is scaled by the same factor as its position, or Resolution
            // would change the rhythm without changing how long the notes sound and the phrase
            // would turn staccato as it sped up. Gate is then a percentage of the scaled slot,
            // which is what it already means in every other mode.
            const double len = std::max(
                1.0, static_cast<double>(arpScalePatternTicks(ev.durTicks, grid.patternTicks))
                         * gate);
            const int octaves = clampInt(s.octaveRange, 0, kArpMaxOctaves - 1) + 1;

            for (int k = 0; k < heldCount_; ++k) {
                for (int o = 0; o < octaves; ++o) {
                    const int note = static_cast<int>(held_[k].note) +
                                     static_cast<int>(ev.keyOffset) + 12 * o;
                    if (note < 0 || note > 127)
                        continue;  // a transposed note off the keyboard is dropped, not wrapped
                    const int vel = ev.vel == 0 ? static_cast<int>(held_[k].vel)
                                                : static_cast<int>(ev.vel);
                    emitNoteOn(sampleOff, note, vel, route, next + len, sink);
                }
            }
            ++cursor_;
        } else {
            const int pi = poolIndexFor(grid, s.mode, genStep_);
            if (pi >= 0) {
                const double len = std::max(1.0, static_cast<double>(grid.stepTicks) * gate);
                emitNoteOn(sampleOff, poolNote_[pi], poolVel_[pi], route, next + len, sink);
            }
            ++genStep_;
        }
    }

    // --- anything left in the queue happens at the end of the block --------------------------------
    applyKeysUpTo(tickEnd);
    keyQueueCount_ = 0;

    if (poolDirty_)
        rebuildPool(s);

    // --- advance ----------------------------------------------------------------------------------
    if (!hostSynced)
        freeTick_ = tickEnd;
    expectedTick_ = tickEnd;
    haveExpected_ = true;

    const double cycle = grid.cycleTicks > 0 ? static_cast<double>(grid.cycleTicks)
                                             : static_cast<double>(kArpPPQN);
    const double rel = tickStart - phaseOffset_;
    playheadTicks_.store(
        static_cast<std::int64_t>(rel - std::floor(rel / cycle) * cycle),
        std::memory_order_relaxed);
}

}  // namespace proteus
