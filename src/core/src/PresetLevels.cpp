#include "proteus/PresetLevels.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "proteus/VoiceEngine.h"

namespace proteus {

static_assert(Bank::kEngineVoiceHeadroom == VoiceEngine::kVoiceHeadroom,
              "Bank's mirror of the engine's per-voice headroom has drifted; the structural "
              "trims in Bank::computePresetTrims() would be aimed at the wrong level.");

namespace {

// ---------------------------------------------------------------------------
// WHICH NOTES ARE PLAYED, AND WHY THESE.
//
// The first version played seven keys at full velocity for a third of a second. Checked against a
// far wider search (13 keys, 5 velocities, 1.5 s), 229 of the 1,024 presets in two ROMs turned out
// to go over full scale somewhere it had not looked:
//   * more than half of them LATE, once a filter envelope or an LFO had opened the sound;
//   * a third at a velocity below 127, because a layer's own velocity window ends before 127 and
//     the layer that answers 127 is a different, quieter one;
//   * most of the rest at the bottom or top of the keyboard, outside C2..C6.
// So the notes are now picked from the preset's own layers, a short listen covers all of them, and
// a few are then held long enough to hear what opens late.
// ---------------------------------------------------------------------------
constexpr int kBlockSize   = 256;
constexpr double kShortRate = 48000.0;
constexpr int kShortBlocks  = 30;      // 0.16 s: past every early peak
// The long listen runs at half rate, for half the cost. What it is listening for is a filter or an
// amplifier opening, and nothing that decides how loud that gets is above 10 kHz.
constexpr double kLongRate  = 24000.0;
constexpr int kLongBlocks   = 150;     // 1.6 s: past the envelopes and a cycle of a slow LFO

// Keys every preset is played on. An octave and a half apart is not enough for a resonant filter,
// whose peak lands on a harmonic of one key and between those of the next.
constexpr int kKeys[] = { 24, 30, 36, 38, 42, 48, 54, 60, 66, 72, 78, 84, 96 };
// Keys for the velocities under 127, and for the long listen.
constexpr int kFewKeys[] = { 36, 60, 84 };
// Velocities for a preset whose cords make a softer note the louder one (`velocitySwitched`), all on
// one key so that they can be compared. Close together, because a cord from velocity to the sample
// start slides two layers against each other, and they add up at one velocity and cancel at the next.
constexpr int kSofter[]   = { 118, 110, 100, 88, 64, 25 };
constexpr int kSofterKey  = 60;

struct Note {
    std::uint8_t key{60};
    std::uint8_t velocity{127};
    float        peak{0.0f};
};

// Three notes are measured at once, each as its own part on its own output. The engine works four
// voices at a time whether or not it has four to work on, so for the ordinary one- and two-layer
// preset the second and third note cost almost nothing.
constexpr int kAtOnce = 3;
static_assert(kAtOnce <= VoiceEngine::kNumBuses && kAtOnce <= VoiceEngine::kNumParts);
static_assert(kAtOnce * VoiceEngine::kMaxZonesPerNote <= VoiceEngine::kMaxVoices,
              "the notes measured together must never steal a voice from one another");

/// The notes to play for one preset, without repeats.
class NoteList {
public:
    void clear() noexcept { count_ = 0; }
    void add(int key, int velocity) noexcept {
        if (count_ >= kMax || key < 0 || key > 127 || velocity < 1 || velocity > 127) return;
        for (int i = 0; i < count_; ++i)
            if (notes_[i].key == key && notes_[i].velocity == velocity) return;
        notes_[count_++] = Note{ static_cast<std::uint8_t>(key),
                                 static_cast<std::uint8_t>(velocity), 0.0f };
    }
    float peakOf(int key, int velocity) const noexcept {
        for (int i = 0; i < count_; ++i)
            if (notes_[i].key == key && notes_[i].velocity == velocity) return notes_[i].peak;
        return 0.0f;
    }
    int   size() const noexcept { return count_; }
    Note& operator[](int i) noexcept { return notes_[i]; }
    Note* begin() noexcept { return notes_; }
    Note* end() noexcept { return notes_ + count_; }

private:
    static constexpr int kMax = 96;
    Note notes_[kMax]{};
    int  count_ = 0;
};

void chooseNotes(const Bank& bank, const Bank::Preset& preset, NoteList& out) noexcept {
    out.clear();
    out.add(preset.trimKey, 127);
    for (int k : kKeys) out.add(k, 127);
    if (preset.velocitySwitched)
        for (int v : kSofter) out.add(kSofterKey, v);

    for (std::uint32_t li = 0; li < preset.layerCount; ++li) {
        const LayerProgram* lp = bank.layerProgram(preset.firstLayer + li);
        if (lp == nullptr || !lp->valid) continue;
        if (lp->volumeDb <= -96.0f && !lp->risesFromSilence) continue;      // never sounds
        const bool everyKey = lp->keyLow == 0 && lp->keyHigh == 127;
        const int  middle   = (static_cast<int>(lp->keyLow) + static_cast<int>(lp->keyHigh)) / 2;

        // One key from inside every layer's own window: a drum map or a multisample puts each
        // sound on a key or two, which no fixed set of keys can be relied on to hit.
        if (!everyKey) out.add(middle, 127);

        // And the hardest this layer is ever hit, where that is not 127.
        const auto atTop = [&](int top) {
            if (top >= 127) return;
            if (!everyKey) out.add(middle, top);
            else for (int k : kFewKeys) out.add(k, top);
        };
        atTop(lp->velHigh);
        const Bank::Layer& layer = bank.layers()[preset.firstLayer + li];
        for (std::uint32_t zi = 0; zi < layer.zoneCount; ++zi) {
            const Bank::Zone& zone = bank.zones()[layer.firstZone + zi];
            if (zone.velocity.high < std::min<int>(127, lp->velHigh)) atTop(zone.velocity.high);
        }
    }
}

/// Plays up to `kAtOnce` notes together and raises each one's `peak` to what it reached.
class Listener {
public:
    Listener(const CalibrationState& state, double sampleRate)
        : engine_(std::make_unique<VoiceEngine>()) {
        engine_->prepare(sampleRate);
        engine_->setFilterType(state.modelIndex);
        engine_->setFilterQ01(state.q01);
        engine_->setFilterFreq01(state.freq01);
        engine_->setDefaultEnvelope(state.defaultEnvelope);
        for (int p = 0; p < kAtOnce; ++p) {
            VoiceEngine::PartState ps{};
            ps.outputBus = static_cast<std::uint8_t>(p);
            engine_->setPart(p, ps);
        }
        audio_.resize(static_cast<std::size_t>(2 * kAtOnce * kBlockSize));
        for (int p = 0; p < kAtOnce; ++p) {
            left_[p]  = audio_.data() + 2 * p * kBlockSize;
            right_[p] = left_[p] + kBlockSize;
        }
    }

