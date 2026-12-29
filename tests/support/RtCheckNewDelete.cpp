// operator new / delete for the real-time detector.
//
// Compiled directly into each test executable that wants allocation detection, rather than into
// libproteus_rtcheck: C++ allocation is inlined into our own objects by the time it reaches
// operator new, so a definition in the executable catches it, and the executable's definition is
// the one the linker prefers. Keeping it out of the shared library also means a test binary that
// only wants the lock and file-IO gates does not have its allocator replaced.
//
// Every form is overridden, including the sized and aligned ones, so an allocation hidden inside
// something we call is caught as surely as one we wrote. The bodies do nothing but record and
// forward to malloc/free — no logging, no lock, nothing that could recurse.
#include "RtCheck.h"

#include <cstdlib>
#include <new>

namespace {

using proteus::qa::rt::Kind;

inline void* rawAlloc(std::size_t n) {
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}

inline void* rawAlignedAlloc(std::size_t n, std::size_t a) {
    if (a < sizeof(void*)) a = sizeof(void*);
    void* p = nullptr;
    if (posix_memalign(&p, a, n ? n : 1) != 0) throw std::bad_alloc();
    return p;
}

}  // namespace

void* operator new(std::size_t n) {
    proteus::qa::rt::detail::record(Kind::Alloc, "operator new");
    return rawAlloc(n);
}
void* operator new[](std::size_t n) {
    proteus::qa::rt::detail::record(Kind::Alloc, "operator new[]");
    return rawAlloc(n);
}
void* operator new(std::size_t n, std::align_val_t a) {
    proteus::qa::rt::detail::record(Kind::Alloc, "operator new(align_val_t)");
    return rawAlignedAlloc(n, static_cast<std::size_t>(a));
}
void* operator new[](std::size_t n, std::align_val_t a) {
    proteus::qa::rt::detail::record(Kind::Alloc, "operator new[](align_val_t)");
    return rawAlignedAlloc(n, static_cast<std::size_t>(a));
}
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    proteus::qa::rt::detail::record(Kind::Alloc, "operator new(nothrow)");
    return std::malloc(n ? n : 1);
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    proteus::qa::rt::detail::record(Kind::Alloc, "operator new[](nothrow)");
    return std::malloc(n ? n : 1);
}

void operator delete(void* p) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete");
    std::free(p);
}
void operator delete[](void* p) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete[]");
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete(sized)");
    std::free(p);
}
void operator delete[](void* p, std::size_t) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete[](sized)");
    std::free(p);
}
void operator delete(void* p, std::align_val_t) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete(align_val_t)");
    std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete[](align_val_t)");
    std::free(p);
}
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete(sized, align_val_t)");
    std::free(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete[](sized, align_val_t)");
    std::free(p);
}
void operator delete(void* p, const std::nothrow_t&) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete(nothrow)");
    std::free(p);
}
void operator delete[](void* p, const std::nothrow_t&) noexcept {
    proteus::qa::rt::detail::record(Kind::Free, "operator delete[](nothrow)");
    std::free(p);
}
