/*
 * libev linux aio fd activity backend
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
 * qb-io: loop_destroy skips close(backend_fd) when this backend is active so
 * linuxaio_destroy can ev_io_stop the internal epoll watcher before closing the
 * epoll fd (see ev.c). io_setup failure after epoll_init closes that fd here.
 */

/*
 * general notes about linux aio:
 *
 * a) at first, the linux aio IOCB_CMD_POLL functionality introduced in
 *    4.18 looks too good to be true: both watchers and events can be
 *    batched, and events can even be handled in userspace using
 *    a ring buffer shared with the kernel. watchers can be canceled
 *    regardless of whether the fd has been closed. no problems with fork.
 *    ok, the ring buffer is 200% undocumented (there isn't even a
 *    header file), but otherwise, it's pure bliss!
 * b) ok, watchers are one-shot, so you have to re-arm active ones
 *    on every iteration. so much for syscall-less event handling,
 *    but at least these re-arms can be batched, no big deal, right?
 * c) well, linux as usual: the documentation lies to you: io_submit
 *    sometimes returns EINVAL because the kernel doesn't feel like
 *    handling your poll mask - ttys can be polled for POLLOUT,
 *    POLLOUT|POLLIN, but polling for POLLIN fails. just great,
 *    so we have to fall back to something else (hello, epoll),
 *    but at least the fallback can be slow, because these are
 *    exceptional cases, right?
 * d) hmm, you have to tell the kernel the maximum number of watchers
 *    you want to queue when initialising the aio context. but of
 *    course the real limit is magically calculated in the kernel, and
 *    is often higher then we asked for. so we just have to destroy
 *    the aio context and re-create it a bit larger if we hit the limit.
 *    (starts to remind you of epoll? well, it's a bit more deterministic
 *    and less gambling, but still ugly as hell).
 * e) that's when you find out you can also hit an arbitrary system-wide
 *    limit. or the kernel simply doesn't want to handle your watchers.
 *    what the fuck do we do then? you guessed it, in the middle
 *    of event handling we have to switch to 100% epoll polling. and
 *    that better is as fast as normal epoll polling, so you practically
 *    have to use the normal epoll backend with all its quirks.
 * f) end result of this train wreck: it inherits all the disadvantages
 *    from epoll, while adding a number on its own. why even bother to use
 *    it? because if conditions are right and your fds are supported and you
 *    don't hit a limit, this backend is actually faster, doesn't gamble with
 *    your fds, batches watchers and events and doesn't require costly state
 *    recreates. well, until it does.
 * g) all of this makes this backend use almost twice as much code as epoll.
 *    which in turn uses twice as much code as poll. and that#s not counting
 *    the fact that this backend also depends on the epoll backend, making
 *    it three times as much code as poll, or kqueue.
 * h) bleah. why can't linux just do kqueue. sure kqueue is ugly, but by now
 *    it's clear that whatever linux comes up with is far, far, far worse.
 */

#include <sys/time.h> /* actually linux/time.h, but we must assume they are compatible */
#include <stdint.h>
#include <poll.h>
#include <linux/aio_abi.h>

#ifndef POLLRDHUP
#define POLLRDHUP 0
#endif

/*****************************************************************************/
/* syscall wrappers — raw api/abi definitions */

#include <sys/syscall.h> /* no glibc wrappers */

/* aio_abi.h is not versioned in any way, so we cannot test for its existance */
#define IOCB_CMD_POLL 5

/* taken from linux/fs/aio.c. yup, that's a .c file.
 * not only is this totally undocumented, not even the source code
 * can tell you what the future semantics of compat_features and
 * incompat_features are, or what header_length actually is for.
 */
#define AIO_RING_MAGIC 0xa10a10a1
#define EV_AIO_RING_INCOMPAT_FEATURES 0
struct aio_ring {
    unsigned id;   /* kernel internal index number */
    unsigned nr;   /* number of io_events */
    unsigned head; /* Written to by userland or by kernel. */
    unsigned tail;

    unsigned magic;
    unsigned compat_features;
    unsigned incompat_features;
    unsigned header_length; /* size of aio_ring */

    struct io_event io_events[];
};

inline_size int
evsys_io_setup(unsigned nr_events, aio_context_t *ctx_idp) {
    return ev_syscall2(SYS_io_setup, nr_events, ctx_idp);
}

