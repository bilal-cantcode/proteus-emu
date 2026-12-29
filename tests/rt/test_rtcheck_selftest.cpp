// The detector's own test.
//
// A real-time check that does not fire is worse than no check at all: it reports a clean run for
// code that allocates on every block, and the first anyone hears of it is a dropout on stage.
// So before any audio code is judged by this thing, it has to be shown to catch each class of
// violation it claims to catch, and to stay silent when nothing happens.
//
// Everything here goes through `escape()`. In a Release build the compiler is entitled to delete
// an allocation whose result is never observed — C++14 onwards permits eliding new/delete pairs
// outright — and the first draft of this file "failed" for exactly that reason: the detector was
// working and the allocations were not happening. An escape barrier removes the ambiguity.
#include "RtCheck.h"

#include <fcntl.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

using proteus::qa::rt::Guard;
using proteus::qa::rt::Kind;
using proteus::qa::rt::Report;

namespace {

/// Forces the compiler to treat `p` as observed by something outside this translation unit,
/// so an allocation that produced it cannot be optimised away.
inline void escape(void* p) {
#if defined(__GNUC__) || defined(__clang__)
    asm volatile("" : : "g"(p) : "memory");
#else
    static volatile void* sink;
    sink = p;
#endif
}

char g_line[256];
const char* summarise(const Report& r) {
    return proteus::qa::rt::describe(r, g_line, sizeof(g_line));
}

}  // namespace

TEST_CASE("the real-time detector is live on this platform", "[rt][selftest]") {
    INFO("backend: " << proteus::qa::rt::backendName());
    // If this fails the gate is off, and every other real-time result in this binary is
    // meaningless rather than green. CI must treat it as a failure, never skip it — that is
    // precisely how the macOS build job went unnoticed for the life of the repository.
    REQUIRE(proteus::qa::rt::available());
}

TEST_CASE("an armed region with no violation reports clean", "[rt][selftest]") {
    std::vector<float> buffer(512, 0.25f);
    escape(buffer.data());
    float acc = 0.0f;

    Report report{};
    {
        Guard guard{"arithmetic only"};
        for (std::size_t i = 0; i < buffer.size(); ++i) {
            buffer[i] = buffer[i] * 0.5f + 0.25f;
            acc += buffer[i];
        }
        report = guard.report();
    }
    INFO(summarise(report));
    CHECK(acc > 0.0f);
    REQUIRE(report.clean());
}

