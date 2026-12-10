/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/actor-header-closure.cpp
 * @brief What `<qb/core/Actor.h>` pulls: no system socket header, so no `<windows.h>` in a user's translation unit.
 *
 * `qb/io/async/listener.h` is in every qb-core translation unit, and every user's. A `#include <qb/io/config.h>` there
 * (f1835ecc, Huly QB-1284, for one function's getsockopt) brought the system's socket headers into all of
 * them -- on Windows `<winsock2.h>` and `<windows.h>`, whose macros (`far`, `near`, `small`, `min`, `max`...) break
 * ordinary code: the first Windows build of the composed train failed in qb-core's own `actor-id.cpp`, whose
 * `probe_slot ... far{far_slot}` met `far`, an empty macro of `<minwindef.h>` (root run 48443537651, MSVC 19.52). This
 * translation unit includes `<qb/core/Actor.h>` FIRST and refuses to compile if config.h, or a socket header that
 * 3.3.0's closure did not reach, came with it: the check holds on every platform, Windows not needed (red at
 * abbc2390 on macOS: config.h and 35 system socket headers in the closure, none in 466d3d55's).
 */

#include <qb/core/Actor.h>

#if defined(QB_IO_CONFIG_HPP)
#error "<qb/core/Actor.h> reached <qb/io/config.h>, and with it the system's socket headers (<windows.h> on Windows)"
#endif
#if defined(_WIN32) && (defined(_WINSOCK2API_) || defined(_WINDOWS_) || defined(far))
#error "<qb/core/Actor.h> reached <winsock2.h> or <windows.h>: their macros (far, near, min, max...) break user code"
#endif
#if defined(__APPLE__) && defined(_SYS_SOCKET_H_)
#error "<qb/core/Actor.h> reached <sys/socket.h>, which 3.3.0's closure did not (measured on macOS)"
#endif

#include <gtest/gtest.h>

// The check is the compilation above; this case makes the binary a registered test, so a lane that builds it says so.
TEST(ActorHeaderClosure, ActorHeaderPullsNoSystemSocketHeader) {
    SUCCEED() << "held at compile time: <qb/core/Actor.h> reached neither <qb/io/config.h> nor a system socket header";
}