inline_size int
evsys_io_destroy(aio_context_t ctx_id) {
    return ev_syscall1(SYS_io_destroy, ctx_id);
}

inline_size int
evsys_io_submit(aio_context_t ctx_id, long nr, struct iocb *cbp[]) {
    return ev_syscall3(SYS_io_submit, ctx_id, nr, cbp);
}

inline_size int
evsys_io_cancel(aio_context_t ctx_id, struct iocb *cbp, struct io_event *result) {
    return ev_syscall3(SYS_io_cancel, ctx_id, cbp, result);
}

inline_size int
evsys_io_getevents(aio_context_t ctx_id, long min_nr, long nr, struct io_event *events, struct timespec *timeout) {
    return ev_syscall5(SYS_io_getevents, ctx_id, min_nr, nr, events, timeout);
}

/*****************************************************************************/
/* actual backed implementation */

ecb_cold static int
linuxaio_nr_events(EV_P) {
    /* we start with 16 iocbs and incraese from there
     * that's tiny, but the kernel has a rather low system-wide
     * limit that can be reached quickly, so let's be parsimonious
     * with this resource.
     * Rest assured, the kernel generously rounds up small and big numbers
     * in different ways (but doesn't seem to charge you for it).
     * The 15 here is because the kernel usually has a power of two as aio-max-nr,
     * and this helps to take advantage of that limit.
     */

    /* we try to fill 4kB pages exactly.
     * the ring buffer header is 32 bytes, every io event is 32 bytes.
     * the kernel takes the io requests number, doubles it, adds 2
     * and adds the ring buffer.
     * the way we use this is by starting low, and then roughly doubling the
     * size each time we hit a limit.
     */

    int requests   = 15 << linuxaio_iteration;
    int one_page   = (4096 / sizeof(struct io_event)) / 2;                                 /* how many fit into one page */
    int first_page = ((4096 - sizeof(struct aio_ring)) / sizeof(struct io_event) - 2) / 2; /* how many fit into the first page */

    /* if everything fits into one page, use count exactly */
    if (requests > first_page)
        /* otherwise, round down to full pages and add the first page */
        requests = requests / one_page * one_page + first_page;

    return requests;
}

/* we use out own wrapper structure in case we ever want to do something "clever" */
typedef struct aniocb {
    struct iocb io;
    /*int inuse;*/
} *ANIOCBP;

inline_size void
linuxaio_array_needsize_iocbp(ANIOCBP *base, int offset, int count) {
    while (count--) {
        /* TODO: quite the overhead to allocate every iocb separately, maybe use our own allocator? */
        ANIOCBP iocb = (ANIOCBP) ev_malloc(sizeof(*iocb));

        /* full zero initialise is probably not required at the moment, but
         * this is not well documented, so we better do it.
         */
        memset(iocb, 0, sizeof(*iocb));

        iocb->io.aio_lio_opcode = IOCB_CMD_POLL;
        iocb->io.aio_fildes     = offset;

        base[offset++] = iocb;
    }
}

ecb_cold static void
linuxaio_free_iocbp(EV_P) {
    while (linuxaio_iocbpmax--)
        ev_free(linuxaio_iocbps[linuxaio_iocbpmax]);

    linuxaio_iocbpmax = 0; /* next resize will completely reallocate the array, at some overhead */
}

/* The backend's final release (qev QB-338): the iocbs, and the two pointer arrays it grows itself --
 * the per-fd iocb table and the io_submit batch -- which linuxaio_free_iocbp keeps on purpose, for
 * a fork or a regrow to reuse. Called where this backend ends for good: its destroy, and the
 * permanent switch to epoll, after which no destroy of this backend runs. */
ecb_cold static void
linuxaio_free_arrays(EV_P) {
    linuxaio_free_iocbp(EV_A);
    ev_free(linuxaio_iocbps);
    linuxaio_iocbps = 0;
    array_free(linuxaio_submit, EMPTY);
}

/* the poll(2) events a request asks for */
inline_speed __u64
linuxaio_events(int ev) {
    return (ev & EV_READ ? POLLIN | POLLRDHUP : 0) | (ev & EV_WRITE ? POLLOUT : 0);
}

