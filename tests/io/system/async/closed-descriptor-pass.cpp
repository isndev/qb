/**
 * @file qb/tests/io/system/async/closed-descriptor-pass.cpp
 * @brief A pass of the event loop after a watched descriptor was closed reports what is ready, and waits (Huly
 *        QB-1283).
 *
 * A watcher stopped before its descriptor is closed leaves the loop a change for its next pass -- the removal of the
 * descriptor's filter --, and that change finds the descriptor gone: no filter on macOS (ENOENT -- XNU drops a
 * descriptor's filters at close and looks for no descriptor to delete one), no descriptor on FreeBSD and OpenBSD
 * (EBADF), and no filter wherever the number was taken by a new descriptor. On kqueue a kevent() call whose changes met
 * an error returns that error alone, neither scanning for what is ready nor waiting: the pass reported nothing, not
 * even the socket writable beside it, and a blocking pass returned at once, its timer unfired. Found as a quic-adapter
 * case red on macOS alone (2 of 4 runs of qb's cmake lane): a NOWAIT pass that should have retried a credit drain on
 * EV_WRITE invoked nothing. kqueue is the default backend on macOS and NetBSD. On io_uring the blocking case found a
 * defect of its own: stopping a watcher submits a POLL_REMOVE whose completions are posted at once, and the blocking
 * pass after it ended without sleeping (linux aio, which qb builds only with QB_EV_USE_LINUXAIO, had the same: qev's
 * test-loops and test-linux-internals hold it). Every case runs under whichever backend the run selects. The ready case
 * holds the other half of io_uring's fix: a completion that tells something still ends the pass at once. On epoll a
 * watcher stopped on a descriptor that stays open and ready ended the next blocking pass at once: epoll takes such a
 * descriptor out of the kernel's set only at the event that follows the stop, and that event fed nobody (review 52,
 * m3; a pipe left readable, a regular file on epoll's EPERM list -- the stopped-ready cases). The kill
 * cases, compiled in a build without assertions, hold the cut of a pass that killed a descriptor (epoll's waited its
 * timeout until the loop cut it; kqueue's retry must not wait after a kill) and the restart: a killed watcher started
 * again was never asked for again on epoll, kqueue and io_uring until fd_kill asked for it -- poll and select told it
 * again, and are its controls. The matrix (QB_IO_EV_TEST_BACKENDS) runs this binary under epoll and io_uring on Linux
 * in CI, poll and select by hand; macOS runs it once, under its default kqueue. An unbound datagram socket is never
 * readable here and always writable: a pass reports it exactly once.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <chrono>
#include <cstdio>
#include <string>

#include <fcntl.h>      // ::open
#include <netinet/in.h> // AF_INET
#include <sys/socket.h> // ::socket
#include <unistd.h>     // ::close

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/listener.h>

namespace closed_descriptor_pass_test {

struct Told {
    int times  = 0;
    int events = 0;

    void
    on_io(ev::io &, int const revents) {
        ++times;
        events |= revents;
    }

    void
    on_timer(ev::timer &, int) {
        ++times;
    }
};

[[nodiscard]] int
datagram_socket() {
    return ::socket(AF_INET, SOCK_DGRAM, 0);
}

[[nodiscard]] std::string
backend_of(qb::io::async::listener const &handler) {
    return "ev_backend() " + std::to_string(ev_backend(handler.loop()))
           + ": select 1, poll 2, epoll 4, kqueue 8, port 32, linux aio 64, io_uring 128";
}

} // namespace closed_descriptor_pass_test

using closed_descriptor_pass_test::Told;

/**
 * @test The pass after a watched descriptor was closed still reports the socket writable beside it
 * @brief The closed descriptor's filter removal fails (ENOENT on macOS, EBADF on FreeBSD and OpenBSD); on kqueue that
 *        pass reported nothing.
 */
