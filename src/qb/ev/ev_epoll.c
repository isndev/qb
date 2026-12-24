/*
 * libev epoll fd activity backend
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor).
 *
 * Part of qev, a modernized cross-platform fork of libev.
 * Based on libev by Marc Alexander Lehmann <libev@schmorp.de>.
 *   Upstream: http://software.schmorp.de/pkg/libev.html
 *
 * Released under the MIT License (see LICENSE). Portions derived from libev
 * remain Copyright (c) Marc Alexander Lehmann under the BSD-2-Clause license;
 * see THIRD-PARTY-NOTICES.
 */

/*
 * general notes about epoll:
 *
 * a) epoll silently removes fds from the fd set. as nothing tells us
 *    that an fd has been removed otherwise, we have to continually
 *    "rearm" fds that we suspect *might* have changed (same
 *    problem with kqueue, but much less costly there).
 * b) the fact that ADD != MOD creates a lot of extra syscalls due to a)
 *    and seems not to have any advantage.
 * c) the inability to handle fork or file descriptors (think dup)
 *    limits the applicability over poll, so this is not a generic
 *    poll replacement.
 * d) epoll doesn't work the same as select with many file descriptors
 *    (such as files). while not critical, no other advanced interface
 *    seems to share this (rather non-unixy) limitation.
 * e) epoll claims to be embeddable, but in practise you never get
 *    a ready event for the epoll fd (broken: <=2.6.26, working: >=2.6.32).
 * f) epoll_ctl returning EPERM means the fd is always ready.
 *
 * lots of "weird code" and complication handling in this file is due
 * to these design problems with epoll, as we try very hard to avoid
 * epoll_ctl syscalls for common usage patterns and handle the breakage
 * ensuing from receiving events for closed and otherwise long gone
 * file descriptors.
 */

#ifdef _WIN32
#include "wepoll.c"
#else
#include <sys/epoll.h>
#endif /* _WIN32 */

#ifndef EPOLLRDHUP
#define EPOLLRDHUP 0
#endif

/*
 * qb-io / VirtualCore execution model (this tree vendors libev for qb):
 * - One struct ev_loop per OS thread; all ev_* calls and watcher callbacks for
 *   that loop run on that thread only (see qb::io::async::listener::current).
 * - On Windows, wepoll is therefore used in the intended single-threaded mode:
 *   no concurrent epoll_wait vs epoll_close on the same handle from different
 *   threads, which sidesteps IOCP lifetime races that multi-threaded misuse could
 *   otherwise create.
 * - ev_embeddable_backends() clears EVBACKEND_EPOLL on _WIN32 so ev_embed is not
 *   advertised for wepoll-backed inner loops (HANDLE is not an embeddable int fd).
 * - Build with EV_VERIFY >= 2 (see ev.c) to enable extra epoll_poll asserts; default
 *   release paths avoid per-event defensive branches for latency.
 * - wepoll waits inside GetQueuedCompletionStatusEx while the port CRITICAL_SECTION is
 *   released; another thread calling epoll_close / CloseHandle on that IOCP is therefore
 *   unsafe. One loop per thread (qb-io) matches wepoll's intended use.
 * - EV_READ registrations use EPOLLRDHUP when available (Linux + wepoll) for TCP half-close.
 */

#define EV_EMASK_EPERM 0x80

/* On Windows wepoll expects a full SOCKET handle (uintptr_t), whereas libev
 * stores file descriptors as plain int.  The ANFD.handle field (populated in
 * ev_io_start for EV_SELECT_IS_WINSOCKET builds) holds the correct 64-bit
 * value; fall back to zero-extending the int when the slot is unset. */
#ifdef _WIN32
#define EV_FD_TO_SOCK(fd) ((anfds[(fd)].handle != 0) ? anfds[(fd)].handle : (SOCKET) (unsigned int) (fd))
#else
#define EV_FD_TO_SOCK(fd) (fd)
#endif

