/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/part/two-bases.cpp
 * @brief A class that has two of the bases qb asks one of does not compile where it is asked (Huly QB-1284).
 *
 * `qb::detail::part` finds the base of qb's a class is built on among its bases, and asks that base what it used to ask the
 * class by name. A class built on `input<>` AND `output<>` has two io bases: which of them stops, ends or caps the
 * object is not qb's to guess -- taken for a class with none, it was asked itself, where each of those names is
 * ambiguous. `part_t` refuses it with a static_assert.
 * This unit is built on demand by the ctest entry `qb-io-test-unit-part-two-bases`, which passes when the build fails
 * with the static_assert's message as its only error -- a unit that compiles, or one refused for another reason too,
 * fails it. Built with `QB_CONTRACT_CONTROL`, the class is built on `io<>` alone: that unit is the target of the
 * entry's name, built and linked with the suite, so the contract's unit is otherwise sound.
 */

#include <qb/io/async.h>
#include <qb/utility/part.h>

namespace part_contract {

#ifdef QB_CONTRACT_CONTROL
struct object : qb::io::async::io<object> {}; // one io base: found
#else
struct object // two: refused, by every compiler with the message
    : qb::io::async::input<object>
    , qb::io::async::output<object> {};
#endif

/// Where the class is asked: the alias names its io base.
using asked = qb::io::async::detail::io_base_t<object>;

} // namespace part_contract

int
main() {
    return 0;
}
