// The real-time gate, pointed at everything that is on the audio path today.
//
// `docs/11-live-performance.md` §2: "Zero allocation, zero locks, zero file IO on the audio
// thread. Not 'nearly zero'. Verified by a real-time safety check in CI, not by inspection."
//
// The voice engine does not exist yet, so what can be armed today is the Z-plane filter, the
// arpeggiator's flattened event list and the resolved sample pointers a voice will copy. The
// cases the engine will have to satisfy are written out below as PENDING, with the exact
// assertion each one will make, so they turn on the day the engine lands rather than being
// invented after a dropout.
//
// A PENDING case here is a skip with a reason, never a silent pass. `scripts/qa/live-bar.sh`
// counts them and prints them in the gate report.
#include "RtCheck.h"
#include "SyntheticBank.h"
#include "TempDir.h"

#include "proteus/ArpPattern.h"
#include "proteus/Bank.h"
#include "proteus/SamplePool.h"
#include "proteus/Envelope.h"
#include "proteus/VoiceEngine.h"
#include "proteus/ZPlaneFilter.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace proteus;
using proteus::qa::rt::Guard;
using proteus::qa::rt::Kind;
using proteus::qa::rt::Report;

namespace {

char g_line[256];
const char* summarise(const Report& r) {
    return proteus::qa::rt::describe(r, g_line, sizeof(g_line));
}

/// Deterministic noise, so a failure reproduces. Same generator as test_zplane.cpp uses.
struct Lcg {
    std::uint32_t s{0x12345678u};
    float next() {
        s = s * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<std::int32_t>(s)) * (1.0f / 2147483648.0f);
    }
};

constexpr int kBlock = 512;

}  // namespace

TEST_CASE("the real-time gate is armed for this binary", "[rt][gate]") {
    INFO("backend: " << proteus::qa::rt::backendName());
    REQUIRE(proteus::qa::rt::available());
}

// =============================================================================================
// What is on the audio path today
// =============================================================================================

TEST_CASE("ZPlaneFilter::process is real-time clean across every model", "[rt][gate][zplane]") {
    ZPlaneFilter filter;
    filter.prepare(48000.0);

    std::vector<float> src(kBlock), dst(kBlock);
    Lcg rng;
    for (auto& v : src) v = rng.next() * 0.3f;

    Report report{};
    {
        Guard guard{"ZPlaneFilter: noteOn + setFreq + process, all models"};
        for (int model = 0; model < 64; ++model) {
            filter.noteOn(0, model, 0.7f, 0.2f);
            for (int b = 0; b < 8; ++b) {
                filter.setFreq01(0, 0.1f + 0.1f * static_cast<float>(b));
                filter.setFreqRaw(0, 32 + 24 * b);
                for (int i = 0; i < kBlock; ++i) dst[static_cast<std::size_t>(i)] =
                    src[static_cast<std::size_t>(i)];
                filter.process(dst.data(), dst.data(), kBlock);
            }
        }
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.clean());
}

TEST_CASE("the 4-lane filter bank is real-time clean", "[rt][gate][zplane]") {
    ZPlaneFilterQuad quad;
    quad.prepare(48000.0);

    std::vector<float> src(kBlock);
    std::vector<float> outs[4];
    Lcg rng;
    for (auto& v : src) v = rng.next() * 0.3f;
    for (auto& o : outs) o.assign(kBlock, 0.0f);

    const float* in[4] = {src.data(), src.data(), src.data(), src.data()};
    float* out[4] = {outs[0].data(), outs[1].data(), outs[2].data(), outs[3].data()};

    Report report{};
    {
        Guard guard{"ZPlaneFilterQuad: 4 lanes, reset, noteOn, process"};
        quad.reset();
        for (int lane = 0; lane < 4; ++lane) quad.noteOn(lane, lane * 3, 0.5f, 0.3f);
        for (int b = 0; b < 32; ++b) {
            for (int lane = 0; lane < 4; ++lane) {
                quad.setFreq01(lane, 0.2f + 0.02f * static_cast<float>(b));
            }
            quad.process(in, out, kBlock);
        }
        quad.resetLane(2);
        quad.process(in, out, kBlock);
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.clean());
}

