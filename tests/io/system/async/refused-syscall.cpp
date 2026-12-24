/**
 * @file qb/tests/io/system/async/refused-syscall.cpp
 * @brief Under a seccomp filter that refuses a system call the event loop can do without, the loop takes the path it
 *        has for a kernel without that call, whatever errno the filter answers (Huly QB-1284).
 *
 * A filter written before a call existed answers it with the errno the filter was written with -- EPERM in most: a
 * container runtime's default profile, a service's `SystemCallFilter=` --, where a kernel older than the call answers
 * ENOSYS. The loop asked the kernel for `epoll_pwait2` (Linux 5.11) once and took every answer but ENOSYS for "the
 * call is there": under such a filter it believed it had the call, its first blocking wait failed, and a wait that
 * fails ends the process (`(libev) epoll_wait: Operation not permitted`, SIGABRT) -- any program that waits. A call
 * serves only if it WORKED when the loop asked; refused, the loop waits through `epoll_wait`. The same rule for
 * io_uring's own calls, asked once as the backend comes up: with `io_uring_enter` refused, `QB_EV_BACKEND=iouring`
 * gives the listener its default backend, where the first pass ended the process.
 *
 * A filter is never taken off, so each case is a process of its own: the filter, a listener of its own, a 20 ms timer,
 * blocking passes. The process is made before anything here builds a loop, and its listener is built after the filter
 * is on: the loop's questions are asked under it. qev's own suite refuses each of the loop's calls the same way
 * (tests/test-loops.c) and reads the loop's state (tests/test-linux-internals.c).
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>

#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/listener.h>

namespace refused_syscall_test {

// What a case's process says by its exit code.
enum : int { told = 0, no_filter = 10, other_backend = 12, not_told = 13, threw = 15 };

struct Fired {
    int times = 0;

    void
    on_timer(ev::timer &, int) {
        ++times;
    }
};

// `nr` answers `error` from here on, in this process and its children.
[[nodiscard]] bool
refuse(int const nr, int const error) {
    sock_filter filter[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)), BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<__u32>(nr), 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (static_cast<__u32>(error) & SECCOMP_RET_DATA)),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
    };
    sock_fprog program{static_cast<unsigned short>(sizeof(filter) / sizeof(filter[0])), filter};
    return ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) == 0;
}

// The process of one case: `QB_EV_BACKEND` as asked (unset when empty), the filter (none when `error` is 0), a listener
// of its own, a 20 ms timer, blocking passes until it fires. Never returns: what it throws -- a listener no backend
// comes up for -- ends it with a code of its own, never in the test's body.
[[noreturn]] void
in_its_process(char const *const backend, int const nr, int const error, unsigned const expected) {
    ::alarm(20); // a wait that never ends is a signal the parent reads, not a hang of the binary
    if (*backend)
        ::setenv("QB_EV_BACKEND", backend, 1);
    else
        ::unsetenv("QB_EV_BACKEND");
    if (error && !refuse(nr, error))
        ::_exit(no_filter);
    try {
        qb::io::async::listener handler;
        if (ev_backend(handler.loop()) != expected)
            ::_exit(other_backend);
        Fired     fired;
        ev::timer timer(handler.loop());
        timer.set<Fired, &Fired::on_timer>(&fired);
        timer.start(0.02, 0.);
        for (int pass = 0; pass < 1000 && !fired.times; ++pass)
            handler.run(EVRUN_ONCE);
        ::_exit(fired.times == 1 ? told : not_told);
    } catch (...) {
        ::_exit(threw);
    }
}

// Runs it: its exit code, or minus the signal that ended it.
[[nodiscard]] int
ending_of(char const *const backend, int const nr, int const error, unsigned const expected) {
    pid_t const child = ::fork();
    if (child == 0)
        in_its_process(backend, nr, error, expected);
    if (child < 0)
        return -1000;
    int   status = 0;
    pid_t got;
    do
        got = ::waitpid(child, &status, 0);
    while (got < 0 && errno == EINTR);
    if (got != child)
        return -1000;
    return WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status);
}

constexpr struct {
    int         error;
    char const *name;
} errors[] = {{EPERM, "EPERM"}, {ENOSYS, "ENOSYS"}, {EACCES, "EACCES"}};

char const *const endings = " (0 told; 10 no filter; 12 another backend; 13 its timer did not fire; 15 it threw; under 0: ended by that "
                            "signal, 6 the loop's abort, 14 the watchdog)";

} // namespace refused_syscall_test

using namespace refused_syscall_test;

#if defined(SYS_epoll_pwait2) && EV_USE_EPOLL_PWAIT2 // where the loop compiles the call (glibc 2.35 declares it)
/**
 * @test A loop whose `epoll_pwait2` a filter refuses waits through `epoll_wait`, whatever errno the filter answers
 * @brief With EPERM or EACCES the first blocking wait ended the process; ENOSYS, a kernel older than the call, is the
 *        answer the loop always took.
 */
TEST(RefusedSystemCall, EpollWaitsThroughEpollWaitWhenAFilterRefusesEpollPwait2) {
    ASSERT_EQ(ending_of("epoll", 0, 0, EVBACKEND_EPOLL), told) << "control, no filter: an epoll loop fires a 20 ms timer" << endings;
    for (auto const &e : errors) {
        int const ending = ending_of("epoll", SYS_epoll_pwait2, e.error, EVBACKEND_EPOLL);
        if (ending == no_filter)
            GTEST_SKIP() << "no seccomp filter can be put on a process here";
        EXPECT_EQ(ending, told) << "epoll_pwait2 refused " << e.name << endings;
    }
}
#endif

#if defined(SYS_io_uring_enter)
/**
 * @test `QB_EV_BACKEND=iouring` under a filter that refuses `io_uring_enter` gives the listener its default backend
 * @brief The ring was made (`io_uring_setup` is let through), the listener took io_uring for available, and the first
 *        pass that submitted ended the process. The call is asked once as the backend comes up.
 */
TEST(RefusedSystemCall, TheListenerFallsBackWhenAFilterRefusesIoUringEnter) {
    if (ending_of("iouring", 0, 0, EVBACKEND_IOURING) != told)
        GTEST_SKIP() << "without a filter QB_EV_BACKEND=iouring gives no io_uring loop here: the case would refuse nothing";
    for (auto const &e : errors) {
        int const ending = ending_of("iouring", SYS_io_uring_enter, e.error, EVBACKEND_EPOLL);
        if (ending == no_filter)
            GTEST_SKIP() << "no seccomp filter can be put on a process here";
        EXPECT_EQ(ending, told) << "io_uring_enter refused " << e.name << endings;
    }
}
#endif
