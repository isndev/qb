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
 * sanitizer -- it could not fail there. A class a case destroys gives its block to bury() instead, from a
 * `static void operator delete(void *, std::size_t)` of its own:
 *  - under AddressSanitizer the block is freed, and the read is reported where it is made;
 *  - in any other build its bytes are overwritten and the block kept until the process ends: what reads the object
 *    after its end finds no pointer it can follow and no count that is one -- 0xA5 in every byte is no address a
 *    process has on the platforms qb builds for --, and stops the case there.
 * The blocks kept are freed when the process ends, the first 64 of them: a binary that buries more leaves the rest to
 * the system.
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

/// The block of an object a case destroyed: freed under AddressSanitizer, overwritten and kept in any other build.
inline void
bury(void *block, std::size_t size) noexcept {
#ifdef QB_TEST_BURIED_UNDER_ASAN
    static_cast<void>(size);
    ::operator delete(block);
#else
    struct yard {
        std::array<void *, 64> held{};
        std::size_t            count = 0;
        ~yard() {
            for (std::size_t i = 0; i < count; ++i)
                ::operator delete(held[i]);
        }
    };
    static yard kept;
    std::memset(block, 0xA5, size);
    if (kept.count < kept.held.size())
        kept.held[kept.count++] = block;
#endif
}

} // namespace qb::test

#endif // QB_TESTS_SHARED_QB_TEST_BURIED_H
