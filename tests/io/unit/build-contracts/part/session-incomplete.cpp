/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/part/session-incomplete.cpp
 * @brief A session's class asked for its io base where it is not complete does not compile (Huly QB-1284).
 *
 * A registry befriends, and reaches a session through, the io base of the session's class
 * (`session_io_base_t`): the one of qb's it is built on, or the one a class built on none names. An incomplete class
 * shows no base and names nothing: read there, the session itself was taken for its io base, and the base it turned
 * out to have was no friend of its registry. `session_io_base_t` refuses it with a static_assert.
 * This unit is built on demand by the ctest entry `qb-io-test-unit-part-session-incomplete`, which passes when the
 * build fails with the static_assert's message as its only error -- a unit that compiles, or one refused for another
 * reason too, fails it. Built with `QB_CONTRACT_CONTROL`, the class is defined first: that unit is the target of the
 * entry's name, built and linked with the suite, so the contract's unit is otherwise sound.
 */

#include <qb/io/async.h>
#include <qb/utility/part.h>

namespace part_contract {

#ifdef QB_CONTRACT_CONTROL
struct session : qb::io::async::io<session> {}; // complete where it is asked: its io base is found
#else
struct session; // declared only: refused, by every compiler with the message
#endif

/// Where the class is asked: the alias names the io base a registry would reach it through.
using asked = qb::io::async::session_io_base_t<session>;

} // namespace part_contract

int
main() {
    return 0;
}
