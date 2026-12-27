/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/part/two-of-one-kind.cpp
 * @brief A class that has two specializations of ONE of the bases qb asks for, and says nothing of the name asked, does
 *        not compile where the name is asked (Huly QB-1284).
 *
 * The two answer `qb::detail::part` as none does: the class is asked itself, where the name both declare is ambiguous.
 * That holds for two that are not public, which no conversion finds and which say themselves that they are bases of the
 * class: neither is taken for the other.
 * This unit is built on demand by the ctest entry `qb-io-test-unit-part-two-of-one-kind`, which passes when the build
 * fails with the compiler's message for an ambiguous name as its only error -- a unit that compiles, or one refused for
 * another reason too, fails it. Built with `QB_CONTRACT_CONTROL`, the class has one of the two: that unit is the target of
 * the entry's name, built and linked with the suite, so the contract's unit is otherwise sound.
 */

#include <qb/io/async.h>
#include <qb/utility/part.h>

namespace part_contract {

struct first_half {};
struct second_half {};

template <typename T>
bool asked(T &on);

#ifdef QB_CONTRACT_CONTROL
struct object : private qb::io::async::io<first_half> {}; // one, that is not public: found
#else
struct object // two of one kind: the name is asked of the class, by every compiler
    : private qb::io::async::io<first_half>
    , private qb::io::async::io<second_half> {
    // Who asks may name them: Visual Studio 2022's compiler adds that it may not to its message (Huly QB-1360).
    template <typename T>
    friend bool asked(T &on);
};
#endif

/// Where the class is asked: whether it is connected.
template <typename T>
bool
asked(T &on) {
    return qb::io::async::detail::io_base(on).is_connected();
}

template bool asked<object>(object &);

} // namespace part_contract

int
main() {
    return 0;
}
