/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/operations/pending-write-alone.cpp
 * @brief A session whose pendingWrite() is its own, and whose write() is qb's, does not compile where it is started (Huly QB-1284).
 *
 * 3.3.0 asked the class what is left to send, and sent its own queue: a class that counts its own messages under that name
 * had its answers withheld while it counted none.
 * The ctest entry `qb-io-test-unit-operations-pending-write-alone` builds this unit and passes when the static_assert's message is its
 * only error. With `QB_CONTRACT_CONTROL` the class supplies both, and the unit builds and links.
 */

#include <cstddef>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>

namespace operations_contract {

class object : public qb::io::use<object>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<object>;
    void
    on(Protocol::message &&) {}
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return 0;
    }
#ifdef QB_CONTRACT_CONTROL
    int
    write() noexcept {
        return 0; // the messages it counts: none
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