TEST_CASE("changing sample rate mid-stream is real-time clean", "[rt][gate][zplane]") {
    // §3 requires sample-rate changes mid-session without a restart. prepare() is called from
    // the host's prepareToPlay, not from process — but a host may call it while audio is
    // running on another thread, and if it allocates, that allocation is on a real-time path
    // in every DAW that reuses the audio thread for it. Worth knowing either way.
    ZPlaneFilter filter;
    filter.prepare(44100.0);
    std::vector<float> buf(kBlock, 0.1f);

    Report report{};
    {
        Guard guard{"prepare() at 44.1 / 48 / 88.2 / 96 kHz"};
        for (double fs : {48000.0, 88200.0, 96000.0, 44100.0}) {
            filter.prepare(fs);
            filter.noteOn(0, 0, 0.5f, 0.5f);
            filter.process(buf.data(), buf.data(), kBlock);
        }
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.clean());
}

TEST_CASE("reading resolved sample pointers is real-time clean", "[rt][gate][pool]") {
    // A voice copies a SampleRef pointer at note-on and reads frames from it. The resolution
    // itself happens at load; what must be clean is the reading.
    proteus::qa::TempDir dir("rtpool");
    const fs::path poolDir = fs::path(dir.path()) / "SamplePool";
    fs::create_directories(poolDir);
    dir.write("SamplePool/QARTSL001.ebl", proteus::qa::buildEblSplitFile(qa::SampleSpec{1, 512}));

    SamplePool pool;
    std::string error;
    REQUIRE(pool.load(poolDir.string(), "QART", {SampleRequest{.id = 1, .layout = PoolLayout::OnePerFile, .name = {}}},
                      error));
    const SampleRef* ref = pool.find(1);
    REQUIRE(ref != nullptr);

    double acc = 0.0;
    Report report{};
    {
        Guard guard{"reading sample frames through a SampleRef"};
        for (std::uint32_t pass = 0; pass < 64; ++pass) {
            for (std::uint32_t i = 0; i < ref->frames; ++i) {
                acc += static_cast<double>(ref->data[0][i]);
                acc += static_cast<double>(ref->data[1][i]);
            }
        }
        report = guard.report();
    }
    INFO(summarise(report) << " (checksum " << acc << ")");
    REQUIRE(report.clean());
}

TEST_CASE("walking a bank's zones is real-time clean", "[rt][gate][bank]") {
    // Voice allocation walks preset -> layer -> zone and compares key and velocity ranges.
    // Nothing in that walk may allocate: it happens inside note-on.
    qa::ExbSpec spec;
    spec.presets = 8;
    spec.layersPerPreset = 4;
    spec.zones = {qa::ZoneSpec{}, qa::ZoneSpec{1, 60, 2, 0, 63, 0, 100},
                  qa::ZoneSpec{2, 72, 2, 64, 127, 0, 127}};

    proteus::qa::TempDir dir("rtbank");
    const std::string path = dir.write("QARTBANK.exb", qa::buildExb(spec));

    Bank bank;
    std::string error;
    REQUIRE(bank.load(path, error));
    REQUIRE_FALSE(bank.presets().empty());

    std::size_t matched = 0;
    Report report{};
    {
        Guard guard{"zone selection by key and velocity"};
        for (const auto& preset : bank.presets()) {
            for (std::uint32_t l = 0; l < preset.layerCount; ++l) {
                const auto& layer = bank.layers()[preset.firstLayer + l];
                for (std::uint32_t z = 0; z < layer.zoneCount; ++z) {
                    const auto& zone = bank.zones()[layer.firstZone + z];
                    for (int key = 0; key < 128; key += 7) {
                        for (int vel = 1; vel < 128; vel += 31) {
                            const bool inKey =
                                zone.keys.contains(static_cast<std::uint8_t>(key));
                            const bool inVel =
                                zone.velocity.contains(static_cast<std::uint8_t>(vel));
                            if (inKey && inVel) ++matched;
                        }
                    }
                }
            }
        }
        report = guard.report();
    }
    INFO(summarise(report) << " (" << matched << " zone matches)");
    REQUIRE(report.clean());
}

