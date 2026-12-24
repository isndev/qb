/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/owned-callable/does-not-copy.cpp
 * @brief A callable that does not copy, given to a door by its name, does not compile (Huly QB-1284).
 *
 * The door would copy the name. Handed over with `std::move`, the callable is the door's.
 * The refusal is `qb::detail::owns_callable`'s (qb/utility/owned_callable.h), asked here as a door asks it, and it is
 * one message: the clause's own, with what to write. This unit is built on demand by the ctest entry
 * `qb-io-test-unit-owned-callable-does-not-copy`, which passes when the build fails with that message as its only
 * error. Built with `QB_CONTRACT_CONTROL`, the callable is handed over: that unit is the target of the entry's name,
 * built and linked with the suite.
 */

#include <memory>

#include <qb/utility/owned_callable.h>

namespace owned_callable_does_not_copy_contract {
struct answer {};

struct completion {
    std::unique_ptr<int> held;
    void
    operator()(answer &&) const {}
};

#ifdef QB_CONTRACT_CONTROL
using given = completion;
#else
using given = completion &;
#endif
static_assert(qb::detail::owns_callable<given, answer &&>::value);
} // namespace owned_callable_does_not_copy_contract

int
main() {
    return 0;
}
