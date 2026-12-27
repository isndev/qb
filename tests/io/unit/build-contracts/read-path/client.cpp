/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

/**
 * @file unit/build-contracts/read-path/client.cpp
 * @brief A client that declares every handler of a read: its dispatch tells one of the last two at the end of each read.
 *        Compiled and read, never run (check.cmake).
 */

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>

extern "C" void qb_contract_after_a_read(void const *, std::size_t) noexcept;
extern "C" void qb_contract_handler(void const *, std::size_t) noexcept;

namespace {

class Client : public qb::io::use<Client>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<Client>;

    void
    on(Protocol::message &&message) {
        qb_contract_handler(&message, 0);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        qb_contract_handler(this, 1);
    }
    void
    on(qb::io::async::event::eof &&) {
        qb_contract_after_a_read(this, 2);
    }
    void
    on(qb::io::async::event::eos &&) {
        qb_contract_handler(this, 3);
    }
    void
    on(qb::io::async::event::pending_read &&) {
        qb_contract_after_a_read(this, 4);
    }
    void
    on(qb::io::async::event::pending_write &&) {
        qb_contract_handler(this, 5);
    }
};

} // namespace

void
qb_contract_run() {
    Client client;
    client.start();
    qb::io::async::run();
}