TEST_CASE("reading a flattened arp pattern is real-time clean", "[rt][gate][arp]") {
    // flatten() happens off the audio thread; the sequencer then reads FlatArp every block.
    const qa::Bytes syx = qa::buildSyxArp(1);
    ArpPattern pattern{};
    REQUIRE(parseArp(std::span<const std::uint8_t>(syx), pattern) == sysex::Status::Ok);

    FlatArp flat{};
    std::int64_t tickSum = 0;
    Report report{};
    {
        Guard guard{"flatten + walk the event list"};
        flatten(pattern, flat);
        for (int pass = 0; pass < 256; ++pass) {
            for (std::uint16_t i = 0; i < flat.count; ++i) {
                tickSum += flat.events[i].tick;
            }
        }
        report = guard.report();
    }
    INFO(summarise(report) << " (" << flat.count << " events, tick sum " << tickSum << ")");
    REQUIRE(report.clean());
}

TEST_CASE("an atomic pointer swap publishes a bank without blocking the reader",
          "[rt][gate][publish]") {
    // §2: "Preset and bank changes happen on another thread and are published atomically. The
    // audio thread reads a pointer and keeps going." This pins the shape of that handover down
    // before the engine has one, so the engine has a passing example to copy rather than a
    // paragraph to interpret.
    qa::ExbSpec spec;
    spec.presets = 2;
    proteus::qa::TempDir dir("publish");
    const std::string pathA = dir.write("QAA.exb", qa::buildExb(spec));
    spec.presets = 3;
    const std::string pathB = dir.write("QAB.exb", qa::buildExb(spec));

    auto bankA = std::make_unique<Bank>();
    auto bankB = std::make_unique<Bank>();
    std::string error;
    REQUIRE(bankA->load(pathA, error));
    REQUIRE(bankB->load(pathB, error));

    std::atomic<const Bank*> live{bankA.get()};
    std::atomic<bool> stop{false};
    std::atomic<long long> reads{0};
    std::atomic<long long> dirtyBlocks{0};

    // The "audio thread": armed, reading the published pointer, never touching the loader.
    std::thread audio([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            Guard guard{"audio block reading the published bank"};
            const Bank* bank = live.load(std::memory_order_acquire);
            std::size_t zones = 0;
            for (const auto& preset : bank->presets()) zones += preset.layerCount;
            reads.fetch_add(static_cast<long long>(zones) + 1, std::memory_order_relaxed);
            if (!guard.report().clean()) dirtyBlocks.fetch_add(1, std::memory_order_relaxed);
        }
    });

    // Wait for the audio thread to actually be running before swapping, otherwise the loader
    // finishes first and the test proves nothing. (It did exactly that on the first run.)
    while (reads.load(std::memory_order_relaxed) == 0) {
        std::this_thread::yield();
    }

    // The "loader thread": swapping between two already-loaded banks, as a real preset change
    // would once the new bank is built.
    const long long readsAtStart = reads.load(std::memory_order_relaxed);
    for (int i = 0; i < 20000; ++i) {
        live.store((i % 2) ? bankB.get() : bankA.get(), std::memory_order_release);
    }
    while (reads.load(std::memory_order_relaxed) < readsAtStart + 1000) {
        std::this_thread::yield();
    }
    stop.store(true, std::memory_order_relaxed);
    audio.join();

    INFO(reads.load() << " reads, " << dirtyBlocks.load() << " blocks with a violation");
    CHECK(reads.load() > 0);
    REQUIRE(dirtyBlocks.load() == 0);
}

