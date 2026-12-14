/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/qb_test_private_member.h
 * @brief A test's door to a private member, with nothing in a shipped header (Huly QB-1284).
 * A shipped header that befriends a test's struct names a test, and any translation unit that defines that struct reads
 * every private member -- two definitions being an undiagnosed violation of the one-definition rule. A test reaches a
 * private member instead by the rule C++ gives for it: the usual access checking does not apply to the names used to
 * specify an explicit instantiation ([temp.spec.general]). `private_member_door<Tag, &Class::member>`, explicitly
 * instantiated once at namespace scope, stores the member pointer in `private_member<Tag>::pointer` at static
 * initialisation; `Tag::type` is the member pointer's type. qb_test_registered_event_access.h is the same rule for a
 * registered event's watcher. Both are on the include path of every test qb_add_test() builds -- qb's own and a module's
 * (qb_register_module_test()) -- through qb-test-main (cmake/qbTestMain.cmake): `#include "qb_test_private_member.h"`.
 *
 *     struct endpoint_io_event { using type = qb::io::async::event::io *qb::io::async::quic::endpoint::*; };
 *     template struct qb::io::test::private_member_door<endpoint_io_event, &qb::io::async::quic::endpoint::_io_event>;
 *     auto *watcher = ep.*qb::io::test::private_member<endpoint_io_event>::pointer;
 *
 * The tag and the explicit instantiation at namespace scope -- the instantiation outside any namespace but the
 * template's own enclosing ones --, the read anywhere after.
 */

#ifndef QB_TEST_PRIVATE_MEMBER_H
#define QB_TEST_PRIVATE_MEMBER_H

namespace qb::io::test {

/// The member pointer `Tag` names, once its door was instantiated; nullptr before.
template <typename Tag>
struct private_member {
    static inline typename Tag::type pointer = nullptr;
};

/// The door: explicitly instantiated with `&Class::member`, it stores that member pointer at static initialisation.
template <typename Tag, typename Tag::type Member>
struct private_member_door {
    static inline bool const opened = (private_member<Tag>::pointer = Member, true);
};

} // namespace qb::io::test

#endif // QB_TEST_PRIVATE_MEMBER_H
