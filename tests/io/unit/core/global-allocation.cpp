/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/global-allocation.cpp
 * @brief The global allocation functions a test binary replaces through tests/shared/qb_test_global_allocation.h: all
 *        twenty forms, each allocation shown to admit() with the size asked for, each block given back by every
 *        release form of its family, a refused allocation failing as its form fails (Huly QB-1284).
 *
 * Every test of qb's that counts what the program allocates, or makes an allocation fail, takes the replacement from
 * that header; this binary holds the header to its word. Each of the eight allocating forms is called by name, once, and
 * must reach admit() once with its size -- an aligned block at its alignment, past any malloc() gives --, and each of the
 * twelve releases gives back a block of its own family: under AddressSanitizer a block a form left to the runtime took,
 * and a replaced one gave back, is an alloc-dealloc mismatch. Refused, a throwing form throws std::bad_alloc and a
 * nothrow one returns nullptr. The allocations the standard library makes itself come through it too: the temporary
 * buffer of std::stable_sort() (the nothrow new; GoogleTest's sort of a suite's cases took that path), and an
 * over-aligned type's new-expressions and std::allocator (the aligned forms). And live(), which the header gives a binary
 * that defines QB_TEST_GLOBAL_ALLOCATION_LIVE (Huly QB-1280): what a block of each form holds, counted while it is held.
 *
 * Alone in its binary, and registered only where a program can replace the forms: where a sanitizer's runtime defines
 * them all, the header replaces none -- the static_assert below holds that registration gate and the header's to the
 * same configurations.
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <numeric>
#include <vector>

#include <gtest/gtest.h>

#define QB_TEST_GLOBAL_ALLOCATION_LIVE // live(), asserted below
#include "qb_test_global_allocation.h" // the replacement under test: admit() below watches it

static_assert(qb::test::global_allocation::replaced,
              "registered where the header replaces no form: tests/io/unit/CMakeLists.txt's gate of this binary and "
              "qb_test_global_allocation.h's disagree");

namespace global_allocation_test {

// volatile: clang holds that an operator new changes nothing the program can see, and at -O2 a count read after one is the
// value stored before it.
thread_local bool volatile watching         = false; ///< admit() records this thread's allocations only while set.
thread_local bool volatile refusing         = false; ///< admit() refuses them while set.
thread_local std::size_t volatile admitted  = 0;     ///< Allocations shown to admit() while watching.
thread_local std::size_t volatile last_size = 0;     ///< The size the last of them asked for.

/// Watches this thread's allocations for its lifetime -- nothing a case asserts allocates inside it.
struct Watch {
    explicit Watch(bool const refuse = false) noexcept {
        admitted  = 0;
        last_size = static_cast<std::size_t>(-1);
        refusing  = refuse;
        watching  = true;
    }
    ~Watch() {
        watching = false;
        refusing = false;
    }
    Watch(Watch const &)            = delete;
    Watch &operator=(Watch const &) = delete;
};

/// What admit() saw of one call to an allocating form, and the block it returned.
struct Seen {
    std::size_t admitted;
    std::size_t size;
    void       *block;
};

Seen
seen_of(std::function<void *()> const &allocate) {
    void *block = nullptr;
    Seen  seen{};
    {
        Watch watch;
        block = allocate();
        seen  = Seen{admitted, last_size, block};
    }
    return seen;
}

/// An alignment past what malloc() gives any block: a block at it came from the aligned family.
constexpr std::size_t          kAlign = 4096;
constexpr std::align_val_t     kAlignment{kAlign};
inline constexpr unsigned char kFill = 0xA5;

bool
aligned(void const *const block) noexcept {
    return reinterpret_cast<std::uintptr_t>(block) % kAlign == 0;
}

struct alignas(256) Line {
    unsigned char bytes[256];
};

/// Where each block goes that a new-expression or a std::allocator gave: the language lets a compiler remove such an
/// allocation when it sees all that is done with it, and clang does at -O2.
void const *volatile seen_elsewhere = nullptr;

} // namespace global_allocation_test

bool
qb::test::global_allocation::admit(std::size_t const size) noexcept {
    using namespace global_allocation_test;
    if (!watching)
        return true;
    admitted  = admitted + 1;
    last_size = size;
    return !refusing;
}

