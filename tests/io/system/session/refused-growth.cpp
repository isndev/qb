/**
 * @file qb/tests/io/system/session/refused-growth.cpp
 * @brief A pipe whose growth the system refuses: it says so, and is as it was (Huly QB-1284).
 *
 * The refusal is made with the global allocation functions replaced: the next requests of a pipe's size fail on this
 * thread, as many as the case asks, and the others are served.
 *
 * Alone in its binary for that replacement, not registered under the sanitizers whose runtime defines those functions
 * strong (close-after-peer-alloc's gate in CMakeLists.txt).
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <cstddef>
#include <cstring>
#include <new>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include <qb/system/allocator/pipe.h>

#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below refuses some

namespace refused_growth_test {

/// A request this large is a pipe's: its first capacity is 4 096 octets, and the test asks for less in one
/// allocation.
constexpr std::size_t PIPE_SIZED = 5000;

thread_local int  left  = 0;     ///< Requests of a pipe's size still to refuse on this thread.
thread_local int  asked = 0;     ///< Those seen while armed, refused and served.
thread_local bool armed = false; ///< Whether a `refusing` lives.

/// While it lives, the next `count` requests of a pipe's size are refused on this thread, and the later ones served.
struct refusing {
    explicit refusing(int count) noexcept {
        left  = count;
        asked = 0;
        armed = true;
    }
    ~refusing() {
        armed = false;
    }
};

} // namespace refused_growth_test

bool
qb::test::global_allocation::admit(std::size_t const size) noexcept {
    using namespace refused_growth_test;
    if (!armed || size < PIPE_SIZED)
        return true;
    ++asked;
    if (left == 0)
        return true;
    --left;
    return false;
}

namespace refused_growth_test {

using char_pipe = qb::allocator::pipe<char>;

/// What a pipe holds.
std::string
held(char_pipe const &p) {
    return {p.begin(), p.size()};
}

const std::string LARGE(20000, 'p'); ///< More than a pipe's first capacity.

} // namespace refused_growth_test

using namespace refused_growth_test;

// ---------------------------------------------------------------------------
// The pipe
// ---------------------------------------------------------------------------

TEST(RefusedPipeGrowth, TakeBackSaysSoAndThePipeIsAsItWas) {
    char_pipe p;
    p << std::string_view{"kept"};
    const auto  capacity = p.capacity();
    const auto *begin    = p.begin();
    char       *place    = p.begin();
    {
        refusing const once{1};
        EXPECT_FALSE(p.take_back(LARGE.size(), place));
        EXPECT_EQ(asked, 1);
    }
    EXPECT_EQ(place, nullptr);
    EXPECT_EQ(held(p), "kept");
    EXPECT_EQ(p.capacity(), capacity);
    EXPECT_EQ(p.begin(), begin);

    ASSERT_TRUE(p.take_back(LARGE.size(), place)); // the system has the memory again
    std::memcpy(place, LARGE.data(), LARGE.size());
    EXPECT_EQ(held(p), "kept" + LARGE);
}

TEST(RefusedPipeGrowth, TakeBackAsksForNothingWhereThePipeHasRoom) {
    char_pipe      p;
    const auto     capacity = p.capacity();
    char          *place    = nullptr;
    refusing const any{1000};
    ASSERT_TRUE(p.take_back(capacity - 4, place)); // the room after the last element
    EXPECT_EQ(place, p.begin());
    std::memcpy(p.end() - 4, "kept", 4);
    p.free_front(capacity - 8);
    ASSERT_TRUE(p.take_back(100, place)); // the room before the first: the elements are moved to the front
    EXPECT_EQ(place, p.begin() + 4);
    EXPECT_EQ(std::string_view(p.begin(), 4), "kept");
    EXPECT_EQ(p.capacity(), capacity);
    EXPECT_EQ(asked, 0);
}

// The pipe doubled its next growth before it asked for the memory: each refusal doubled what the next growth took.
TEST(RefusedPipeGrowth, ARefusalDoesNotMakeTheNextGrowthLarger) {
    char_pipe never_refused;
    never_refused << std::string_view{LARGE};
    char_pipe thrown, answered;
    for (int i = 0; i != 6; ++i) {
        refusing const both{2};
        EXPECT_THROW(thrown << std::string_view{LARGE}, std::bad_alloc);
        char *place = nullptr;
        EXPECT_FALSE(answered.take_back(LARGE.size(), place));
        EXPECT_EQ(asked, 2);
    }
    for (int growth : {1, 2}) {
        SCOPED_TRACE(growth);
        if (growth == 2)
            never_refused << std::string_view{LARGE};
        thrown << std::string_view{LARGE};
        answered << std::string_view{LARGE};
        EXPECT_EQ(thrown.capacity(), never_refused.capacity());
        EXPECT_EQ(answered.capacity(), never_refused.capacity());
    }
    EXPECT_EQ(held(thrown), LARGE + LARGE);
    EXPECT_EQ(held(answered), LARGE + LARGE);
}

// A size the pipe itself refuses asks for no memory. It left the pipe at the end of its growths: every later one threw.
TEST(RefusedPipeGrowth, ASizeNoMemoryHoldsLeavesThePipeAbleToGrow) {
    char_pipe p;
    p << std::string_view{"kept"};
    EXPECT_THROW(p.reserve(static_cast<std::size_t>(-1) / 2), std::bad_alloc);
    char *place = nullptr;
    EXPECT_FALSE(p.take_back(static_cast<std::size_t>(-1) / 2, place));
    ASSERT_NO_THROW(p << std::string_view{LARGE});
    EXPECT_EQ(held(p), "kept" + LARGE);
}

// No in-file main(): links the framework's shared gtest-main.
