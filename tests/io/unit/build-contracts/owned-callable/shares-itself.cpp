/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/owned-callable/shares-itself.cpp
 * @brief A callable that shares itself, given to a door by its name, does not compile (Huly QB-1284).
 *
 * A copy of it has no owner, so its `shared_from_this()` throws and its `weak_from_this()` is empty; so has the object
 * `std::move(name)` makes, and the message does not propose it.
 * The refusal is `qb::detail::owns_callable`'s (qb/utility/owned_callable.h), asked here as a door asks it, and it is
 * one message: the clause's own, with what to write. This unit is built on demand by the ctest entry
 * `qb-io-test-unit-owned-callable-shares-itself`, which passes when the build fails with that message as its only
 * error. Built with `QB_CONTRACT_CONTROL`, the name is shared with `std::ref`: that unit is the target of the entry's
 * name, built and linked with the suite.
 */

#include <functional>
#include <memory>

#include <qb/utility/owned_callable.h>

namespace owned_callable_shares_itself_contract {
struct answer {};

struct completion : std::enable_shared_from_this<completion> {
    void
    operator()(answer &&) const {}
};

#ifdef QB_CONTRACT_CONTROL
using given = std::reference_wrapper<completion>;
#else
using given = completion &;
#endif
static_assert(qb::detail::owns_callable<given, answer &&>::value);
} // namespace owned_callable_shares_itself_contract

int
main() {
    return 0;
}
