/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/private_member.h
 * @brief A test's door to a private member, with nothing in a shipped header (Huly QB-1284).
 * A shipped header that befriends a test's struct names a test, and any translation unit that defines that struct reads
 * every private member -- two definitions being an undiagnosed violation of the one-definition rule. A test reaches a
 * private member instead by the rule C++ gives for it: the usual access checking does not apply to the names used to
 * specify an explicit instantiation ([temp.spec.general]). `private_member_door<Tag, &Class::member>`, explicitly
 * instantiated once at namespace scope, stores the member pointer in `private_member<Tag>::pointer` at static
 * initialisation; `Tag::type` is the member pointer's type. registered_event_access.h is the same rule for a registered
 * event's watcher.
 */

#ifndef QB_IO_TEST_PRIVATE_MEMBER_H
#define QB_IO_TEST_PRIVATE_MEMBER_H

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

#endif // QB_IO_TEST_PRIVATE_MEMBER_H