/* qev (qb Huly QB-1284): the queue outlives an iteration whose pass makes no poll (EVRUN_NOPOLL): linuxaio_poll()
 * alone submits it. A request therefore knows its place in the queue, one based, in aio_key -- a field of the kernel's
 * own, which io_submit does not look at and writes 0, KIOCB_KEY, into as it takes the request (fs/aio.c,
 * __io_submit_one(), io_submit_one() before it was split) --, and is queued only where the queue says so at that
 * place. The key is 0 in every request that is not queued: the kernel's 0, or the one written where a request leaves
 * the queue another way -- io_cancel refuses a request of any other key EINVAL (fs/aio.c, io_cancel()), and is asked
 * only for one the kernel took. A queued request was never submitted: a change asks it for the new events where it
 * stands, and a stop takes it out of the queue. It was left there: the poll of a later pass submitted it, its descriptor
 * closed meanwhile -- "event loop rejected bad fd", the process ended where assertions are compiled in --, or still
 * open and polled for no event, the file held open behind the program's close(); and changed or started again it stood
 * there twice, two polls in flight of which a stop cancels one, the file held open as well. */
static void
linuxaio_modify(EV_P_ int fd, int oev, int nev) {
    array_needsize(ANIOCBP, linuxaio_iocbps, linuxaio_iocbpmax, fd + 1, linuxaio_array_needsize_iocbp);
    ANIOCBP iocb = linuxaio_iocbps[fd];
    ANFD   *anfd = &anfds[fd];

    if (ecb_expect_false(iocb->io.aio_reqprio < 0)) {
        /* we handed this fd over to epoll, so undo this first */
        /* we do it manually because the optimisations on epoll_modify won't do us any good */
        epoll_ctl((int) (uintptr_t) backend_fd, EPOLL_CTL_DEL, fd, 0);
        anfd->emask          = 0;
        iocb->io.aio_reqprio = 0;
    } else if (ecb_expect_false(iocb->io.aio_buf)) {
        unsigned int const place = iocb->io.aio_key - 1U;
        int                eintr; /* bound EINTR retries so a signal storm cannot wedge us here (cf. kqueue) */

        if (place < (unsigned int) linuxaio_submitcnt && linuxaio_submits[place] == &iocb->io) {
            /* still queued: nothing in flight to cancel, no event of this generation to come */
            if (!nev) {
                struct iocb *last = linuxaio_submits[--linuxaio_submitcnt];

                linuxaio_submits[place] = last;
                last->aio_key           = place + 1U;
                iocb->io.aio_key        = 0; /* after the last one's: it may be the last itself */
            }

            iocb->io.aio_buf = linuxaio_events(nev);
            return;
        }

        /* iocb active, so cancel it first before resubmit */
        for (eintr = 0;; ++eintr) {
            /* on all relevant kernels, io_cancel fails with EINPROGRESS on "success" */
            if (ecb_expect_false(evsys_io_cancel(linuxaio_ctx, &iocb->io, (struct io_event *) 0) == 0))
                break;

            if (ecb_expect_true(errno == EINPROGRESS))
                break;

            /* the EINPROGRESS test is for nicer error message. clumsy. */
            if (errno != EINTR) {
                EV_ASSERT_MSG(errno != EINTR && errno != EINPROGRESS, "libev: linuxaio unexpected io_cancel failed");
                break;
            }

            /* EINTR: the cancel did not take effect; retry, but give up after a
             * bounded number of attempts. Bailing out is safe because the egen
             * bump below makes linuxaio_parse_events drop any late completion. */
            if (ecb_expect_false(eintr >= 255))
                break;
        }

        /* increment generation counter to avoid handling old events */
        ++anfd->egen;
    }

    iocb->io.aio_buf = linuxaio_events(nev);

    if (nev) {
        iocb->io.aio_data = (uint32_t) fd | ((__u64) (uint32_t) anfd->egen << 32);

        /* queue iocb up for io_submit; one still queued returned above */
        ++linuxaio_submitcnt;
        array_needsize(struct iocb *, linuxaio_submits, linuxaio_submitmax, linuxaio_submitcnt, array_needsize_noinit);
        linuxaio_submits[linuxaio_submitcnt - 1] = &iocb->io;
        iocb->io.aio_key                         = (unsigned int) linuxaio_submitcnt;
    }
}

