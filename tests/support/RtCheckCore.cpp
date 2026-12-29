// Real-time detector: state, arming, and the interposed pthread / file-IO symbols.
//
// Built as a SHARED library on purpose. On macOS the interposition below is published as
// __DATA,__interpose tuples, which dyld applies to every image in the process — including
// libc++.dylib, where std::mutex::lock() actually lives. A definition in the executable does not
// reach it: measured, with a probe, before this file was written. A std::lock_guard on the audio
// thread is the single most likely real-time fault in a synth, so a detector that cannot see one
// on the primary platform is not a detector.
//
// On ELF the same bodies are plain strong definitions, forwarding through dlsym(RTLD_NEXT).
//
// Nothing in the interposed path allocates, locks or makes a syscall of its own: it increments
// two thread-locals and one relaxed atomic. A detector that allocated in order to record an
// allocation would recurse the first time it fired.
#include "RtCheck.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace {

using proteus::qa::rt::Kind;
using proteus::qa::rt::Report;

constexpr int kKinds = static_cast<int>(Kind::Count);

struct ThreadState {
    int           armed{0};
    const char*   label{""};
    unsigned long counts[kKinds]{};
    const char*   firstSymbol{nullptr};
    Kind          firstKind{Kind::Alloc};
};

thread_local ThreadState t_state{};

/// Stops a forwarded call that itself performs an interposed call from being counted twice
/// (fopen -> open, for instance).
thread_local bool t_reentrant{false};

std::atomic<unsigned long long> g_intercepted{0};

/// Set by the image constructor, once thread-local storage is usable.
///
/// Interposed symbols are reached during libSystem's own start-up — __malloc_init calls through
/// the feature-flag table before any TLS exists — and touching a thread_local there aborts the
/// process in _tlv_bootstrap_error. Found by crashing: the first version of this file interposed
/// mmap and died inside libSystem_initializer on every run. The gate is a plain atomic, read
/// before any thread_local is touched.
std::atomic<bool> g_tlsReady{false};

struct ReentrancyScope {
    bool previous;
    ReentrancyScope() noexcept : previous(t_reentrant) { t_reentrant = true; }
    ~ReentrancyScope() noexcept { t_reentrant = previous; }
};

}  // namespace

namespace proteus::qa::rt::detail {

void record(Kind k, const char* symbol) noexcept {
    if (!g_tlsReady.load(std::memory_order_relaxed)) return;  // pre-TLS start-up; see g_tlsReady
    g_intercepted.fetch_add(1, std::memory_order_relaxed);
    ThreadState& s = t_state;
    if (s.armed == 0 || t_reentrant) return;
    s.counts[static_cast<int>(k)] += 1;
    if (s.firstSymbol == nullptr) {
        s.firstSymbol = symbol;
        s.firstKind = k;
    }
}

}  // namespace proteus::qa::rt::detail

using proteus::qa::rt::detail::record;

// =============================================================================================
// Platform plumbing.
//
//   PROTEUS_RT_FN(name)   the name the replacement is compiled under.
//                         Apple: qa_<name>, bound by a tuple. ELF: <name>, bound by the linker.
//   PROTEUS_RT_CALL(...)  how the replacement reaches the real implementation.
//                         Apple: directly by name — dyld does not rewrite the interposer's own
//                         binding, so this is the original, not a loop.
//                         ELF: through a pointer resolved once at load with dlsym(RTLD_NEXT),
//                         because a direct call there WOULD be a loop.
// =============================================================================================
#if defined(__APPLE__)
  #define PROTEUS_RT_FN(name) qa_##name
  #define PROTEUS_INTERPOSE(name)                                                           \
      __attribute__((used)) static struct {                                                 \
          const void* replacement;                                                          \
          const void* replacee;                                                             \
      } proteus_interpose_##name __attribute__((section("__DATA,__interpose"))) = {         \
          reinterpret_cast<const void*>(&PROTEUS_RT_FN(name)),                              \
          reinterpret_cast<const void*>(&name)};
#else
  #define PROTEUS_RT_FN(name) name
  #define PROTEUS_INTERPOSE(name)
#endif

