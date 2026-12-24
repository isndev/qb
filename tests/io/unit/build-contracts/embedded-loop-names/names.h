/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/embedded-loop-names/names.h
 * @brief A program's own names, spelled as the loop spells some of its functions: read by a unit that includes qb and by
 *        one that does not (Huly QB-1139).
 */

#ifndef QB_TESTS_EMBEDDED_LOOP_NAMES_H
#define QB_TESTS_EMBEDDED_LOOP_NAMES_H

#define EMBEDDED_LOOP_NAMES_TEXT_(x) #x
#define EMBEDDED_LOOP_NAMES_TEXT(x) EMBEDDED_LOOP_NAMES_TEXT_(x)

struct ev_loop;

namespace embedded_loop_names_test {

struct Meter {
    int    ev_depth = 3;
    double ev_now() const;
    int    ev_run(int turns);
};

int        ev_sleep(int ms);
extern int ev_timer_start;

template <class T>
struct Traits {
    static T ev_ref(T value);
};
extern template struct Traits<int>;

char const *text_without_qb(); // what the unit without qb reads for the text of ev_run

using run_function = int (*)(struct ev_loop *, int);
template <run_function Run>
struct Runner {
    static int turn(struct ev_loop *loop);
};
run_function     run_of_another_unit(); // from the second unit that includes qb, as the two below
int              overload_of_another_unit(char const *text);
struct ev_loop **default_loop_pointer_of_another_unit();

} // namespace embedded_loop_names_test

#endif // QB_TESTS_EMBEDDED_LOOP_NAMES_H