static void
linuxaio_epoll_cb(EV_P_ struct ev_io *w, int revents) {
    epoll_poll(EV_A_ 0);
}

inline_speed void
linuxaio_fd_rearm(EV_P_ int fd) {
    anfds[fd].events                = 0;
    linuxaio_iocbps[fd]->io.aio_buf = 0;
    fd_change(EV_A_ fd, EV_ANFD_REIFY);
}

/* the context is gone, and every request with it, in flight or queued: each is armed again by the next reify */
ecb_cold static void
linuxaio_rearm_all(EV_P) {
    int fd;

    linuxaio_submitcnt = 0;

    for (fd = 0; fd < linuxaio_iocbpmax; ++fd)
        if (linuxaio_iocbps[fd]->io.aio_buf) {
            linuxaio_iocbps[fd]->io.aio_key = 0;
            linuxaio_fd_rearm(EV_A_ fd);
        }
}

/* The backend ends here and the loop goes on as an epoll loop, on the epoll set it embeds: upstream's road for a
 * context that cannot be made again (linuxaio_poll()), and the one a refusal takes (linuxaio_refused()). */
ecb_cold static void
linuxaio_becomes_epoll(EV_P) {
    linuxaio_free_arrays(EV_A);
    ev_io_stop(EV_A_ & linuxaio_epoll_w);
    ev_ref(EV_A);
    linuxaio_ctx = 0;

    backend        = EVBACKEND_EPOLL;
    backend_modify = epoll_modify;
    backend_poll   = epoll_poll;
}

/* qev (qb Huly QB-1284): io_submit or io_getevents failed with an errno the call does not have -- of io_submit EAGAIN,
 * EBADF, EFAULT, EINTR and EINVAL, of io_getevents EFAULT, EINTR and EINVAL --, in a loop both worked for as it came
 * up: a seccomp filter put on the process since. Taken for fatal, it ended the process at that pass. The context is
 * given up, every descriptor with a request in it is armed again, and the loop goes on as an epoll loop: the next
 * reify adds each to the embedded set, where the descriptors io_submit never took already are. io_destroy waits for
 * the requests in flight: it holds the loop's thread from some tens of milliseconds to seconds, once. */
ecb_noinline ecb_cold static void
linuxaio_refused(EV_P) {
    evsys_io_destroy(linuxaio_ctx); /* refused as well, or not: nothing reads the context again */
    linuxaio_rearm_all(EV_A);
    linuxaio_becomes_epoll(EV_A);
}

/* qev (qb Huly QB-1283): the descriptors io_submit refuses -- a terminal polled for input -- are watched
 * in the embedded epoll set, and the set through its own descriptor's poll here. A watcher stopped on one of them has
 * it taken out of the set by its reify (linuxaio_modify()), but a completion of the set's poll posted before -- the
 * descriptor became ready while its watcher was active -- was found by the next blocking pass, which it ended at once
 * with nothing to invoke: the drain (linuxaio_epoll_cb()) fed nobody. Such a completion tells the wait something only
 * when the set's drain feeds a watcher -- epoll_wait_once()'s own count, by the descriptors' masks: a watcher another
 * thread changed during the wait (EV_RELEASE_CB) still counts by its old one, and ends the pass, as on epoll -- or asks
 * for the kernel's state to be made again: drained here, on a blocking pass, when it is the one completion that told
 * (its watcher pending since this parse). Fed nothing -- nothing in the set ready, or a removal made by the drain --,
 * the poll, one-shot and spent, is submitted again at once, so that the wait made again sees the set, its watcher's
 * mask put back as the reify the parse asked for would compute it, and that reify's flag cleared: fd_event() feeds no
 * descriptor whose reify is pending, and the completion of the poll submitted here must reach its watcher, in this
 * wait or after it (the reify then finds nothing changed). Returns whether the completion told something: a watcher
 * fed, the state to be made again, or the poll not submitted again. */
