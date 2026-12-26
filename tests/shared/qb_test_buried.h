/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/qb_test_buried.h
 * @brief Where the block of a test object goes that a case destroys while code of qb may still read it:
 *        `qb::test::bury()` (Huly QB-1284).
 *
 * A case that ends a server from one of its sessions' handlers or destructors holds that qb reads nothing of the
 * server afterwards. Freed with the global `operator delete`, the block keeps what the allocator leaves in it: a read
 * of it then finds the bytes of the dead object, mostly as they were, and the case passes in every build that has no
 * sanitizer -- it could not fail there. A class a case destroys derives from `qb::test::buried` instead, whose
 * `operator delete` gives the block to bury():
 *  - under AddressSanitizer the block is freed, and the read is reported where it is made;
 *  - in any other build its bytes are overwritten and the block kept until the process ends: what reads the object
 *    after its end finds no pointer it can follow and no count that is one -- 0xA5 in every byte is no address a
 *    process has on the platforms qb builds for --, and stops the case there.
 * The blocks kept are freed when the process ends, the first 64 of them: a binary that buries more leaves the rest to
 * the system. A WRITE to a buried object stops nothing by itself: buried_intact() says whether every block kept still
 * holds what bury() wrote, and a case that destroys an object asks it at its end.
 */

#ifndef QB_TESTS_SHARED_QB_TEST_BURIED_H
#define QB_TESTS_SHARED_QB_TEST_BURIED_H

#include <array>
#include <cstddef>
#include <cstring>
#include <new>

// Whether AddressSanitizer reads this binary's memory: g++ and MSVC define __SANITIZE_ADDRESS__, clang answers
// __has_feature.
#if defined(__SANITIZE_ADDRESS__)
#define QB_TEST_BURIED_UNDER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define QB_TEST_BURIED_UNDER_ASAN 1
#endif
#endif

namespace qb::test {

namespace buried_detail {
/// The blocks kept, with their sizes.
struct yard {
    struct plot {
        void       *block = nullptr;
        std::size_t size  = 0;
    };
    std::array<plot, 64> held{};
    std::size_t          count = 0;
    ~yard() {
        for (std::size_t i = 0; i < count; ++i)
            ::operator delete(held[i].block);
    }
};
[[nodiscard]] inline yard &
kept() noexcept {
    static yard blocks;
    return blocks;
}
} // namespace buried_detail

/// The block of an object a case destroyed: freed under AddressSanitizer, overwritten and kept in any other build.
inline void
bury(void *block, std::size_t size) noexcept {
#ifdef QB_TEST_BURIED_UNDER_ASAN
    static_cast<void>(size);
    ::operator delete(block);
#else
    auto &yard = buried_detail::kept();
    std::memset(block, 0xA5, size);
    if (yard.count < yard.held.size())
        yard.held[yard.count++] = {block, size};
#endif
}

/// Whether every block buried so far still holds what bury() wrote: something that wrote to a destroyed object changed
/// one. Always true under AddressSanitizer, which reports such a write where it is made.
[[nodiscard]] inline bool
buried_intact() noexcept {
#ifndef QB_TEST_BURIED_UNDER_ASAN
    const auto &yard = buried_detail::kept();
    for (std::size_t i = 0; i < yard.count; ++i) {
        const auto *const bytes = static_cast<const unsigned char *>(yard.held[i].block);
        for (std::size_t at = 0; at < yard.held[i].size; ++at)
            if (bytes[at] != 0xA5)
                return false;
    }
#endif
    return true;
}

/// The base of a class whose objects a case destroys. Both functions, for the pair is what g++ checks: a class that has
/// the `operator delete` alone is refused where nothing is inlined (-Wmismatched-new-delete, -O0).
struct buried {
    static void *
    operator new(std::size_t size) {
        return ::operator new(size);
    }
    static void
    operator delete(void *block, std::size_t size) noexcept {
        bury(block, size);
    }
};

} // namespace qb::test

#endif // QB_TESTS_SHARED_QB_TEST_BURIED_H