namespace {

#if !defined(__APPLE__)
using MutexFn  = int (*)(pthread_mutex_t*);
using RwFn     = int (*)(pthread_rwlock_t*);
using CondFn   = int (*)(pthread_cond_t*, pthread_mutex_t*);
using OpenFn   = int (*)(const char*, int, ...);
using OpenAtFn = int (*)(int, const char*, int, ...);
using ReadFn   = ssize_t (*)(int, void*, size_t);
using WriteFn  = ssize_t (*)(int, const void*, size_t);
using PreadFn  = ssize_t (*)(int, void*, size_t, off_t);
using PwriteFn = ssize_t (*)(int, const void*, size_t, off_t);
using FopenFn  = FILE* (*)(const char*, const char*);
using FreadFn  = size_t (*)(void*, size_t, size_t, FILE*);
using FsyncFn  = int (*)(int);
using GuardAcquireFn = int (*)(void*);

struct Reals {
    MutexFn  mutexLock{nullptr};
    MutexFn  mutexTryLock{nullptr};
    RwFn     rwRdLock{nullptr};
    RwFn     rwWrLock{nullptr};
    CondFn   condWait{nullptr};
    OpenFn   open{nullptr};
    OpenAtFn openat{nullptr};
    ReadFn   read{nullptr};
    WriteFn  write{nullptr};
    PreadFn  pread{nullptr};
    PwriteFn pwrite{nullptr};
    FopenFn  fopen{nullptr};
    FreadFn  fread{nullptr};
    FsyncFn  fsync{nullptr};
    GuardAcquireFn guardAcquire{nullptr};
};
Reals g_real{};
#endif

std::atomic<bool> g_ready{false};

// Resolved eagerly at image load: a function-local static would need a guard variable, and
// acquiring that guard can itself take a lock, which we interpose.
__attribute__((constructor(101))) void proteusRtCheckInit() noexcept {
#if defined(__APPLE__)
    // Nothing to resolve: the tuples name the originals directly, and dyld has already bound
    // them by the time any user code runs.
    g_ready.store(true, std::memory_order_relaxed);
    g_tlsReady.store(true, std::memory_order_relaxed);
#else
    auto look = [](const char* n) { return dlsym(RTLD_NEXT, n); };
    g_real.mutexLock    = reinterpret_cast<MutexFn>(look("pthread_mutex_lock"));
    g_real.mutexTryLock = reinterpret_cast<MutexFn>(look("pthread_mutex_trylock"));
    g_real.rwRdLock     = reinterpret_cast<RwFn>(look("pthread_rwlock_rdlock"));
    g_real.rwWrLock     = reinterpret_cast<RwFn>(look("pthread_rwlock_wrlock"));
    g_real.condWait     = reinterpret_cast<CondFn>(look("pthread_cond_wait"));
    g_real.open         = reinterpret_cast<OpenFn>(look("open"));
    g_real.openat       = reinterpret_cast<OpenAtFn>(look("openat"));
    g_real.read         = reinterpret_cast<ReadFn>(look("read"));
    g_real.write        = reinterpret_cast<WriteFn>(look("write"));
    g_real.pread        = reinterpret_cast<PreadFn>(look("pread"));
    g_real.pwrite       = reinterpret_cast<PwriteFn>(look("pwrite"));
    g_real.fopen        = reinterpret_cast<FopenFn>(look("fopen"));
    g_real.fread        = reinterpret_cast<FreadFn>(look("fread"));
    g_real.fsync        = reinterpret_cast<FsyncFn>(look("fsync"));
    g_real.guardAcquire = reinterpret_cast<GuardAcquireFn>(look("__cxa_guard_acquire"));
    g_ready.store(g_real.mutexLock != nullptr && g_real.open != nullptr
                      && g_real.read != nullptr && g_real.write != nullptr,
                  std::memory_order_relaxed);
    g_tlsReady.store(true, std::memory_order_relaxed);
#endif
}

}  // namespace

#if defined(__APPLE__)
  #define PROTEUS_REAL_MUTEX_LOCK     pthread_mutex_lock
  #define PROTEUS_REAL_MUTEX_TRYLOCK  pthread_mutex_trylock
  #define PROTEUS_REAL_RW_RDLOCK      pthread_rwlock_rdlock
  #define PROTEUS_REAL_RW_WRLOCK      pthread_rwlock_wrlock
  #define PROTEUS_REAL_COND_WAIT      pthread_cond_wait
  #define PROTEUS_REAL_OPEN           open
  #define PROTEUS_REAL_OPENAT         openat
  #define PROTEUS_REAL_READ           read
  #define PROTEUS_REAL_WRITE          write
  #define PROTEUS_REAL_PREAD          pread
  #define PROTEUS_REAL_PWRITE         pwrite
  #define PROTEUS_REAL_FOPEN          fopen
  #define PROTEUS_REAL_FREAD          fread
  #define PROTEUS_REAL_FSYNC          fsync
  #define PROTEUS_REAL_GUARD_ACQUIRE  __cxa_guard_acquire