ecb_noinline ecb_cold static int
linuxaio_epoll_tells(EV_P) {
    int const    fd = (int) (uintptr_t) backend_fd;
    int          told;
    struct iocb *iocb;

    (void) ev_clear_pending(EV_A_ & linuxaio_epoll_w); /* drained here: its callback would drain the set again */
    (void) epoll_wait_once(EV_A_ EV_TS_CONST(0.), &told);
    if (told)
        return 1;

    iocb           = &linuxaio_iocbps[fd]->io;
    iocb->aio_buf  = POLLIN | POLLRDHUP; /* EV_READ, as linuxaio_modify() asks it */
    iocb->aio_data = (uint32_t) fd | ((__u64) (uint32_t) anfds[fd].egen << 32);
    if (evsys_io_submit(linuxaio_ctx, 1, &iocb) != 1) {
        iocb->aio_buf = 0; /* left to the reify: the pass ends, as before */
        return 1;
    }
    anfds[fd].events = EV_READ;
    anfds[fd].reify  = 0; /* its entry in fdchanges stays: a reify of no flag and no change does nothing */
    return 0;
}

/* returns how many of them told something: an event of an older generation tells nothing -- the cancel of a stopped
 * or changed watcher's poll, posted by a kernel worker after io_cancel returned, or a poll that completed before its
 * watcher changed, left in the ring (Huly QB-1283) */
static int
linuxaio_parse_events(EV_P_ struct io_event *ev, int nr) {
    int told = 0;

    while (nr) {
        int      fd  = (int) (uint32_t) (ev->data & 0xffffffffU);
        uint32_t gen = (uint32_t) (ev->data >> 32);
        int      res = ev->res;

        EV_ASSERT_MSG(fd >= 0 && fd < anfdmax, "libev: iocb fd must be in-bounds");

        /* only accept events if generation counter matches */
        if (ecb_expect_true(gen == (uint32_t) anfds[fd].egen)) {
            /* feed events, we do not expect or handle POLLNVAL */
            fd_event(EV_A_ fd,
                     (res & (POLLOUT | POLLERR | POLLHUP) ? EV_WRITE : 0) | (res & (POLLIN | POLLERR | POLLHUP | POLLRDHUP) ? EV_READ : 0));

            /* linux aio is oneshot: rearm fd. TODO: this does more work than strictly needed */
            linuxaio_fd_rearm(EV_A_ fd);
            ++told;
        }

        --nr;
        ++ev;
    }

    return told;
}

/* get any events from ring buffer, return how many of them told something (0: none, or only an older generation's) */
static int
linuxaio_get_events_from_ring(EV_P) {
    struct aio_ring *ring = (struct aio_ring *) linuxaio_ctx;
    unsigned         head, tail;
    int              told;

    /* the kernel reads and writes both of these variables, */
    /* as a C extension, we assume that volatile use here */
    /* both makes reads atomic and once-only */
    head = *(volatile unsigned *) &ring->head;
    ECB_MEMORY_FENCE_ACQUIRE;
    tail = *(volatile unsigned *) &ring->tail;

    if (head == tail)
        return 0;

    /* parse all available events, but only once, to avoid starvation */
    if (ecb_expect_true(tail > head)) /* normal case around */
        told = linuxaio_parse_events(EV_A_ ring->io_events + head, tail - head);
    else /* wrapped around */
    {
        told = linuxaio_parse_events(EV_A_ ring->io_events + head, ring->nr - head);
        told += linuxaio_parse_events(EV_A_ ring->io_events, tail);
    }

    ECB_MEMORY_FENCE_RELEASE;
    /* as an extension to C, we hope that the volatile will make this atomic and once-only */
    *(volatile unsigned *) &ring->head = tail;

    return told;
}

inline_size int
linuxaio_ringbuf_valid(EV_P) {
    struct aio_ring *ring = (struct aio_ring *) linuxaio_ctx;

    return ecb_expect_true(ring->magic == AIO_RING_MAGIC) && ring->incompat_features == EV_AIO_RING_INCOMPAT_FEATURES
           && ring->header_length == sizeof(struct aio_ring); /* TODO: or use it to find io_event[0]? */
}

/* read at least one event from kernel, or timeout -- qev (Huly QB-1283): events of an older generation only (the
 * cancel of a stopped or changed watcher's poll, posted by a kernel worker after io_cancel returned -- found in the
 * ring as the pass begins, or ending its sleep, as the scheduler has it) tell nothing: the pass goes on to its sleep,
 * or sleeps again for the time it has left. The blocking pass after every stopped or changed watcher ended at once,
 * its timer unfired, where epoll, poll and select wait. An interrupted wait ends the wait, as before. And on a blocking
 * pass the embedded epoll set's poll, the one completion that told, tells as the set's drain says
 * (linuxaio_epoll_tells()). */