    bool select(const Bank& bank, std::size_t preset) noexcept {
        for (int p = 0; p < kAtOnce; ++p)
            if (!engine_->publishPreset(p, &bank, static_cast<std::uint16_t>(preset))) return false;
        return true;
    }

    /// False if `stop` was raised, and then the peaks are not to be used.
    bool listen(Note* const* notes, int count, int blocks, const std::atomic<bool>* stop) noexcept {
        // Reset and not released: a release tail left ringing would be measured as the next note.
        engine_->reset();
        for (int p = 0; p < count; ++p) engine_->noteOn(p, notes[p]->key, notes[p]->velocity);
        for (int b = 0; b < blocks && engine_->activeVoiceCount() > 0; ++b) {
            if (stop != nullptr && stop->load(std::memory_order_relaxed)) return false;
            engine_->renderBuses(left_, right_, kAtOnce, kBlockSize);
            for (int p = 0; p < count; ++p) {
                float top = notes[p]->peak;
                for (int i = 0; i < kBlockSize; ++i) {
                    const float l = std::fabs(left_[p][i]), r = std::fabs(right_[p][i]);
                    if (l > top && std::isfinite(l)) top = l;
                    if (r > top && std::isfinite(r)) top = r;
                }
                notes[p]->peak = top;
            }
        }
        return true;
    }

