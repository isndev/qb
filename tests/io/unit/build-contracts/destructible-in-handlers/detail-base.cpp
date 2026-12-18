/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/destructible-in-handlers/detail-base.cpp
 * @brief A class derived directly from `detail::handler_destructible` -- the base of `destructible_in_handlers<T>`, a
 *        name of `detail` -- does not compile (Huly QB-1284).
 *
 * qb reads the opt-in from that base: derived from it directly, a class skipped every refusal of
 * `destructible_in_handlers<T>` -- on a class derived from a client that did not opt in, the opt-in was ignored without
 * a word, and the object destroyed in its handler was read after it. Only `destructible_in_handlers<T>` constructs
 * the base: the compiler's own access error, at the constructor of the class -- its one error, whatever the compiler
 * says of it (`private`, and the base's name).
 * This unit is built on demand by the ctest entry `qb-io-test-unit-destructible-detail-base`, which passes when the
 * build fails with that error as its only one. Built with `QB_CONTRACT_CONTROL`, the class derives from
 * `destructible_in_handlers<Client>`: that unit is the target of the entry's name, built and linked with the suite.
 */

#include <qb/io/async.h>
#include <qb/io/async/destructible.h>
#include <qb/io/protocol/text.h>

namespace destructible_detail_base_contract {
using namespace qb::io;

class Client
    : public use<Client>::tcp::client<>
#ifdef QB_CONTRACT_CONTROL
    , public async::destructible_in_handlers<Client> // the spelling honoured
#else
    , public async::detail::handler_destructible // the base's own base: refused
#endif
{

public:
    using Protocol = qb::protocol::text::command<Client>;

    Client() {}

    void
    on(Protocol::message &&) {}
};

/// What makes and destroys one; never called.
[[maybe_unused]] inline void
make() {
    Client client;
    client.start();
}
} // namespace destructible_detail_base_contract

int
main() {
    return 0;
}
