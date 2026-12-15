/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/qb_test_registered_event_access.h
 * @brief A test's door to the watcher behind a registered event's interface (Huly QB-1284).
 *
 * An object of qb-io keeps, for a watcher the loop owns, only its interface: `IRegisteredKernelEvent *` (the TCP
 * connector's `io_iface_`, which the test reads through qb_test_private_member.h). The watcher itself is
 * the private member `_event` of `listener::RegisteredKernelEvent<Event, Owner>`, which befriends the listener alone:
 * a connector carries no member a test alone would read. A test reaches `_event` by the one rule C++ gives for it --
 * the usual access checking does not apply to the names used to specify an explicit instantiation
 * ([temp.spec.general]): `QB_TEST_REGISTERED_EVENT_DOOR(Event, Owner)`, written once per owner type at namespace scope,
 * explicitly instantiates qb_test_private_member.h's door with the member pointer
 * `&RegisteredKernelEvent<Event, Owner>::_event`, as every door of that file. No shipped file names any of this.
 *
 * `registered_watcher<Event, Owner>(iface)` checks before it reads: `iface` must BE that concrete registered event --
 * a `dynamic_cast` of the interface, the cast being the fragile part, not the member pointer --; otherwise the case
 * fails loudly and nothing is read. With no door written for that owner the program does not link.
 */

#ifndef QB_TEST_REGISTERED_EVENT_ACCESS_H
#define QB_TEST_REGISTERED_EVENT_ACCESS_H

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include "qb_test_private_member.h"

namespace qb::io::test {

/// The tag of the watcher of `listener::RegisteredKernelEvent<Event, Owner>` for qb_test_private_member.h's door.
template <typename Event, typename Owner>
struct registered_event_member {
    using registered = qb::io::async::listener::RegisteredKernelEvent<Event, Owner>;
    using type       = Event registered::*;
};

/// The watcher behind `iface`, the registered event of `Owner` for `Event` -- or nullptr, with the case failed, when the
/// interface is no such event. nullptr, and nothing failed, for no interface.
template <typename Event, typename Owner>
[[nodiscard]] Event *
registered_watcher(qb::io::async::IRegisteredKernelEvent *iface) {
    if (iface == nullptr)
        return nullptr;
    using registered     = typename registered_event_member<Event, Owner>::registered;
    auto *const concrete = dynamic_cast<registered *>(iface);
    if (concrete == nullptr) {
        ADD_FAILURE() << "the interface is not the registered event the door was written for: nothing is read";
        return nullptr;
    }
    return &(concrete->*private_member<registered_event_member<Event, Owner>>::pointer);
}

} // namespace qb::io::test

/// The door for one owner type, written once at namespace scope (an explicit instantiation; see the file's note).
#define QB_TEST_REGISTERED_EVENT_DOOR(Event, ...)                                                                \
    template struct qb::io::test::private_member_door<qb::io::test::registered_event_member<Event, __VA_ARGS__>, \
                                                      &qb::io::async::listener::RegisteredKernelEvent<Event, __VA_ARGS__>::_event>

#endif // QB_TEST_REGISTERED_EVENT_ACCESS_H