/* backend_fd holds a uintptr_t: Linux epoll fd, or Windows wepoll HANDLE address bits. */
#ifdef _WIN32
#define EV_EPOLL_API_HND ((HANDLE) (void *) (uintptr_t) backend_fd)
#else
#define EV_EPOLL_API_HND ((int) (uintptr_t) backend_fd)
#endif

#define EV_BACKEND_FD_INVALID ((uintptr_t) -1)

static uintptr_t
epoll_epoll_create(void) {
#ifndef _WIN32
    int fd;

#if defined EPOLL_CLOEXEC && !defined __ANDROID__
    fd = epoll_create1(EPOLL_CLOEXEC);

    if (fd < 0 && (errno == EINVAL || errno == ENOSYS))
#endif
    {
        fd = epoll_create(256);
        if (fd >= 0)
            fcntl(fd, F_SETFD, FD_CLOEXEC);
    }

    if (fd < 0)
        return EV_BACKEND_FD_INVALID;
    return (uintptr_t) (unsigned) fd;
#else
    {
        HANDLE h = epoll_create(256);

        if (!h)
            return EV_BACKEND_FD_INVALID;
        return (uintptr_t) (void *) h;
    }
#endif
}

static void
epoll_modify(EV_P_ int fd, int oev, int nev) {
    struct epoll_event ev;
    unsigned char      oldmask;

    /*
     * we handle EPOLL_CTL_DEL by ignoring it here
     * on the assumption that the fd is gone anyways
     * if that is wrong, we have to handle the spurious
     * event in epoll_poll.
     * if the fd is added again, we try to ADD it, and, if that
     * fails, we assume it still has the same eventmask.
     */
    if (!nev)
        return;

    oldmask         = anfds[fd].emask;
    anfds[fd].emask = nev;

    /* store the generation counter in the upper 32 bits, the fd in the lower 32 bits */
    ev.data.u64 = (uint64_t) (uint32_t) fd | ((uint64_t) (uint32_t) ++anfds[fd].egen << 32);
    ev.events   = (nev & EV_READ ? EPOLLIN | EPOLLRDHUP : 0) | (nev & EV_WRITE ? EPOLLOUT : 0);

    if (ecb_expect_true(!epoll_ctl(EV_EPOLL_API_HND, oev && oldmask != nev ? EPOLL_CTL_MOD : EPOLL_CTL_ADD, EV_FD_TO_SOCK(fd), &ev)))
        return;

    if (ecb_expect_true(errno == ENOENT)) {
        /* if ENOENT then the fd went away, so try to do the right thing */
        if (!nev)
            goto dec_egen;

        if (!epoll_ctl(EV_EPOLL_API_HND, EPOLL_CTL_ADD, EV_FD_TO_SOCK(fd), &ev))
            return;
    } else if (ecb_expect_true(errno == EEXIST)) {
        /* EEXIST means we ignored a previous DEL, but the fd is still active */
        /* if the kernel mask is the same as the new mask, we assume it hasn't changed */
        if (oldmask == nev)
            goto dec_egen;

        if (!epoll_ctl(EV_EPOLL_API_HND, EPOLL_CTL_MOD, EV_FD_TO_SOCK(fd), &ev))
            return;
    } else if (ecb_expect_true(errno == EPERM)) {
        /* EPERM means the fd is always ready, but epoll is too snobbish */
        /* to handle it, unlike select or poll. */
        anfds[fd].emask = EV_EMASK_EPERM;

        /* add fd to epoll_eperms, if not already inside */
        if (!(oldmask & EV_EMASK_EPERM)) {
            array_needsize(int, epoll_eperms, epoll_epermmax, epoll_epermcnt + 1, array_needsize_noinit);
            epoll_eperms[epoll_epermcnt++] = fd;
        }

        return;
    } else
        EV_ASSERT_MSG(errno != EBADF && errno != ELOOP && errno != EINVAL, "libev: I/O watcher with invalid fd found in epoll_ctl");

    fd_kill(EV_A_ fd);

dec_egen:
    /* we didn't successfully call epoll_ctl, so decrement the generation counter again */
    --anfds[fd].egen;
}