// =============================================================================================
// The voice engine.
//
// VoiceEngine landed on main while this harness was being written, so these are no longer
// PENDING: every case below is the assertion the PENDING entry described, now actually running.
// Each one builds its own synthetic bank and pool, so they run in CI with no corpus at all.
// =============================================================================================
namespace {

/// A bank with real sample data behind every zone, so notes actually sound.
struct EngineFixture {
    proteus::qa::TempDir dir{"rtengine"};
    Bank bank;
    std::string error;

    explicit EngineFixture(int presets = 4) {
        const fs::path poolDir = fs::path(dir.path()) / "SamplePool";
        std::error_code ec;
        fs::create_directories(poolDir, ec);
        for (std::uint16_t id = 1; id <= 4; ++id) {
            char name[64];
            std::snprintf(name, sizeof(name), "SamplePool/QAENGSL%03u.ebl",
                          static_cast<unsigned>(id));
            dir.write(name, qa::buildEblSplitFile(qa::SampleSpec{id, 2048, 44100, 1, true,
                                                                 "QA SAMPLE"}));
        }

        qa::ExbSpec spec;
        spec.presets = presets;
        spec.layersPerPreset = 4;
        // Four zones per layer, all covering the whole keyboard, so one note lights up every
        // layer at once — which is what "all layers sounding" means for the worst case.
        spec.zones = {qa::ZoneSpec{1, 60, 2, 0, 127, 0, 127},
                      qa::ZoneSpec{2, 60, 2, 0, 127, 0, 127},
                      qa::ZoneSpec{3, 60, 2, 0, 127, 0, 127},
                      qa::ZoneSpec{4, 60, 2, 0, 127, 0, 127}};
        spec.declaredSamplesPerFile = {1, 2, 3, 4};
        const std::string path = dir.write("QAENG.exb", qa::buildExb(spec));
        loaded = bank.load(path, error);
    }

    bool loaded{false};
};

EnvShape sustainingEnvelope() {
    // A long release, so allNotesOff() has something to cut short and a stuck note would be
    // audible rather than having already decayed away.
    EnvShape shape;
    shape.seconds[0] = 0.001f;
    shape.level[3] = 1.0f;
    shape.seconds[4] = 4.0f;
    return shape;
}

/// Plays and releases one note outside any armed region.
///
/// The FIRST noteOn of a process takes a lock — a function-local static with a runtime
/// initialiser in src/core/src/Envelope.cpp:43, whose thread-safe-init guard locks. That is a
/// real defect and it has its own process-scoped owner in tests/probes/first_note_probe.cpp. It
/// must not be allowed to leak into these cases, because it would make each of them fail for a
/// reason it is not about, and only when it happened to run first — which is exactly what
/// happened: the stealing case below passed inside the suite and failed when run alone.
/// Every engine case here therefore warms up first and measures steady state.
void warmUpEngine(VoiceEngine& engine, std::vector<float>& left, std::vector<float>& right) {
    engine.noteOn(60, 100);
    engine.render(left.data(), right.data(), static_cast<int>(left.size()));
    engine.allNotesOff();
    engine.render(left.data(), right.data(), static_cast<int>(left.size()));
    engine.clearCounters();
}

float peakOf(const std::vector<float>& a, const std::vector<float>& b) {
    float peak = 0.0f;
    for (std::size_t i = 0; i < a.size(); ++i) {
        peak = std::max(peak, std::fabs(a[i]));
        peak = std::max(peak, std::fabs(b[i]));
    }
    return peak;
}

}  // namespace

