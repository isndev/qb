/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/operations/pending-read-alone.cpp
 * @brief A datagram server whose pendingRead() is its own, and whose read() is qb's, does not compile where it is started (Huly QB-1284).
 *
 * 3.3.0 asked the class what a read left, and read into its own buffer: a class that counts its own messages under that name
 * had an incomplete datagram kept for the next sender's while it counted none.
 * The ctest entry `qb-io-test-unit-operations-pending-read-alone` builds this unit and passes when the static_assert's message is its
 * only error. With `QB_CONTRACT_CONTROL` the class supplies both, and the unit builds and links.
 */

#include <cstddef>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>

namespace operations_contract {

class object : public qb::io::use<object>::udp::server {
public:
    using Protocol = qb::protocol::text::command<object>;
    void
    on(Protocol::message &&) {}
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return 0;
    }
#ifdef QB_CONTRACT_CONTROL
    int
    read() noexcept {
        return server::read();
    }
#endif
};

} // namespace operations_contract

int
main() {
    operations_contract::object started;
    started.start();
    return 0;
}