inline_size void
linuxaio_get_events(EV_P_ ev_tstamp timeout) {
    struct timespec ts;
    struct io_event ioev[8];           /* 256 octet stack space */
    int             want          = 1; /* how many events to request */
    int             ringbuf_valid = linuxaio_ringbuf_valid(EV_A);
    int             told          = 0; /* events that told something */
    int             interrupted   = 0;
    ev_tstamp const whole         = timeout;
    /* whether this wait has a deadline -- a flag, never the deadline's own value: a wall clock at or before the epoch
       gives one of 0 or less */
    int const       timed         = timeout > 0.;
    ev_tstamp       deadline      = 0.;
    /* a blocking pass, the embedded epoll set's watcher not pending as it begins: a parse that told one completion and
       left that watcher pending told the set's poll alone, which tells as its drain says (linuxaio_epoll_tells()) */
    int const       epoll_check   = timed && !ev_is_pending(&linuxaio_epoll_w);

    if (ecb_expect_true(ringbuf_valid)) {
        /* if the ring buffer has any events that tell something, we don't wait or call the kernel at all */
        told = linuxaio_get_events_from_ring(EV_A);
        if (ecb_expect_false(told == 1 && epoll_check && ev_is_pending(&linuxaio_epoll_w)))
            told = linuxaio_epoll_tells(EV_A);
        if (told)
            return;

        /* if the ring buffer is empty, and we don't have a timeout, then don't call the kernel */
        if (!timeout)
            return;
    } else
        /* no ringbuffer, request slightly larger batch */
        want = sizeof(ioev) / sizeof(ioev[0]);

    /* the wait is made from here, and its deadline taken here: a pass the ring answered read no clock.
       The loop's own time -- no clock read more, but whenever an io collect interval is set, its sleep taken or not
       (wait_deadline()) --, moved by wait_left() alone, when a wall clock stepped back */
    if (timed)
        deadline = wait_deadline(EV_A_ timeout);

    /* no events, so wait for some
     * for fairness reasons, we do this in a loop, to fetch all events
     */
    for (;;) {
        int res;

        EV_RELEASE_CB;

        EV_TS_SET(ts, timeout);
        res = evsys_io_getevents(linuxaio_ctx, 1, want, ioev, &ts);

        EV_ACQUIRE_CB;

        if (res < 0) {
            if (errno == EINTR)
                interrupted = 1; /* ignored, retry without waiting */
            else if (errno != EFAULT && errno != EINVAL) {
                linuxaio_refused(EV_A); /* no wait: the next pass is an epoll one */
                return;
            } else
                ev_syserr("(libev) linuxaio io_getevents");
        } else if (res) {
            /* at least one event available, handle them */
            int got = linuxaio_parse_events(EV_A_ ioev, res);

            if (ecb_expect_true(ringbuf_valid))
                /* if we have a ring buffer, handle any remaining events in it */
                got += linuxaio_get_events_from_ring(EV_A);
            if (ecb_expect_false(got == 1 && !told && epoll_check && ev_is_pending(&linuxaio_epoll_w)))
                got = linuxaio_epoll_tells(EV_A); /* the embedded epoll set's poll alone: as its drain says */
            told += got;

            if (ecb_expect_true(ringbuf_valid)) {
                /* at this point, we should have handled all outstanding events -- and told something, or wait on */
                if (told)
                    break;
            } else if (res < want && told)
                /* otherwise, if there were fewer events than we wanted, we assume there are no more */
                break;
        } else
            break; /* no events from the kernel, we are done */

        if (told || interrupted || !timed)
            timeout = EV_TS_CONST(0.); /* only wait in the first iteration */
        else {
            /* everything read told nothing -- an older generation's, or the epoll set's poll that fed nobody: wait
               again, for the time left */
            timeout = wait_left(&deadline, whole);
            if (timeout <= 0.)
                break;
        }
    }
}

inline_size int
linuxaio_io_setup(EV_P) {
    linuxaio_ctx = 0;
    return evsys_io_setup(linuxaio_nr_events(EV_A), &linuxaio_ctx);
}