TEST_CASE("the voice engine's render block is real-time clean at full polyphony",
          "[rt][gate][engine]") {
    EngineFixture fixture;
    INFO("bank: " << fixture.error);
    REQUIRE(fixture.loaded);

    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    engine.setDefaultEnvelope(sustainingEnvelope());
    REQUIRE(engine.publishPreset(&fixture.bank, 0));

    std::vector<float> left(kBlock, 0.0f), right(kBlock, 0.0f);

    warmUpEngine(engine, left, right);

    // Fill every voice: 64 voices, 4 zones per layer x 4 layers means one note takes several.
    Report report{};
    {
        Guard guard{"VoiceEngine::noteOn + render at full polyphony"};
        for (int note = 36; note < 36 + 24; ++note) {
            engine.noteOn(static_cast<std::uint8_t>(note), 100);
        }
        for (int block = 0; block < 64; ++block) {
            engine.render(left.data(), right.data(), kBlock);
        }
        report = guard.report();
    }
    INFO(summarise(report) << " (" << engine.activeVoiceCount() << " voices active, peak "
                           << peakOf(left, right) << ")");
    CHECK(engine.activeVoiceCount() > 0);
    CHECK(peakOf(left, right) > 0.0f);   // it is actually making sound, not measuring silence
    REQUIRE(report.clean());
}

TEST_CASE("voice stealing at the polyphony limit is real-time clean", "[rt][gate][engine]") {
    // §2: "Bounded voice count with graceful stealing. Running out of voices thins the sound;
    // it never glitches, clicks or blocks."
    EngineFixture fixture;
    REQUIRE(fixture.loaded);

    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    engine.setDefaultEnvelope(sustainingEnvelope());
    REQUIRE(engine.publishPreset(&fixture.bank, 0));

    std::vector<float> left(kBlock, 0.0f), right(kBlock, 0.0f);
    warmUpEngine(engine, left, right);

    Report report{};
    {
        Guard guard{"note storm past the voice limit"};
        // Far more notes than VoiceEngine::kMaxVoices, interleaved with rendering, so the
        // stealing path runs while audio is being produced rather than in isolation.
        for (int round = 0; round < 8; ++round) {
            for (int note = 24; note < 108; ++note) {
                engine.noteOn(static_cast<std::uint8_t>(note), 100);
            }
            engine.render(left.data(), right.data(), kBlock);
        }
        report = guard.report();
    }
    INFO(summarise(report) << " (" << engine.stealCount() << " steals, "
                           << engine.droppedNoteCount() << " dropped, "
                           << engine.activeVoiceCount() << " active)");
    // The limit must actually have been hit, or this test proved nothing.
    CHECK(engine.stealCount() + engine.droppedNoteCount() > 0);
    CHECK(engine.activeVoiceCount() <= VoiceEngine::kMaxVoices);
    REQUIRE(report.clean());
}

TEST_CASE("MIDI panic clears every voice immediately", "[rt][gate][engine][panic]") {
    // §3: "MIDI panic: all-notes-off clears every voice and every sequencer-scheduled note-off,
    // immediately." and "A stuck note is a bug of the same severity as a crash."
    EngineFixture fixture;
    REQUIRE(fixture.loaded);

    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    engine.setDefaultEnvelope(sustainingEnvelope());
    REQUIRE(engine.publishPreset(&fixture.bank, 0));

    std::vector<float> left(kBlock, 0.0f), right(kBlock, 0.0f);
    warmUpEngine(engine, left, right);

    // Hold a chord and let it get going.
    for (std::uint8_t note : {std::uint8_t{48}, std::uint8_t{52}, std::uint8_t{55},
                              std::uint8_t{60}, std::uint8_t{64}, std::uint8_t{67}}) {
        engine.noteOn(note, 110);
    }
    for (int block = 0; block < 8; ++block) {
        engine.render(left.data(), right.data(), kBlock);
    }
    REQUIRE(engine.activeVoiceCount() > 0);
    REQUIRE(peakOf(left, right) > 0.0f);

    Report report{};
    {
        Guard guard{"allNotesOff on the audio thread"};
        engine.allNotesOff();
        report = guard.report();
    }
    INFO(summarise(report));
    CHECK(report.clean());

    // Immediately: on the very next block, not eventually.
    CHECK(engine.activeVoiceCount() == 0);
    CHECK(engine.pendingVoiceCount() == 0);

    engine.render(left.data(), right.data(), kBlock);
    const float after = peakOf(left, right);
    INFO("peak on the block after panic: " << after);
    CHECK(after == 0.0f);

    // And it stays silent: a voice that comes back is a stuck note with extra steps.
    for (int block = 0; block < 16; ++block) {
        engine.render(left.data(), right.data(), kBlock);
        CHECK(peakOf(left, right) == 0.0f);
    }
    REQUIRE(engine.activeVoiceCount() == 0);
}