TEST(ClosedDescriptorPass, APassAfterAWatchedDescriptorWasClosedReportsWhatIsReady) {
    qb::io::async::listener handler;
    Told                    readable;
    Told                    writable;
    int const               closed = closed_descriptor_pass_test::datagram_socket();
    int const               ready  = closed_descriptor_pass_test::datagram_socket();
    ASSERT_GE(closed, 0);
    ASSERT_GE(ready, 0);
    ev::io on_closed(handler.loop());
    ev::io on_ready(handler.loop());
    on_closed.set<Told, &Told::on_io>(&readable);
    on_ready.set<Told, &Told::on_io>(&writable);
    on_closed.start(closed, ev::READ);
    on_ready.start(ready, ev::WRITE);
    handler.run(EVRUN_NOWAIT); // the backend learns both
    ASSERT_EQ(writable.times, 1) << closed_descriptor_pass_test::backend_of(handler);
    on_closed.stop(); // the filter's removal is left for the next pass ...
    ::close(closed);  // ... which finds the descriptor gone
    handler.run(EVRUN_NOWAIT);
    EXPECT_EQ(writable.times, 2) << "the pass after a closed descriptor reported nothing (" << closed_descriptor_pass_test::backend_of(handler)
                                 << ")";
    EXPECT_EQ(readable.times, 0);
    on_ready.stop();
    ::close(ready);
}

/**
 * @test A closed descriptor's number taken again by a socket watched for writing is reported writable by the next pass
 * @brief The old filter's removal meets the new socket, which has none (ENOENT, every kernel); on kqueue that pass
 *        reported nothing.
 */
TEST(ClosedDescriptorPass, ADescriptorNumberTakenAgainIsReportedByTheNextPass) {
    qb::io::async::listener handler;
    Told                    readable;
    Told                    writable;
    int const               first = closed_descriptor_pass_test::datagram_socket();
    ASSERT_GE(first, 0);
    ev::io reading(handler.loop());
    reading.set<Told, &Told::on_io>(&readable);
    reading.start(first, ev::READ);
    handler.run(EVRUN_NOWAIT); // the backend learns it for reading
    reading.stop();
    ::close(first);
    int const second = closed_descriptor_pass_test::datagram_socket();
    ASSERT_EQ(second, first) << "POSIX gives socket() the lowest free number, the one just closed: something else took it";
    ev::io writing(handler.loop());
    writing.set<Told, &Told::on_io>(&writable);
    writing.start(second, ev::WRITE);
    handler.run(EVRUN_NOWAIT);
    EXPECT_EQ(writable.times, 1) << "the number taken again was not reported writable (" << closed_descriptor_pass_test::backend_of(handler)
                                 << ")";
    EXPECT_EQ(readable.times, 0);
    writing.stop();
    ::close(second);
}

/**
 * @test A blocking pass after a watched descriptor was closed waits for its timer
 * @brief Review 35 (m3): nothing ready, a 100 ms timer, one `EVRUN_ONCE` pass. On kqueue the failed removal made the
 *        kevent() return at once, nothing waited for: the pass ended at once, its timer unfired. What is asserted is
 *        the wait, not the timer's firing: a wait may end a hair before a deadline, which leaves the timer to the next
 *        pass (seen on a hosted Windows VM by qev's own suite).
 */
TEST(ClosedDescriptorPass, ABlockingPassAfterAWatchedDescriptorWasClosedWaitsForItsTimer) {
    qb::io::async::listener handler;
    Told                    readable;
    Told                    fired;
    int const               closed = closed_descriptor_pass_test::datagram_socket();
    ASSERT_GE(closed, 0);
    ev::io on_closed(handler.loop());
    on_closed.set<Told, &Told::on_io>(&readable);
    on_closed.start(closed, ev::READ);
    handler.run(EVRUN_NOWAIT); // the backend learns it
    on_closed.stop();
    ::close(closed);
    ev::timer  timer(handler.loop());
    auto const began = std::chrono::steady_clock::now();
    handler.loop().now_update(); // the timer counts from now, not from the loop time of the pass above (review 36, d2)
    timer.set<Told, &Told::on_timer>(&fired);
    timer.start(0.1, 0.);
    handler.loop().run(EVRUN_ONCE); // one blocking pass: it waits for the timer, the one thing it has to wait for
    auto const took = std::chrono::steady_clock::now() - began;
    EXPECT_GE(took, std::chrono::milliseconds(50))
        << "the blocking pass returned at once (" << closed_descriptor_pass_test::backend_of(handler) << ")";
    for (int pass = 0; pass < 100 && fired.times == 0; ++pass) // the wait may end a hair early: the timer is next
        handler.loop().run(EVRUN_ONCE);
    EXPECT_EQ(fired.times, 1);
    EXPECT_EQ(readable.times, 0);
    timer.stop();
}

