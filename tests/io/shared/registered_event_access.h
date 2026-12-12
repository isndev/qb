/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/registered_event_access.h
 * @brief A test's door to the watcher behind a registered event's interface (Huly QB-1284).
 *
 * An object of qb-io keeps, for a watcher the loop owns, only its interface: `IRegisteredKernelEvent *` (the TCP
 * connector's `io_iface_`, which its own door, `tcp::detail::connector_test_access`, reads). The watcher itself is
 * the private member `_event` of `listener::RegisteredKernelEvent<Event, Owner>`, which befriends the listener alone:
 * a connector carries no member a test alone would read. A test reaches `_event` by the one rule C++ gives for it --
 * the usual access checking does not apply to the names used to specify an explicit instantiation
 * ([temp.spec.general]): `QB_TEST_REGISTERED_EVENT_DOOR(Event, Owner)`, written once per owner type at namespace scope,
 * explicitly instantiates `registered_event_door` with the member pointer `&RegisteredKernelEvent<Event, Owner>::_event`,
 * whose static data member stores it. No shipped file names any of this.
 *
 * `registered_watcher<Event, Owner>(iface)` checks before it reads: `iface` must BE that concrete registered event --
 * a `dynamic_cast` of the interface, the cast being the fragile part, not the member pointer --, and the door must have
 * been written for that owner; otherwise the case fails loudly and nothing is read.
 */

#ifndef QB_IO_TEST_REGISTERED_EVENT_ACCESS_H
#define QB_IO_TEST_REGISTERED_EVENT_ACCESS_H

#include <gtest/gtest.h>
#include <qb/io/async.h>

namespace qb::io::test {

/// The member pointer to the watcher of `listener::RegisteredKernelEvent<Event, Owner>`, once a door set it.
template <typename Event, typename Owner>
struct registered_event_member {
    using registered                         = qb::io::async::listener::RegisteredKernelEvent<Event, Owner>;
    static inline Event registered::*pointer = nullptr;
};

/// The door: explicitly instantiated with `&RegisteredKernelEvent<Event, Owner>::_event` (QB_TEST_REGISTERED_EVENT_DOOR),
/// it stores that member pointer at static initialisation.
template <typename Event, typename Owner, Event qb::io::async::listener::RegisteredKernelEvent<Event, Owner>::*Member>
struct registered_event_door {
    static inline bool const opened = (registered_event_member<Event, Owner>::pointer = Member, true);
};

/// The watcher behind `iface`, the registered event of `Owner` for `Event` -- or nullptr, with the case failed, when the
/// interface is no such event or no door was written for `Owner`. nullptr, and nothing failed, for no interface.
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
    auto const member = registered_event_member<Event, Owner>::pointer;
    if (member == nullptr) {
        ADD_FAILURE() << "no QB_TEST_REGISTERED_EVENT_DOOR was written for this owner";
        return nullptr;
    }
    return &(concrete->*member);
}

} // namespace qb::io::test

/// The door for one owner type, written once at namespace scope (an explicit instantiation; see the file's note).
#define QB_TEST_REGISTERED_EVENT_DOOR(Event, ...)                           \
    template struct qb::io::test::registered_event_door<Event, __VA_ARGS__, \
                                                        &qb::io::async::listener::RegisteredKernelEvent<Event, __VA_ARGS__>::_event>

#endif // QB_IO_TEST_REGISTERED_EVENT_ACCESS_H
