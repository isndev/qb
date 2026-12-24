/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file tests/core/shared/UnpooledFrames.cpp
 * @brief In an AddressSanitizer build, `QB_TEST_UNPOOLED_FRAMES=1` in the environment gives every coroutine frame back
 *        to the allocator as it dies (Huly QB-1284). Linked into every qb-core test of such a build
 *        (`tests/core/CMakeLists.txt`); without the variable it does nothing.
 *
 * A frame up to 4 KiB comes from a per-thread pool (`qb::io::async::detail::CoroutineFrameAllocator`) and goes back to
 * its free list, which the sanitizer reads as live memory: a use of a dead frame goes unreported. The pool has a state
 * in which it recycles nothing: a thread whose pool is not alive -- its exit -- hands each frame straight to
 * `::operator delete`. This file puts every thread in that state from its first frame on. The pool is brought alive by
 * the allocation that finds it empty, which then asks `::operator new` for the block; the sanitizer calls the hook
 * installed here for that block, on that thread, and the hook marks the pool not alive. Its free lists are never fed,
 * so every later frame takes the same path. Nothing of the product is changed or compiled differently: the same
 * binaries run with the pool and without it.
 *
 * The hook runs inside the allocator, on every thread, some before their thread-local storage exists: on Mach-O the
 * first read of a `thread_local` allocates that storage, and calls the hook again. A `pthread` key, which allocates
 * nothing for the first keys a process makes, stops that second call.
 */

#include <pthread.h>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <qb/io/async/coroutine/task.h>
#include "qb_test_private_member.h"

// Both sanitizer runtimes export it; GCC installs no header that declares it (clang's is <sanitizer/allocator_interface.h>).
extern "C" int __sanitizer_install_malloc_and_free_hooks(void (*on_allocation)(void const volatile *, std::size_t),
                                                         void (*on_release)(void const volatile *));

namespace unpooled_frames_test {

/// The per-thread flag the pool reads before it recycles a frame (`CoroutineFrameAllocator::pool_alive()`).
struct pool_alive_flag {
    using type = bool &(*) () noexcept;
};

} // namespace unpooled_frames_test

template struct qb::io::test::private_member_door<unpooled_frames_test::pool_alive_flag,
                                                  &qb::io::async::detail::CoroutineFrameAllocator::pool_alive>;

namespace unpooled_frames_test {

pthread_key_t g_marking; ///< set while this thread is in the hook

void
on_allocation(void const volatile *, std::size_t) {
    if (pthread_getspecific(g_marking) != nullptr)
        return;
    pthread_setspecific(g_marking, &g_marking);
    qb::io::test::private_member<pool_alive_flag>::pointer() = false;
    pthread_setspecific(g_marking, nullptr);
}

void
on_release(void const volatile *) {}

/// Installs the hook before `main()`, when the environment asks for it.
bool
install() noexcept {
    char const *const asked = std::getenv("QB_TEST_UNPOOLED_FRAMES");
    if (asked == nullptr || std::strcmp(asked, "1") != 0)
        return false;
    if (pthread_key_create(&g_marking, nullptr) != 0 || __sanitizer_install_malloc_and_free_hooks(&on_allocation, &on_release) == 0) {
        std::fputs("QB_TEST_UNPOOLED_FRAMES=1: the sanitizer took no allocation hook, the frames stay pooled\n", stderr);
        std::abort(); // a run that says it frees its frames and does not would prove nothing
    }
    return true;
}

bool const g_installed = install();

} // namespace unpooled_frames_test