static void
linuxaio_poll(EV_P_ ev_tstamp timeout) {
    int submitted;
    /* qev (Huly QB-1283): the pass's changes are submitted here, after ev_run sized the wait -- a descriptor refused
     * now (io_submit's EBADF in a build without assertions, or epoll's ENOSPC / ENOMEM in the EINVAL fallback below, in
     * every build) is killed, its watchers told EV_ERROR, and this pass does not then wait for it: the change list,
     * empty as a pass that waits comes here, holds it (as in ev_run) */

    /* first phase: submit new iocbs */

    /* io_submit might return less than the requested number of iocbs */
    /* this is, afaics, only because of errors, but we go by the book and use a loop, */
    /* which allows us to pinpoint the erroneous iocb */
    for (submitted = 0; submitted < linuxaio_submitcnt;) {
        int res = evsys_io_submit(linuxaio_ctx, linuxaio_submitcnt - submitted, linuxaio_submits + submitted);

        if (ecb_expect_false(res < 0)) {
            if (errno == EINVAL) {
                /* This happens for unsupported fds, officially, but in my testing,
                 * also randomly happens for supported fds. We fall back to good old
                 * poll() here, under the assumption that this is a very rare case.
                 * See https://lore.kernel.org/patchwork/patch/1047453/ to see
                 * discussion about such a case (ttys) where polling for POLLIN
                 * fails but POLLIN|POLLOUT works.
                 */
                struct iocb *iocb = linuxaio_submits[submitted];
                epoll_modify(EV_A_ iocb->aio_fildes, 0, anfds[iocb->aio_fildes].events);
                iocb->aio_reqprio = -1; /* mark iocb as epoll */
                iocb->aio_key     = 0;  /* out of the queue */

                res = 1; /* skip this iocb - another iocb, another chance */
            } else if (errno == EAGAIN) {
                /* This happens when the ring buffer is full, or some other shit we
                 * don't know and isn't documented. Most likely because we have too
                 * many requests and linux aio can't be assed to handle them.
                 * In this case, we try to allocate a larger ring buffer, freeing
                 * ours first. This might fail, in which case we have to fall back to 100%
                 * epoll.
                 * God, how I hate linux not getting its act together. Ever.
                 */
                evsys_io_destroy(linuxaio_ctx);
                linuxaio_rearm_all(EV_A);

                ++linuxaio_iteration;
                if (linuxaio_io_setup(EV_A) < 0) {
                    /* TODO: rearm all and recreate epoll backend from scratch */
                    /* TODO: might be more prudent? */

                    /* to bad, we can't get a new aio context, go 100% epoll */
                    linuxaio_becomes_epoll(EV_A);
                }

                timeout = EV_TS_CONST(0.);
                /* it's easiest to handle this mess in another iteration */
                return;
            } else if (errno == EBADF) {
                struct iocb *iocb = linuxaio_submits[submitted];
                EV_ASSERT_MSG(errno != EBADF, "libev: event loop rejected bad fd");
                iocb->aio_key = 0; /* out of the queue, and never the kernel's: nothing to cancel */
                iocb->aio_buf = 0;
                fd_kill(EV_A_ iocb->aio_fildes);

                res = 1;               /* skip this iocb */
            } else if (errno == EINTR) /* not seen in reality, not documented */
                res = 0;               /* silently ignore and retry */
            else if (errno != EFAULT) {
                linuxaio_refused(EV_A); /* no wait: the next pass is an epoll one */
                return;
            } else {
                ev_syserr("(libev) linuxaio io_submit");
                res = 0;
            }
        }

        submitted += res;
    }

    linuxaio_submitcnt = 0;

    if (ecb_expect_false(fdchangecnt))
        timeout = EV_TS_CONST(0.); /* a kill at submission: its EV_ERROR is pending */

    /* second phase: fetch and parse events */

    linuxaio_get_events(EV_A_ timeout);
}

