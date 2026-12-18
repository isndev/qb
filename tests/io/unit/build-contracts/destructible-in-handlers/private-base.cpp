/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/destructible-in-handlers/private-base.cpp
 * @brief A class that derives from `destructible_in_handlers<T>` without `public` -- private, as the bases of a `class`
 *        are unless written otherwise -- does not compile (Huly QB-1284).
 *
 * qb reads the opt-in from the public bases of the class: a private one was ignored without a word, and the object
 * destroyed in its handler was read after it. The base says where its class is complete that it is not a public base.
 * This unit is built on demand by the ctest entry `qb-io-test-unit-destructible-private-base`, which passes when the build fails with the
 * static_assert's message as its only error. Built with `QB_CONTRACT_CONTROL`, the base is public: that
 * unit is the target of the entry's name, built and linked with the suite.
 */

#include <qb/io/async.h>
#include <qb/io/async/destructible.h>
#include <qb/io/protocol/text.h>

namespace destructible_private_base_contract {
using namespace qb::io;

class Client
    : public use<Client>::tcp::client<>
#ifdef QB_CONTRACT_CONTROL
    , public async::destructible_in_handlers<Client> // public: honoured
#else
    , async::destructible_in_handlers<Client> // private: refused
#endif
{

public:
    using Protocol = qb::protocol::text::command<Client>;
    void
    on(Protocol::message &&) {}
};

/// What makes and destroys one; never called.
[[maybe_unused]] inline void
make() {
    Client client;
    client.start();
}
} // namespace destructible_private_base_contract

int
main() {
    return 0;
}
