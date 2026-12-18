/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/destructible-in-handlers/named-twice.cpp
 * @brief A client that opts in, and whose mixin opts in too -- for itself -- does not compile (Huly QB-1284).
 *
 * With the base twice among its bases a class was not "derived from it" for qb -- the conversion is ambiguous --, and
 * the opt-in was ignored without a word. Each `destructible_in_handlers<T>` names its class: the mixin's names a class
 * that is no io object, which is what its base says where the mixin is complete. (A mixin that names the CLIENT does
 * not compile either: only the class named constructs the base -- the compiler's access error, held by
 * tests/io/system/tcp/destroyed-in-handler.cpp.)
 * This unit is built on demand by the ctest entry `qb-io-test-unit-destructible-named-twice`, which passes when the build fails with the
 * static_assert's message as its only error. Built with `QB_CONTRACT_CONTROL`, the mixin has no such base and the client opts in once: that
 * unit is the target of the entry's name, built and linked with the suite.
 */

#include <qb/io/async.h>
#include <qb/io/async/destructible.h>
#include <qb/io/protocol/text.h>

namespace destructible_named_twice_contract {
using namespace qb::io;

#ifdef QB_CONTRACT_CONTROL
struct Mixin {};
#else
/// A mixin of the program's that opts in for itself: no io object, refused.
struct Mixin : async::destructible_in_handlers<Mixin> {};
#endif

class Client
    : public use<Client>::tcp::client<>
    , public async::destructible_in_handlers<Client>
    , public Mixin {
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
} // namespace destructible_named_twice_contract

int
main() {
    return 0;
}