inline_size int
linuxaio_init(EV_P_ int flags) {
    /* would be great to have a nice test for IOCB_CMD_POLL instead */
    /* also: test some semi-common fd types, such as files and ttys in recommended_backends */
    /* 4.18 introduced IOCB_CMD_POLL, 4.19 made epoll work, and we need that */
    if (ev_linux_version() < 0x041300)
        return 0;

    if (!epoll_init(EV_A_ 0))
        return 0;

    linuxaio_iteration = 0;

    /* The context, then the backend's own two calls beside it, asked once as epoll_init asks for epoll_pwait2:
     * io_submit of nothing, and io_getevents for nothing, at once. The backend serves only if all three WORKED;
     * refused, whatever the errno (a seccomp filter that lets io_setup through and not these), it is not available and
     * the loop takes the next one it was asked for: a pass that meets the refusal is fatal (ev_syserr). A call that
     * worked here and is refused later makes the loop an epoll one (linuxaio_refused()). EINTR is no refusal:
     * io_getevents answers it when it has no event to give and a signal is pending (fs/aio.c, io_getevents()), and is
     * asked again. */
    {
        struct timespec zero  = {0, 0};
        int const       made  = linuxaio_io_setup(EV_A) >= 0;
        int             asked = -1;

        if (made && evsys_io_submit(linuxaio_ctx, 0, 0) >= 0)
            {
                /* asked again when a signal interrupts it, sixteen times at most: a filter that answers EINTR to the
                 * call made the creation of a loop go round for ever -- then the backend is not available */
                int tries = 0;
                do
                    asked = evsys_io_getevents(linuxaio_ctx, 0, 0, 0, &zero);
                while (asked < 0 && errno == EINTR && ++tries < 16);
            }

        if (asked < 0) {
            if (made)
                evsys_io_destroy(linuxaio_ctx);
            epoll_destroy(EV_A);
            if (backend_fd != (uintptr_t) -1) {
                close((int) (uintptr_t) backend_fd);
                backend_fd = (uintptr_t) -1;
            }
            return 0;
        }
    }

    ev_io_init(&linuxaio_epoll_w, linuxaio_epoll_cb, (int) (uintptr_t) backend_fd, EV_READ);
    ev_set_priority(&linuxaio_epoll_w, EV_MAXPRI);
    ev_io_start(EV_A_ & linuxaio_epoll_w);
    ev_unref(EV_A); /* watcher should not keep loop alive */

    backend_modify = linuxaio_modify;
    backend_poll   = linuxaio_poll;

    linuxaio_iocbpmax = 0;
    linuxaio_iocbps   = 0;

    linuxaio_submits   = 0;
    linuxaio_submitmax = 0;
    linuxaio_submitcnt = 0;

    return EVBACKEND_LINUXAIO;
}

inline_size void
linuxaio_destroy(EV_P) {
    ev_io_stop(EV_A_ & linuxaio_epoll_w);
    epoll_destroy(EV_A);
    linuxaio_free_arrays(EV_A);
    evsys_io_destroy(linuxaio_ctx); /* fails in child, aio context is destroyed */
    if (backend_fd != (uintptr_t) -1) {
        close((int) (uintptr_t) backend_fd);
        backend_fd = (uintptr_t) -1;
    }
}

ecb_cold static void
linuxaio_fork(EV_P) {
    linuxaio_submitcnt = 0;         /* all pointers were invalidated */
    linuxaio_free_iocbp(EV_A);      /* this frees all iocbs, which is very heavy-handed */
    evsys_io_destroy(linuxaio_ctx); /* fails in child, aio context is destroyed */

    linuxaio_iteration = 0; /* we start over in the child */

    if (linuxaio_io_setup(EV_A) < 0) {
        /* qev (qb Huly QB-1284): no context for the child -- io_setup refused there by a filter put on since the loop
         * came up, or the system's quota taken --: it goes on as an epoll loop, as a loop refused one of the backend's
         * calls in a pass does. It asked again for ever, the error at each turn: the child's process ended. */
        epoll_fork(EV_A);
        linuxaio_becomes_epoll(EV_A);
        return;
    }

    /* forking epoll should also effectively unregister all fds from the backend */
    epoll_fork(EV_A);
    /* epoll_fork already did this. hopefully */
    /*fd_rearm_all (EV_A);*/

    ev_io_stop(EV_A_ & linuxaio_epoll_w);
    ev_io_set(&linuxaio_epoll_w, (int) (uintptr_t) backend_fd, EV_READ);
    ev_io_start(EV_A_ & linuxaio_epoll_w);
}