/**
 * @test A ready descriptor ends a blocking pass at once
 * @brief Review 37 (m3): on io_uring a blocking wait woken by completions that change nothing waits again; a completion
 *        that tells something -- an event fed -- must end it. A byte in a pipe before the pass, a 0.5 s timer: the
 *        pass tells the read and returns, on every backend.
 */
TEST(ClosedDescriptorPass, AReadyDescriptorEndsABlockingPassAtOnce) {
    qb::io::async::listener handler;
    Told                    readable;
    Told                    fired;
    int                     fds[2];
    ASSERT_EQ(::pipe(fds), 0);
    ASSERT_EQ(::write(fds[1], "x", 1), 1);
    ev::io reading(handler.loop());
    reading.set<Told, &Told::on_io>(&readable);
    reading.start(fds[0], ev::READ);
    ev::timer  timer(handler.loop());
    auto const began = std::chrono::steady_clock::now();
    handler.loop().now_update();
    timer.set<Told, &Told::on_timer>(&fired);
    timer.start(0.5, 0.);
    handler.loop().run(EVRUN_ONCE);
    auto const took = std::chrono::steady_clock::now() - began;
    EXPECT_EQ(readable.times, 1) << closed_descriptor_pass_test::backend_of(handler);
    EXPECT_LT(took, std::chrono::milliseconds(250))
        << "the read was told after the pass's whole timeout (" << closed_descriptor_pass_test::backend_of(handler) << ")";
    EXPECT_EQ(fired.times, 0);
    reading.stop();
    timer.stop();
    ::close(fds[0]);
    ::close(fds[1]);
}

namespace closed_descriptor_pass_test {

/// One blocking pass with a 100 ms timer, after `stopped` was told once and stopped on a descriptor that stays open
/// and ready: the pass waits for the timer. What it took.
[[nodiscard]] std::chrono::steady_clock::duration
blocking_pass_after_a_stop(qb::io::async::listener &handler, ev::io &stopped, Told &fired) {
    stopped.stop();
    ev::timer  timer(handler.loop());
    auto const began = std::chrono::steady_clock::now();
    handler.loop().now_update(); // the timer counts from now, not from the loop time of the pass that told it
    timer.set<Told, &Told::on_timer>(&fired);
    timer.start(0.1, 0.);
    handler.loop().run(EVRUN_ONCE); // one blocking pass: it waits for the timer, the one thing it has to wait for
    auto const took = std::chrono::steady_clock::now() - began;
    for (int pass = 0; pass < 100 && fired.times == 0; ++pass) // the wait may end a hair early: the timer is next
        handler.loop().run(EVRUN_ONCE);
    timer.stop();
    return took;
}

} // namespace closed_descriptor_pass_test

/**
 * @test A blocking pass after a watcher was stopped on a descriptor that stays open and ready waits for its timer
 * @brief Review 52 (m3): epoll defers the removal of a stopped watcher's descriptor -- epoll_modify() ignores it, on
 *        the assumption that the descriptor is gone --, so a descriptor that stays open and READY stayed in the
 *        kernel's set: the next blocking wait returned at once with its event, which the backend answered with the
 *        removal and fed to nobody, and the pass ended there, its timer unfired -- once per such stop (upstream
 *        libev's). qb stops a read watcher on a readable descriptor by design: a suspended reading, a size guard. A
 *        byte in a pipe, told once and left unread, its watcher stopped; a 100 ms timer, one `EVRUN_ONCE` pass: it
 *        waits for the timer, on every backend (poll, select, kqueue and io_uring take the descriptor out of their wait
 *        at the stop).
 */
