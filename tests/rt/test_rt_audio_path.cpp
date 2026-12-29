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
#include "proteus/ZPlaneFilter.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <filesystem>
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
// PENDING — needs the voice engine. Skipped with a reason, never silently green.
// =============================================================================================

TEST_CASE("PENDING: the voice engine's process block is real-time clean", "[rt][pending]") {
    SKIP("Needs the voice engine (src/core). When it lands, arm a Guard around "
         "Engine::process() at maximum polyphony with every layer sounding and require "
         "report.clean() — the same assertion the ZPlaneFilter cases above already pass.");
}

TEST_CASE("PENDING: voice stealing at the polyphony limit is real-time clean", "[rt][pending]") {
    SKIP("Needs the voice engine. §2 requires bounded voice count with graceful stealing: "
         "thin the sound, never glitch or block. Arm a Guard around a note storm that exceeds "
         "the voice limit and require no allocation and no lock in the stealing path.");
}

TEST_CASE("PENDING: a preset change while holding a chord is real-time clean", "[rt][pending]") {
    SKIP("Needs the voice engine. §2 calls this \"the single most common live action and the "
         "easiest to get wrong\". Hold 8 notes, publish a new preset, and require the audio "
         "thread's block to stay clean AND the held notes to keep sounding from the old data "
         "until they release.");
}

TEST_CASE("PENDING: old bank data is reclaimed off the audio thread", "[rt][pending]") {
    SKIP("Needs the voice engine. §2: \"Old data is reclaimed later, never freed under the "
         "audio thread.\" The deallocation half of this detector (Kind::Free) is what proves "
         "it: arm the audio thread across a bank swap and require zero frees.");
}

TEST_CASE("PENDING: denormals are flushed per block", "[rt][pending]") {
    SKIP("Needs the voice engine's block entry point. §2: \"Denormals flushed per block. One "
         "denormal storm mid-set is indistinguishable from a crash.\" Assert that FTZ/DAZ are "
         "set on entry to process() and restored on exit, and measure a decaying tail's block "
         "time before and after.");
}

TEST_CASE("PENDING: MIDI panic clears every voice and scheduled note-off", "[rt][pending]") {
    SKIP("Needs the voice engine and the sequencer. §3: \"A stuck note is a bug of the same "
         "severity as a crash.\" Start the arp, hold a chord, send all-notes-off, and require "
         "zero sounding voices and zero scheduled note-offs on the very next block, with the "
         "panic path itself real-time clean.");
}