#else
  #define PROTEUS_REAL_MUTEX_LOCK     g_real.mutexLock
  #define PROTEUS_REAL_MUTEX_TRYLOCK  g_real.mutexTryLock
  #define PROTEUS_REAL_RW_RDLOCK      g_real.rwRdLock
  #define PROTEUS_REAL_RW_WRLOCK      g_real.rwWrLock
  #define PROTEUS_REAL_COND_WAIT      g_real.condWait
  #define PROTEUS_REAL_OPEN           g_real.open
  #define PROTEUS_REAL_OPENAT         g_real.openat
  #define PROTEUS_REAL_READ           g_real.read
  #define PROTEUS_REAL_WRITE          g_real.write
  #define PROTEUS_REAL_PREAD          g_real.pread
  #define PROTEUS_REAL_PWRITE         g_real.pwrite
  #define PROTEUS_REAL_FOPEN          g_real.fopen
  #define PROTEUS_REAL_FREAD          g_real.fread
  #define PROTEUS_REAL_FSYNC          g_real.fsync
  #define PROTEUS_REAL_GUARD_ACQUIRE  g_real.guardAcquire
#endif

extern "C" int __cxa_guard_acquire(void*);

extern "C" {

int PROTEUS_RT_FN(pthread_mutex_lock)(pthread_mutex_t* m) {
    record(Kind::Lock, "pthread_mutex_lock");
    ReentrancyScope guard;
    return PROTEUS_REAL_MUTEX_LOCK(m);
}
int PROTEUS_RT_FN(pthread_mutex_trylock)(pthread_mutex_t* m) {
    record(Kind::Lock, "pthread_mutex_trylock");
    ReentrancyScope guard;
    return PROTEUS_REAL_MUTEX_TRYLOCK(m);
}
int PROTEUS_RT_FN(pthread_rwlock_rdlock)(pthread_rwlock_t* l) {
    record(Kind::Lock, "pthread_rwlock_rdlock");
    ReentrancyScope guard;
    return PROTEUS_REAL_RW_RDLOCK(l);
}
int PROTEUS_RT_FN(pthread_rwlock_wrlock)(pthread_rwlock_t* l) {
    record(Kind::Lock, "pthread_rwlock_wrlock");
    ReentrancyScope guard;
    return PROTEUS_REAL_RW_WRLOCK(l);
}
int PROTEUS_RT_FN(pthread_cond_wait)(pthread_cond_t* c, pthread_mutex_t* m) {
    record(Kind::Lock, "pthread_cond_wait");
    ReentrancyScope guard;
    return PROTEUS_REAL_COND_WAIT(c, m);
}

int PROTEUS_RT_FN(open)(const char* path, int flags, ...) {
    record(Kind::FileIo, "open");
    ReentrancyScope guard;
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = static_cast<mode_t>(va_arg(ap, int));
        va_end(ap);
    }
    return PROTEUS_REAL_OPEN(path, flags, mode);
}
int PROTEUS_RT_FN(openat)(int fd, const char* path, int flags, ...) {
    record(Kind::FileIo, "openat");
    ReentrancyScope guard;
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = static_cast<mode_t>(va_arg(ap, int));
        va_end(ap);
    }
    return PROTEUS_REAL_OPENAT(fd, path, flags, mode);
}
ssize_t PROTEUS_RT_FN(read)(int fd, void* buf, size_t n) {
    record(Kind::FileIo, "read");
    ReentrancyScope guard;
    return PROTEUS_REAL_READ(fd, buf, n);
}
ssize_t PROTEUS_RT_FN(write)(int fd, const void* buf, size_t n) {
    record(Kind::FileIo, "write");
    ReentrancyScope guard;
    return PROTEUS_REAL_WRITE(fd, buf, n);
}
ssize_t PROTEUS_RT_FN(pread)(int fd, void* buf, size_t n, off_t off) {
    record(Kind::FileIo, "pread");
    ReentrancyScope guard;
    return PROTEUS_REAL_PREAD(fd, buf, n, off);
}
ssize_t PROTEUS_RT_FN(pwrite)(int fd, const void* buf, size_t n, off_t off) {
    record(Kind::FileIo, "pwrite");
    ReentrancyScope guard;
    return PROTEUS_REAL_PWRITE(fd, buf, n, off);
}
FILE* PROTEUS_RT_FN(fopen)(const char* path, const char* mode) {
    record(Kind::FileIo, "fopen");
    ReentrancyScope guard;
    return PROTEUS_REAL_FOPEN(path, mode);
}
size_t PROTEUS_RT_FN(fread)(void* p, size_t sz, size_t n, FILE* f) {
    record(Kind::FileIo, "fread");
    ReentrancyScope guard;
    return PROTEUS_REAL_FREAD(p, sz, n, f);
}
int PROTEUS_RT_FN(fsync)(int fd) {
    record(Kind::FileIo, "fsync");
    ReentrancyScope guard;
    return PROTEUS_REAL_FSYNC(fd);
}

