/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/embedded-loop-names/without-qb.cpp
 * @brief The unit that includes nothing of qb and defines the program's names of names.h.
 */

#include "names.h"

int ev_run(char const *text);
int
ev_run(char const *text) {
    return text[0];
}

namespace embedded_loop_names_test {

double
Meter::ev_now() const {
    return 1.5;
}

int
Meter::ev_run(int turns) {
    return turns * ev_depth;
}

int
ev_sleep(int ms) {
    return ms + 1;
}

int ev_timer_start = 9;

template <class T>
T
Traits<T>::ev_ref(T value) {
    return 2 * value;
}
template struct Traits<int>;

char const *
text_without_qb() {
    return EMBEDDED_LOOP_NAMES_TEXT(ev_run);
}

} // namespace embedded_loop_names_test
