/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/operations/session-name.cpp
 * @brief A QUIC session's class that declares an id() -- or another of the eight names qb asks of a session's stream -- does
 *        not compile where its registry feeds it (Huly QB-1284).
 *
 * 3.3.0 asked the class: its answers were sent on the stream the class's id() named, or waited behind its pendingWrite().
 * Each ctest entry `qb-io-test-unit-operations-session-<name>` builds this unit with one `QB_CONTRACT_NAMES_<NAME>` and
 * passes when the static_assert's message is its only error. With `QB_CONTRACT_CONTROL` the class calls its member
 * something else, and the unit builds, links, and has its answer queued.
 */

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>

namespace operations_contract {

class object : public qb::io::use<object>::quic::session {
public:
    using Protocol = qb::protocol::text::command<object>;
    void
    on(Protocol::message &&) {
        publish("ok", std::size_t{2});
    }
    qb::allocator::pipe<char> notes;
#ifdef QB_CONTRACT_CONTROL
#define QB_CONTRACT_NAME(name) players_##name
#else
#define QB_CONTRACT_NAME(name) name
#endif
#if defined(QB_CONTRACT_NAMES_ID)
    std::uint64_t
    QB_CONTRACT_NAME(id)() const noexcept {
        return 777;
    }
#elif defined(QB_CONTRACT_NAMES_CONNECTION_ID)
    std::uint64_t
    QB_CONTRACT_NAME(connection_id)() const noexcept {
        return 42;
    }
#elif defined(QB_CONTRACT_NAMES_PENDING_WRITE)
    std::size_t
    QB_CONTRACT_NAME(pendingWrite)() const noexcept {
        return 0;
    }
#elif defined(QB_CONTRACT_NAMES_OUT)
    auto &
    QB_CONTRACT_NAME(out)() noexcept {
        return notes;
    }
#elif defined(QB_CONTRACT_NAMES_PENDING_READ)
    std::size_t
    QB_CONTRACT_NAME(pendingRead)() const noexcept {
        return 0;
    }
#elif defined(QB_CONTRACT_NAMES_APPEND)
    bool
    QB_CONTRACT_NAME(append)(std::string_view octets) {
        notes << octets;
        return true;
    }
#elif defined(QB_CONTRACT_NAMES_PROCESS)
    bool
    QB_CONTRACT_NAME(process)() noexcept {
        return true;
    }
#elif defined(QB_CONTRACT_NAMES_DISPOSE)
    void
    QB_CONTRACT_NAME(dispose)() noexcept {
        notes.reset();
    }
#else
#error "one of the eight names"
#endif
};

struct registry : qb::io::async::quic::io_handler<registry, object> {
    using io_handler::feed_stream_data;
};

} // namespace operations_contract

int
main() {
    operations_contract::registry sessions;
    auto *const                   session = sessions.registerSession(5, 4);
    return session && sessions.feed_stream_data({5, 4, "a\n", false})
                   && session->qb::io::use<operations_contract::object>::quic::session::pendingWrite() == 2
               ? 0
               : 1;
}
