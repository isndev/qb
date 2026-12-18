/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/destructible-in-handlers/not-an-io-object.cpp
 * @brief An `input<>` object -- a kind the opt-in does not cover -- that derives from `destructible_in_handlers<T>`
 *        does not compile (Huly QB-1284).
 *
 * `input<>`, `output<>`, `buffered_io<>` and the watchers hold no frame around their handlers: the base compiled on
 * them and did nothing, and the object destroyed in its handler was read after it. The base says where its class is
 * complete that it is not an io object the opt-in covers.
 * This unit is built on demand by the ctest entry `qb-io-test-unit-destructible-not-an-io-object`, which passes when the build fails with the
 * static_assert's message as its only error. Built with `QB_CONTRACT_CONTROL`, the reader has no such base: that
 * unit is the target of the entry's name, built and linked with the suite.
 */

#include <qb/io/async.h>
#include <qb/io/async/destructible.h>
#include <qb/io/protocol/text.h>
#include <qb/io/transport/tcp.h>

namespace destructible_not_an_io_object_contract {
using namespace qb::io;

class Reader
    : public async::input<Reader>
    , public transport::tcp
#ifndef QB_CONTRACT_CONTROL
    , public async::destructible_in_handlers<Reader> // an input<>: refused
#endif
{

public:
    using Protocol = qb::protocol::text::command<Reader>;
    void
    on(Protocol::message &&) {}
    void
    on(async::event::disconnected &&) {}
};

/// What makes and destroys one; never called.
[[maybe_unused]] inline void
make() {
    Reader reader;
    reader.start();
}
} // namespace destructible_not_an_io_object_contract

int
main() {
    return 0;
}
