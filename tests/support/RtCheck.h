// Real-time safety detector.
//
// `docs/11-live-performance.md` §2: "Zero allocation, zero locks, zero file IO on the audio
// thread. Not 'nearly zero'. Verified by a real-time safety check in CI, not by inspection."
// This is that check. It exists before the voice engine does, so the engine is written against
// it from the first line instead of having it bolted on after a dropout on stage.
//
// HOW IT WORKS
// ------------
// While a thread is *armed* (an rt::Guard is alive on it), any interposed call made by that
// thread is counted as a violation. Unarmed threads are unaffected, so a soak test may load
// banks on a worker thread while the audio thread is under scrutiny.
//
// Interposition is split in two, because the two halves need different mechanisms:
//
//   libproteus_rtcheck (shared)  pthread and file-IO symbols. On macOS these are published as
//                                __DATA,__interpose tuples, which dyld applies to every loaded
//                                image. That matters: std::mutex::lock() is compiled into
//                                libc++.dylib, so its pthread_mutex_lock call never reaches a
//                                definition in the executable — measured, not assumed. With the
//                                tuples a std::lock_guard on an armed thread is caught; without
//                                them it is invisible on the primary platform. On ELF the same
//                                file uses plain strong definitions and dlsym(RTLD_NEXT).
//   RtCheckNewDelete.cpp         operator new / delete, compiled directly into each test
//                                executable that wants allocation detection. C++ allocation is
//                                inlined into our own objects, so a local definition is both
//                                sufficient and the most reliable option.
//
// Arming is thread-local. That is deliberate: a process-wide allocation counter — which is what
// tests/unit/test_zplane.cpp uses today — cannot tell an audio-thread allocation from a loader
// allocation, so it either misses real faults or reports phantom ones as soon as a second thread
// exists. Every real-time check from here on should use this, not a global counter.
//
// WHAT IT CATCHES
// ---------------
//   Alloc   every form of operator new  (all C++ allocation: vector, string, make_unique, ...)
//   Free    every form of operator delete (freeing under the audio thread is a lock too)
//   Lock    pthread_mutex_lock / trylock, pthread_rwlock_rdlock / wrlock, pthread_cond_wait
//           (std::mutex, std::shared_mutex and std::condition_variable all land here), plus
//           __cxa_guard_acquire — the thread-safe-init guard around a function-local static
//           with a runtime initialiser, which blocks any other thread that reaches it first.
//           That one is interposed by name rather than inferred from the lock it takes, because
//           libc++abi reaches pthread_mutex_lock and glibc uses a futex instead: without it the
//           same defect is visible on macOS and invisible on Linux.
//   FileIo  open, openat, read, pread, write, pwrite, fopen, fread, fsync
//
// WHAT IT DOES NOT CATCH — read this before trusting a green result
// ----------------------------------------------------------------
//   * Bare malloc/calloc/realloc/strdup from C code. Interposing malloc portably requires
//     either a platform-specific allocator zone (macOS) or -Wl,--wrap (Linux), and getting it
//     wrong breaks dlsym itself. Our own code is C++ and allocates through operator new, so the
//     gap is third-party C only. If we ever link one, extend this and say so here.
//   * An allocation made inside a system library rather than inlined into our code. operator new
//     is caught per executable, not process-wide.
//   * mmap, deliberately. It is called by libSystem's own malloc initialiser before thread-local
//     storage exists, and recording from there aborts the process in _tlv_bootstrap_error — the
//     first version of this detector did exactly that on every run. Losing it costs little:
//     nothing in this codebase maps a file without opening it first, and `open` is caught.
//   * Priority inversion, unbounded loops, page faults on first touch of a lazily mapped file.
//     A clean report means "no allocation, no lock, no syscall", not "fast".
//   * Anything on a thread that was never armed.
//
// Nothing here is compiled into the shipped plugin: it lives in tests/ and links only into the
// real-time test binary.
#pragma once

#include <cstddef>
#include <cstdint>

namespace proteus::qa::rt {

enum class Kind : int {
    Alloc = 0,
    Free,
    Lock,
    FileIo,
    Count
};

const char* kindName(Kind k) noexcept;

/// What a guard saw. Trivially copyable and never allocates, so it is safe to collect
/// inside an armed region and inspect afterwards.
struct Report {
    const char*   label{""};
    unsigned long counts[static_cast<int>(Kind::Count)]{};
    /// The first violation's symbol, e.g. "operator new" or "pthread_mutex_lock".
    /// Static storage; valid for the life of the process.
    const char*   firstSymbol{nullptr};
    Kind          firstKind{Kind::Alloc};

    unsigned long count(Kind k) const noexcept { return counts[static_cast<int>(k)]; }
    unsigned long total() const noexcept {
        unsigned long t = 0;
        for (int i = 0; i < static_cast<int>(Kind::Count); ++i) t += counts[i];
        return t;
    }
    bool clean() const noexcept { return total() == 0; }
};

/// Writes a one-line human-readable summary into `out` (no allocation, no iostream).
/// Always NUL-terminates. Returns `out`.
const char* describe(const Report& r, char* out, std::size_t outSize) noexcept;

/// Arms the detector on the calling thread for the lifetime of the object.
///
///     {
///         proteus::qa::rt::Guard g{"ZPlaneFilter::process"};
///         filter.process(in, out, n);
///         report = g.report();
///     }
///     REQUIRE(report.clean());
///
/// Guards do not nest: constructing one while another is alive on the same thread is a
/// programming error and is reported through `nestingError()` rather than by aborting a
/// test run from inside a destructor.
class Guard {
public:
    explicit Guard(const char* label) noexcept;
    ~Guard() noexcept;

    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

    /// What the region has seen. Callable inside the region for a running snapshot, and after
    /// it has ended — the destructor freezes the final figures, so the common
    ///
    ///     Report r;
    ///     { Guard g{"..."}; work(); r = g.report(); }
    ///
    /// and the equivalent with the guard in an outer scope both give the same answer.
    Report report() const noexcept;

    /// True if this guard was constructed while another was already armed on this thread.
    bool nestingError() const noexcept { return nested_; }

private:
    const char* label_{""};
    bool        nested_{false};
    bool        finished_{false};
    Report      frozen_{};
};

/// True when symbol interposition resolved on this platform and the detector is live.
/// If this is ever false in CI the real-time gate is not running and must be treated as a
/// failure, not as a pass — an unarmed detector reports a clean run for everything.
bool available() noexcept;

/// Short description of how interposition was established, for the CI log.
const char* backendName() noexcept;

/// Process-wide totals since start, armed or not. Diagnostic only.
unsigned long long totalIntercepted() noexcept;

/// Called by RtCheckNewDelete.cpp from inside operator new / delete. Not for general use:
/// it must stay allocation-free and lock-free, because it runs inside the allocator.
namespace detail {
void record(Kind k, const char* symbol) noexcept;
}

}  // namespace proteus::qa::rt
