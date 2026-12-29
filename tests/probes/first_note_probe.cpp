// "Is the FIRST note of the process real-time clean?"
//
// Its own process, because that is the only way to ask. One-time lazy initialisation happens
// once per process, so inside a shared test binary any earlier case warms it up and the question
// answers itself the wrong way: an earlier draft of this lived in tests/rt/test_rt_audio_path.cpp
// and passed, not because the audio thread was clean but because another test case had already
// paid the cost.
//
//   proteus_first_note_probe
//
// Exit 0 means the first noteOn of a fresh process allocated nothing, locked nothing and touched
// no file. Non-zero means it did, and says what.
//
// WHAT THIS FOUND
// ---------------
// src/core/src/Envelope.cpp:43
//
//     inline float curveSpan() noexcept {
//         static const float v = 1.0f - std::exp(-kEnvCurve);
//         return v;
//     }
//
// A function-local static with a runtime initialiser. C++ requires thread-safe initialisation,
// so the compiler wraps it in __cxa_guard_acquire / __cxa_guard_release, which take a lock — and
// the first call arrives from VoiceEngine::noteOn() on the audio thread. Measured: exactly two
// pthread_mutex_lock calls, on the first noteOn and never again. A render with no voices never
// reaches the envelope and is clean, which is why this probe renders first and then plays a note:
// it isolates the note, not the block.
//
// `docs/11-live-performance.md` §2 is absolute: "Zero allocation, zero locks, zero file IO on the
// audio thread. Not 'nearly zero'." One uncontended lock is tens of nanoseconds and will not by
// itself cause a dropout, so the risk today is small — but the 16-part pass will put sixteen
// engines on that same guard variable, at which point the first note of a set can block on
// another part's initialisation. The comment above it ("Computed once, not per note") is the
// reason it is written that way and the fix keeps that intent: initialise at namespace scope, or
// simply drop `static`. Reported, not fixed: src/core belongs to another agent.
#include "RtCheck.h"
#include "SyntheticBank.h"
#include "TempDir.h"

#include "proteus/Bank.h"
#include "proteus/Envelope.h"
#include "proteus/VoiceEngine.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace proteus;
using proteus::qa::rt::Guard;
using proteus::qa::rt::Kind;
using proteus::qa::rt::Report;

int main() {
    if (!proteus::qa::rt::available()) {
        std::fprintf(stderr, "the real-time detector did not arm; this probe proves nothing\n");
        return 2;
    }

    proteus::qa::TempDir dir("firstnote");
    std::error_code ec;
    fs::create_directories(fs::path(dir.path()) / "SamplePool", ec);
    for (std::uint16_t id = 1; id <= 4; ++id) {
        char name[64];
        std::snprintf(name, sizeof(name), "SamplePool/QAFNSL%03u.ebl",
                      static_cast<unsigned>(id));
        dir.write(name, proteus::qa::buildEblSplitFile(
                            proteus::qa::SampleSpec{id, 2048, 44100, 1, true, "QA SAMPLE"}));
    }

    proteus::qa::ExbSpec spec;
    spec.presets = 1;
    spec.layersPerPreset = 2;
    spec.zones = {proteus::qa::ZoneSpec{1, 60, 2, 0, 127, 0, 127},
                  proteus::qa::ZoneSpec{2, 60, 2, 0, 127, 0, 127}};
    spec.declaredSamplesPerFile = {1, 2, 3, 4};
    const std::string path = dir.write("QAFN.exb", proteus::qa::buildExb(spec));

    Bank bank;
    std::string error;
    if (!bank.load(path, error)) {
        std::fprintf(stderr, "fixture bank failed to load: %s\n", error.c_str());
        return 2;
    }

    VoiceEngine engine;
    engine.prepare(48000.0);
    EnvShape shape;
    shape.seconds[0] = 0.001f;
    shape.level[3] = 1.0f;
    shape.seconds[4] = 4.0f;
    engine.setDefaultEnvelope(shape);
    if (!engine.publishPreset(&bank, 0)) {
        std::fprintf(stderr, "publishPreset refused the fixture bank\n");
        return 2;
    }

    constexpr int kBlock = 512;
    std::vector<float> left(kBlock, 0.0f), right(kBlock, 0.0f);
    char line[256];

    // A render with no voices: this must be clean, and if it is not the finding is elsewhere.
    {
        Guard guard{"render before any note"};
        engine.render(left.data(), right.data(), kBlock);
        const Report report = guard.report();
        std::printf("%s\n", proteus::qa::rt::describe(report, line, sizeof(line)));
        if (!report.clean()) {
            std::fprintf(stderr, "the empty render block is not real-time clean; this probe is "
                                 "about the first NOTE, so look at that first\n");
            return 1;
        }
    }

    Report first{};
    {
        Guard guard{"the first noteOn of the process"};
        engine.noteOn(60, 100);
        first = guard.report();
    }
    std::printf("%s\n", proteus::qa::rt::describe(first, line, sizeof(line)));

    // And the second, to show it is one-time rather than per-note.
    Report second{};
    {
        Guard guard{"the second noteOn"};
        engine.noteOn(64, 100);
        second = guard.report();
    }
    std::printf("%s\n", proteus::qa::rt::describe(second, line, sizeof(line)));

    if (first.clean()) {
        std::printf("the first noteOn of the process is real-time clean.\n");
        return 0;
    }

    std::printf("DEFECT: the first noteOn of the process is not real-time clean.\n");
    std::printf("        %lu alloc, %lu free, %lu lock, %lu file-IO; first was %s\n",
                first.count(Kind::Alloc), first.count(Kind::Free), first.count(Kind::Lock),
                first.count(Kind::FileIo),
                first.firstSymbol ? first.firstSymbol : "?");
    if (second.clean()) {
        std::printf("        the second note is clean, so this is one-time lazy "
                    "initialisation.\n");
        std::printf("        src/core/src/Envelope.cpp:43 holds a function-local static with a "
                    "runtime\n        initialiser; its thread-safe-init guard is the lock.\n");
    }
    std::printf("        docs/11-live-performance.md §2: \"zero locks on the audio thread. "
                "Not 'nearly zero'.\"\n");
    return 1;
}