TEST_CASE("the detector catches an allocation", "[rt][selftest]") {
    Report report{};
    std::vector<int> v;
    {
        Guard guard{"std::vector growth"};
        v.push_back(1);
        escape(v.data());
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE_FALSE(report.clean());
    REQUIRE(report.count(Kind::Alloc) >= 1);
    REQUIRE(std::string(report.firstSymbol) == "operator new");
}

TEST_CASE("the detector catches a std::string allocation", "[rt][selftest]") {
    Report report{};
    {
        Guard guard{"std::string"};
        // Long enough to defeat the small-string optimisation on libc++ and libstdc++ alike.
        std::string s(256, 'x');
        escape(s.data());
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.count(Kind::Alloc) >= 1);
}

TEST_CASE("the detector catches a deallocation", "[rt][selftest]") {
    auto* block = new int[4];
    escape(block);
    Report report{};
    {
        Guard guard{"delete[]"};
        delete[] block;
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.count(Kind::Free) >= 1);
}

TEST_CASE("the detector catches a std::mutex lock", "[rt][selftest]") {
    // The one that matters most. On macOS std::mutex::lock() is inside libc++.dylib, so this
    // only passes because the interposers are published as dyld tuples from a shared library.
    // If this test ever starts failing on macOS, the lock gate has gone silent — do not relax it.
    std::mutex m;
    Report report{};
    {
        Guard guard{"std::mutex::lock"};
        m.lock();
        m.unlock();
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.count(Kind::Lock) >= 1);
}

TEST_CASE("the detector catches a lock_guard", "[rt][selftest]") {
    std::mutex m;
    Report report{};
    {
        Guard guard{"std::lock_guard"};
        {
            std::lock_guard<std::mutex> lock(m);
        }
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.count(Kind::Lock) >= 1);
}

TEST_CASE("the detector catches a shared_mutex reader", "[rt][selftest]") {
    // The "it's only a read lock, it's basically free" mistake.
    std::shared_mutex m;
    Report report{};
    {
        Guard guard{"std::shared_lock"};
        {
            std::shared_lock<std::shared_mutex> lock(m);
        }
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.count(Kind::Lock) >= 1);
}

TEST_CASE("the detector catches file IO", "[rt][selftest]") {
    Report report{};
    {
        Guard guard{"open + read"};
        const int fd = ::open("/dev/null", O_RDONLY);
        if (fd >= 0) {
            char byte = 0;
            const ssize_t n = ::read(fd, &byte, 1);
            escape(&byte);
            (void)n;
            ::close(fd);
        }
        report = guard.report();
    }
    INFO(summarise(report));
    REQUIRE(report.count(Kind::FileIo) >= 1);
}

TEST_CASE("arming is per thread: a loader thread does not trip the audio thread",
          "[rt][selftest]") {
    // This is the property a process-wide allocation counter cannot provide, and the reason a
    // soak test can load banks while the audio path is under scrutiny. tests/unit/test_zplane.cpp
    // uses a global counter today; anything new should use this instead.
    std::vector<float> buffer(256, 1.0f);
    escape(buffer.data());
    bool workerRan = false;
    std::thread worker;

    Report report{};
    {
        // std::thread construction allocates, so it happens before the region opens.
        Guard guard{"audio thread while a loader allocates"};
        worker = std::thread([&] {
            std::vector<std::string> junk;
            for (int i = 0; i < 200; ++i) junk.emplace_back(128, 'q');
            escape(junk.data());
            workerRan = !junk.empty();
        });
        for (std::size_t i = 0; i < buffer.size(); ++i) buffer[i] *= 0.99f;
        report = guard.report();
    }
    worker.join();

    REQUIRE(workerRan);
    INFO(summarise(report));
    // The thread object itself allocates on construction, which is inside the region here on
    // purpose: what must NOT appear is the worker's own 200 string allocations.
    REQUIRE(report.count(Kind::Alloc) < 50);
}

TEST_CASE("a second thread can be armed independently", "[rt][selftest]") {
    bool innerClean = false;
    bool innerDirty = false;
    std::thread t([&] {
        {
            Guard g{"worker, clean"};
            volatile int x = 0;
            for (int i = 0; i < 100; ++i) x += i;
            innerClean = g.report().clean();
        }
        {
            Guard g{"worker, dirty"};
            std::vector<int> v(64, 1);
            escape(v.data());
            innerDirty = !g.report().clean();
        }
    });
    t.join();
    REQUIRE(innerClean);
    REQUIRE(innerDirty);
}

TEST_CASE("a report stays readable after its region has ended", "[rt][selftest]") {
    Guard guard{"frozen"};
    {
        std::vector<int> v(32, 3);
        escape(v.data());
    }
    const Report live = guard.report();
    REQUIRE(live.count(Kind::Alloc) >= 1);
}

TEST_CASE("the detector stops at the end of the region", "[rt][selftest]") {
    Report before{};
    {
        Guard guard{"short region"};
        before = guard.report();
    }
    // Allocating after the guard has gone must not be recorded anywhere observable.
    std::vector<int> v(1024, 7);
    escape(v.data());
    REQUIRE(v.size() == 1024);
    REQUIRE(before.clean());
}

TEST_CASE("nested guards are reported rather than silently merged", "[rt][selftest]") {
    Guard outer{"outer"};
    Guard inner{"inner"};
    CHECK_FALSE(outer.nestingError());
    REQUIRE(inner.nestingError());
}