using global_allocation_test::aligned;
using global_allocation_test::kAlignment;
using global_allocation_test::kFill;
using global_allocation_test::seen_of;

/**
 * @test Each of the eight allocating forms reaches admit() once, with the size asked for, and gives a block of that size
 *       -- an aligned one at its alignment --, which a release of its family gives back
 * @brief Each block is written whole (AddressSanitizer reads a shorter one), and given back by the release paired with
 *        its form: the plain, nothrow and sized ones, the aligned ones with and without a size. live() counts it at its
 *        size at least while it is held, and no longer once it is given back.
 */
TEST(GlobalAllocation, EachAllocatingFormIsShownToAdmitWithItsSize) {
    struct Form {
        char const                 *name;
        std::size_t                 size;
        bool                        over_aligned;
        std::function<void *()>     allocate;
        std::function<void(void *)> release;
    };
    const Form forms[] = {
        {"new", 24, false, [] { return ::operator new(24); }, [](void *p) { ::operator delete(p); }},
        {"new[]", 40, false, [] { return ::operator new[](40); }, [](void *p) { ::operator delete[](p); }},
        {"new nothrow", 56, false, [] { return ::operator new(56, std::nothrow); }, [](void *p) { ::operator delete(p, std::nothrow); }},
        {"new[] nothrow", 72, false, [] { return ::operator new[](72, std::nothrow); }, [](void *p) { ::operator delete[](p, std::nothrow); }},
        {"new aligned", 88, true, [] { return ::operator new(88, kAlignment); }, [](void *p) { ::operator delete(p, kAlignment); }},
        {"new[] aligned", 104, true, [] { return ::operator new[](104, kAlignment); }, [](void *p) { ::operator delete[](p, kAlignment); }},
        {"new aligned nothrow", 120, true, [] { return ::operator new(120, kAlignment, std::nothrow); },
         [](void *p) { ::operator delete(p, kAlignment, std::nothrow); }},
        {"new[] aligned nothrow", 136, true, [] { return ::operator new[](136, kAlignment, std::nothrow); },
         [](void *p) { ::operator delete[](p, kAlignment, std::nothrow); }},
#if defined(__cpp_sized_deallocation)
        {"new, given back sized", 152, false, [] { return ::operator new(152); }, [](void *p) { ::operator delete(p, 152); }},
        {"new[], given back sized", 168, false, [] { return ::operator new[](168); }, [](void *p) { ::operator delete[](p, 168); }},
        {"new aligned, given back sized", 184, true, [] { return ::operator new(184, kAlignment); },
         [](void *p) { ::operator delete(p, 184, kAlignment); }},
        {"new[] aligned, given back sized", 200, true, [] { return ::operator new[](200, kAlignment); },
         [](void *p) { ::operator delete[](p, 200, kAlignment); }},
#endif
    };
    for (Form const &form : forms) {
        const auto before = qb::test::global_allocation::live();
        const auto seen   = seen_of(form.allocate);
        const auto held   = qb::test::global_allocation::live() - before;
        EXPECT_EQ(seen.admitted, 1u) << form.name << ": the allocation was not shown to admit() once";
        EXPECT_EQ(seen.size, form.size) << form.name;
        ASSERT_NE(seen.block, nullptr) << form.name;
        if (form.over_aligned) {
            EXPECT_TRUE(aligned(seen.block)) << form.name << ": the block is not at its alignment";
        }
        EXPECT_GE(held, form.size) << form.name << ": live() does not count the block";
        EXPECT_LT(held, form.size + 2 * global_allocation_test::kAlign) << form.name << ": live() counts more than the block";
        std::memset(seen.block, kFill, form.size);
        form.release(seen.block);
        EXPECT_EQ(qb::test::global_allocation::live(), before) << form.name << ": live() still counts a block given back";
    }
}

/**
 * @test An allocation admit() refuses fails as its form fails: std::bad_alloc out of the four throwing forms, nullptr
 *       out of the four nothrow ones
 */
