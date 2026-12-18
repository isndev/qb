/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/part/incomplete.cpp
 * @brief A class asked for its base of qb's where it is not complete does not compile (Huly QB-1284).
 *
 * `qb::detail::part` finds the base among the bases of the class, and an incomplete class shows none: read there, a session
 * built on qb's base was taken for a class of the program's own making and asked by name -- and the answer kept for
 * the rest of the unit. `part_t` refuses it with a static_assert (`has_part`, a constraint, answers "none" instead).
 * This unit is built on demand by the ctest entry `qb-io-test-unit-part-incomplete`, which passes when the build fails
 * with the static_assert's message as its only error -- a unit that compiles, or one refused for another reason too,
 * fails it. Built with `QB_CONTRACT_CONTROL`, the class is defined first: that unit is the target of the entry's name,
 * built and linked with the suite, so the contract's unit is otherwise sound.
 */

#include <qb/io/async.h>
#include <qb/utility/part.h>

namespace part_contract {

#ifdef QB_CONTRACT_CONTROL
struct object : qb::io::async::io<object> {}; // complete where it is asked: found
#else
struct object; // declared only: refused, by every compiler with the message
#endif

/// Where the class is asked: the alias names its io base.
using asked = qb::io::async::detail::io_base_t<object>;

} // namespace part_contract

int
main() {
    return 0;
}
