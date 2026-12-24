/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/embedded-loop-names/witness.cpp
 * @brief The embedded loop's link names never reach a program's source (Huly QB-1139).
 *
 * The functions of qb's event loop link as `qb_` + libev's name (embedded-loop-prefix). When that was done by one
 * `#define` per name, every unit that included qb read `qb_ev_run` where it had written `ev_run`: a member, a
 * namespace's function or a variable of the program with one of those names, declared in a header that another unit
 * read without qb, did not link any more, and its text changed. So, after qb's headers:
 *
 *   - no name the loop exports is a macro, and each has exactly the type its line of ev.h declares
 *     (loop-declarations.h, written by CMake from those lines, so a name added there is read here);
 *   - the program's own names link between a unit with qb and one without;
 *   - the loop's functions are used as ev.h declares them: default arguments, noexcept, one address in every unit,
 *     template argument, constant initialisation, and a second declaration of the program's own.
 */

#include <qb/io/async.h>
#include <qb/ev/ev++.h>
#include <functional>
#include <gtest/gtest.h>
#include <type_traits>
#include "names.h"

// Every declaration of ev.h again, in a namespace of this test and with nothing of the link names.
#undef EV_DECLARE_
#undef EV_DECLARE_DATA_
#define EV_DECLARE_(type, name, params, args)         \
    namespace embedded_loop_names_test::as_declared { \
    type name params;                                 \
    }                                                 \
    static_assert(std::is_same_v<decltype(&::name), decltype(&embedded_loop_names_test::as_declared::name)>, #name);
#define EV_DECLARE_DATA_(type, name) static_assert(std::is_same_v<decltype(&::name), type *>, #name);
#include <loop-declarations.h>

// A program's own declarations of the loop's functions, after qb's. cl refuses them (C2732): there the name is an
// inline C++ function, its link name being out of a declaration's reach.
#if !defined(_MSC_VER) || defined(__clang__)
extern "C" int             ev_run(struct ev_loop *, int);
extern "C" void            ev_break(struct ev_loop *, int) noexcept;
extern "C" struct ev_loop *ev_default_loop_ptr;
#endif

namespace embedded_loop_names_test {

static_assert(noexcept(ev_time()) && noexcept(ev_default_loop()));
#ifndef _MSC_VER // where /EHsc makes every extern "C" function one that does not throw
static_assert(!noexcept(::ev_run(EV_DEFAULT)));
#endif
constexpr run_function     at_compile_time = &::ev_run;
constinit struct ev_loop **pointer_at_load = &ev_default_loop_ptr;

TEST(EmbeddedLoopNames, AProgramsOwnNamesLinkBetweenAUnitWithQbAndOneWithout) {
    Meter meter;
    EXPECT_EQ(meter.ev_now(), 1.5);
    EXPECT_EQ(meter.ev_run(2), 6);
    EXPECT_EQ(embedded_loop_names_test::ev_sleep(1), 2);
    EXPECT_EQ(embedded_loop_names_test::ev_timer_start, 9);
    EXPECT_EQ(Traits<int>::ev_ref(4), 8);
    EXPECT_EQ(overload_of_another_unit("x"), 'x');
    EXPECT_STREQ(EMBEDDED_LOOP_NAMES_TEXT(ev_run), text_without_qb());
}

TEST(EmbeddedLoopNames, TheLoopsFunctionsAreWhatTheirHeaderDeclares) {
    struct ev_loop *const loop = ev_loop_new();
    ASSERT_NE(loop, nullptr);

    int      fired = 0;
    ev_timer timer;
    ev_timer_init(&timer, [](struct ev_loop *, ev_timer *w, int) { ++*static_cast<int *>(w->data); }, 0., 0.);
    timer.data = &fired;
    ::ev_timer_start(loop, &timer);
    EXPECT_EQ(::ev_run(loop), 0);
    EXPECT_EQ(fired, 1);
    ev_break(loop);
    ev_break(loop, EVBREAK_CANCEL);
    EXPECT_EQ(::ev_run(loop, EVRUN_NOWAIT), 0);

    run_function const                run  = ::ev_run;
    std::function<decltype(::ev_run)> held = &::ev_run;
    EXPECT_EQ(run(loop, EVRUN_NOWAIT) + held(loop, EVRUN_NOWAIT) + run_of_another_unit()(loop, EVRUN_NOWAIT), 0);
    EXPECT_EQ(Runner<&::ev_run>::turn(loop), 0);
    EXPECT_EQ(at_compile_time, run);
    EXPECT_EQ(run_of_another_unit(), run);

    ev::timer wrapped{ev::loop_ref{loop}};
    wrapped.start(1.);
    EXPECT_TRUE(wrapped.is_active());
    wrapped.stop();
    ev_loop_destroy(loop);
}

TEST(EmbeddedLoopNames, TheDefaultLoopsPointerIsReadAndWritten) {
    struct ev_loop *const loop = ev_default_loop();
    ASSERT_NE(loop, nullptr);
    EXPECT_EQ(EV_DEFAULT, loop);
    EXPECT_EQ(EV_DEFAULT_UC, loop);
    EXPECT_EQ(ev_default_loop_ptr, loop);
    EXPECT_TRUE(ev_is_default_loop(loop));
    EXPECT_EQ(default_loop_pointer_of_another_unit(), &ev_default_loop_ptr);
    EXPECT_EQ(pointer_at_load, &ev_default_loop_ptr);

    ev_default_loop_ptr = nullptr;
    EXPECT_EQ(EV_DEFAULT_UC, nullptr);
    EXPECT_EQ(*default_loop_pointer_of_another_unit(), nullptr);
    ev_default_loop_ptr = loop;
    ev_loop_destroy(EV_DEFAULT);
    EXPECT_EQ(ev_default_loop_ptr, nullptr);
}

} // namespace embedded_loop_names_test
