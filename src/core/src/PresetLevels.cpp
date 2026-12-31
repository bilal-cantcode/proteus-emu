#include "proteus/PresetLevels.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

#include "proteus/VoiceEngine.h"

namespace proteus {

static_assert(Bank::kEngineVoiceHeadroom == VoiceEngine::kVoiceHeadroom,
              "Bank's mirror of the engine's per-voice headroom has drifted; the structural "
              "trims in Bank::computePresetTrims() would be aimed at the wrong level.");

namespace {

// Long enough to pass the attack of everything in the corpus that peaks early, short enough that
// 1,057 presets are done in under a second. A preset whose peak is later than this -- a reversed
// cymbal, a pad that swells over four seconds -- keeps the structural trim's answer for the part
// of itself that sounds inside the window, which is deliberately not boosted up to meet it.
constexpr int kCalibrationBlocks = 64;      // 64 x 256 == 0.34 s at 48 kHz, past the sweep's own 0.32 s window
constexpr int kCalibrationBlockSize = 256;

// The keys played. `Bank::Preset::trimKey` is where the layer stack is deepest, but depth is not
// loudness: the same zone played five octaves below its root peaks lower than it does at its root,
// so the five octaves of the keyboard are played as well and the loudest answer wins. Six renders
// of 0.3 s each, measured at about 6 ms a preset -- about 6 s for the largest ROM in the corpus,
// on the loader thread, next to the tens of megabytes of samples that same load is reading.
// C2..C6 plus the two keys a General MIDI drum map puts snare and hi-hat on, which is the same
// spread `tools/hostrig`'s sweep plays and for the same reason: a kit maps one sample per key and
// a bass maps only the bottom, so judging either on middle C alone judges the wrong sound.
constexpr int kSpreadKeys[] = { 36, 48, 60, 72, 84, 38, 42 };

// Velocities. One is enough for 98.8% of the library, where harder is louder and 127 is therefore
// the worst case. The rest switch samples by velocity, so the loudest thing they do can sit in the
// middle of the range; those get four.
constexpr int kOneVelocity[] = { 127 };
constexpr int kSwitchedVelocities[] = { 127, 96, 64, 32 };

}  // namespace

namespace {

// One worker's share of the bank. Threads take presets off a shared counter rather than a fixed
// slice, because a drum kit costs several times what a one-layer pad does and a fixed split would
// leave one thread finishing long after the rest.
void calibrateRange(Bank& bank, CalibrationState state, std::atomic<std::size_t>& next) noexcept {
    auto engine = std::make_unique<VoiceEngine>();
    engine->prepare(48000.0);
    engine->setFilterType(state.modelIndex);
    engine->setFilterQ01(state.q01);
    engine->setFilterFreq01(state.freq01);
    engine->setDefaultEnvelope(state.defaultEnvelope);

    std::vector<float> left(kCalibrationBlockSize), right(kCalibrationBlockSize);

    const std::size_t count = bank.presets().size();
    for (std::size_t pi = next.fetch_add(1); pi < count; pi = next.fetch_add(1)) {
        const Bank::Preset& preset = bank.presets()[pi];
        const std::uint8_t key = preset.trimKey;

        // Measured with the trim OUT: `publishPreset` copies `trimGain` into the selection and
        // `noteOn` spends it, so leaving the structural trim in would calibrate the trim against
        // itself and converge on nothing.
        bank.setPresetTrim(pi, 1.0f);
        if (!engine->publishPreset(0, &bank, static_cast<std::uint16_t>(pi))) continue;

        engine->allNotesOff(0);
        for (int b = 0; b < 4; ++b) engine->render(left.data(), right.data(), kCalibrationBlockSize);

        // ONE KEY FROM INSIDE EVERY LAYER'S OWN WINDOW, on top of the fixed spread.
        //
        // The spread alone was right while every layer sounded on every key. It stopped being
        // right the moment `noteOn` started honouring each layer's key window, because the
        // preset's response became key-dependent in a way a fixed sample of keys cannot see.
        // "Steel Real" is the case that found this: eight layers of a multisampled guitar at
        // 0..42, 43..47, 48..52, 53..57, 58..61, 62..66, 67..94 and 95..108, each ONE zone
        // spanning the whole keyboard. The spread misses 95..108 entirely, so the trim would be
        // measured without the loudest layer in it and that layer would then play over the top.
        //
        // At most sixteen extra keys per preset, so the cost is bounded and small.
        constexpr int kMaxWindowKeys = 16;
        std::uint8_t windowKeys[kMaxWindowKeys];
        int windowKeyCount = 0;
        for (std::uint32_t li = 0; li < preset.layerCount && windowKeyCount < kMaxWindowKeys; ++li) {
            const LayerProgram* lp = bank.layerProgram(preset.firstLayer + li);
            if (lp == nullptr || !lp->valid) continue;
            if (lp->keyLow == 0 && lp->keyHigh == 127) continue;   // the spread already covers it
            windowKeys[windowKeyCount++] =
                static_cast<std::uint8_t>((static_cast<int>(lp->keyLow)
                                           + static_cast<int>(lp->keyHigh)) / 2);
        }

        float peak = 0.0f;
        const int spreadCount = static_cast<int>(sizeof(kSpreadKeys) / sizeof(kSpreadKeys[0]));
        for (int ki = 0; ki <= spreadCount + windowKeyCount; ++ki) {
            const int keyToPlay = ki == 0           ? static_cast<int>(key)
                                : ki <= spreadCount ? kSpreadKeys[ki - 1]
                                                    : static_cast<int>(windowKeys[ki - spreadCount - 1]);
            if (ki > 0 && keyToPlay == static_cast<int>(key)) continue;   // already played
            const auto k = static_cast<std::uint8_t>(keyToPlay);

            const int* velocities = preset.velocitySwitched ? kSwitchedVelocities : kOneVelocity;
            const int  velocityCount = preset.velocitySwitched
                                           ? static_cast<int>(sizeof(kSwitchedVelocities)
                                                              / sizeof(kSwitchedVelocities[0]))
                                           : 1;
            for (int vi = 0; vi < velocityCount; ++vi) {
                engine->noteOn(k, static_cast<std::uint8_t>(velocities[vi]));
                for (int b = 0; b < kCalibrationBlocks; ++b) {
                    engine->render(left.data(), right.data(), kCalibrationBlockSize);
                    for (int i = 0; i < kCalibrationBlockSize; ++i) {
                        const float l = std::fabs(left[i]), r = std::fabs(right[i]);
                        if (std::isfinite(l) && l > peak) peak = l;
                        if (std::isfinite(r) && r > peak) peak = r;
                    }
                }
                engine->noteOff(0, k);
                // Released and then RESET between notes: a four-second release left running would
                // steal the voices the next note needs and that note would measure quiet.
                engine->allNotesOff(0);
                engine->reset();
                for (int b = 0; b < 2; ++b)
                    engine->render(left.data(), right.data(), kCalibrationBlockSize);
            }
        }

        // A preset that made no sound on its own loudest key keeps the structural answer: there
        // is nothing to divide by, and 1.0 is the honest trim for a preset whose samples are
        // missing. Everything else is placed exactly, which is the whole point of measuring.
        if (!(peak > 0.0f) || !std::isfinite(peak)) {
            bank.setPresetTrim(pi, preset.trimGain);
            continue;
        }
        float trim = Bank::kCalibratedPeakTarget / peak;
        if (trim > Bank::kPresetTrimCeiling) trim = Bank::kPresetTrimCeiling;
        bank.setPresetTrim(pi, trim);
    }

    engine->clearPreset(0);
}

}  // namespace

void calibrateBankLevels(Bank& bank, CalibrationState state) noexcept {
    if (!bank.isLoaded() || bank.presets().empty()) return;

    // Threaded because it is 7 s of work on the largest ROM in the corpus against 100 ms to load
    // the bank in the first place, and a player switching ROMs waits for both. Nothing is playing
    // from this bank yet -- it is not published until `load()` returns -- and each worker writes
    // only the presets it took off the counter, so there is no shared mutable state but the
    // counter itself. Measured on this machine: 7.25 s to 1.0 s.
    unsigned workers = std::thread::hardware_concurrency();
    if (workers < 1) workers = 1;
    if (workers > 8) workers = 8;
    if (bank.presets().size() < 32) workers = 1;

    std::atomic<std::size_t> next{0};
    if (workers == 1) {
        calibrateRange(bank, state, next);
    } else {
        std::vector<std::thread> pool;
        pool.reserve(workers);
        for (unsigned w = 0; w < workers; ++w)
            pool.emplace_back([&bank, state, &next] { calibrateRange(bank, state, next); });
        for (std::thread& t : pool) t.join();
    }
    bank.markLevelsCalibrated();
}

}  // namespace proteus
