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
 * @brief What qb's headers pull: no system socket header where 3.3.0's pulled none, so no `<windows.h>` and its macros
 *        in a user's translation unit.
 *
 * `qb/io/async/listener.h` is in every qb-core translation unit, and every user's. A `#include <qb/io/config.h>` there
 * (f1835ecc, Huly QB-1284, for one function's getsockopt) brought the system's socket headers into all of them -- on
 * Windows `<winsock2.h>` and `<windows.h>`, whose macros (`far`, `near`, `small`, `min`, `max`...) break ordinary
 * code: the first Windows build of the composed train failed in qb-core's own `actor-id.cpp`, whose
 * `probe_slot ... far{far_slot}` met `far`, an empty macro of `<minwindef.h>` (root run 48443537651, MSVC 19.52).
 *
 * `<qb/core/Actor.h>` comes FIRST, under every arm: no `config.h`, no `<winsock2.h>` or `<windows.h>` on Windows
 * (`actor-id.cpp` built there before), no `<sys/socket.h>` on macOS. Then EVERY other header whose inclusion alone
 * reached neither `config.h` nor `<sys/socket.h>` at 466d3d55, under the `config.h` arm and the macOS one: that include
 * reached 32 of the 156 headers under `src/qb`, 20 of them outside `<qb/core/Actor.h>`'s closure -- `qb/main.h`,
 * `VirtualCore.h`, `TestKit.h`, the patterns -- which this file's first version did not hold (review X-SEAMS-H, d4).
 * The list was derived, not chosen: 112 headers (vendor and ev apart) whose inclusion alone, at 466d3d55 with every
 * feature on, defined neither `QB_IO_CONFIG_HPP` nor `_SYS_SOCKET_H_` -- guards, not paths: six protocol headers reach
 * `config.h` as `qb/io/protocol/../config.h` --, measured on macOS (`clang -E -dM` per header). A header that is an
 * `#error` without its feature stands under that feature's macro, as the census ran it with every feature off, with SSL
 * alone and with compression alone: 4 of them (review X-SEAMS-I, M1: listed bare, the unit stopped every build with
 * OpenSSL or zlib off, the `feature-gates` preset's). The list is FROZEN as that census measured it on 2026-12-10, by
 * scripts kept outside the repository -- the census, and a generator that refused a header that, in a configuration it
 * is listed for, did not preprocess or reached either header, at 466d3d55 or then --: this file's compilation is the
 * guard (review X-SEAMS-J, d4). No qb header in their closure includes another under a platform's condition (measured:
 * every qb include of the 124 files of that closure is taken on macOS), so the `config.h` arm holds on Linux and
 * Windows too. The Windows arms stay `<qb/core/Actor.h>`'s alone: `VirtualCore.h` includes `<windows.h>` on Windows, as
 * 3.3.0 did. A header added since is not in the list.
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

// clang-format off
#include <qb/actor.h>
#include <qb/actorid.h>
#include <qb/config.h>
#include <qb/core/ActorId.h>
#include <qb/core/CoreSet.h>
#include <qb/core/CoreStats.h>
#include <qb/core/DeadLetter.h>
#include <qb/core/DeathWatch.h>
#include <qb/core/Event.h>
#include <qb/core/ICallback.h>
#include <qb/core/Main.h>
#include <qb/core/Pipe.h>
#include <qb/core/TestKit.h>
#include <qb/core/VirtualCore.h>
#include <qb/core/detail/actor_id_pool.h>
#include <qb/core/detail/monotonic_wait.h>
#include <qb/core/metrics.h>
#include <qb/core/metrics_registry.h>
#include <qb/core/patterns.h>
#include <qb/core/patterns/aggregate.h>
#include <qb/core/patterns/discovery.h>
#include <qb/core/patterns/idempotency.h>
#include <qb/core/patterns/pubsub.h>
#include <qb/core/patterns/request.h>
#include <qb/core/patterns/resilience.h>
#include <qb/core/patterns/routing.h>
#include <qb/core/patterns/saga.h>
#include <qb/core/patterns/scatter.h>
#include <qb/core/patterns/spawn.h>
#include <qb/core/patterns/streaming.h>
#include <qb/core/patterns/supervisor.h>
#include <qb/coreset.h>
#include <qb/event.h>
#include <qb/icallback.h>
#include <qb/io.h>
#include <qb/io/async/coroutine.h>
#include <qb/io/async/coroutine/awaiter.h>
#include <qb/io/async/coroutine/cancellation.h>
#include <qb/io/async/coroutine/channel.h>
#include <qb/io/async/coroutine/combinators.h>
#include <qb/io/async/coroutine/generator.h>
#include <qb/io/async/coroutine/offload.h>
#include <qb/io/async/coroutine/promise_access.h>
#include <qb/io/async/coroutine/retry.h>
#include <qb/io/async/coroutine/scheduler.h>
#include <qb/io/async/coroutine/scope.h>
#include <qb/io/async/coroutine/shared_task.h>
#include <qb/io/async/coroutine/stream.h>
#include <qb/io/async/coroutine/sync.h>
#include <qb/io/async/coroutine/task.h>
#include <qb/io/async/coroutine/tracking.h>
#include <qb/io/async/coroutine/utils.h>
#include <qb/io/async/event/all.h>
#include <qb/io/async/event/base.h>
#include <qb/io/async/event/disconnected.h>
#include <qb/io/async/event/dispose.h>
#include <qb/io/async/event/eof.h>
#include <qb/io/async/event/eos.h>
#include <qb/io/async/event/extracted.h>
#include <qb/io/async/event/file.h>
#include <qb/io/async/event/handshake.h>
#include <qb/io/async/event/io.h>
#include <qb/io/async/event/pending_read.h>
#include <qb/io/async/event/pending_write.h>
#include <qb/io/async/event/signal.h>
#include <qb/io/async/event/timer.h>
#include <qb/io/async/listener.h>
#include <qb/io/async/protocol.h>
#include <qb/io/async/quic/events.h>
#ifdef QB_HAS_COMPRESSION // needs its feature: an #error without it
#include <qb/io/compression.h>
#endif
#include <qb/io/crypto.h>
#ifdef QB_HAS_SSL // needs its feature: an #error without it
#include <qb/io/crypto_jwt.h>
#endif
#include <qb/io/protocol/handshake.h>
#include <qb/io/quic/types.h>
#include <qb/io/reconnect.h>
#include <qb/io/system/ev_config.h>
#include <qb/io/system/file.h>
#include <qb/io/system/sys__utils.h>
#ifdef QB_HAS_SSL // needs its feature: an #error without it
#include <qb/io/tcp/ssl/context.h>
#endif
#ifdef QB_HAS_SSL // needs its feature: an #error without it
#include <qb/io/tcp/ssl/openssl_required.h>
#endif
#include <qb/main.h>
#include <qb/patterns.h>
#include <qb/string.h>
#include <qb/system/allocator/pipe.h>
#include <qb/system/allocator/region.h>
#include <qb/system/allocator/segmented_pipe.h>
#include <qb/system/allocator/slab.h>
#include <qb/system/allocator/thread_arena.h>
#include <qb/system/container/growable_ring.h>
#include <qb/system/container/ring_buffer.h>
#include <qb/system/container/unordered_map.h>
#include <qb/system/container/unordered_set.h>
#include <qb/system/cpu.h>
#include <qb/system/endian.h>
#include <qb/system/event/router.h>
#include <qb/system/lockfree/mpsc.h>
#include <qb/system/lockfree/mpsc_unbounded_queue.h>
#include <qb/system/lockfree/spinlock.h>
#include <qb/system/lockfree/spsc.h>
#include <qb/system/parse.h>
#include <qb/system/time.h>
#include <qb/testkit.h>
#include <qb/utility/abi.h>
#include <qb/utility/branch_hints.h>
#include <qb/utility/build_macros.h>
#include <qb/utility/compat.h>
#include <qb/utility/functional.h>
#include <qb/utility/nocopy.h>
#include <qb/utility/prefix.h>
#include <qb/utility/type_traits.h>
#include <qb/uuid.h>
// clang-format on

#if defined(QB_IO_CONFIG_HPP)
#error "a qb header that reached no <qb/io/config.h> at 466d3d55 reaches it now, and the system's socket headers with it"
#endif
#if defined(__APPLE__) && defined(_SYS_SOCKET_H_)
#error "a qb header that reached no <sys/socket.h> at 466d3d55 reaches it now (measured on macOS)"
#endif

#include <gtest/gtest.h>

// The check is the compilation above; this case makes the binary a registered test, so a lane that builds it says so.
TEST(ActorHeaderClosure, ActorHeaderPullsNoSystemSocketHeader) {
    SUCCEED() << "held at compile time: <qb/core/Actor.h> reached neither <qb/io/config.h> nor a system socket header";
}

TEST(ActorHeaderClosure, TheHeadersThatPulledNoSocketHeaderAt466d3d55PullNoneNow) {
    SUCCEED() << "held at compile time: 111 headers more, none reaching <qb/io/config.h>";
}
