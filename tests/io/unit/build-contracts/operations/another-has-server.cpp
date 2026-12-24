/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/operations/another-has-server.cpp
 * @brief A server's session whose class says it has no server does not compile (Huly QB-1284).
 *
 * 3.3.0 read the class's `has_server`: the session's end was told to nobody, and its server kept it.
 * The ctest entry `qb-io-test-unit-operations-another-has-server` builds this unit and passes when the static_assert's message
 * is its only error. With `QB_CONTRACT_CONTROL` the class says again what qb's base says, and the unit builds and links.
 */

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>

namespace operations_contract {

class server;

class object : public qb::io::use<object>::tcp::client<server> {
public:
#ifdef QB_CONTRACT_CONTROL
    static constexpr bool has_server = true;
#else
    static constexpr bool has_server = false;
#endif
    using Protocol = qb::protocol::text::command<object>;
    using client::client;
    void
    on(Protocol::message &&) {}
};

class server : public qb::io::use<server>::tcp::server<object> {
public:
    void
    on(object &) {}
};

} // namespace operations_contract

int
main() {
    operations_contract::server started;
    started.start();
    return 0;
}
