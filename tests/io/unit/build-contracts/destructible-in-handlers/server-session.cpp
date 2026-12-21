/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/destructible-in-handlers/server-session.cpp
 * @brief A server's session that derives from `destructible_in_handlers<T>` does not compile (Huly QB-1284).
 *
 * A session is shared-owned -- its server holds it, and its io dispatch holds a reference to it for its length --: it
 * is not destroyed inside its handlers, whatever it derives from. The base says so where its class is complete.
 * This unit is built on demand by the ctest entry `qb-io-test-unit-destructible-server-session`, which passes when the build fails with the
 * static_assert's message as its only error. Built with `QB_CONTRACT_CONTROL`, the session has no such base: that
 * unit is the target of the entry's name, built and linked with the suite.
 */

#include <qb/io/async.h>
#include <qb/io/async/destructible.h>
#include <qb/io/protocol/text.h>

namespace destructible_server_session_contract {
using namespace qb::io;

class Server;

class Session
    : public use<Session>::tcp::client<Server>
#ifndef QB_CONTRACT_CONTROL
    , public async::destructible_in_handlers<Session> // a server's session: refused
#endif
{

public:
    // A name in the program's class cannot turn a server session into a standalone client.
    static constexpr bool has_server = false;
    using Protocol                   = qb::protocol::text::command<Session>;
    explicit Session(Server &server);
    void
    on(Protocol::message &&) {}
};

class Server : public use<Server>::tcp::server<Session> {
public:
    void
    on(IOSession &) {}
};

Session::Session(Server &server)
    : client(server) {}

/// What makes a server and its sessions; never called.
[[maybe_unused]] inline void
make() {
    Server server;
    server.start();
}
} // namespace destructible_server_session_contract

int
main() {
    return 0;
}
