// Fuzz entry points for every reader that consumes a file we did not write.
//
// `docs/11-live-performance.md` §1: "Fuzz the .exb, .ebl and .syx readers. A fuzzer finds in an
// hour what a gig finds at the worst possible moment."
//
// ONE BODY, TWO DRIVERS
// ---------------------
// `runDispatch` is the single place an input is fed to a parser. It is driven by:
//
//   * `fuzz_libfuzzer.cpp` — libFuzzer's LLVMFuzzerTestOneInput, with coverage-guided mutation
//     and ASan/UBSan. This is the real fuzzer, run for a wall-clock budget per release.
//   * `fuzz_standalone.cpp` — a deterministic PRNG driver with no sanitiser or compiler support
//     required. It is slower and dumber, but it builds everywhere, runs inside `ctest`, and
//     means a platform without libFuzzer still gets a smoke run on every push. A corpus
//     reproducer found by either driver replays identically in the other.
//
// The first byte of an input selects the target, so one corpus covers all five parsers and
// libFuzzer gets to decide how to spend its budget between them.
//
// A finding is a crash, a hang, a sanitiser report, or a read past the mapping. A parse that
// *fails* is the correct outcome for almost every input here and is never a finding.
#pragma once

#include <cstddef>
#include <cstdint>

namespace proteus::qa::fuzz {

enum class Target : int {
    Container = 0,   ///< readFormHeader + readContainer: .exb and .ebl share this layer
    Bank,            ///< Bank::load — presets, layers, zones, and the nested-LIST walk
    SamplePoolFile,  ///< SamplePool::load against a one-file-per-sample .ebl
    SysexFrames,     ///< sysex::scanFrames
    SysexPreset,     ///< sysex::parsePreset
    Arp,             ///< parseArp + flatten
    Count
};

const char* targetName(Target t) noexcept;

/// Feeds `data` to one parser. Never throws. Returns false only when the input was too short
/// to be worth running, which the drivers use to avoid counting empty work.
bool runOne(Target t, const std::uint8_t* data, std::size_t size);

/// Uses `data[0]` to pick a target and passes the rest along.
bool runDispatch(const std::uint8_t* data, std::size_t size);

/// Number of inputs this process has handed to a parser. Reported by both drivers.
unsigned long long executions() noexcept;

}  // namespace proteus::qa::fuzz
