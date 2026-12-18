/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/part/not-public.cpp
 * @brief A class that has the base qb asks for as a base that is not public does not compile where it is asked (Huly
 *        QB-1284).
 *
 * `qb::detail::part` returns the object as the base of qb's its class is built on. A base that is not public cannot be
 * reached from qb: taken for a class with none, the class was asked itself, by the names the hidden base declares --
 * which found nothing, or something of the program's. `part_t` refuses it with a static_assert.
 * This unit is built on demand by the ctest entry `qb-io-test-unit-part-not-public`, which passes when the build fails
 * with the static_assert's message as its only error -- a unit that compiles, or one refused for another reason too,
 * fails it. Built with `QB_CONTRACT_CONTROL`, the base is public: that unit is the target of the entry's name, built
 * and linked with the suite, so the contract's unit is otherwise sound.
 */

#include <qb/io/async.h>
#include <qb/utility/part.h>

namespace part_contract {

#ifdef QB_CONTRACT_CONTROL
struct object : qb::io::async::io<object> {}; // a public base: found
#else
struct object : private qb::io::async::io<object> {}; // out of qb's reach: refused, by every compiler with the message
#endif

/// Where the class is asked: the alias names its io base.
using asked = qb::io::async::detail::io_base_t<object>;

} // namespace part_contract

int
main() {
    return 0;
}
