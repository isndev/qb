/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/coroutine/queued-wake-teardown.cpp
 * @brief A coroutine of the program's own type may be destroyed at any step of any wait of qb-io (Huly QB-1292).
 *
 * One case a wait; qb_test_queued_wake.h says what each one does. In 3.3.0 each of these waits left the handle of the
 * destroyed coroutine in the queue, and the loop resumed a frame that was gone.
 */

#include <chrono>
#include <coroutine>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/udp/socket.h>

#include "qb_test_queued_wake.h"

namespace queued_wake_teardown_test {

using namespace qb::io::async;
using namespace std::chrono_literals;

using qb::test::queued_wake::wait_on;

struct QueuedWakeTeardown : qb::test::queued_wake::Teardown {};

task<int>
seven() {
    co_return 7;
}
task<int>
seven_after(async_event &go) {
    co_await go.wait();
    co_return 7;
}
task<void>
nothing_after(async_event &go) {
    co_await go.wait();
}
template <typename Task>
std::vector<Task>
two(Task first, Task second) {
    std::vector<Task> both;
    both.push_back(std::move(first));
    both.push_back(std::move(second));
    return both;
}

struct cancellable_wait {
    async_event        go;
    cancellation_token token;
};

auto const set = [](async_event &go) {
    go.set();
};

/// A lock nobody holds.
template <typename Awaiter>
bool
taken_at_once(Awaiter &&lock) {
    if (!lock.await_ready())
        return false;
    lock.await_resume();
    return true;
}

QB_EVERY_STEP_OF(QueuedWakeTeardown, AYield, [] { return wait_on([] { return sleep(0ms); }); })
QB_EVERY_STEP_OF(QueuedWakeTeardown, ASleep, [] { return wait_on([] { return sleep(1ms); }); })
QB_EVERY_STEP_OF(QueuedWakeTeardown, AYieldThatReadsAToken, [] { return wait_on([] { return yield_or_cancel(cancellation_token{}); }); })
QB_EVERY_STEP_OF(QueuedWakeTeardown, AnOffloadedCall, [] { return wait_on([] { return offload([] { return 7; }); }); })
QB_EVERY_STEP_OF(QueuedWakeTeardown, AnAsyncOperation, [] {
    auto told = std::make_shared<std::function<void(int)>>();
    return wait_on(
        told, [](std::function<void(int)> &tell) { return async_awaiter<int>([&tell](auto done) { tell = std::move(done); }); },
        [](std::function<void(int)> &tell) { tell(7); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ASocket, [] {
    auto socket = std::make_shared<qb::io::udp::socket>();
    EXPECT_EQ(socket->bind_v4(0, "127.0.0.1"), 0);
    return wait_on(
        socket, [](qb::io::udp::socket &s) { return socket_awaiter(s.native_handle(), EV_WRITE, listener::current.loop()); },
        [](qb::io::udp::socket &) {});
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ACancellation, [] {
    return wait_on(
        std::make_shared<cancellable_wait>(), [](cancellable_wait &c) { return check_cancelled(c.token); },
        [](cancellable_wait &c) { c.token.cancel(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AnEvent,
                 [] { return wait_on(std::make_shared<async_event>(), [](async_event &go) { return go.wait(); }, set); })
QB_EVERY_STEP_OF(QueuedWakeTeardown, ALatch, [] {
    return wait_on(
        std::make_shared<async_latch>(1), [](async_latch &latch) { return latch.wait(); }, [](async_latch &latch) { latch.count_down(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AMutex, [] {
    auto mutex = std::make_shared<async_mutex>();
    EXPECT_TRUE(mutex->try_lock());
    return wait_on(mutex, [](async_mutex &m) { return m.lock(); }, [](async_mutex &m) { m.unlock(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ASemaphore, [] {
    auto permit = std::make_shared<semaphore>(1);
    EXPECT_TRUE(permit->try_acquire());
    return wait_on(permit, [](semaphore &s) { return s.acquire(); }, [](semaphore &s) { s.release(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AReadLock, [] {
    auto lock = std::make_shared<async_rw_lock>();
    EXPECT_TRUE(taken_at_once(lock->lock_write()));
    return wait_on(lock, [](async_rw_lock &l) { return l.lock_read(); }, [](async_rw_lock &l) { l.unlock_write(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AWriteLock, [] {
    auto lock = std::make_shared<async_rw_lock>();
    EXPECT_TRUE(taken_at_once(lock->lock_read()));
    return wait_on(lock, [](async_rw_lock &l) { return l.lock_write(); }, [](async_rw_lock &l) { l.unlock_read(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AReceive, [] {
    return wait_on(
        std::make_shared<channel<int>>(1), [](channel<int> &ch) { return ch.recv(); }, [](channel<int> &ch) { EXPECT_TRUE(ch.try_send(7)); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ASend, [] {
    auto full = std::make_shared<channel<int>>(1);
    EXPECT_TRUE(full->try_send(1));
    return wait_on(full, [](channel<int> &ch) { return ch.send(2); }, [](channel<int> &ch) { EXPECT_TRUE(ch.try_recv()); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ASelect, [] {
    return wait_on(
        std::make_shared<channel<int>>(1), [](channel<int> &ch) { return select(ch); }, [](channel<int> &ch) { EXPECT_TRUE(ch.try_send(7)); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ASelectOverAVector, [] {
    return wait_on(
        std::make_shared<channel<int>>(1), [](channel<int> &ch) { return select(std::vector<channel<int> *>{&ch}); },
        [](channel<int> &ch) { EXPECT_TRUE(ch.try_send(7)); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ACancellableValue, [] {
    return wait_on(
        std::make_shared<cancellable_wait>(), [](cancellable_wait &c) { return make_cancellable(seven_after(c.go), c.token); },
        [](cancellable_wait &c) { c.go.set(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ACancellableVoid, [] {
    return wait_on(
        std::make_shared<cancellable_wait>(), [](cancellable_wait &c) { return make_cancellable(nothing_after(c.go), c.token); },
        [](cancellable_wait &c) { c.go.set(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ACancellableValueThatIsCancelled, [] {
    return wait_on(
        std::make_shared<cancellable_wait>(), [](cancellable_wait &c) { return make_cancellable(seven_after(c.go), c.token); },
        [](cancellable_wait &c) { c.token.cancel(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ACancellableVoidThatIsCancelled, [] {
    return wait_on(
        std::make_shared<cancellable_wait>(), [](cancellable_wait &c) { return make_cancellable(nothing_after(c.go), c.token); },
        [](cancellable_wait &c) { c.token.cancel(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AWhenAll, [] {
    return wait_on(std::make_shared<async_event>(), [](async_event &go) { return when_all(seven_after(go), nothing_after(go)); }, set);
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AWhenAllOverAVector, [] {
    return wait_on(std::make_shared<async_event>(), [](async_event &go) { return when_all(two(seven_after(go), seven())); }, set);
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AWhenAny, [] {
    return wait_on(std::make_shared<async_event>(), [](async_event &go) { return when_any(seven_after(go), nothing_after(go)); }, set);
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AWhenAnyOverAVector, [] {
    return wait_on(std::make_shared<async_event>(), [](async_event &go) { return when_any(two(seven_after(go), seven_after(go))); }, set);
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AValueWithATimeout, [] {
    return wait_on(std::make_shared<async_event>(), [](async_event &go) { return coro_with_timeout(seven_after(go), 1h); }, set);
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AVoidWithATimeout, [] {
    return wait_on(std::make_shared<async_event>(), [](async_event &go) { return coro_with_timeout(nothing_after(go), 1h); }, set);
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AValueThatTimesOut, [] {
    return wait_on(
        std::make_shared<async_event>(), [](async_event &go) { return coro_with_timeout(seven_after(go), 1ms); }, [](async_event &) {});
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, AVoidThatTimesOut, [] {
    return wait_on(
        std::make_shared<async_event>(), [](async_event &go) { return coro_with_timeout(nothing_after(go), 1ms); }, [](async_event &) {});
})

template <typename T>
struct shared {
    async_event    go;
    shared_task<T> task;
};
QB_EVERY_STEP_OF(QueuedWakeTeardown, ASharedValue, [] {
    auto state  = std::make_shared<shared<int>>();
    state->task = make_shared_task(seven_after(state->go));
    return wait_on(state, [](shared<int> &s) { return s.task; }, [](shared<int> &s) { s.go.set(); });
})
QB_EVERY_STEP_OF(QueuedWakeTeardown, ASharedVoid, [] {
    auto state  = std::make_shared<shared<void>>();
    state->task = make_shared_task(nothing_after(state->go));
    return wait_on(state, [](shared<void> &s) { return s.task; }, [](shared<void> &s) { s.go.set(); });
})

/// A listener whose backlog completes the connects: nothing is accepted.
struct server {
    qb::io::tcp::listener listener;
    qb::io::uri           uri;

    server() {
        EXPECT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        uri = qb::io::uri{"tcp://127.0.0.1:" + std::to_string(listener.local_endpoint().port())};
    }
};
struct plain {
    static constexpr bool enabled = true;
    tcp::starttls_action
    advance(qb::io::tcp::socket &, int) {
        return tcp::starttls_action::keep_plaintext;
    }
};
auto const nothing = [](server &) {
};

QB_EVERY_STEP_OF(QueuedWakeTeardown, AConnect,
                 [] { return wait_on(std::make_shared<server>(), [](server &s) { return tcp::connect(s.uri, 5s); }, nothing); })
QB_EVERY_STEP_OF(QueuedWakeTeardown, AConnectWithItsSocket, [] {
    return wait_on(std::make_shared<server>(), [](server &s) { return tcp::connect_with_socket(qb::io::tcp::socket{}, s.uri, 5s); }, nothing);
})
#ifdef QB_HAS_SSL
QB_EVERY_STEP_OF(QueuedWakeTeardown, AConnectThatNegotiates, [] {
    return wait_on(
        std::make_shared<server>(), [](server &s) { return tcp::starttls_connect<qb::io::transport::stcp, plain>(s.uri, 5s, false); }, nothing);
})
#endif

} // namespace queued_wake_teardown_test