    /// Lets go of the bank, so that nothing here still points at it once it has been freed.
    void release() noexcept {
        engine_->reset();
        for (int p = 0; p < kAtOnce; ++p) engine_->clearPreset(p);
    }

private:
    std::unique_ptr<VoiceEngine> engine_;
    std::vector<float> audio_;
    float* left_[kAtOnce]{};
    float* right_[kAtOnce]{};
};

/// The loudest the preset gets, with its present trim. 0 for silence, negative if stopped.
float loudest(const Bank& bank, std::size_t index, Listener& early, Listener& late, NoteList& notes,
              const std::atomic<bool>* stop) noexcept {
    if (!early.select(bank, index) || !late.select(bank, index)) return 0.0f;

    const auto playFrom = [&](int first) {
        for (int i = first; i < notes.size(); i += kAtOnce) {
            Note* group[kAtOnce]{};
            const int n = std::min(kAtOnce, notes.size() - i);
            for (int k = 0; k < n; ++k) group[k] = &notes[i + k];
            if (!early.listen(group, n, kShortBlocks, stop)) return false;
        }
        return true;
    };
    chooseNotes(bank, bank.presets()[index], notes);
    if (!playFrom(0)) return -1.0f;

    // Did a softer note beat full velocity? Then that is the velocity this preset is
    // loud at, and it has only been tried on one key so far. Try it on the rest of the keyboard.
    if (bank.presets()[index].velocitySwitched) {
        float top = 1.05f * notes.peakOf(kSofterKey, 127);
        int velocity = 127;
        for (int v : kSofter)
            if (notes.peakOf(kSofterKey, v) > top) { top = notes.peakOf(kSofterKey, v); velocity = v; }
        if (velocity < 127) {
            const int first = notes.size();
            for (int k : { 36, 48, 54, 66, 78, 96 }) notes.add(k, velocity);
            if (!playFrom(first)) return -1.0f;
        }
    }

    // The long listen: the loudest notes so far, and one each from the bottom, middle and top of
    // the keyboard, since what opens late need not be what was loud early.
    std::sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.peak > b.peak; });
    Note held[2 * kAtOnce];
    for (int k = 0; k < kAtOnce; ++k) {
        held[k] = notes[k];
        held[kAtOnce + k].key = static_cast<std::uint8_t>(kFewKeys[k]);
    }
    for (int i = 0; i < 2 * kAtOnce; i += kAtOnce) {
        Note* group[kAtOnce]{};
        for (int k = 0; k < kAtOnce; ++k) group[k] = &held[i + k];
        if (!late.listen(group, kAtOnce, kLongBlocks, stop)) return -1.0f;
    }

    // The loudest two again, three times each. A free-running LFO or a random cord gives the same
    // key a different level every time it is struck, by as much as 1.4x on some percussion, so one
    // take of it is not the worst of it.
    Note again[2 * kAtOnce];
    for (int i = 0; i < 2; ++i) {
        Note* group[kAtOnce]{};
        for (int k = 0; k < kAtOnce; ++k) {
            again[i * kAtOnce + k] = notes[i];
            group[k] = &again[i * kAtOnce + k];
        }
        if (!early.listen(group, kAtOnce, kShortBlocks, stop)) return -1.0f;
    }

    float peak = notes[0].peak;
    for (const Note& n : held)  peak = std::max(peak, n.peak);
    for (const Note& n : again) peak = std::max(peak, n.peak);
    return peak;
}

}  // namespace

struct PresetCalibrator::Impl {
    explicit Impl(const CalibrationState& state) : early(state, kShortRate), late(state, kLongRate) {}
    Listener early, late;
    NoteList notes;
};