/* Both paths of epoll_poll() inline the one wait below: a non-blocking pass is then upstream's and a test of its
 * timeout, the count of what it fed and the verdict dead code there. Written as one function with the wait made
 * again, the deadline and the whole wait kept across the system call, it cost the NOWAIT pass over a quiet socket more
 * (qb Huly QB-1283). Forced for clang too: libecb's
 * ECB_GCC_VERSION is 0 under clang, which made it a hint there; clang-cl, which defines _MSC_VER as
 * well, takes the attribute. */
#if ECB_GCC_VERSION(3, 1) || ECB_CLANG_VERSION(2, 8)
#define EV_EPOLL_WAIT_INLINE static inline __attribute__((__always_inline__))
#elif defined(_MSC_VER)
#define EV_EPOLL_WAIT_INLINE static __forceinline
#else
#define EV_EPOLL_WAIT_INLINE static inline
#endif

#if EV_USE_EPOLL_PWAIT2
/* qev (qb Huly QB-1284): a wait through epoll_pwait2 failed with an errno the call does not have -- its own are EBADF,
 * EFAULT, EINTR and EINVAL (epoll_pwait2(2)) --, in a loop the call worked for as it came up: a seccomp filter put on
 * the process since. Taken for fatal, as every failed wait, it ended the process at its first blocking pass. The call
 * is given up as loop init gives it up -- epoll_wait, whole milliseconds rounded up and the millisecond minimum from
 * here on: a timer under a millisecond away fires up to a millisecond late, as on a kernel without the call --, and
 * the wait is made through epoll_wait at once. Its own failure is the error it always was: a filter that refuses
 * epoll_wait too ends the loop as before. The call's own errors are still errors, and leave the call in place. */
ecb_noinline ecb_cold static int
epoll_pwait2_refused(EV_P_ ev_tstamp timeout) {
    int eventcnt;

    epoll_have_pwait2 = 0;
    backend_mintime   = EV_TS_CONST(1e-3);
    EV_RELEASE_CB;
    eventcnt = epoll_wait(EV_EPOLL_API_HND, epoll_events, epoll_eventmax, EV_TS_TO_MSEC(timeout));
    EV_ACQUIRE_CB;
    return eventcnt;
}
#endif

/* One wait of the kernel's set, and what it fed (upstream's epoll_poll, the events it feeds counted). Returns 1 when
 * the wait may be made again (qb Huly QB-1283): it fed nothing -- every event for a descriptor no
 * watcher wants, its removal made by that event --, and events ended it or it was not made at all (the epoll_eperms
 * list made it non-blocking, and lost there what no watcher wants any more); never after an interruption, nor once
 * the kernel's state must be made again (postfork). *told says whether the wait fed a watcher, or asked for that
 * state to be made again: what linux aio's drain of its embedded set reads (dead in epoll_poll's
 * copies, which read the verdict alone). */
