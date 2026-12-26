/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/qb_test_global_allocation.h
 * @brief The global allocation functions of a test binary, replaced: all twenty forms, each block given back to the
 *        allocator that made it, every allocation shown first to the binary, which may count it or make it fail
 *        (Huly QB-1284).
 *
 * A test that counts what the program allocates, or makes an allocation fail, replaces the global allocation functions,
 * and it replaces every form or none. A sanitizer's runtime defines all twenty -- the plain, array, nothrow and aligned
 * news, and the deletes that take a size, an alignment or a nothrow tag besides -- and a form the program leaves out
 * stays the runtime's: a block that form takes and a replaced one gives back, or the reverse, is an alloc-dealloc
 * mismatch under AddressSanitizer. std::get_temporary_buffer() takes its buffer with the nothrow new and gives it back
 * with the sized delete, and GoogleTest's stable_sort of a suite's cases calls it in every test binary. An allocation a
 * form left out makes is not counted either, nor made to fail. Here the plain and array forms take from std::malloc()
 * and give back to std::free(), the aligned ones take from posix_memalign() -- _aligned_malloc() on Windows -- and give
 * back to std::free() -- _aligned_free() --, whichever delete of the family, sized or nothrow, gives the block back.
 *
 * Where the runtime defines the twenty forms strong -- clang's Thread-, Memory- and DataFlowSanitizer, and its
 * LeakSanitizer alone, off Apple: static archives the driver links whole (libclang_rt.tsan_cxx, msan_cxx, dfsan, lsan;
 * `nm`: T) -- a form the program defines is a duplicate definition at the link, and no form can be replaced. There this
 * header defines none and QB_TEST_REPLACES_GLOBAL_ALLOCATION is 0: a case that needs the replacement skips, by
 * qb::test::global_allocation::replaced, and a binary whose every case needs it is not registered under those runtimes
 * (the gate of uri-alloc, close-after-peer-alloc and quic-native-alloc-failure in tests/io). With Address- or
 * HWAddressSanitizer, LeakSanitizer is theirs and the runtime's forms are weak (asan_cxx, hwasan_cxx: W): the
 * replacement wins. g++'s runtimes and Apple's are shared libraries: the program's own forms take precedence there.
 *
 * Include it in ONE translation unit of a binary -- a second one defines every form twice -- and define the hook there:
 *
 *     bool qb::test::global_allocation::admit(std::size_t size) noexcept { ++made; return true; }
 *
 * It is called on the allocating thread before every allocation a replaced form makes, with the size asked for: true
 * lets the allocation be made, false makes it fail -- std::bad_alloc out of a throwing form, nullptr out of a nothrow
 * one. It may count the allocations or their bytes, fail the n-th, record a size; it must not allocate. On the include
 * path of every test qb_add_test() builds -- qb's own and a module's -- through qb-test-main (cmake/qbTestMain.cmake):
 * `#include "qb_test_global_allocation.h"`.
 *
 * A test that weighs what an object holds, rather than what it asks for, defines QB_TEST_GLOBAL_ALLOCATION_LIVE before
 * it includes the header: qb::test::global_allocation::live() is then the octets of every block the program holds, each
 * at what its allocator gave it (its usable size), whichever thread made it (Huly QB-1280). Without the macro no block
 * is measured.
 */

#ifndef QB_TESTS_SHARED_QB_TEST_GLOBAL_ALLOCATION_H
#define QB_TESTS_SHARED_QB_TEST_GLOBAL_ALLOCATION_H

#include <cstddef>
#include <cstdlib>
#include <new>
#if defined(_WIN32)
#include <malloc.h> // _aligned_malloc(), _aligned_free(), _msize(), _aligned_msize()
#endif
#if defined(QB_TEST_GLOBAL_ALLOCATION_LIVE)
#include <atomic>
#if defined(__APPLE__)
#include <malloc/malloc.h> // malloc_size()
#elif !defined(_WIN32)
#include <malloc.h> // malloc_usable_size()
#endif
#endif

#if defined(__clang__) && !defined(__APPLE__) && defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer) || __has_feature(dataflow_sanitizer) \
    || (__has_feature(leak_sanitizer) && !__has_feature(address_sanitizer) && !__has_feature(hwaddress_sanitizer))
#define QB_TEST_REPLACES_GLOBAL_ALLOCATION 0
#endif
#endif
#if !defined(QB_TEST_REPLACES_GLOBAL_ALLOCATION)
#define QB_TEST_REPLACES_GLOBAL_ALLOCATION 1
#endif

