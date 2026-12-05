/*
 * libev kqueue backend
 *
 * qb-io: kevent() EINTR retries without clearing kqueue_changecnt first, so a signal
 * during kevent does not drop pending changelist entries before the kernel applies them.
 *
 * qb-io: a kevent() call that returned the errors of its changelist alone -- the kernel
 * neither scans nor waits once a change failed -- is made again, so the pass after a
 * watcher was stopped and its descriptor closed still reports what is ready, and waits.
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

#include <sys/types.h>
#include <sys/time.h>
#include <stdint.h>
#include <sys/event.h>
#include <string.h>
#include <errno.h>

inline_speed void
kqueue_change(EV_P_ int fd, int filter, int flags, int fflags) {
    ++kqueue_changecnt;
    array_needsize(struct kevent, kqueue_changes, kqueue_changemax, kqueue_changecnt, array_needsize_noinit);

    EV_SET(&kqueue_changes[kqueue_changecnt - 1], fd, filter, flags, fflags, 0, 0);
}

/* OS X at least needs this */
#ifndef EV_ENABLE
#define EV_ENABLE 0
#endif
#ifndef NOTE_EOF
#define NOTE_EOF 0
#endif

static void
kqueue_modify(EV_P_ int fd, int oev, int nev) {
    if (oev != nev) {
        if (oev & EV_READ)
            kqueue_change(EV_A_ fd, EVFILT_READ, EV_DELETE, 0);

        if (oev & EV_WRITE)
            kqueue_change(EV_A_ fd, EVFILT_WRITE, EV_DELETE, 0);
    }

    /* to detect close/reopen reliably, we have to re-add */
    /* event requests even when oev == nev */

    if (nev & EV_READ)
        kqueue_change(EV_A_ fd, EVFILT_READ, EV_ADD | EV_ENABLE, NOTE_EOF);

    if (nev & EV_WRITE)
        kqueue_change(EV_A_ fd, EVFILT_WRITE, EV_ADD | EV_ENABLE, NOTE_EOF);
}

/* A descriptor the kernel refused: killed -- its watchers stopped and told EV_ERROR --, and the rounds after this one
 * scan without waiting, that EV_ERROR pending (Huly QB-1283). */
inline_size void
kqueue_kill(EV_P_ int fd, ev_tstamp *blocktime) {
    fd_kill(EV_A_ fd);
    *blocktime = EV_TS_CONST(0.);
}