EV_EPOLL_WAIT_INLINE int
epoll_wait_once(EV_P_ ev_tstamp timeout, int *told) {
    int i;
    int eventcnt;
    int fed    = 0; /* the events of this wait a watcher of their descriptor wants: what it gave the pass to invoke */
    int forced = 0; /* the epoll_eperms list made this wait a non-blocking one */

    if (ecb_expect_false(epoll_epermcnt)) {
        timeout = EV_TS_CONST(0.);
        forced  = 1;
    }

    /* epoll wait times cannot be larger than (LONG_MAX - 999UL) / HZ msecs, which is below */
    /* the default libev max wait time, however. */
    EV_RELEASE_CB;
#if EV_USE_EPOLL_PWAIT2
    /* qev: a blocking wait is asked for in nanoseconds (Huly QB-196). epoll_wait takes whole
     * milliseconds and EV_TS_TO_MSEC rounds UP, so a wait bounded under a millisecond -- an
     * embedder's park capped by a 100 us latency, a timer 200 us away -- slept a full one on this
     * backend: measured in qb 3.2's core on WSL2 g++-14 (Linux 6.6), a 100 us timer on a parked
     * core fired 1010 us late and a 1 ms one 110 us late, against 0.2 us on a spinning core.
     * epoll_pwait2 (Linux >= 5.11, glibc >= 2.35) takes a timespec, and the kernel honours it to
     * the thread's timer slack, 50 us by default (prctl PR_SET_TIMERSLACK). A non-blocking poll
     * keeps epoll_wait: both enter the same kernel path and epoll_wait copies nothing in, so the
     * NOWAIT pass measured at its floor (QB-188) pays nothing for this. */
    if (epoll_have_pwait2 && timeout > EV_TS_CONST(0.)) {
        struct timespec ts;
        EV_TS_SET(ts, timeout);
        eventcnt = epoll_pwait2(EV_EPOLL_API_HND, epoll_events, epoll_eventmax, &ts, 0);
    } else
#endif
        eventcnt = epoll_wait(EV_EPOLL_API_HND, epoll_events, epoll_eventmax, EV_TS_TO_MSEC(timeout));
    EV_ACQUIRE_CB;

    if (ecb_expect_false(eventcnt < 0)) {
#if EV_USE_EPOLL_PWAIT2
        /* made through epoll_pwait2 (the test above), and refused: through epoll_wait, from here on */
        if (epoll_have_pwait2 && timeout > EV_TS_CONST(0.) && errno != EINTR && errno != EBADF && errno != EFAULT && errno != EINVAL)
            eventcnt = epoll_pwait2_refused(EV_A_ timeout);
#endif
        if (eventcnt < 0) {
            if (errno != EINTR)
                ev_syserr("(libev) epoll_wait");

            *told = 0;
            return 0;
        }
    }

    /* qev (qb Huly QB-1284): a pointer walks the events, the array's address read once -- nothing in the walk moves
     * the array, which grows only below. Indexed from the loop's own member, clang 19 read that member again and scaled
     * the index at every event: one instruction an event and four a pass more than v5.2.0's walk cost it, eight
     * descriptors ready. The walk is entered only when the wait gave events: unguarded, g++ 14 paid seven instructions
     * on a pass with none. */
    if (eventcnt > 0) {
        struct epoll_event       *ev  = epoll_events;
        struct epoll_event *const end = ev + eventcnt;

        do {
            int fd = (uint32_t) ev->data.u64; /* mask out the lower 32 bits */
#if EV_VERIFY >= 2
            EV_ASSERT_MSG(fd >= 0 && fd < anfdmax, "libev: epoll event fd out of range");
#endif
            /* the kernel only ever returns fds we registered, which stay < anfdmax
             * (anfds is never shrunk), so this never trips in correct operation; the
             * guard hardens the unconditional anfds[fd] indexing below against a
             * corrupted/foreign event, mirroring the kqueue backend. Such an event
             * ends the pass, as it always did: nothing here can take it out of the set. */
            if (ecb_expect_false(fd < 0 || fd >= anfdmax)) {
                fed = EV_READ | EV_WRITE;
                continue;
            }

            int want = anfds[fd].events;
            int got  = (ev->events & (EPOLLOUT | EPOLLERR | EPOLLHUP) ? EV_WRITE : 0)
                       | (ev->events & (EPOLLIN | EPOLLERR | EPOLLHUP | EPOLLRDHUP) ? EV_READ : 0);

            /*
             * check for spurious notification.
             * this only finds spurious notifications on egen updates
             * other spurious notifications will be found by epoll_ctl, below
             * we assume that fd is always in range, as we never shrink the anfds array
             */
            if (ecb_expect_false((uint32_t) anfds[fd].egen != (uint32_t) (ev->data.u64 >> 32))) {
                /* recreate kernel state */
                postfork |= 2;
                continue;
            }

            if (ecb_expect_false(got & ~want)) {
                anfds[fd].emask = want;

                /*
                 * we received an event but are not interested in it, try mod or del
                 * this often happens because we optimistically do not unregister fds
                 * when we are no longer interested in them, but also when we get spurious
                 * notifications for fds from another process. this is partially handled
                 * above with the gencounter check (== our fd is not the event fd), and
                 * partially here, when epoll_ctl returns an error (== a child has the fd
                 * but we closed it).
                 * note: for events such as POLLHUP, where we can't know whether it refers
                 * to EV_READ or EV_WRITE, we might issue redundant EPOLL_CTL_MOD calls.
                 */
                ev->events = (want & EV_READ ? EPOLLIN | EPOLLRDHUP : 0) | (want & EV_WRITE ? EPOLLOUT : 0);

                /* pre-2.6.9 kernels require a non-null pointer with EPOLL_CTL_DEL, */
                /* which is fortunately easy to do for us. */
                if (epoll_ctl(EV_EPOLL_API_HND, want ? EPOLL_CTL_MOD : EPOLL_CTL_DEL, EV_FD_TO_SOCK(fd), ev)) {
                    postfork |= 2; /* an error occurred, recreate kernel state */
                    continue;
                }
            }

            fed |= got & want;
            fd_event(EV_A_ fd, got);
        } while (++ev < end);
    }

    /* if the receive array was full, increase its size */
    if (ecb_expect_false(eventcnt == epoll_eventmax)) {
        ev_free(epoll_events);
        epoll_eventmax = array_nextsize(sizeof(struct epoll_event), epoll_eventmax, epoll_eventmax + 1);
        epoll_events   = (struct epoll_event *) ev_malloc(sizeof(struct epoll_event) * epoll_eventmax);
    }

    /* now synthesize events for all fds where epoll fails, while select works... */
    for (i = epoll_epermcnt; i--;) {
        int fd = epoll_eperms[i];
#if EV_VERIFY >= 2
        EV_ASSERT_MSG(fd >= 0 && fd < anfdmax, "libev: epoll_eperms fd out of range");
#endif
        unsigned char events = anfds[fd].events & (EV_READ | EV_WRITE);

        if (anfds[fd].emask & EV_EMASK_EPERM && events) {
            fed |= events;
            fd_event(EV_A_ fd, events);
        } else {
            epoll_eperms[i] = epoll_eperms[--epoll_epermcnt];
            anfds[fd].emask = 0;
        }
    }

    /* nothing to invoke: events that fed nothing ended the wait, or it was not made at all -- the epoll_eperms list,
       emptied above of what no watcher wants any more */
    *told = fed || postfork;
    return !fed && (eventcnt || forced) && !postfork;
}

