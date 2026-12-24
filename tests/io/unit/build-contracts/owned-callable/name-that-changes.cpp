/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/owned-callable/name-that-changes.cpp
 * @brief A callback connect given, by its name, a completion its call changes does not compile (Huly QB-1284).
 *
 * The connector owns its completion, so it would copy the name, and the program would read on its own object what the
 * copy alone was told. The refusal is `qb::detail::owns_callable`'s message (qb/utility/owned_callable.h), at the call:
 * what it asks of each callable is pinned by qb-io-test-unit-owned-callable; that the connector asks, and about the call
 * it makes, is held here. The completion takes the error, which is the call the connector makes, as an object that
 * is not const; it takes the socket alone as const, which would be accepted. This unit is built on demand by the ctest
 * entry `qb-io-test-unit-connect-name-that-changes`, which passes when the build fails with that message as its only
 * error. Built with `QB_CONTRACT_CONTROL`, the name is shared with `std::ref`, as the message says: that unit is the
 * target of the entry's name, built and linked with the suite.
 */

#include <functional>
#include <system_error>

#include <qb/io/async.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/uri.h>

namespace connect_name_that_changes_contract {
using qb::io::tcp::socket;

struct completion {
    int failures = 0;
    void
    operator()(socket &&, std::error_code const &error) {
        failures += error ? 1 : 0;
    }
    void
    operator()(socket &&) const {}
};

/// What instantiates the connector; never called.
[[maybe_unused]] inline void
open(qb::io::uri const &to, completion &name) {
#ifdef QB_CONTRACT_CONTROL
    qb::io::async::tcp::connect<socket>(to, std::ref(name));
#else
    qb::io::async::tcp::connect<socket>(to, name);
#endif
}
} // namespace connect_name_that_changes_contract

int
main() {
    return 0;
}
