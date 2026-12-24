/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/embedded-loop-names/with-qb.cpp
 * @brief The second unit that includes qb: the loop's functions and its default loop's pointer, seen from here.
 */

#include <qb/io/async.h>
#include "names.h"

int ev_run(char const *text); // the program's overload of the loop's function, defined in the unit without qb

namespace embedded_loop_names_test {

template <run_function Run>
int
Runner<Run>::turn(struct ev_loop *loop) {
    return Run(loop, EVRUN_NOWAIT);
}
template struct Runner<&ev_run>;

run_function
run_of_another_unit() {
    return &ev_run;
}

int
overload_of_another_unit(char const *text) {
    return ::ev_run(text);
}

struct ev_loop **
default_loop_pointer_of_another_unit() {
    return &ev_default_loop_ptr;
}

} // namespace embedded_loop_names_test