namespace qb::test::global_allocation {

/// Whether this binary's allocations go through the replacement: false where a sanitizer's runtime defines every form.
inline constexpr bool replaced = QB_TEST_REPLACES_GLOBAL_ALLOCATION != 0;

/// Defined by the binary that includes this header: called on the allocating thread before every allocation a
/// replaced form makes, with the size asked for; false makes that allocation fail. It must not allocate.
bool admit(std::size_t size) noexcept;

namespace detail {

/// How a block came: from malloc(), or from the aligned family at the alignment asked for.
inline constexpr std::size_t unaligned = 0;

#if defined(QB_TEST_GLOBAL_ALLOCATION_LIVE)
inline std::atomic<std::size_t> live_octets{0};

inline std::size_t
usable_size(void *const block, [[maybe_unused]] std::size_t const alignment) noexcept {
#if defined(__APPLE__)
    return ::malloc_size(block);
#elif defined(_WIN32)
    return alignment == unaligned ? ::_msize(block) : ::_aligned_msize(block, alignment, 0);
#else
    return ::malloc_usable_size(block);
#endif
}
#endif

/// Counts @p block, just made at @p alignment, among the live ones when the binary asked for live(), and returns it.
inline void *
made(void *const block, [[maybe_unused]] std::size_t const alignment) noexcept {
#if defined(QB_TEST_GLOBAL_ALLOCATION_LIVE)
    if (block != nullptr)
        live_octets.fetch_add(usable_size(block, alignment), std::memory_order_relaxed);
#endif
    return block;
}

/// Counts @p block, about to be given back, no longer.
inline void
gone([[maybe_unused]] void *const block, [[maybe_unused]] std::size_t const alignment) noexcept {
#if defined(QB_TEST_GLOBAL_ALLOCATION_LIVE)
    if (block != nullptr)
        live_octets.fetch_sub(usable_size(block, alignment), std::memory_order_relaxed);
#endif
}

inline void *
take(std::size_t const size) noexcept {
    return admit(size) ? made(std::malloc(size == 0 ? 1 : size), unaligned) : nullptr;
}

inline void *
take_aligned(std::size_t const size, std::align_val_t const alignment) noexcept {
    if (!admit(size))
        return nullptr;
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    return made(_aligned_malloc(size == 0 ? 1 : size, align), align);
#else
    void *block = nullptr;
    if (::posix_memalign(&block, align < sizeof(void *) ? sizeof(void *) : align, size == 0 ? 1 : size) != 0)
        return nullptr;
    return made(block, align);
#endif
}

inline void *
or_throw(void *const block) {
    if (block == nullptr)
        throw std::bad_alloc();
    return block;
}

// g++ 16 pairs the free() below with an inlined ::operator new as mismatched, not reading that every plain and array
// block of the replacement comes from std::malloc().
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
inline void
give_back(void *const block) noexcept {
    gone(block, unaligned);
    std::free(block);
}

inline void
give_back_aligned(void *const block, std::align_val_t const alignment) noexcept {
    gone(block, static_cast<std::size_t>(alignment));
#if defined(_WIN32)
    _aligned_free(block);
#else
    std::free(block);
#endif
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

} // namespace detail

#if defined(QB_TEST_GLOBAL_ALLOCATION_LIVE)
/// The octets of the blocks the program holds now, each at its usable size: what a replaced form made and none gave back.
/// 0 where nothing is replaced (`replaced`).
[[nodiscard]] inline std::size_t
live() noexcept {
    return detail::live_octets.load(std::memory_order_relaxed);
}
#endif

} // namespace qb::test::global_allocation

#if QB_TEST_REPLACES_GLOBAL_ALLOCATION
void *
operator new(std::size_t size) {
    return qb::test::global_allocation::detail::or_throw(qb::test::global_allocation::detail::take(size));
}
void *
operator new[](std::size_t size) {
    return qb::test::global_allocation::detail::or_throw(qb::test::global_allocation::detail::take(size));
}
void *
operator new(std::size_t size, std::nothrow_t const &) noexcept {
    return qb::test::global_allocation::detail::take(size);
}
void *
operator new[](std::size_t size, std::nothrow_t const &) noexcept {
    return qb::test::global_allocation::detail::take(size);
}
void *
operator new(std::size_t size, std::align_val_t alignment) {
    return qb::test::global_allocation::detail::or_throw(qb::test::global_allocation::detail::take_aligned(size, alignment));
}
void *
operator new[](std::size_t size, std::align_val_t alignment) {
    return qb::test::global_allocation::detail::or_throw(qb::test::global_allocation::detail::take_aligned(size, alignment));
}
void *
operator new(std::size_t size, std::align_val_t alignment, std::nothrow_t const &) noexcept {
    return qb::test::global_allocation::detail::take_aligned(size, alignment);
}
void *
operator new[](std::size_t size, std::align_val_t alignment, std::nothrow_t const &) noexcept {
    return qb::test::global_allocation::detail::take_aligned(size, alignment);
}
void
operator delete(void *block) noexcept {
    qb::test::global_allocation::detail::give_back(block);
}
void
operator delete[](void *block) noexcept {
    qb::test::global_allocation::detail::give_back(block);
}
void
operator delete(void *block, std::size_t) noexcept {
    qb::test::global_allocation::detail::give_back(block);
}
void
operator delete[](void *block, std::size_t) noexcept {
    qb::test::global_allocation::detail::give_back(block);
}
void
operator delete(void *block, std::nothrow_t const &) noexcept {
    qb::test::global_allocation::detail::give_back(block);
}
void
operator delete[](void *block, std::nothrow_t const &) noexcept {
    qb::test::global_allocation::detail::give_back(block);
}
void
operator delete(void *block, std::align_val_t alignment) noexcept {
    qb::test::global_allocation::detail::give_back_aligned(block, alignment);
}
void
operator delete[](void *block, std::align_val_t alignment) noexcept {
    qb::test::global_allocation::detail::give_back_aligned(block, alignment);
}
void
operator delete(void *block, std::size_t, std::align_val_t alignment) noexcept {
    qb::test::global_allocation::detail::give_back_aligned(block, alignment);
}
void
operator delete[](void *block, std::size_t, std::align_val_t alignment) noexcept {
    qb::test::global_allocation::detail::give_back_aligned(block, alignment);
}
void
operator delete(void *block, std::align_val_t alignment, std::nothrow_t const &) noexcept {
    qb::test::global_allocation::detail::give_back_aligned(block, alignment);
}
void
operator delete[](void *block, std::align_val_t alignment, std::nothrow_t const &) noexcept {
    qb::test::global_allocation::detail::give_back_aligned(block, alignment);
}
#endif // QB_TEST_REPLACES_GLOBAL_ALLOCATION

#endif // QB_TESTS_SHARED_QB_TEST_GLOBAL_ALLOCATION_H
