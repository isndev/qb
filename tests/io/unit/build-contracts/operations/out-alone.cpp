/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/operations/out-alone.cpp
 * @brief A session whose out() is its own, and whose write() is qb's, does not compile where it is started (Huly QB-1284).
 *
 * 3.3.0 appended what the class published to the queue the class returned, and sent its own.
 * The ctest entry `qb-io-test-unit-operations-out-alone` builds this unit and passes when the static_assert's message is its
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
    qb::allocator::pipe<char> queue;
    auto &
    out() noexcept {
        return queue;
    }
#ifdef QB_CONTRACT_CONTROL
    int
    write() noexcept {
        const int sent = transport().write(queue.begin(), queue.size());
        if (sent > 0)
            queue.free_front(static_cast<std::size_t>(sent));
        return sent;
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