// Thread-safe initialisation of a function-local static with a runtime initialiser. The
// precise symbol, which is why it is interposed rather than being inferred from the lock it
// takes: on macOS libc++abi reaches pthread_mutex_lock and the lock detector sees it, while on
// glibc the same guard is a futex that never passes through any symbol here. Catching the guard
// itself makes "a lazily initialised static on the audio thread" one finding on both platforms
// instead of a macOS-only one.
//
// Counted as a lock because that is what it is, and because it blocks: a second thread reaching
// the same guard while the first is still initialising waits for it.
int PROTEUS_RT_FN(__cxa_guard_acquire)(void* g) {
    record(Kind::Lock, "__cxa_guard_acquire (lazy static init)");
    ReentrancyScope guard;
    return PROTEUS_REAL_GUARD_ACQUIRE(g);
}

}  // extern "C"

PROTEUS_INTERPOSE(pthread_mutex_lock)
PROTEUS_INTERPOSE(pthread_mutex_trylock)
PROTEUS_INTERPOSE(pthread_rwlock_rdlock)
PROTEUS_INTERPOSE(pthread_rwlock_wrlock)
PROTEUS_INTERPOSE(pthread_cond_wait)
PROTEUS_INTERPOSE(open)
PROTEUS_INTERPOSE(openat)
PROTEUS_INTERPOSE(read)
PROTEUS_INTERPOSE(write)
PROTEUS_INTERPOSE(pread)
PROTEUS_INTERPOSE(pwrite)
PROTEUS_INTERPOSE(fopen)
PROTEUS_INTERPOSE(fread)
PROTEUS_INTERPOSE(fsync)
PROTEUS_INTERPOSE(__cxa_guard_acquire)

// =============================================================================================
namespace proteus::qa::rt {

const char* kindName(Kind k) noexcept {
    switch (k) {
        case Kind::Alloc:  return "allocation";
        case Kind::Free:   return "deallocation";
        case Kind::Lock:   return "lock";
        case Kind::FileIo: return "file IO";
        case Kind::Count:  break;
    }
    return "unknown";
}

const char* describe(const Report& r, char* out, std::size_t outSize) noexcept {
    if (outSize == 0) return out;
    if (r.clean()) {
        std::snprintf(out, outSize, "%s: real-time clean", r.label ? r.label : "(unnamed)");
        return out;
    }
    std::snprintf(out, outSize,
                  "%s: %lu alloc, %lu free, %lu lock, %lu file-IO; first was %s (%s)",
                  r.label ? r.label : "(unnamed)",
                  r.count(Kind::Alloc), r.count(Kind::Free),
                  r.count(Kind::Lock), r.count(Kind::FileIo),
                  r.firstSymbol ? r.firstSymbol : "?", kindName(r.firstKind));
    return out;
}

namespace {
Report snapshot(const char* label) noexcept {
    const ThreadState& s = t_state;
    Report r{};
    r.label = label;
    for (int i = 0; i < kKinds; ++i) r.counts[i] = s.counts[i];
    r.firstSymbol = s.firstSymbol;
    r.firstKind = s.firstKind;
    return r;
}
}  // namespace

Guard::Guard(const char* label) noexcept : label_(label ? label : "(unnamed)") {
    ThreadState& s = t_state;
    if (s.armed != 0) {
        nested_ = true;
        return;
    }
    for (int i = 0; i < kKinds; ++i) s.counts[i] = 0;
    s.firstSymbol = nullptr;
    s.firstKind = Kind::Alloc;
    s.label = label_;
    s.armed = 1;
}

Guard::~Guard() noexcept {
    if (nested_) return;
    // Freeze before disarming, so report() is still answerable from an outer scope.
    frozen_ = snapshot(label_);
    finished_ = true;
    t_state.armed = 0;
}

Report Guard::report() const noexcept {
    if (finished_) return frozen_;
    if (nested_) {
        Report r{};
        r.label = label_;
        return r;
    }
    return snapshot(label_);
}

bool available() noexcept { return g_ready.load(std::memory_order_relaxed); }

const char* backendName() noexcept {
#if defined(__APPLE__)
    return available() ? "dyld __DATA,__interpose tuples (process-wide, libc++ included)"
                       : "macOS interposition not initialised";
#else
    return available() ? "ELF strong definitions + dlsym(RTLD_NEXT)"
                       : "ELF interposition did not resolve";
#endif
}

unsigned long long totalIntercepted() noexcept {
    return g_intercepted.load(std::memory_order_relaxed);
}

}  // namespace proteus::qa::rt
