// Nested-LIST depth probe.
//
// Runs as its own process because the thing it measures is a stack overflow, and a stack overflow
// cannot be caught inside a Catch2 assertion — it takes the whole test binary with it.
//
//   proteus_nesting_probe <depth>        load one fixture at this depth; exit 0 unless it crashes
//   proteus_nesting_probe --find-limit   bisect for the shallowest depth that crashes
//
// WHAT THIS FOUND
// ---------------
// `forEachList` (src/core/src/Bank.cpp:29) recurses once per nested LIST chunk with no depth
// limit, so how deep a bank may nest before the reader dies is decided by whatever stack the
// calling thread happens to have, not by the reader. Measured on macOS arm64, Release -O3, from
// an 8 MB main-thread stack: depth 18,000 (216,108 bytes) loads, depth 18,500 (222,108 bytes)
// SIGSEGVs — about 440 bytes of stack per level. A thread with a 512 KB stack, a normal size for
// a plugin worker and the order of magnitude a Zynthian gives one, would die at roughly 1,100
// levels: a 13 KB file.
//
// `docs/11-live-performance.md` §1 requires a malformed bank to "degrade, never die". This one
// dies. Reported, not fixed: src/core belongs to another agent.
//
// WHY --find-limit RATHER THAN A FIXED DEPTH
// ------------------------------------------
// The first version of this asserted a crash at a hard-coded depth of 25,000. It crashed when
// run from a shell and loaded cleanly when run under ctest, because the two gave the process
// different amounts of stack. A gate whose verdict depends on who launched it is worse than no
// gate. --find-limit instead searches for the boundary in forked children and reports where it
// is: while the recursion is unbounded, a boundary always exists, whatever the stack. The exit
// code says only whether one was found, so ctest's WILL_FAIL can invert it — and because the
// parent exits normally rather than dying, WILL_FAIL actually applies here, which it does not to
// a signal-terminated test.
//
// When the recursion is capped, --find-limit stops finding a boundary, that ctest entry starts
// failing, and that is the signal to delete it.
#include "SyntheticBank.h"
#include "TempDir.h"

#include "proteus/Bank.h"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

/// Loads a fixture nested `depth` deep. Returns 0 if it loaded or was rejected with a message,
/// 1 if it was rejected with no message. Crashing is the interesting outcome and is not a return.
int loadAtDepth(int depth, bool verbose) {
    const proteus::qa::Bytes bytes = proteus::qa::buildNestedListExb(depth);
    proteus::qa::TempDir dir("nesting");
    const std::string path = dir.write("QANEST.exb", bytes);
    if (path.empty()) {
        std::fprintf(stderr, "cannot write the fixture\n");
        return 2;
    }

    if (verbose) {
        std::printf("depth %d, %zu bytes: loading\n", depth, bytes.size());
        std::fflush(stdout);
    }

    proteus::Bank bank;
    std::string error;
    const bool ok = bank.load(path, error);

    if (ok) {
        if (verbose) {
            std::printf("depth %d: loaded (%zu presets)\n", depth, bank.presets().size());
        }
        return 0;
    }
    if (error.empty()) {
        std::fprintf(stderr, "depth %d: rejected with NO MESSAGE\n", depth);
        return 1;
    }
    if (verbose) {
        std::printf("depth %d: rejected cleanly: %s\n", depth, error.c_str());
    }
    return 0;
}

enum class Outcome { Survived, Crashed, Error };

/// Runs one depth in a forked child so a stack overflow is an observation, not an exit.
Outcome probeInChild(const char* self, int depth) {
    const pid_t pid = fork();
    if (pid < 0) return Outcome::Error;
    if (pid == 0) {
        // Re-exec rather than recursing in-process: the child gets a pristine stack, so the
        // measurement is not shifted by whatever the parent had already used.
        char depthBuf[32];
        std::snprintf(depthBuf, sizeof(depthBuf), "%d", depth);
        execl(self, self, "--quiet", depthBuf, static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return Outcome::Error;
    if (WIFSIGNALED(status)) return Outcome::Crashed;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 127) return Outcome::Error;
    return Outcome::Survived;
}

}  // namespace

int main(int argc, char** argv) {
    bool findLimit = false;
    bool quiet = false;
    const char* depthArg = nullptr;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--find-limit") == 0) {
            findLimit = true;
        } else if (std::strcmp(argv[i], "--quiet") == 0) {
            quiet = true;
        } else {
            depthArg = argv[i];
        }
    }

    if (findLimit) {
        // Ceiling: 400,000 nested LISTs is a 4.8 MB file. Anything that survives that is
        // bounded by something other than the stack — no realistic thread has that much.
        constexpr int kCeiling = 400000;
        std::printf("searching for the shallowest nesting depth that kills the reader "
                    "(ceiling %d)\n", kCeiling);
        std::fflush(stdout);

        int low = 0;        // known to survive
        int high = 0;       // known to crash, 0 meaning "not found yet"
        for (int depth = 1000; depth <= kCeiling; depth *= 2) {
            const Outcome outcome = probeInChild(argv[0], depth);
            if (outcome == Outcome::Error) {
                std::fprintf(stderr, "could not run a child process\n");
                return 2;
            }
            std::printf("  depth %7d: %s\n", depth,
                        outcome == Outcome::Crashed ? "CRASHED" : "survived");
            std::fflush(stdout);
            if (outcome == Outcome::Crashed) {
                high = depth;
                break;
            }
            low = depth;
        }

        if (high == 0) {
            std::printf("no crashing depth up to %d: nesting is bounded by something other "
                        "than the stack. If this is the first time you have seen this, the "
                        "recursion has been capped — delete the WILL_FAIL ctest entry.\n",
                        kCeiling);
            return 0;
        }

        while (high - low > 250) {
            const int mid = low + (high - low) / 2;
            const Outcome outcome = probeInChild(argv[0], mid);
            if (outcome == Outcome::Error) break;
            if (outcome == Outcome::Crashed) high = mid; else low = mid;
        }

        // 12 bytes of file per nesting level: LIST tag + size + type.
        std::printf("DEFECT: unbounded recursion in forEachList (src/core/src/Bank.cpp:29).\n");
        std::printf("        deepest surviving nesting: %d levels (%d-byte file)\n",
                    low, low * 12 + 108);
        std::printf("        crashes by:               %d levels (%d-byte file)\n",
                    high, high * 12 + 108);
        std::printf("        a malformed bank of a few hundred KB takes the process down, "
                    "which docs/11-live-performance.md §1 forbids.\n");
        return 1;
    }

    if (depthArg == nullptr) {
        std::fprintf(stderr, "usage: %s [--find-limit] [--quiet] <nesting-depth>\n", argv[0]);
        return 2;
    }
    const int depth = std::atoi(depthArg);
    if (depth < 0) {
        std::fprintf(stderr, "depth must not be negative\n");
        return 2;
    }
    return loadAtDepth(depth, !quiet);
}