TEST(GlobalAllocation, ARefusedAllocationThrowsFromAThrowingFormAndIsNullFromANothrowOne) {
    std::function<void *()> const throwing[] = {
        [] { return ::operator new(32); },
        [] { return ::operator new[](32); },
        [] { return ::operator new(32, kAlignment); },
        [] { return ::operator new[](32, kAlignment); },
    };
    bool        threw[4]    = {};
    void       *returned[4] = {&threw[0], &threw[0], &threw[0], &threw[0]};
    std::size_t shown       = 0;
    const auto  held        = qb::test::global_allocation::live();
    {
        global_allocation_test::Watch refusing{true};
        for (std::size_t i = 0; i < 4; ++i) {
            try {
                static_cast<void>(throwing[i]());
            } catch (std::bad_alloc const &) {
                threw[i] = true;
            }
        }
        returned[0] = ::operator new(32, std::nothrow);
        returned[1] = ::operator new[](32, std::nothrow);
        returned[2] = ::operator new(32, kAlignment, std::nothrow);
        returned[3] = ::operator new[](32, kAlignment, std::nothrow);
        shown       = global_allocation_test::admitted;
    }
    EXPECT_EQ(shown, 8u) << "each refused allocation is shown to admit() once";
    EXPECT_EQ(qb::test::global_allocation::live(), held) << "live() counts an allocation that was refused";
    for (std::size_t i = 0; i < 4; ++i) {
        EXPECT_TRUE(threw[i]) << "throwing form " << i << " did not throw std::bad_alloc";
        EXPECT_EQ(returned[i], nullptr) << "nothrow form " << i << " returned a block";
    }
}

/**
 * @test The standard library's own allocations come through the replacement: std::stable_sort()'s temporary buffer,
 *       and an over-aligned type's new-expressions and std::allocator
 * @brief The temporary buffer is the nothrow new's -- the form the runtime kept when a test replaced the plain ones
 *        alone, and the block the replaced sized delete gave to free().
 */
TEST(GlobalAllocation, TheStandardLibrarysOwnAllocationsComeThroughIt) {
    std::vector<int> values(4096);
    std::iota(values.rbegin(), values.rend(), 0);
    std::size_t sorting = 0;
    {
        global_allocation_test::Watch watch;
        std::stable_sort(values.begin(), values.end());
        sorting = global_allocation_test::admitted;
    }
    EXPECT_GE(sorting, 1u) << "std::stable_sort's temporary buffer was not shown to admit()";
    EXPECT_TRUE(std::is_sorted(values.begin(), values.end()));

    using global_allocation_test::Line;
    std::allocator<Line> allocator;
    std::size_t          lines            = 0;
    bool                 at_its_alignment = true;
    {
        global_allocation_test::Watch watch;
        auto                          one   = std::make_unique<Line>();
        auto                          three = std::make_unique<Line[]>(3);
        Line *const                   five  = allocator.allocate(5);
        lines                               = global_allocation_test::admitted;
        for (void const *block :
             {static_cast<void const *>(one.get()), static_cast<void const *>(three.get()), static_cast<void const *>(five)}) {
            global_allocation_test::seen_elsewhere = block;
            at_its_alignment                       = at_its_alignment && reinterpret_cast<std::uintptr_t>(block) % alignof(Line) == 0;
        }
        allocator.deallocate(five, 5);
    }
    EXPECT_EQ(lines, 3u) << "an over-aligned type's allocations were not each shown to admit()";
    EXPECT_TRUE(at_its_alignment);
}

/**
 * @test A size of 0 gives a block, a distinct one each time, from every throwing form
 */
TEST(GlobalAllocation, ASizeOfZeroGivesADistinctBlock) {
    void *const first  = ::operator new(0);
    void *const second = ::operator new(0);
    void *const array  = ::operator new[](0);
    void *const over   = ::operator new(0, kAlignment);
    EXPECT_NE(first, nullptr);
    EXPECT_NE(second, nullptr);
    EXPECT_NE(first, second);
    EXPECT_NE(array, nullptr);
    EXPECT_NE(over, nullptr);
    EXPECT_TRUE(aligned(over));
    ::operator delete(first);
    ::operator delete(second);
    ::operator delete[](array);
    ::operator delete(over, kAlignment);
}
