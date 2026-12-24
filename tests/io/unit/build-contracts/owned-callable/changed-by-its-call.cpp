/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/owned-callable/changed-by-its-call.cpp
 * @brief A callable that its call changes, given to a door by its name, does not compile (Huly QB-1284).
 *
 * The copy alone would be told of the call, where the program reads its own object: a closure written `mutable` that
 * holds something, a class whose call operator is not const, a `std::function`.
 * The refusal is `qb::detail::owns_callable`'s (qb/utility/owned_callable.h), asked here as a door asks it, and it is
 * one message: the clause's own, with what to write. This unit is built on demand by the ctest entry
 * `qb-io-test-unit-owned-callable-changed-by-its-call`, which passes when the build fails with that message as its only
 * error. Built with `QB_CONTRACT_CONTROL`, the name is shared with `std::ref`: that unit is the target of the entry's
 * name, built and linked with the suite.
 */

#include <functional>

#include <qb/utility/owned_callable.h>

namespace owned_callable_changed_by_its_call_contract {
struct answer {};

struct completion {
    int answers = 0;
    void
    operator()(answer &&) {
        ++answers;
    }
};

#ifdef QB_CONTRACT_CONTROL
using given = std::reference_wrapper<completion>;
#else
using given = completion &;
#endif
static_assert(qb::detail::owns_callable<given, answer &&>::value);
} // namespace owned_callable_changed_by_its_call_contract

int
main() {
    return 0;
}