TEST(ClosedDescriptorPass, ABlockingPassAfterAWatcherStoppedOnAReadyDescriptorWaitsForItsTimer) {
    qb::io::async::listener handler;
    Told                    readable;
    Told                    fired;
    int                     fds[2];
    ASSERT_EQ(::pipe(fds), 0);
    ASSERT_EQ(::write(fds[1], "x", 1), 1);
    ev::io reading(handler.loop());
    reading.set<Told, &Told::on_io>(&readable);
    reading.start(fds[0], ev::READ);
    handler.run(EVRUN_NOWAIT); // the backend learns it, and tells it: the byte is left where it is
    ASSERT_EQ(readable.times, 1) << "the case proves nothing: the ready descriptor was not told ("
                                 << closed_descriptor_pass_test::backend_of(handler) << ")";
    auto const took = closed_descriptor_pass_test::blocking_pass_after_a_stop(handler, reading, fired);
    EXPECT_GE(took, std::chrono::milliseconds(50))
        << "the blocking pass after the stop returned at once (" << closed_descriptor_pass_test::backend_of(handler) << ")";
    EXPECT_EQ(fired.times, 1);
    EXPECT_EQ(readable.times, 1) << "a stopped watcher was told";
    ::close(fds[0]);
    ::close(fds[1]);
}

/**
 * @test A blocking pass after a watcher was stopped on a regular file waits for its timer
 * @brief Review 52 (m3), the same on the descriptors epoll refuses (EPERM: a regular file, always ready): the backend
 *        keeps such a descriptor on a list whose events it makes up at each pass, and while the list is not empty a
 *        pass does not wait. A watcher stopped there left it on the list until the next pass, which took it off and
 *        ended, not waiting -- its timer unfired. A file holding one octet, at its start: ready to read on every
 *        backend (kqueue's EVFILT_READ on a file reports the octets past its offset).
 */
TEST(ClosedDescriptorPass, ABlockingPassAfterAWatcherStoppedOnARegularFileWaitsForItsTimer) {
    qb::io::async::listener handler;
    Told                    readable;
    Told                    fired;
    std::FILE *const        file = std::tmpfile();
    ASSERT_NE(file, nullptr);
    int const fd = ::fileno(file);
    ASSERT_EQ(::write(fd, "x", 1), 1);
    ASSERT_EQ(::lseek(fd, 0, SEEK_SET), 0);
    ev::io reading(handler.loop());
    reading.set<Told, &Told::on_io>(&readable);
    reading.start(fd, ev::READ);
    handler.run(EVRUN_NOWAIT); // the backend learns it, and tells it: the file is ready
    ASSERT_EQ(readable.times, 1) << "the case proves nothing: the file was not told (" << closed_descriptor_pass_test::backend_of(handler)
                                 << ")";
    auto const took = closed_descriptor_pass_test::blocking_pass_after_a_stop(handler, reading, fired);
    EXPECT_GE(took, std::chrono::milliseconds(50))
        << "the blocking pass after the stop returned at once (" << closed_descriptor_pass_test::backend_of(handler) << ")";
    EXPECT_EQ(fired.times, 1);
    EXPECT_EQ(readable.times, 1) << "a stopped watcher was told";
    std::fclose(file);
}