PresetCalibrator::PresetCalibrator(const CalibrationState& state)
    : impl_(std::make_unique<Impl>(state)) {}
PresetCalibrator::~PresetCalibrator() = default;

bool PresetCalibrator::calibrate(Bank& bank, std::size_t index,
                                 const std::atomic<bool>* stop) noexcept {
    using State = Bank::Preset::LevelState;
    Bank::Preset* preset = bank.presetForCalibration(index);
    if (preset == nullptr || !bank.isLoaded()) return false;

    // One thread measures a preset; another that wants the same one waits for it, which is a few
    // tens of milliseconds and never the audio thread.
    while (!preset->levelState.claim(State::Structural, State::Measuring)) {
        if (preset->levelState == State::Measured) return true;
        if (stop != nullptr && stop->load(std::memory_order_relaxed)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Measured WITH the present trim in and divided out afterwards. Writing 1.0 for the duration
    // would be simpler and would let anyone who selected the preset meanwhile hear it raw.
    const float before = preset->trimGain;
    const float peak   = loudest(bank, index, impl_->early, impl_->late, impl_->notes, stop);
    impl_->early.release();
    impl_->late.release();
    if (peak < 0.0f) {
        preset->levelState = State::Structural;
        return false;
    }
    // A preset that made no sound keeps the trim it had: there is nothing to divide by.
    if (peak > 0.0f && std::isfinite(peak))
        bank.setPresetTrim(index, std::min(Bank::kCalibratedPeakTarget * before / peak,
                                           Bank::kPresetTrimCeiling));
    preset->levelState = State::Measured;
    return true;
}

bool calibratePreset(Bank& bank, std::size_t index, const CalibrationState& state,
                     const std::atomic<bool>* stop) {
    // Worth asking before building two engines to find out.
    if (index < bank.presets().size()
        && bank.presets()[index].levelState == Bank::Preset::LevelState::Measured)
        return true;
    return PresetCalibrator(state).calibrate(bank, index, stop);
}

bool calibrateBankLevels(Bank& bank, CalibrationState state, CalibrationRun run) noexcept {
    if (!bank.isLoaded()) return false;
    const std::size_t count = bank.presets().size();

    unsigned workers = run.workers > 0 ? static_cast<unsigned>(run.workers)
                                       : std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
    if (count < 32) workers = 1;

    // Threads take presets off a shared counter rather than a fixed slice, because a drum kit costs
    // several times what a one-layer pad does and a fixed split would leave one thread finishing
    // long after the rest.
    std::atomic<std::size_t> next{0};
    std::atomic<bool> complete{true};
    const auto work = [&]() noexcept {
        try {
            PresetCalibrator calibrator(state);
            for (std::size_t i = next.fetch_add(1); i < count; i = next.fetch_add(1))
                if (!calibrator.calibrate(bank, i, run.stop)) { complete = false; return; }
        } catch (...) {                     // out of memory: those presets keep their structural trim
            complete = false;
        }
    };
    std::vector<std::thread> pool;
    try {
        for (unsigned w = 1; w < workers; ++w) pool.emplace_back(work);
    } catch (...) {
        // Fewer threads than asked for is only slower.
    }
    work();
    for (std::thread& t : pool) t.join();
    if (complete) bank.markLevelsCalibrated();
    return complete;
}

// ---------------------------------------------------------------------------
// Bytes. Little-endian: "PLVL", version, key (8), preset count, checksum, then a float per preset,
// where 0 stands for "not measured".
// ---------------------------------------------------------------------------
namespace {

constexpr std::uint32_t kMagic       = 0x4C564C50u;
constexpr std::size_t   kHeaderBytes = 24;

std::uint64_t fnv(std::uint64_t h, std::uint64_t v, int bytes) noexcept {
    for (int i = 0; i < bytes; ++i) h = (h ^ ((v >> (8 * i)) & 0xFF)) * 0x100000001B3ull;
    return h;
}
std::uint32_t bitsOf(float f) noexcept {
    std::uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    return u;
}
void put(std::uint8_t* at, std::uint64_t v, int bytes) noexcept {
    for (int i = 0; i < bytes; ++i) at[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
std::uint64_t get(const std::uint8_t* at, int bytes) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < bytes; ++i) v |= static_cast<std::uint64_t>(at[i]) << (8 * i);
    return v;
}
std::uint32_t checksum(const std::uint8_t* data, std::size_t size) noexcept {
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (std::size_t i = 0; i < size; ++i)
        if (i < 20 || i >= kHeaderBytes) h = fnv(h, data[i], 1);
    return static_cast<std::uint32_t>(h ^ (h >> 32));
}

}  // namespace

std::uint64_t calibrationKey(std::uint64_t fileSizeBytes, std::int64_t modifiedTime,
                             const CalibrationState& state) noexcept {
    std::uint64_t h = 0xCBF29CE484222325ull;
    h = fnv(h, kCalibrationVersion, 4);
    h = fnv(h, fileSizeBytes, 8);
    h = fnv(h, static_cast<std::uint64_t>(modifiedTime), 8);
    h = fnv(h, static_cast<std::uint64_t>(state.modelIndex), 4);
    h = fnv(h, bitsOf(state.freq01), 4);
    h = fnv(h, bitsOf(state.q01), 4);
    for (int s = 0; s < kEnvSegments; ++s) {
        h = fnv(h, bitsOf(state.defaultEnvelope.level[s]), 4);
        h = fnv(h, bitsOf(state.defaultEnvelope.seconds[s]), 4);
    }
    return h;
}

std::vector<std::uint8_t> saveLevels(const Bank& bank, std::uint64_t key) {
    const auto& presets = bank.presets();
    std::vector<std::uint8_t> out(kHeaderBytes + 4 * presets.size());
    put(&out[0], kMagic, 4);
    put(&out[4], kCalibrationVersion, 4);
    put(&out[8], key, 8);
    put(&out[16], presets.size(), 4);
    for (std::size_t i = 0; i < presets.size(); ++i) {
        const bool done = presets[i].levelState == Bank::Preset::LevelState::Measured;
        put(&out[kHeaderBytes + 4 * i], bitsOf(done ? presets[i].trimGain.load() : 0.0f), 4);
    }
    put(&out[20], checksum(out.data(), out.size()), 4);
    return out;
}

bool restoreLevels(Bank& bank, std::uint64_t key, const std::uint8_t* data, std::size_t size) noexcept {
    using State = Bank::Preset::LevelState;
    const std::size_t count = bank.presets().size();
    if (!bank.isLoaded() || data == nullptr || size != kHeaderBytes + 4 * count) return false;
    if (get(data, 4) != kMagic || get(data + 4, 4) != kCalibrationVersion || get(data + 8, 8) != key
        || get(data + 16, 4) != count || get(data + 20, 4) != checksum(data, size))
        return false;

    const auto trimAt = [&](std::size_t i) {
        const auto u = static_cast<std::uint32_t>(get(data + kHeaderBytes + 4 * i, 4));
        float f;
        std::memcpy(&f, &u, sizeof f);
        return f;
    };
    for (std::size_t i = 0; i < count; ++i)     // all of it is checked before any of it is used
        if (!(trimAt(i) >= 0.0f && trimAt(i) <= 1.0e6f)) return false;

    bool all = true;
    for (std::size_t i = 0; i < count; ++i) {
        const float trim = trimAt(i);
        if (trim == 0.0f) { all = false; continue; }
        Bank::Preset* preset = bank.presetForCalibration(i);
        if (!preset->levelState.claim(State::Structural, State::Measuring)) continue;
        bank.setPresetTrim(i, trim);
        preset->levelState = State::Measured;
    }
    if (all) bank.markLevelsCalibrated();
    return true;
}

}  // namespace proteus