static void
epoll_poll(EV_P_ ev_tstamp timeout) {
    /* qev (qb Huly QB-1283): a BLOCKING wait whose events fed nothing waits again, for the time left to
     * its deadline. epoll_modify() ignores a removal, so a watcher stopped on a descriptor that stays open and ready
     * -- a reading suspended, a size guard -- left it in the kernel's set: the next wait returned at once with that
     * descriptor's event, which epoll_wait_once() answers with the removal and feeds to nobody, and the pass ended
     * there, nothing to invoke and its timer unfired -- once per such stop (upstream libev's). poll, select, kqueue and
     * io_uring wait there. The same for a watcher stopped on a descriptor epoll refuses (EPERM, a regular file): its
     * place in epoll_eperms made the next pass a non-blocking one, which only took it off the list. The deadline is
     * the one every backend sizes a wait made again against (wait_deadline(), wait_left(): never more than the whole
     * wait); the clock is read on that path alone, and whenever an io collect interval is set. A non-blocking pass
     * waits once, as upstream's did; an interrupted wait still ends the pass. Under EV_RELEASE_CB another thread may
     * start a watcher while the wait runs: its descriptor's mask is the reify's to change, so a stale
     * event of it is answered with the removal -- the descriptor's kernel mask left empty, the reify that follows the
     * pass an EPOLL_CTL_ADD -- and the wait goes on until what libev's threading contract asks of that thread wakes it
     * (ev_async_send(), whose event is fed); upstream's pass ended at that stale event, by accident. */
    ev_tstamp whole, deadline;
    int       told; /* not read here: the verdict says it all */

    /* no ecb_expect_true: with it clang takes the blocking wait below for cold code and leaves fd_event a call there,
     * 16 instructions of a pass over one ready descriptor (qb Huly QB-1284) */
    if (timeout <= EV_TS_CONST(0.)) {
        (void) epoll_wait_once(EV_A_ timeout, &told);
        return;
    }

    whole    = timeout;
    deadline = wait_deadline(EV_A_ timeout);
    while (ecb_expect_false(epoll_wait_once(EV_A_ timeout, &told))) {
        timeout = wait_left(&deadline, whole);
        if (timeout <= EV_TS_CONST(0.))
            break;
    }
}

