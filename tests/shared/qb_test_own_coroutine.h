/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file qb_test_own_coroutine.h
 * @brief A coroutine type of a program's own, whose destroyed frames tell who resumes them (Huly QB-1292).
 *
 * Nothing of qb is in its promise, so nothing of qb hears of its end. It starts suspended, stops at its end, and an
 * exception that leaves it ends the program. The block of a frame ended by `end()` is kept until `forget_frames()`, its
 * two function pointers -- where every ABI has them -- made one that counts: a handle left in a queue of qb is seen by
 * `resumed_after_end`, with or without a sanitizer. One thread only.
 */

#ifndef QB_TESTS_SHARED_QB_TEST_OWN_COROUTINE_H
#define QB_TESTS_SHARED_QB_TEST_OWN_COROUTINE_H

#include <coroutine>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <utility>
#include <vector>

namespace qb::test {

struct own_coroutine {
    static inline int                 resumed_after_end = 0;
    static inline std::vector<void *> blocks{};

    struct promise_type {
        static void *
        operator new(std::size_t size) {
            void *const block = std::malloc(size);
            if (!block)
                throw std::bad_alloc{};
            blocks.push_back(block);
            return block;
        }
        static void
        operator delete(void *) noexcept {}
        own_coroutine
        get_return_object() noexcept {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always
        initial_suspend() const noexcept {
            return {};
        }
        std::suspend_always
        final_suspend() const noexcept {
            return {};
        }
        void
        return_void() const noexcept {}
        void
        unhandled_exception() const noexcept {
            std::terminate();
        }
    };

    std::coroutine_handle<promise_type> handle{};

    void
    end() {
        void *const frame = handle.address();
        std::exchange(handle, {}).destroy();
        void (*const counts)(void *) = +[](void *) {
            ++resumed_after_end;
        };
        std::memcpy(frame, &counts, sizeof counts);
        std::memcpy(static_cast<char *>(frame) + sizeof counts, &counts, sizeof counts);
    }

    static void
    forget_frames() {
        for (void *block : blocks)
            std::free(block);
        blocks.clear();
        resumed_after_end = 0;
    }
};

/// `co_await own_handle{}` gives a coroutine its own handle, without suspending it.
struct own_handle {
    std::coroutine_handle<> handle{};
    [[nodiscard]] bool
    await_ready() const noexcept {
        return false;
    }
    bool
    await_suspend(std::coroutine_handle<> h) noexcept {
        handle = h;
        return false;
    }
    [[nodiscard]] std::coroutine_handle<>
    await_resume() const noexcept {
        return handle;
    }
};

} // namespace qb::test

#endif // QB_TESTS_SHARED_QB_TEST_OWN_COROUTINE_H