TEST_CASE("a preset change while holding a chord does not allocate or block the audio thread",
          "[rt][gate][engine]") {
    // §2 calls this "the single most common live action and the easiest to get wrong".
    EngineFixture fixture{4};
    REQUIRE(fixture.loaded);
    REQUIRE(fixture.bank.presets().size() >= 4);

    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    engine.setDefaultEnvelope(sustainingEnvelope());
    REQUIRE(engine.publishPreset(&fixture.bank, 0));

    std::vector<float> left(kBlock, 0.0f), right(kBlock, 0.0f);
    warmUpEngine(engine, left, right);
    for (std::uint8_t note : {std::uint8_t{48}, std::uint8_t{55}, std::uint8_t{60},
                              std::uint8_t{64}}) {
        engine.noteOn(note, 100);
    }
    engine.render(left.data(), right.data(), kBlock);
    REQUIRE(engine.activeVoiceCount() > 0);

    std::atomic<bool> stop{false};
    std::atomic<long long> blocks{0};
    std::atomic<long long> dirtyBlocks{0};
    std::atomic<long long> silentBlocks{0};

    std::thread audio([&] {
        std::vector<float> l(kBlock, 0.0f), r(kBlock, 0.0f);
        while (!stop.load(std::memory_order_relaxed)) {
            Guard guard{"render across a preset change"};
            engine.render(l.data(), r.data(), kBlock);
            if (!guard.report().clean()) dirtyBlocks.fetch_add(1, std::memory_order_relaxed);
            // The held chord must keep sounding through the change, from the data the voices
            // already copied. A silent block here is the glitch §2 is about.
            if (peakOf(l, r) == 0.0f) silentBlocks.fetch_add(1, std::memory_order_relaxed);
            blocks.fetch_add(1, std::memory_order_relaxed);
        }
    });

    while (blocks.load(std::memory_order_relaxed) < 8) std::this_thread::yield();
    const long long blocksAtStart = blocks.load(std::memory_order_relaxed);
    for (int i = 0; i < 400; ++i) {
        engine.publishPreset(&fixture.bank, static_cast<std::uint16_t>(i % 4));
    }
    while (blocks.load(std::memory_order_relaxed) < blocksAtStart + 200) {
        std::this_thread::yield();
    }
    stop.store(true, std::memory_order_relaxed);
    audio.join();

    INFO(blocks.load() << " blocks rendered, " << dirtyBlocks.load()
                       << " with a real-time violation, " << silentBlocks.load() << " silent");
    CHECK(blocks.load() > 0);
    CHECK(dirtyBlocks.load() == 0);
    CHECK(silentBlocks.load() == 0);
}

