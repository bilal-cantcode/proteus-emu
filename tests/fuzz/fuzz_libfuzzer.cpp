// libFuzzer driver. Built only when the compiler supports -fsanitize=fuzzer.
//
//   ./proteus_fuzz corpus/ -max_total_time=3600 -rss_limit_mb=4096
//
// `scripts/qa/run_fuzz.sh` seeds the corpus from the synthetic builders and runs it with the
// per-release budget. Findings land in the working directory as crash-*/timeout-*/oom-* files;
// replay one with `./proteus_fuzz crash-<hash>`, or in the portable driver with
// `./proteus_fuzz_standalone --replay crash-<hash>`.
#include "FuzzTargets.h"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    proteus::qa::fuzz::runDispatch(data, size);
    return 0;
}