static void
kqueue_poll(EV_P_ ev_tstamp timeout) {
    int             res, i, errors, round;
    ev_tstamp       blocktime = timeout;
    /* an interrupted wait waits for the time left to this deadline (Huly QB-1283): the loop's own time, which the wait
       was sized against -- no clock read more, but whenever an io collect interval is set, its sleep taken or not
       (wait_deadline()) --, moved by wait_left() alone, when a wall clock stepped back. Whether the wait has one is a
       flag, never the deadline's own value: a wall clock at or before the epoch gives a deadline of 0 or less, and read
       as "none" it made every retry the whole timeout again (review 50 d10) */
    int const       timed     = timeout > 0.;
    ev_tstamp       deadline  = timed ? wait_deadline(EV_A_ timeout) : 0.;
    struct timespec ts;

    /* A kevent() call whose changelist met an error returns that error alone: the kernel neither scans for
     * what is ready nor waits once it has an error to report (XNU's kevent_internal scans only when no error
     * was output; FreeBSD's and OpenBSD's kevent return the errors at once). A change meets one whenever a
     * descriptor was closed before the loop removed its filters: the EV_DELETE of a watcher stopped before
     * close() finds no filter on XNU (ENOENT -- the close dropped them, and a removal looks for no
     * descriptor), no descriptor on FreeBSD and OpenBSD (EBADF), and no filter anywhere once another
     * descriptor took the number (ENOENT). The pass reported nothing, not even what was ready on every other
     * descriptor, and did not wait: a non-blocking pass returned empty, a blocking one at once. So the call is
     * made again, with the changes those errors resubmit and the same timeout, as long as it returns errors
     * alone -- three times at most, past which the next pass takes it up, as before (two rounds of errors are
     * reachable: a stale removal resubmitting an EV_ADD that the descriptor then refuses). A round that killed a
     * descriptor -- a change refused, its watchers stopped and told EV_ERROR -- has something to invoke: the rounds
     * after it scan without waiting (kqueue_kill, Huly QB-1283). */
    for (round = 0;; ++round) {
        /* need to resize so there is enough space for errors */
        if (kqueue_changecnt > kqueue_eventmax) {
            ev_free(kqueue_events);
            kqueue_eventmax = array_nextsize(sizeof(struct kevent), kqueue_eventmax, kqueue_changecnt);
            kqueue_events   = (struct kevent *) ev_malloc((long) ((size_t) sizeof(struct kevent) * (size_t) kqueue_eventmax));
        }

        EV_RELEASE_CB;
        {
            int eintr;
            for (eintr = 0;; ++eintr) {
                EV_TS_SET(ts, blocktime);
                res = kevent((int) (uintptr_t) backend_fd, kqueue_changes, kqueue_changecnt, kqueue_events, kqueue_eventmax, &ts);
                if (ecb_expect_true(res >= 0) || errno != EINTR)
                    break;
                /* Do not clear kqueue_changecnt until kevent consumes the changelist; retry bounded EINTR storms. */
                if (ecb_expect_false(eintr >= 255))
                    break;
                /* qev (Huly QB-1283): for the time LEFT, never the whole timeout -- each interruption re-armed it,
                 * and a handled signal of a shorter period kept the wait from ever completing (the pass ~255 periods
                 * late). None left: one more kevent() that does not wait. A kill's cut stays (blocktime 0). */
                if (timed && blocktime > 0.)
                    blocktime = wait_left(&deadline, timeout);
            }
        }
        EV_ACQUIRE_CB;

        if (ecb_expect_false(res < 0)) {
            if (errno == EINTR)
                return;

            ev_syserr("(libev) kqueue kevent");
        }

        kqueue_changecnt = 0;
        errors           = 0;

        for (i = 0; i < res; ++i) {
            int fd = (int) kqueue_events[i].ident;

            if (ecb_expect_false(kqueue_events[i].flags & EV_ERROR))
                ++errors;

#if EV_VERIFY >= 2
            EV_ASSERT_MSG(fd >= 0 && fd < anfdmax, "libev: kqueue event fd out of range");
#endif
            if (ecb_expect_false(fd < 0 || fd >= anfdmax))
                continue;

            if (ecb_expect_false(kqueue_events[i].flags & EV_ERROR)) {
                int err = (int) kqueue_events[i].data;

                /* we are only interested in errors for fds that we are interested in :) */
                if (anfds[fd].events) {
                    if (err == ENOENT) /* resubmit changes on ENOENT */
                        kqueue_modify(EV_A_ fd, 0, anfds[fd].events);
                    else if (err == EBADF) /* on EBADF, we re-check the fd */
                    {
                        if (fd_valid(fd))
                            kqueue_modify(EV_A_ fd, 0, anfds[fd].events);
                        else {
                            EV_ASSERT_MSG(0, "libev: kqueue found invalid fd");
                            kqueue_kill(EV_A_ fd, &blocktime);
                        }
                    } else /* on all other errors, we error out on the fd */
                    {
                        EV_ASSERT_MSG(0, "libev: kqueue found invalid fd");
                        kqueue_kill(EV_A_ fd, &blocktime);
                    }
                }
            } else
                fd_event(EV_A_ fd, kqueue_events[i].filter == EVFILT_READ ? EV_READ : kqueue_events[i].filter == EVFILT_WRITE ? EV_WRITE : 0);
        }

        if (ecb_expect_false(res == kqueue_eventmax)) {
            ev_free(kqueue_events);
            kqueue_eventmax = array_nextsize(sizeof(struct kevent), kqueue_eventmax, kqueue_eventmax + 1);
            kqueue_events   = (struct kevent *) ev_malloc((long) ((size_t) sizeof(struct kevent) * (size_t) kqueue_eventmax));
        }

        /* errors alone: the kernel did not scan -- once more, unless something else came back or the rounds are
         * spent */
        if (ecb_expect_true(errors == 0) || errors != res || round >= 3)
            break;
    }
}

inline_size int
kqueue_init(EV_P_ int flags) {
    int kq;
    (void) flags;

    /* initialize the kernel queue */
    kqueue_fd_pid = getpid();
    if ((kq = kqueue()) < 0)
        return 0;

    backend_fd = (uintptr_t) (unsigned) kq;

    fcntl(kq, F_SETFD, FD_CLOEXEC); /* not sure if necessary, hopefully doesn't hurt */

    backend_mintime = EV_TS_CONST(1e-9); /* apparently, they did the right thing in freebsd */
    backend_modify  = kqueue_modify;
    backend_poll    = kqueue_poll;

    kqueue_eventmax = 64; /* initial number of events receivable per poll */
    kqueue_events   = (struct kevent *) ev_malloc((long) ((size_t) sizeof(struct kevent) * (size_t) kqueue_eventmax));

    kqueue_changes   = 0;
    kqueue_changemax = 0;
    kqueue_changecnt = 0;

    return EVBACKEND_KQUEUE;
}

inline_size void
kqueue_destroy(EV_P) {
    ev_free(kqueue_events);
    ev_free(kqueue_changes);
}

inline_size void
kqueue_fork(EV_P) {
    /* some BSD kernels don't just destroy the kqueue itself,
     * but also close the fd, which isn't documented, and
     * impossible to support properly.
     * we remember the pid of the kqueue call and only close
     * the fd if the pid is still the same.
     * this leaks fds on sane kernels, but BSD interfaces are
     * notoriously buggy and rarely get fixed.
     */
    pid_t newpid = getpid();

    if (newpid == kqueue_fd_pid)
        close((int) (uintptr_t) backend_fd);

    kqueue_fd_pid = newpid;
    {
        int kq2;

        while ((kq2 = kqueue()) < 0)
            ev_syserr("(libev) kqueue");

        backend_fd = (uintptr_t) (unsigned) kq2;
    }

    fcntl((int) (uintptr_t) backend_fd, F_SETFD, FD_CLOEXEC);

    /* re-register interest in fds */
    fd_rearm_all(EV_A);
}

/* sys/event.h defines EV_ERROR */
#undef EV_ERROR