namespace closed_descriptor_pass_test {

int waits = 0; ///< The waits of a pass: the loop's release callback runs once per wait on epoll.

void
count_wait(struct ev_loop *) noexcept {
    ++waits;
}

/// What a blocking pass did after a removal the kernel refuses (`refused_removal_pass()`).
struct Refused {
    std::chrono::steady_clock::duration took{};
    int                                 waits = 0;
    int                                 told  = 0;
};

/// A pipe's read end watched, learned by the backend in one pass, its watcher stopped; then the descriptor closed while
/// a dup keeps its file open -- and, with `reopened`, `/dev/null` put at its number --, and a byte written: one
/// blocking pass with a 100 ms timer, its waits counted.
[[nodiscard]] Refused
refused_removal_pass(qb::io::async::listener &handler, bool reopened) {
    Refused out;
    Told    readable;
    Told    fired;
    int     fds[2];
    if (::pipe(fds) != 0) {
        ADD_FAILURE() << "pipe()";
        return out;
    }
    ev::io reading(handler.loop());
    reading.set<Told, &Told::on_io>(&readable);
    reading.start(fds[0], ev::READ);
    handler.run(EVRUN_NOWAIT); // the backend learns it: nothing to read yet
    reading.stop();            // its removal is left to the next pass
    int const keep  = ::dup(fds[0]);
    int const other = reopened ? ::open("/dev/null", O_RDONLY) : -1;
    EXPECT_GE(keep, 0);
    EXPECT_EQ(::close(fds[0]), 0);
    if (reopened) {
        EXPECT_EQ(::dup2(other, fds[0]), fds[0]) << "the case proves nothing: no other file at the number";
    }
    EXPECT_EQ(::write(fds[1], "x", 1), 1);
    auto *const raw = static_cast<struct ev_loop *>(handler.loop());
    waits           = 0;
    ev_set_loop_release_cb(raw, count_wait, nullptr);
    ev::timer  timer(handler.loop());
    auto const began = std::chrono::steady_clock::now();
    handler.loop().now_update();
    timer.set<Told, &Told::on_timer>(&fired);
    timer.start(0.1, 0.);
    handler.loop().run(EVRUN_ONCE);
    out.took = std::chrono::steady_clock::now() - began;
    ev_set_loop_release_cb(raw, nullptr, nullptr);
    out.waits = waits;
    out.told  = readable.times;
    timer.stop();
    handler.run(EVRUN_NOWAIT); // epoll's set made again, where the pass asked for it
    if (reopened) {
        ::close(fds[0]);
        ::close(other);
    }
    ::close(keep);
    ::close(fds[1]);
    return out;
}

} // namespace closed_descriptor_pass_test

/**
 * @test A removal the kernel refuses ends an epoll pass after one wait, never the wait made again on the same event
 * @brief Review 53 (m2): a watcher stopped on a pipe's read end epoll's set holds, the descriptor then closed while a
 *        dup keeps its file open -- or another file put at its number: the set still holds the old file's entry, ready
 *        once a byte is in the pipe, and its removal is refused (EBADF; ENOENT). The backend asks for the kernel's
 *        state to be made again (its postfork), and the pass ends there; were the wait made again -- the event fed
 *        nothing -- it would return that same event at once, a spin to the deadline. Counted, not timed: the loop's
 *        release callback runs once per wait on epoll. Every other backend took the descriptor out of its wait at the
 *        stop: the pass waits for the timer.
 */
TEST(ClosedDescriptorPass, ARemovalTheKernelRefusesEndsAnEpollPassAfterOneWait) {
    for (bool const reopened : {false, true}) {
        qb::io::async::listener handler;
        auto const              pass = closed_descriptor_pass_test::refused_removal_pass(handler, reopened);
        std::string const       what = reopened ? "another file put at its number" : "a dup keeping its file open";
        EXPECT_EQ(pass.told, 0) << what << ": a stopped watcher was told";
        if (ev_backend(handler.loop()) == EVBACKEND_EPOLL)
            EXPECT_EQ(pass.waits, 1) << what << ": the wait was made again on the event of a refused removal ("
                                     << std::chrono::duration<double>(pass.took).count() << " s)";
        else
            EXPECT_GE(pass.took, std::chrono::milliseconds(50))
                << what << ": the blocking pass returned at once (" << closed_descriptor_pass_test::backend_of(handler) << ")";
    }
}

#ifdef NDEBUG
/**
 * @test A pass whose changes killed a descriptor tells it without waiting -- under the run's backend
 * @brief Review 35 (m1), review 37 (m2): a watcher started on a descriptor number that is not open -- the loop's
 *        contract broken, which a build with assertions stops at -- is refused (kqueue's EV_ADD, epoll's EPOLL_CTL_ADD,
 *        linux aio's io_submit, io_uring's poll, poll's POLLNVAL, select's EBADF), killed: its watcher stopped and told
 *        EV_ERROR. The pass must tell it without waiting its timeout -- the 0.5 s timer --: kqueue's retry waited after
 *        the kill (round 35), epoll's wait ignored what its reify had fed, linux aio waited after a kill at submission.
 */