inline_size int
epoll_init(EV_P_ int flags) {
    if ((backend_fd = epoll_epoll_create()) == EV_BACKEND_FD_INVALID)
        return 0;

    backend_mintime = EV_TS_CONST(1e-3); /* epoll does sometimes return early, this is just to avoid the worst */
    backend_modify  = epoll_modify;
    backend_poll    = epoll_poll;

    epoll_eventmax = 64; /* initial number of events receivable per poll */
    epoll_events   = (struct epoll_event *) ev_malloc(sizeof(struct epoll_event) * epoll_eventmax);

#if EV_USE_EPOLL_PWAIT2
    /* qev: asked once per loop, and the call serves only if it WORKED here. Refused, whatever the errno, the loop
     * keeps epoll_wait, the millisecond wait and its minimum: ENOSYS is a kernel older than the call; EPERM,
     * or the errno it was written with, a seccomp filter older than the call -- a container's default profile, a
     * service's SystemCallFilter= --, under which a wait through the call fails, and a wait that fails is fatal
     * (ev_syserr). A call that worked here and is refused later is given up then (epoll_pwait2_refused()). EINTR is no
     * refusal: a signal pending as the loop comes up does not cost it the call, which is asked again, sixteen times at
     * most -- a filter that answers EINTR to it would make the creation of a loop go round for ever. Where it works,
     * the minimum wait follows the select backend's microsecond: a wait shorter than the slack returns when the slack
     * does, late by at most that and never early, so a timer a few microseconds away costs one pass, not a spin. */
    {
        struct timespec zero  = {0, 0};
        int             tries = 0, asked;

        do
            asked = epoll_pwait2(EV_EPOLL_API_HND, epoll_events, epoll_eventmax, &zero, 0);
        while (asked < 0 && errno == EINTR && ++tries < 16);

        epoll_have_pwait2 = asked >= 0;
        if (epoll_have_pwait2)
            backend_mintime = EV_TS_CONST(1e-6);
    }
#endif

    return EVBACKEND_EPOLL;
}

inline_size void
epoll_destroy(EV_P) {
    ev_free(epoll_events);
    array_free(epoll_eperm, EMPTY);
}

ecb_cold static void
epoll_fork(EV_P) {
#ifndef _WIN32
    close((int) (uintptr_t) backend_fd);
#else
    epoll_close(EV_EPOLL_API_HND);
#endif

    while ((backend_fd = epoll_epoll_create()) == EV_BACKEND_FD_INVALID)
        ev_syserr("(libev) epoll_create");

    fd_rearm_all(EV_A);
}
