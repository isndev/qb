/**
 * @file qb/tests/io/unit/core/pipe-alloc.cpp
 * @brief A `pipe<char>` refused the memory of what is put in it, or read out of it, throws, and keeps what it held (Huly
 *        QB-1284).
 *
 * `put(data, size)`, `write(data, size)` and `str()` were `noexcept` and allocate: a refused allocation ended the process.
 *
 * Alone in its binary: it replaces the global allocation functions to refuse the next allocation of the calling thread.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <cstddef>
#include <new>
#include <string>

#include <gtest/gtest.h>

#include <qb/system/allocator/pipe.h>

#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below refuses one

namespace pipe_alloc_test {
thread_local bool refuse_next = false;
} // namespace pipe_alloc_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    if (!pipe_alloc_test::refuse_next)
        return true;
    pipe_alloc_test::refuse_next = false;
    return false;
}

namespace pipe_alloc_test {

using qb::allocator::pipe;

static_assert(qb::test::global_allocation::replaced, "registered where a program cannot replace the allocation functions");

/// @p call with its first allocation refused: the exception reaches the caller, and @p out holds what it held.
template <typename Call>
void
refused(pipe<char> &out, Call call) {
    std::string const held(out.cbegin(), out.size());
    refuse_next = true;
    EXPECT_THROW(call(), std::bad_alloc);
    EXPECT_FALSE(refuse_next) << "nothing was asked for: the call is not judged";
    refuse_next = false;
    EXPECT_EQ(std::string(out.cbegin(), out.size()), held);
}

TEST(PipeAlloc, WhatIsPutOrWrittenIsRefusedWhole) {
    std::string const more(100000, 'm'); // past what an empty pipe holds
    pipe<char>        out;
    out.put("held", 4);
    refused(out, [&] { out.put(more.data(), more.size()); });
    refused(out, [&] { out.write(more.data(), more.size()); });
    out.put(more.data(), more.size());
    out.write("end", 3);
    EXPECT_EQ(out.str(), "held" + more + "end");
}

TEST(PipeAlloc, ACopyOfItsBytesIsRefusedToTheCaller) {
    std::string const text(1000, 't'); // past the small string of every library
    pipe<char>        out;
    out.put(text.data(), text.size());
    refused(out, [&] { (void) out.str(); });
    EXPECT_EQ(out.str(), text);
}

} // namespace pipe_alloc_test
