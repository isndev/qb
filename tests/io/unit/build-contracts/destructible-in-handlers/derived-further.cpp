/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/destructible-in-handlers/derived-further.cpp
 * @brief A class DERIVED from the one named to qb's io template that names itself to `destructible_in_handlers<T>`
 *        does not compile (Huly QB-1284).
 *
 * qb calls the handlers of the class named to its template, and reads the opt-in of that class: the base added one
 * class further down was ignored without a word, and the object destroyed in its handler was read after it -- a
 * heap-use-after-free in `process_messages()` and in `dispose()`. The base names its class, and says where that class
 * is complete that it is not the one qb calls.
 * This unit is built on demand by the ctest entry `qb-io-test-unit-destructible-derived-further`, which passes when the build fails with the
 * static_assert's message as its only error. Built with `QB_CONTRACT_CONTROL`, the class named to qb's template opts in,
 * and the class derived from it is seen through it: that unit is the target of the entry's name, built and linked with
 * the suite.
 */

#include <qb/io/async.h>
#include <qb/io/async/destructible.h>
#include <qb/io/protocol/text.h>

namespace destructible_derived_further_contract {
using namespace qb::io;

#ifdef QB_CONTRACT_CONTROL
/// The class named to qb's template opts in: honoured.
class Client
    : public use<Client>::tcp::client<>
    , public async::destructible_in_handlers<Client> {
public:
    using Protocol    = qb::protocol::text::command<Client>;
    virtual ~Client() = default;
    void
    on(Protocol::message &&) {}
};
class Leaf : public Client {};
#else
class Client : public use<Client>::tcp::client<> {
public:
    using Protocol    = qb::protocol::text::command<Client>;
    virtual ~Client() = default;
    void
    on(Protocol::message &&) {}
};
/// Derived from the class named to qb's template, and names itself: refused.
class Leaf
    : public Client
    , public async::destructible_in_handlers<Leaf> {};
#endif

/// What makes and destroys one; never called.
[[maybe_unused]] inline void
make() {
    Leaf leaf;
    leaf.start();
}
} // namespace destructible_derived_further_contract

int
main() {
    return 0;
}