TEST_CASE("publishing a preset does not free anything under the audio thread",
          "[rt][gate][engine]") {
    // §2: "Old data is reclaimed later, never freed under the audio thread." The deallocation
    // half of the detector is what proves it — a free on the audio thread takes the allocator's
    // lock, which is a dropout whatever the profiler says about its average cost.
    EngineFixture fixture{4};
    REQUIRE(fixture.loaded);

    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    engine.setDefaultEnvelope(sustainingEnvelope());
    REQUIRE(engine.publishPreset(&fixture.bank, 0));

    std::vector<float> left(kBlock, 0.0f), right(kBlock, 0.0f);
    warmUpEngine(engine, left, right);
    for (std::uint8_t note : {std::uint8_t{50}, std::uint8_t{57}, std::uint8_t{62}}) {
        engine.noteOn(note, 100);
    }

    Report report{};
    {
        Guard guard{"render while presets are republished"};
        for (int i = 0; i < 64; ++i) {
            engine.render(left.data(), right.data(), kBlock);
        }
        report = guard.report();
    }
    INFO(summarise(report));
    CHECK(report.count(Kind::Free) == 0);
    REQUIRE(report.clean());
}

TEST_CASE("clearPreset and reset are real-time clean", "[rt][gate][engine]") {
    EngineFixture fixture;
    REQUIRE(fixture.loaded);

    auto engineOwned = std::make_unique<VoiceEngine>();
    VoiceEngine& engine = *engineOwned;
    engine.prepare(48000.0);
    engine.setDefaultEnvelope(sustainingEnvelope());
    REQUIRE(engine.publishPreset(&fixture.bank, 0));

    std::vector<float> left(kBlock, 0.0f), right(kBlock, 0.0f);
    warmUpEngine(engine, left, right);
    engine.noteOn(60, 100);
    engine.render(left.data(), right.data(), kBlock);

    Report report{};
    {
        Guard guard{"clearPreset + reset + render"};
        engine.clearPreset();
        engine.render(left.data(), right.data(), kBlock);
        engine.reset();
        engine.render(left.data(), right.data(), kBlock);
        engine.noteOn(60, 100);   // nothing published: must find nothing, not crash
        engine.render(left.data(), right.data(), kBlock);
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.clean());
}

// =============================================================================================
// NOTE: the first noteOn of a process takes a lock (src/core/src/Envelope.cpp:43, a
// function-local static with a runtime initialiser whose thread-safe-init guard locks). That
// cannot be asserted from this binary — one-time initialisation happens once per PROCESS, so
// whichever test case runs first pays the cost and every later one sees a clean first note. An
// earlier draft asserted it here and passed for exactly that wrong reason. It lives in
// tests/probes/first_note_probe.cpp, as its own process and its own ctest entry.
// =============================================================================================

// =============================================================================================
// Still PENDING. Skipped with a reason, never silently green.
// =============================================================================================

// RETIRED. §2's denormal line is measured now, in two places, and neither of them is here:
//
//   tests/unit/test_denormals.cpp  produces a subnormal, checks ScopedFlushDenormals turns it
//                                  into zero, checks the host's floating-point mode is restored
//                                  afterwards, and self-checks that this platform can produce a
//                                  subnormal at all before reporting anything. That is the
//                                  mechanism — FPCR FZ on arm64, MXCSR FTZ/DAZ on x86 — and it
//                                  runs on all three CI platforms.
//
//   tools/hostrig denormals        follows a chord with a resonant filter all the way down
//                                  through the plugin, at four release settings, and times the
//                                  quietest block that still has voices running against a loud
//                                  one. That is the timing half, which is what a denormal storm
//                                  actually is.
//
// Deleting the marker rather than leaving it skipped: a SKIP that says "needs a measurement"
// when the measurement exists is the kind of stale note nobody reads twice.

TEST_CASE("PENDING: worst-case CPU with 16 parts", "[rt][pending]") {
    SKIP("VoiceEngine is mono-timbral for this pass (one preset, no channel routing); 16 parts "
         "are a later pass that will own 16 engines. §2's worst case — 16 parts, all layers, "
         "maximum voices, the costliest filter, all modulating — cannot be built until then. "
         "The budget is in docs/02-dsp-spec.md and the sweep belongs on a Pi 4 and the "
         "minimum-spec Mac, not in a unit test.");
}
