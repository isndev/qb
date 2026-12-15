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
 * instantiated once at namespace scope, DEFINES the function that returns the member pointer, and
 * `private_member<Tag>::pointer` is initialised from that function's value; `Tag::type` is the member pointer's type.
 * The only object here is the one a test reads, so its initialisation comes before its first read
 * ([basic.start.dynamic]: an inline variable's happens before any use of that variable). The door itself holds no
 * object: an inline variable nothing uses may never be initialised at all, and a pointer stored by such a one's
 * initialiser stays null where the implementation takes that leave -- a read through it reads beside the object. A tag
 * read with no door written does not link. qb_test_registered_event_access.h is the same rule for a registered event's
 * watcher. Both are on the include path of every test qb_add_test() builds -- qb's own and a module's
 * (qb_register_module_test()) -- through qb-test-main (cmake/qbTestMain.cmake): `#include "qb_test_private_member.h"`.
 *
 *     struct endpoint_io_event { using type = qb::io::async::event::io *qb::io::async::quic::endpoint::*; };
 *     template struct qb::io::test::private_member_door<endpoint_io_event, &qb::io::async::quic::endpoint::_io_event>;
 *     auto *watcher = ep.*qb::io::test::private_member<endpoint_io_event>::pointer;
 *
 * The tag and the explicit instantiation at namespace scope -- the instantiation outside any namespace but the
 * template's own enclosing ones --, the read anywhere in the translation unit, before the instantiation or after.
 */

#ifndef QB_TEST_PRIVATE_MEMBER_H
#define QB_TEST_PRIVATE_MEMBER_H

namespace qb::io::test {

/// What a door's function is found by: the key declares it, the door defines it (argument-dependent lookup reaches a
/// friend through the class that declared it, and through nothing else).
template <typename Tag>
struct private_member_key {
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnon-template-friend" // one function a tag is what is meant
#endif
    friend constexpr typename Tag::type qb_test_private_member(private_member_key) noexcept;
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
};

/// The door: explicitly instantiated with `&Class::member`, it defines the function that returns that member pointer.
template <typename Tag, typename Tag::type Member>
struct private_member_door {
    friend constexpr typename Tag::type
    qb_test_private_member(private_member_key<Tag>) noexcept {
        return Member;
    }
};

/// The member pointer `Tag` names, the value of its door's function: this object is the one a test reads, so it is
/// initialised before that read. With no door written its initialiser calls a function nothing defines: no link.
template <typename Tag>
struct private_member {
    static inline typename Tag::type const pointer = qb_test_private_member(private_member_key<Tag>{});
};

} // namespace qb::io::test

#endif // QB_TEST_PRIVATE_MEMBER_H