TEST(ClosedDescriptorPass, AKilledDescriptorIsToldWithoutWaiting) {
    qb::io::async::listener handler;
    Told                    told;
    Told                    fired;
    int const               gone = closed_descriptor_pass_test::datagram_socket();
    ASSERT_GE(gone, 0);
    ::close(gone);
    ev::timer  timer(handler.loop());
    auto const began = std::chrono::steady_clock::now();
    handler.loop().now_update();
    timer.set<Told, &Told::on_timer>(&fired);
    timer.start(0.5, 0.);
    ev::io watcher(handler.loop());
    watcher.set<Told, &Told::on_io>(&told);
    watcher.start(gone, ev::READ);
    handler.loop().run(EVRUN_ONCE);
    auto const took = std::chrono::steady_clock::now() - began;
    EXPECT_EQ(told.times, 1) << closed_descriptor_pass_test::backend_of(handler);
    EXPECT_TRUE(told.events & EV_ERROR);
    EXPECT_LT(took, std::chrono::milliseconds(250))
        << "the kill was told after the pass's whole timeout (" << closed_descriptor_pass_test::backend_of(handler) << ")";
    EXPECT_EQ(fired.times, 0);
    timer.stop();
}

namespace closed_descriptor_pass_test {

// Starts its watcher again, as it is, when it is told EV_ERROR -- once.
struct StartsAgain {
    int  errors = 0;
    bool again  = true;

    void
    on_io(ev::io &watcher, int const revents) {
        if (revents & EV_ERROR) {
            ++errors;
            if (again)
                watcher.start(); // no set: the same descriptor, the same events
        }
    }
};

} // namespace closed_descriptor_pass_test

/**
 * @test A killed watcher its callback starts again is asked for again at the next pass -- under the run's backend
 * @brief Review 39 (m4): started again with start() alone -- the same descriptor, the same events --, the watcher left
 *        the next reify nothing that changed, and the backend that had refused it was never asked again: active and
 *        silent for good on Linux epoll, kqueue and io_uring, where this case fails without the fix (poll and select
 *        kept the descriptor in their sets and told it again: under them it is a control). The loop now asks again
 *        after every kill: a number still not open is killed and told again in the next pass, without waiting its
 *        0.5 s timer.
 */
TEST(ClosedDescriptorPass, AKilledWatcherStartedAgainIsAskedForAgain) {
    qb::io::async::listener                  handler;
    closed_descriptor_pass_test::StartsAgain starts;
    Told                                     fired;
    int const                                gone = closed_descriptor_pass_test::datagram_socket();
    ASSERT_GE(gone, 0);
    ::close(gone);
    ev::io watcher(handler.loop());
    watcher.set<closed_descriptor_pass_test::StartsAgain, &closed_descriptor_pass_test::StartsAgain::on_io>(&starts);
    watcher.start(gone, ev::READ);
    handler.loop().run(EVRUN_NOWAIT); // refused: killed, told, started again by its callback
    ASSERT_EQ(starts.errors, 1) << closed_descriptor_pass_test::backend_of(handler);
    starts.again = false;
    ev::timer  timer(handler.loop());
    auto const began = std::chrono::steady_clock::now();
    handler.loop().now_update();
    timer.set<Told, &Told::on_timer>(&fired);
    timer.start(0.5, 0.);
    handler.loop().run(EVRUN_ONCE); // asked again: refused again, killed and told again
    auto const took = std::chrono::steady_clock::now() - began;
    EXPECT_EQ(starts.errors, 2) << "the watcher started again was never asked for again (" << closed_descriptor_pass_test::backend_of(handler)
                                << ")";
    EXPECT_LT(took, std::chrono::milliseconds(250));
    timer.stop();
    watcher.stop();
}
#endif
