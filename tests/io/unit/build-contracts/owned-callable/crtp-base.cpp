/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/owned-callable/crtp-base.cpp
 * @brief A callable given to a door by the name of a CRTP base does not compile (Huly QB-1284).
 *
 * The base answers for the class derived from it, and its copy would be the base alone, read as the whole object: what
 * `std::move(name)` takes too, so the message does not propose it.
 * The refusal is `qb::detail::owns_callable`'s (qb/utility/owned_callable.h), asked here as a door asks it, and it is
 * one message: the clause's own, with what to write. This unit is built on demand by the ctest entry
 * `qb-io-test-unit-owned-callable-crtp-base`, which passes when the build fails with that message as its only error.
 * Built with `QB_CONTRACT_CONTROL`, the name is shared with `std::ref`: that unit is the target of the entry's name,
 * built and linked with the suite.
 */

#include <functional>

#include <qb/utility/owned_callable.h>

namespace owned_callable_crtp_base_contract {
struct answer {};

template <typename Derived>
struct step {
    void
    operator()(answer &&) const {
        static_cast<Derived const &>(*this).done();
    }
};
struct completion : step<completion> {
    int answers = 1;
    void
    done() const {}
};

#ifdef QB_CONTRACT_CONTROL
using given = std::reference_wrapper<step<completion>>;
#else
using given = step<completion> &;
#endif
static_assert(qb::detail::owns_callable<given, answer &&>::value);
} // namespace owned_callable_crtp_base_contract

int
main() {
    return 0;
}
