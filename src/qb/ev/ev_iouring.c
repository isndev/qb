/*
 * qb-io libev backend: Linux io_uring (POLL_ADD / POLL_REMOVE) + timerfd sleep.
 *
 * Goals vs. a minimal upstream-style uring glue:
 * - COOP_TASKRUN | TASKRUN_FLAG when supported, with automatic fallback if io_uring_setup rejects them;
 *   never SINGLE_ISSUER, so a loop may move between threads between calls, as libev allows.
 * - No silent loss of SQEs when the submission ring is full: flush to the kernel, then retry.
 * - Correct iouring_to_submit accounting across enter / fd_event (no blanket zero at poll end).
 * - Blocking: poll(2) on the ring fd for the pass's own deadline (the timerfd, absolute, its precise wake -- with a
 *   monotonic clock; without one poll(2)'s timeout, to the millisecond), EINTR-safe.
 * - mmap: MAP_POPULATE first, fallback without; EINTR retry; total ring size bounds + overflow checks.
 * - Memory fences on SQ tail, CQ head/tail visibility; POLL_ADD one-shot re-arm via fd_change like linuxaio.
 * - CQEs: a stale generation is ignored; a current poll that ended without an event (res 0,
 *   -ECANCELED/-EINTR/-ENOENT) is re-armed; mmap offsets sanity-checked.
 * - timerfd: drain expirations with EINTR retry; EAGAIN ignored; other read errors -> ev_syserr.
 * - loop_destroy skips close(backend_fd) before iouring_destroy (see ev.c) to avoid double-close.
 *
 * Requires a kernel new enough for IORING_OP_POLL_ADD (libev gates the backend in ev.c).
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

#include <linux/io_uring.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <poll.h>
#include <limits.h>

#ifndef POLLRDHUP
#define POLLRDHUP 0
#endif

#define IOURING_QUEUE_DEPTH 64
#define USERDATA_REMOVE ((uint64_t) -2)

#define IOURING_SQ_FLUSH_MAX_SPIN 64
/* Refuse absurd ring maps (bad kernel params / fuzz); normal depth is tiny. */
#define IOURING_MAX_RING_BYTES ((uint64_t) 32 << 20)
#define IOURING_CQ_DRAIN_BUDGET 4096

/* UAPI flags not present in every distro linux/io_uring.h (kernel may still support them). */
#ifndef IORING_SETUP_COOP_TASKRUN
#define IORING_SETUP_COOP_TASKRUN (1U << 8)
#endif
#ifndef IORING_SETUP_TASKRUN_FLAG
#define IORING_SETUP_TASKRUN_FLAG (1U << 9)
#endif
#ifndef IORING_SQ_TASKRUN
#define IORING_SQ_TASKRUN (1U << 2)
#endif

/* CQ-overflow handling flags (stable UAPI, but define defensively for old headers). */
#ifndef IORING_SQ_CQ_OVERFLOW
#define IORING_SQ_CQ_OVERFLOW (1U << 1)
#endif
#ifndef IORING_ENTER_GETEVENTS
#define IORING_ENTER_GETEVENTS (1U << 0)
#endif
#ifndef IORING_FEAT_NODROP
#define IORING_FEAT_NODROP (1U << 1)
#endif

/* NOTE: multishot POLL_ADD (IORING_POLL_ADD_MULTI, kernel 5.13+) was evaluated as
 * an optimisation to drop the one-shot re-arm SQE per event. It is intentionally
 * NOT used: multishot is level-triggered and re-armed by the kernel, so a
 * persistently-ready fd (e.g. a writable socket) delivers completions
 * continuously, which violates libev's "one event per loop iteration, re-arm
 * only if still wanted" contract that qb-io depends on (it broke partial-write/
 * EOS accounting and hung TCP sessions in testing). The one-shot + fd_reify re-arm path below keeps
 * that contract. Unlike epoll it does not poll the file again at a wake: an event may be spurious. */

#ifndef ECANCELED
#define ECANCELED 125 /* Linux asm-generic/errno.h */
#endif

/* Two functions of this backend are written once and compiled twice, the non-blocking pass's copy apart from the
 * blocking pass's (iouring_enter_submit_inline(), iouring_cq_drain_inline()). Forced, as ev_epoll.c forces its wait:
 * left to the compiler, one function with several callers stays one copy, out of line. */
#if ECB_GCC_VERSION(3, 1) || ECB_CLANG_VERSION(2, 8)
#define EV_IOURING_INLINE static inline __attribute__((__always_inline__))
#else
#define EV_IOURING_INLINE static inline
#endif

/* Map a uring region; retry without MAP_POPULATE when populate fails (memory pressure, LXC, old kernels). */
static void *
iouring_mmap_region(int uring_fd, off_t off, size_t len) {
    void *addr;

    do
        addr = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, uring_fd, off);
    while (addr == MAP_FAILED && errno == EINTR);

    if (addr != MAP_FAILED)
        return addr;
    if (errno == ENOMEM || errno == EINVAL || errno == EPERM || errno == EAGAIN) {
        do
            addr = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, uring_fd, off);
        while (addr == MAP_FAILED && errno == EINTR);
    }
    return addr;
}

/* Returns 0 on success; fills *sq_sz, *cq_sz, *sqe_sz as uint32_t for loop storage. */
static int
iouring_validate_ring_layout(struct io_uring_params *p, uint32_t *sq_sz, uint32_t *cq_sz, uint32_t *sqe_sz) {
    uint64_t sq, cq, sqe;
    uint64_t max_u32 = (uint64_t) UINT32_MAX;

    if (ecb_expect_false(!p->sq_entries || !p->cq_entries))
        return -1;

    sq = (uint64_t) p->sq_off.array + (uint64_t) p->sq_entries * sizeof(unsigned);
    if (sq < (uint64_t) p->sq_off.array || sq > IOURING_MAX_RING_BYTES || sq > max_u32)
        return -1;

    cq = (uint64_t) p->cq_off.cqes + (uint64_t) p->cq_entries * sizeof(struct io_uring_cqe);
    if (cq < (uint64_t) p->cq_off.cqes || cq > IOURING_MAX_RING_BYTES || cq > max_u32)
        return -1;

    sqe = (uint64_t) p->sq_entries * sizeof(struct io_uring_sqe);
    if (sqe > IOURING_MAX_RING_BYTES || sqe > max_u32)
        return -1;

    *sq_sz  = (uint32_t) sq;
    *cq_sz  = (uint32_t) cq;
    *sqe_sz = (uint32_t) sqe;
    return 0;
}

/* Kernel must place head/tail/mask/array/cqes inside the mmap windows we computed. */
static int
iouring_validate_ptr_offsets(const struct io_uring_params *p, uint32_t sq_sz, uint32_t cq_sz) {
    const uint64_t u      = sizeof(unsigned);
    const uint64_t cqe_sz = sizeof(struct io_uring_cqe);

    if ((uint64_t) p->sq_off.head + u > (uint64_t) sq_sz || (uint64_t) p->sq_off.tail + u > (uint64_t) sq_sz
        || (uint64_t) p->sq_off.ring_mask + u > (uint64_t) sq_sz || (uint64_t) p->sq_off.flags + u > (uint64_t) sq_sz
        || (uint64_t) p->sq_off.array + (uint64_t) p->sq_entries * u > (uint64_t) sq_sz)
        return -1;

    if ((uint64_t) p->cq_off.head + u > (uint64_t) cq_sz || (uint64_t) p->cq_off.tail + u > (uint64_t) cq_sz
        || (uint64_t) p->cq_off.ring_mask + u > (uint64_t) cq_sz
        || (uint64_t) p->cq_off.cqes + (uint64_t) p->cq_entries * cqe_sz > (uint64_t) cq_sz)
        return -1;

    return 0;
}

static inline int
sys_io_uring_setup(unsigned entries, struct io_uring_params *p) {
    return syscall(__NR_io_uring_setup, entries, p);
}

static inline int
sys_io_uring_enter(int fd, unsigned to_submit, unsigned min_complete, unsigned flags, void *sig, size_t sigsz) {
    return syscall(__NR_io_uring_enter, fd, to_submit, min_complete, flags, sig, sigsz);
}

static void
iouring_account_consumed(EV_P_ unsigned consumed) {
    if (consumed >= iouring_to_submit)
        iouring_to_submit = 0;
    else
        iouring_to_submit -= consumed;
}

static unsigned iouring_submit_busy(EV_P_ int *tfd_fired); /* below, with the drain it makes */
static void     iouring_poll(EV_P_ ev_tstamp timeout); /* the backend's poll, until a refusal replaces it */

#if EV_USE_EPOLL
/* qev (qb Huly QB-1284): one of the backend's two calls -- io_uring_enter, and the timerfd_settime of its timerfd --
 * failed with an errno the call does not have, in a loop both worked for as it came up: a seccomp filter put on the
 * process since. Taken for fatal, as every failure of theirs, it ended the process at the first submission. The loop
 * becomes an epoll loop instead, as upstream libev's ring that cannot grow does and as linux aio does here: the ring
 * and its timerfd released, an epoll set made, every descriptor armed again (fd_rearm_all()).
 * The refusal is met anywhere a submission is made -- under fd_reify, under a drain's caller --, where the ring cannot
 * be unmapped under the functions that read it. So it is only noted there (iouring_refused()): the backend's poll
 * function is replaced, which costs the passing path nothing, and the submission ring is emptied on this side, the
 * count of what is to submit with it -- the count is the entries between the ring's head and its tail, and a flush
 * asks the kernel for that many --, so that a reify that goes on gets the entries it asks for. The backend's next
 * poll is the change itself (iouring_poll_refused()): never under a reify nor a drain, and before any wait. A change
 * of the timerfd's own descriptor is left pending for that pass to be made: a loop embedded in another is run by its
 * embedder for as long as it has changes to reify (embed_prepare_cb()), and the embedder waits on the ring's
 * descriptor otherwise.
 * The call's own errors are still errors: of io_uring_enter (io_uring/io_uring.c, Linux 5.5 to 6.12) EAGAIN, EBADF,
 * EBADFD, EBADR, EBUSY, EEXIST, EFAULT, EINTR, EINVAL, ENOMEM, ENXIO, EOPNOTSUPP, EOWNERDEAD and ETIME; of
 * timerfd_settime EBADF, EFAULT and EINVAL (ECANCELED is not asked for here). */
static void iouring_poll_refused(EV_P_ ev_tstamp timeout);

ecb_noinline ecb_cold static int
iouring_refused(EV_P_ int enter) {
    switch (errno) {
        case EBADF:
        case EFAULT:
        case EINVAL:
            return 0;
        case EAGAIN:
        case EBADFD:
        case EBADR:
        case EBUSY:
        case EEXIST:
        case EINTR:
        case ENOMEM:
        case ENXIO:
        case EOPNOTSUPP:
        case EOWNERDEAD:
        case ETIME:
            if (enter == 1 || (enter == 2 && errno == ENOMEM)) /* io_uring_enter's own; of poll(2)'s, ENOMEM */
                return 0;
            break;
        default:
            break;
    }

    backend_poll = iouring_poll_refused;
    fd_change(EV_A_ iouring_tfd, EV_ANFD_REIFY);
    ECB_MEMORY_FENCE_ACQUIRE;
    *iouring_sq_tail  = *iouring_sq_head;
    iouring_to_submit = 0;
    ECB_MEMORY_FENCE_RELEASE;
    return 1;
}
#else
/* a build made by hand with io_uring and without epoll -- qev's own configuration makes none: io_uring asks for
 * epoll --: no older backend to become, and a refusal is the error it was */
#define iouring_refused(...) 0
#endif

/* One io_uring_enter that submits, compiled in line in the two passes -- the non-blocking one (iouring_poll()) makes it
 * once a pass as soon as one descriptor is ready, its one-shot poll submitted again -- and out of line below for a full
 * submission ring's flush. Compiled once, its three callers kept it out of line, and the non-blocking pass paid the
 * call and the registers it saves: 21 instructions a pass over a ready descriptor (g++ 14, x86-64).
 * A submission refused EBUSY is made again once the completion queue was read (iouring_submit_busy()). A blocking pass
 * hands its timeout and its deadline: when that reading told something both are made none, so that the pass polls the
 * ring once without sleeping and ends, as one a completion woke. It hands its note of the timerfd's expiry too: the
 * reading may be what takes it. The other callers hand none of the three.
 * The reading makes a call of its own, which a filter can refuse: that refusal is noted there (iouring_refused()) and
 * leaves nothing to submit, so no submission is made again and a blocking pass ends, as after a submission refused. */
EV_IOURING_INLINE int
iouring_enter_submit_inline(EV_P_ unsigned to_submit, const char *context, ev_tstamp *timeout, ev_tstamp *deadline, int *tfd_fired) {
    for (;;) {
        int r;

        EV_RELEASE_CB;
        r = sys_io_uring_enter(iouring_fd, to_submit, 0, 0, 0, 0);
        EV_ACQUIRE_CB;

        if (r < 0 && errno == EINTR)
            continue;

        if (r < 0 && errno == EBUSY) {
            unsigned const read = iouring_submit_busy(EV_A_ tfd_fired);

            if (read) {
                if (timeout && (read > 1 || !iouring_to_submit))
                    *timeout = *deadline = EV_TS_CONST(0.);
                if (iouring_to_submit)
                    continue;
                return r; /* the call that asks for the backlog was refused: nothing is left to submit */
            }
            /* nothing to read: not the refusal of a full queue, and the error it is (errno says EBUSY again) */
        }

        if (r < 0) {
            /* refused: noted, and a blocking pass polls the ring once and ends; what follows leaves nothing to
             * submit, as it does after an error that is reported */
            if (!iouring_refused(EV_A_ 1))
                ev_syserr(context);
            else if (timeout)
                *timeout = *deadline = EV_TS_CONST(0.);
        }

        if (ecb_expect_false(r == 0 && to_submit != 0)) {
            errno = EIO;
            ev_syserr("(libev) io_uring_enter consumed no pending SQEs");
        }

        iouring_account_consumed(EV_A_(unsigned) r);
        ECB_MEMORY_FENCE_ACQUIRE;
        return r;
    }
}

/* the copy of a full submission ring's flush */
ecb_noinline static int
iouring_enter_submit(EV_P_ unsigned to_submit, const char *context) {
    return iouring_enter_submit_inline(EV_A_ to_submit, context, 0, 0, 0);
}

/* Peek one SQE slot; does not flush. Caller must ensure kernel has consumed SQEs if full. */
static struct io_uring_sqe *
iouring_sqe_try(EV_P) {
    unsigned tail = *iouring_sq_tail;
    ECB_MEMORY_FENCE_ACQUIRE;
    if ((tail - *iouring_sq_head) >= iouring_sq_ring_entries)
        return 0;
    return &((struct io_uring_sqe *) iouring_sqes)[tail & *iouring_sq_ring_mask];
}

/* Push pending SQEs to the kernel so the SQ ring frees slots (single-threaded libev loop). */
static void
iouring_sq_flush(EV_P) {
    unsigned n = iouring_to_submit;
    if (!n)
        return;

    (void) iouring_enter_submit(EV_A_ n, "(libev) io_uring_enter (flush sq)");
}

static struct io_uring_sqe *
iouring_get_sqe(EV_P) {
    int spin;
    for (spin = 0; spin < IOURING_SQ_FLUSH_MAX_SPIN; ++spin) {
        struct io_uring_sqe *sqe = iouring_sqe_try(EV_A);
        if (ecb_expect_true(sqe))
            return sqe;
        iouring_sq_flush(EV_A);
    }
    ev_syserr("(libev) io_uring submission queue saturated");
    return 0;
}

static void
submit_sqe(EV_P_ struct io_uring_sqe *sqe) {
    (void) sqe;
    unsigned index          = *iouring_sq_tail & *iouring_sq_ring_mask;
    iouring_sq_array[index] = index;
    /* Publish SQE before advancing the submission queue tail (kernel may read immediately). */
    ECB_MEMORY_FENCE_RELEASE;
    (*iouring_sq_tail)++;
    ++iouring_to_submit;
}

static void
iouring_tfd_cb(EV_P_ ev_io *w, int revents) {
    uint64_t val;
    ssize_t  n;
    (void) revents;
    for (;;) {
        n = read(iouring_tfd, &val, sizeof(val));
        if (n == (ssize_t) sizeof(val))
            break;
        if (n < 0 && errno == EINTR)
            continue;
        /* EAGAIN: no expirations to drain; other errors are exceptional for timerfd. */
        if (n < 0 && errno != EAGAIN)
            ev_syserr("(libev) io_uring timerfd read");
        break;
    }
    /* qev (qb Huly QB-1283): the timerfd names no deadline once an expiry was read -- it is one-shot,
     * disarmed from then on. A read that found none is the callback of a completion iouring_poll_wait answered by arming
     * the timerfd again (timerfd_settime resets the count): it is armed for iouring_tfd_to, which stays. Reset there
     * too, the next pass with that same deadline -- the usual one: the timer still pending -- armed it once more. */
    if (n == (ssize_t) sizeof(val))
        iouring_tfd_to = EV_TSTAMP_HUGE;
}

static void
iouring_modify(EV_P_ int fd, int oev, int nev) {
    if (oev) {
        struct io_uring_sqe *sqe = iouring_get_sqe(EV_A);
        if (ecb_expect_false(!sqe))
            return;

        memset(sqe, 0, sizeof(*sqe));
        sqe->opcode    = IORING_OP_POLL_REMOVE;
        sqe->fd        = fd;
        sqe->addr      = (uint64_t) ((uint32_t) fd | ((uint64_t) (uint32_t) anfds[fd].egen << 32));
        sqe->user_data = USERDATA_REMOVE;
        submit_sqe(EV_A_ sqe);
        ++anfds[fd].egen;
    }

    if (nev) {
        struct io_uring_sqe *sqe = iouring_get_sqe(EV_A);
        if (ecb_expect_false(!sqe))
            return;

        memset(sqe, 0, sizeof(*sqe));
        sqe->opcode      = IORING_OP_POLL_ADD;
        sqe->fd          = fd;
        sqe->poll_events = (nev & EV_READ ? POLLIN | POLLRDHUP : 0) | (nev & EV_WRITE ? POLLOUT : 0);
        sqe->user_data   = (uint32_t) fd | ((uint64_t) (uint32_t) anfds[fd].egen << 32);
        submit_sqe(EV_A_ sqe);
    }
}

/* Drain all currently-visible CQEs into the libev pending queue, advancing the
 * CQ head. Bounded by IOURING_CQ_DRAIN_BUDGET to keep one iteration fair.
 * Returns how many of them changed the loop -- an event fed, a descriptor killed or
 * re-armed --: a POLL_REMOVE's own completion, and a poll of an older generation
 * (the one a POLL_REMOVE cancelled), change nothing (Huly QB-1283).
 * The loop's own timerfd is not counted there: its expiry is fed and re-armed like any
 * descriptor's, and noted in *tfd_fired -- told apart by its descriptor, the one thing a
 * completion carries. It says a deadline passed, not which pass's: iouring_poll_wait reads the
 * clock against its own (qb Huly QB-1283).
 * Compiled twice (qb Huly QB-1284): the blocking pass's copy counts and notes, iouring_cq_drain(); the non-blocking
 * pass reads neither answer, and its copy, iouring_cq_drain_quiet(), counts nothing and compares no descriptor with the
 * timerfd's. */
EV_IOURING_INLINE unsigned
iouring_cq_drain_inline(EV_P_ int *tfd_fired) {
    ECB_MEMORY_FENCE_ACQUIRE;
    unsigned head    = *iouring_cq_head;
    unsigned mask    = *iouring_cq_ring_mask;
    unsigned drained = 0;
    unsigned told    = 0;

    for (;;) {
        unsigned tail;

        ECB_MEMORY_FENCE_ACQUIRE;
        tail = *iouring_cq_tail;
        if (head == tail)
            break;
        if (ecb_expect_false(++drained > IOURING_CQ_DRAIN_BUDGET))
            break;

        struct io_uring_cqe *cqe       = &((struct io_uring_cqe *) (void *) ((char *) iouring_cq_ring + iouring_cq_cqes))[head & mask];
        uint64_t             user_data = cqe->user_data;

        /* The one reserved tag is a POLL_REMOVE's own completion: its low half, 0xfffffffe, is no
         * descriptor. Every other tag is fd | generation << 32, 0 included -- descriptor 0 at
         * generation 0, i.e. its first registration, which must be delivered and re-armed like
         * any other (qev QB-336: it was skipped, and a watcher on fd 0 never fired). */
        if (user_data == USERDATA_REMOVE)
            goto skip;

        int fd = (int) (uint32_t) (user_data & 0xffffffffU);
        if (fd < 0 || fd >= anfdmax)
            goto skip;

        int gen = (int) (user_data >> 32);
        if ((uint32_t) anfds[fd].egen != (uint32_t) gen)
            goto skip;

        int res = cqe->res;
        if (ecb_expect_false(res <= 0)) {
            /* The generation matched, so this poll ended without being asked to: a POLL_REMOVE of
             * ours bumps the generation before the poll it cancels completes. */
            ++told;
            if (res == -EBADF)
                fd_kill(EV_A_ fd);
            else if (res == 0 || res == -ECANCELED || res == -EINTR || res == -ENOENT) {
                /* Ended without an event -- an empty mask (some kernels), or cancelled by the
                 * kernel, which does that to a poll whose submitting thread has exited when it
                 * fires (qev QB-744: a loop handed to another thread). Dropping it left the
                 * watcher silent for good; re-armed, fd_reify submits it again from the thread
                 * running the loop now. */
                anfds[fd].events = 0;
                fd_change(EV_A_ fd, EV_ANFD_REIFY);
            } else {
                errno = -res;
                ev_syserr("(libev) io_uring poll error");
            }
            goto skip;
        }

        int ev = 0;
        if (res & (POLLIN | POLLRDHUP))
            ev |= EV_READ;
        if (res & POLLOUT)
            ev |= EV_WRITE;
        if (res & (POLLERR | POLLHUP))
            ev |= (EV_READ | EV_WRITE);

        if (ev) {
            /* POLL_ADD is one-shot; mirror linuxaio_fd_rearm so fd_reify re-submits. */
            if (ecb_expect_false(fd == iouring_tfd))
                *tfd_fired = 1;
            else
                ++told;
            fd_event(EV_A_ fd, ev);
            anfds[fd].events = 0;
            fd_change(EV_A_ fd, EV_ANFD_REIFY);
        }

    skip:
        head++;
    }

    ECB_MEMORY_FENCE_RELEASE;
    *iouring_cq_head = head;
    return told;
}

static unsigned
iouring_cq_drain(EV_P_ int *tfd_fired) {
    return iouring_cq_drain_inline(EV_A_ tfd_fired);
}

ecb_noinline static void
iouring_cq_drain_quiet(EV_P) {
    int tfd_fired; /* written, never read: the store and the test before it are not compiled */

    (void) iouring_cq_drain_inline(EV_A_ & tfd_fired);
}

/* Brings into the ring what the kernel holds back from it: the completions that found it full (IORING_SQ_CQ_OVERFLOW:
 * a kernel with IORING_FEAT_NODROP keeps them aside), and those that wait for this task to enter the kernel
 * (IORING_SQ_TASKRUN, under COOP_TASKRUN -- qev QB-81). The loop wakes through poll(2) on the ring and never enters for
 * completions, so without this an overflow would leave descriptors untold, and a loop that spins in user space would
 * see a ready descriptor only at the scheduler's tick. One io_uring_enter(GETEVENTS), the loop's lock released around
 * it as around every other; the caller drains again. */
ecb_noinline static void
iouring_enter_getevents(EV_P) {
    for (;;) {
        int r;

        EV_RELEASE_CB;
        r = sys_io_uring_enter(iouring_fd, 0, 0, IORING_ENTER_GETEVENTS, 0, 0);
        EV_ACQUIRE_CB;
        if (r < 0 && errno == EINTR)
            continue; /* a signal: asked again at once */
        /* qev (qb Huly QB-1284): the answer is read. A refusal -- an errno the call does not have -- is noted here as
         * anywhere (iouring_refused()), and the caller's wait ends: unread, with handlers that stop their watchers so
         * that nothing is submitted again, the backlog stayed in the kernel, the ring stayed readable and the blocking
         * pass went round until its deadline. An errno the call does have is left as it was: nothing was brought in,
         * and the pass goes on with what the ring holds (EBUSY is not an answer of this form: it submits nothing). */
        if (r < 0)
            (void) iouring_refused(EV_A_ 1);
        break;
    }
}

/* qev (qb Huly QB-1284): a submission was refused EBUSY. Linux 5.5 to 5.12 refuse one (fs/io_uring.c, io_submit_sqes())
 * while completions that overflowed the queue still wait once it was given what it had room for: the queue is full, and
 * the kernel brings the rest in only as it is read. So the queue is read, what the kernel holds back is asked for and
 * read too, and the caller submits again -- once more if the backlog was longer than the queue, which is then full
 * again and read again. Taken for fatal, the refusal ended the process of any loop that had more descriptors ready at
 * one reify than its queues hold.
 * Returns 0 when there was nothing to read: the refusal is not that one, the caller reports it as the error it is, and
 * no submission is made again for nothing. Otherwise 1, plus what the readings told (iouring_cq_drain()) -- also when
 * the entry between them was refused, read or not: iouring_to_submit is 0 then, and the caller submits no more.
 * A reading feeds events and asks for descriptors to be armed again, and it is made wherever a submission is: under
 * fd_reify too, when the submission ring is full (iouring_get_sqe()). fd_reify is written for that: a change made
 * while it runs is kept for the next reify, and an event of a descriptor whose change is still to be made is dropped
 * by fd_event, as always -- that change arms its poll again. A reading can also take the completion of the descriptor
 * whose change is being made, as its POLL_REMOVE asks for an entry: that change and the next reify then arm a poll each,
 * of one generation, and its handler can be called with nothing to read, which libev allows (ev.pod, "spurious"
 * readiness notifications). What was told must not wait behind a blocking pass: ev_run lets no pass wait whose reify
 * left something in the change list, where a reading puts every descriptor it feeds or kills, and every one it asks
 * to arm again but those this reify has still to arm. A blocking pass refused in its own submission is told through the
 * timeout and the deadline it handed (iouring_enter_submit_inline()). And the timerfd's expiry, when a reading takes it,
 * is noted where the caller says: that pass arms the timerfd again before it waits. A caller that hands no place for
 * the note has no wait to make, or is that reify, which leaves the timerfd in the change list. */
ecb_noinline ecb_cold static unsigned
iouring_submit_busy(EV_P_ int *tfd_fired) {
    int      unread; /* the note of a caller that hands no place for it */
    unsigned head, told;

    if (!tfd_fired)
        tfd_fired = &unread;

    ECB_MEMORY_FENCE_ACQUIRE;
    head = *iouring_cq_head;
    told = iouring_cq_drain(EV_A_ tfd_fired);
    iouring_enter_getevents(EV_A);
    told += iouring_cq_drain(EV_A_ tfd_fired);

    if (*iouring_cq_head == head && iouring_to_submit) {
        errno = EBUSY; /* the caller's error: the entry above answered in between */
        return 0;
    }

    return told + 1;
}

/* Whether the deadline timerfd runs on the loop's clock (qb Huly QB-1283). It is created on
 * EV_MONOTONIC_CLOCK and armed ABSOLUTE with the loop's time, which is that clock's only when the loop has it -- built
 * with EV_USE_MONOTONIC and clock_gettime() answering. Without it the loop's clock is the wall clock, a deadline of
 * the wall clock is decades ahead of the monotonic one, and the timerfd never fired: it is not armed then, and
 * poll(2)'s timeout is the wake, rounded up to the millisecond. */
inline_size int
iouring_tfd_on_loop_clock(void) {
#if EV_USE_MONOTONIC
    return EV_WAKE_LOAD(&have_monotonic) != 0;
#else
    return 0;
#endif
}

/* The pass that waits: a timeout above none, or none at all (below 0). iouring_poll() makes the non-blocking pass
 * itself. */
ecb_noinline static void
iouring_poll_wait(EV_P_ ev_tstamp timeout) {
    /* qev (Huly QB-81): arm the timerfd ONLY when this poll will sleep. The timerfd is the
     * wake-up source of a BLOCKING wait (poll(2) on the ring fd, aligned with the earliest
     * deadline); libev's own timers are judged on mn_now every pass and never depend on it.
     * With `>= 0.` a non-blocking pass (timeout 0 -- qb's EVRUN_NOWAIT hot path) armed it at
     * "now": it expired at once, its one-shot POLL_ADD completed, iouring_tfd_cb drained it and
     * reset iouring_tfd_to to HUGE, the POLL_ADD had to be re-armed (io_uring_enter), and the
     * next pass armed "now" again -- three syscalls per cycle, ~300k cycles/s, a quiet-socket
     * pass measured at 1345 ns against epoll's 28.5 (47x), whatever the poll cadence. Upstream
     * libev carries the same `>=`; nobody drives it at millions of NOWAIT passes a second.
     * The deadline is wait_deadline()'s (qb Huly QB-1283): the timerfd is armed ABSOLUTE, and under an io
     * collect interval ev_run slept before this wait with mn_now left where it was -- armed for mn_now + timeout it
     * expired that sleep early, its completion one that tells, and the pass ended there with its timer unfired.
     * And the pass's OWN deadline is the reference of its wait: the timerfd is re-armed below only for
     * an EARLIER deadline -- a pass ended by an event leaves it standing, so that the next one, the same timer pending,
     * need not arm it again --, and it may stand armed for a deadline an earlier pass had and this one has not: a
     * timer stopped or pushed back since, the idle timeout every request of a connection moves. Its expiry then says
     * a deadline passed, not this pass's. The poll's own timeout, and whether the wait is made again, are read
     * against tfd_to; the timerfd's completion is told apart in the drain and never ends the pass by itself. Upstream
     * libev reads all three from the standing deadline: such a pass ended there, nothing told and its timer unfired
     * -- with EVRUN_ONCE, a pass that returns early having invoked nothing. */
    ev_tstamp now       = mn_now; /* the clock the deadline below is read against, then the clock itself */
    ev_tstamp tfd_to    = 0.;     /* this pass's own deadline, when its wait has one (timeout > 0.) */
    int       tfd_fired = 0;      /* the timerfd expired, its one-shot poll with it: seen by a drain of this pass, or by
                                     the reading of a submission of its own that was refused */

    if (timeout > 0.) {
        tfd_to = wait_deadline(EV_A_ timeout);

        if (ecb_expect_false(io_blocktime))
            now = tfd_to - timeout; /* the clock wait_deadline() read as this wait begins */

        if (tfd_to < iouring_tfd_to && ecb_expect_true(iouring_tfd_on_loop_clock())) {
            struct itimerspec its;
            iouring_tfd_to = tfd_to;
            EV_TS_SET(its.it_interval, 0.);
            EV_TS_SET(its.it_value, tfd_to);
            if (ecb_expect_false(timerfd_settime(iouring_tfd, TFD_TIMER_ABSTIME, &its, 0) < 0)) {
                if (iouring_refused(EV_A_ 0))
                    return; /* no wait: the next pass is an epoll one */
                ev_syserr("(libev) io_uring timerfd_settime");
            }
        }
    }

    int      ret = 0;
    unsigned told;

    while (iouring_to_submit > 0)
        (void) iouring_enter_submit_inline(EV_A_ iouring_to_submit, "(libev) io_uring_enter (submit)", &timeout, &tfd_to, &tfd_fired);

    /* qev (Huly QB-1283): a blocking wait that only completions changing nothing woke -- a POLL_REMOVE's own, and
     * the poll of an older generation it cancelled, both posted as soon as the remove is submitted -- waits again for
     * the time it has left. Every watcher stopped or changed before a pass submits such a remove: that pass's wait
     * ended at once, with nothing to tell, its timer unfired -- where epoll, poll, select and kqueue wait. */
again:
    if (ecb_expect_false(tfd_fired) && timeout > 0.) {
        /* The timerfd expired before this pass's deadline -- its expiry ended the wait, or was read as this pass's own
         * submission was refused (iouring_submit_busy()) --: armed again, for that deadline, and its poll -- one-shot,
         * spent with the expiry -- submitted again here, since fd_reify, which the drain asked for, runs only with the
         * next pass: one timerfd_settime and one io_uring_enter, on this path alone. With the poll the wait made next
         * ends as a first wait does; on poll(2)'s timeout alone, whole milliseconds rounded up, it ends later by up to
         * that millisecond. The watcher's mask is put back as the reify would compute it, so that this reify finds
         * nothing changed and submits no second poll. */
        struct itimerspec its;
        iouring_tfd_to = tfd_to;
        EV_TS_SET(its.it_interval, 0.);
        EV_TS_SET(its.it_value, tfd_to);
        if (ecb_expect_false(timerfd_settime(iouring_tfd, TFD_TIMER_ABSTIME, &its, 0) < 0)) {
            if (iouring_refused(EV_A_ 0))
                return;
            ev_syserr("(libev) io_uring timerfd_settime");
        }
        tfd_fired = 0;
        iouring_modify(EV_A_ iouring_tfd, 0, EV_READ);
        anfds[iouring_tfd].events = EV_READ;
        while (iouring_to_submit > 0)
            (void) iouring_enter_submit_inline(EV_A_ iouring_to_submit, "(libev) io_uring_enter (submit)", &timeout, &tfd_to, &tfd_fired);
    }

    /* Sleep until a CQ event (POLL_ADD one-shots, timerfd, other fds): wait for completion traffic on the ring fd
     * (avoids GETEVENTS with min_complete when nothing is in flight, which can misbehave). Skip sleep if CQ already
     * has work. */
    ECB_MEMORY_FENCE_ACQUIRE;
    if (*iouring_cq_head == *iouring_cq_tail) {
        struct pollfd pfd;
        int           pms;
        double        msd;

        pfd.fd      = iouring_fd;
        pfd.events  = (short) (POLLIN | POLLERR | POLLHUP);
        pfd.revents = 0;
        if (timeout < 0.)
            pms = -1;
        else if (tfd_to > now) {
            /* The time left to this pass's own deadline, in milliseconds rounded UP: the backstop of the
             * timerfd, which is armed for that deadline or an earlier one and wakes this poll, through the ring,
             * at its own resolution. */
            msd = (tfd_to - now) * 1000. + 0.9999;
            if (msd >= (double) INT_MAX)
                pms = INT_MAX;
            else
                pms = (int) msd;
        } else
            pms = 0; /* the deadline already passed: poll once without sleeping */
        for (;;) {
            EV_RELEASE_CB;
            ret = poll(&pfd, 1, pms);
            EV_ACQUIRE_CB;
            if (ret < 0 && errno == EINTR) {
                return;
            }
            if (ret < 0) {
                /* poll(2) on the ring refused -- an errno it does not have: its own are EFAULT, EINTR, EINVAL and
                 * ENOMEM --: noted as a refused entry is, and no wait: the next pass is an epoll one */
                if (iouring_refused(EV_A_ 2))
                    return;
                ev_syserr("(libev) poll (io_uring fd)");
            }
            if (ecb_expect_false(pfd.revents & (POLLERR | POLLNVAL | POLLHUP))) {
                ev_syserr("(libev) io_uring fd poll error");
            }
            break;
        }
        /* none ready at its timeout -- one capped at INT_MAX ms is not the deadline's, and one of -1 never ends:
           the wait is over, no time left. Written into `timeout`, where the block after the drains
           finds none and ends the pass. */
        if (ret == 0 && pms >= 0 && pms < INT_MAX)
            timeout = EV_TS_CONST(0.);
    }

    told = iouring_cq_drain(EV_A_ & tfd_fired);

    /* what the kernel holds back from the ring (iouring_enter_getevents()), picked up in this same pass */
    ECB_MEMORY_FENCE_ACQUIRE;
    if (ecb_expect_false(*iouring_sq_flags & (IORING_SQ_CQ_OVERFLOW | IORING_SQ_TASKRUN))) {
        iouring_enter_getevents(EV_A);
        if (ecb_expect_false(backend_poll != iouring_poll))
            return; /* refused, and noted: no wait on a ring that stays readable; the next pass is the change */
        told += iouring_cq_drain(EV_A_ & tfd_fired);
    }

    /* A poll(2) that slept its whole timeout ends the wait (it left `timeout` none: no time left below), as select's,
       kqueue's, linux aio's and epoll's own timeouts end theirs (qb Huly QB-1283): rounded up to the
       millisecond from this pass's deadline, it measured the whole wait on the kernel's monotonic clock. With a
       monotonic loop clock the time left there is none anyway. Without one the loop's clock is the wall clock -- the
       timerfd is not armed, and poll(2)'s timeout is the wake --, and one stepped back under the wait read as a whole
       wait more: the pass doubled. */
    if (told == 0) {
        /* woken by what changes nothing -- the CQ held it before the sleep, or it ended the sleep --, by the timerfd,
           or by poll(2)'s timeout, which left `timeout` none and so no time: the time left to this pass's own deadline
           decides. The timerfd's expiry leaves none when it was armed for that deadline; armed for an earlier pass's,
           it leaves the rest. Never more than the whole wait (wait_left(), as select, kqueue and linux aio):
           a wall clock stepped back before such a wake left more than the whole wait -- the wait made again
           lasted the step. The step is absorbed once, the deadline moved to the whole wait from now: the pass ends at
           most one whole wait past the wake that saw it. */
        ev_tstamp left = EV_TS_CONST(0.);

        if (timeout > 0.) {
            left = wait_left(&tfd_to, timeout);
            now  = tfd_to - left; /* the clock wait_left() read */
        }
        if (timeout < 0. || left > 0.)
            goto again; /* the timerfd armed again first when its expiry was seen */
    }
}

/* qev (qb Huly QB-1284): the non-blocking pass -- EVRUN_NOWAIT, and every pass that has something to invoke already --
 * is made here, and it is what it was before a blocking pass learnt to wait for its own deadline (QB-1283): what is
 * pending is submitted, what completed is drained, what the kernel holds back is asked for. Nothing in it waits, so it
 * has no deadline, counts nothing of what its completions told and does not tell the timerfd's apart: written in the
 * one function that also waits, it set up that function's deadline, clock and counters, handed the drain a place for
 * the timerfd's expiry and tested twice more whether it was to wait -- 24 instructions a pass over a quiet descriptor
 * (g++ 14, x86-64), 46 over a ready one with the io_uring_enter that pass makes, and one per completion drained. A
 * quiet pass is now a test of its timeout and three reads of the rings: it calls nothing. */
static void
iouring_poll(EV_P_ ev_tstamp timeout) {
    if (ecb_expect_false(timeout != EV_TS_CONST(0.))) {
        iouring_poll_wait(EV_A_ timeout);
        return;
    }

    if (iouring_to_submit > 0)
        do
            (void) iouring_enter_submit_inline(EV_A_ iouring_to_submit, "(libev) io_uring_enter (submit)", 0, 0, 0);
        while (ecb_expect_false(iouring_to_submit > 0));

    ECB_MEMORY_FENCE_ACQUIRE;
    if (*iouring_cq_head != *iouring_cq_tail)
        iouring_cq_drain_quiet(EV_A);

    ECB_MEMORY_FENCE_ACQUIRE;
    if (ecb_expect_false(*iouring_sq_flags & (IORING_SQ_CQ_OVERFLOW | IORING_SQ_TASKRUN))) {
        iouring_enter_getevents(EV_A);
        iouring_cq_drain_quiet(EV_A);
    }
}

inline_size int
iouring_init(EV_P_ int flags) {
    struct io_uring_params p;
    (void) flags;

    memset(&p, 0, sizeof(p));
    /* COOP_TASKRUN defers the kernel's completion work to the next time the submitting task enters
     * the kernel -- no IPI into a loop that is busy -- so a loop that never makes a syscall (qev
     * QB-81: a quiet non-blocking pass makes none) would see a ready fd only at the scheduler tick
     * (measured: wake p50 2.0 ms, p99 4.0 ms against epoll's 4 / 15 us). TASKRUN_FLAG is its
     * companion: the kernel raises IORING_SQ_TASKRUN in the SQ ring when such work is pending, and
     * iouring_poll enters (GETEVENTS) exactly then -- a memory read when quiet, one syscall when
     * something completed. Both flags or neither (they need Linux 5.19): the fallback below drops
     * the set, back to prompt IPI delivery.
     * NOT IORING_SETUP_SINGLE_ISSUER (qev QB-744): it binds submission to the creating thread, and a
     * loop may be called from any thread as long as the calls never overlap (docs/ev.pod, THREADS)
     * -- a loop handed to another thread got EEXIST on its first SQE, and ev_syserr. Without
     * DEFER_TASKRUN, which needs it, the flag only stored and checked that thread (Linux 6.6), so
     * it bought this backend nothing. After a hand-off, a poll the previous thread armed completes
     * through that thread's task work: a sleeping thread is woken for it, a running one runs it on
     * its next return from the kernel, an exited one through a kernel worker; the loop's one-shot
     * re-arms move each poll to the new thread after one event. */
    p.flags = (unsigned) IORING_SETUP_COOP_TASKRUN | (unsigned) IORING_SETUP_TASKRUN_FLAG;

    iouring_fd = sys_io_uring_setup(IOURING_QUEUE_DEPTH, &p);
    if (iouring_fd < 0 && (errno == EINVAL || errno == EPERM)) {
        memset(&p, 0, sizeof(p));
        iouring_fd = sys_io_uring_setup(IOURING_QUEUE_DEPTH, &p);
    }
    if (iouring_fd < 0)
        return 0;

    /* The kernel's own word on what the ring does: ev_supported_backends() reads the kernel's version, and a loop asked
     * for io_uring by name is not asked there. Without IORING_FEAT_NODROP (Linux < 5.5) a completion that finds the CQ
     * ring full is dropped, its one-shot poll gone with it, and that watcher is never told again: iouring_poll's
     * overflow flush counts on the kernel keeping it. Such a ring is no backend. */
    if (ecb_expect_false(!(p.features & IORING_FEAT_NODROP))) {
        close(iouring_fd);
        iouring_fd = -1;
        return 0;
    }

    if (ecb_expect_false(iouring_validate_ring_layout(&p, &iouring_sq_ring_size, &iouring_cq_ring_size, &iouring_sqes_size) < 0)) {
        close(iouring_fd);
        iouring_fd = -1;
        return 0;
    }

    if (ecb_expect_false(iouring_validate_ptr_offsets(&p, iouring_sq_ring_size, iouring_cq_ring_size) < 0)) {
        close(iouring_fd);
        iouring_fd = -1;
        return 0;
    }

    iouring_sq_ring_entries = p.sq_entries;
    iouring_cq_ring_entries = p.cq_entries;

    iouring_sq_ring = iouring_mmap_region(iouring_fd, (off_t) IORING_OFF_SQ_RING, (size_t) iouring_sq_ring_size);
    iouring_cq_ring = iouring_mmap_region(iouring_fd, (off_t) IORING_OFF_CQ_RING, (size_t) iouring_cq_ring_size);
    iouring_sqes    = iouring_mmap_region(iouring_fd, (off_t) IORING_OFF_SQES, (size_t) iouring_sqes_size);

    if (iouring_sq_ring == MAP_FAILED || iouring_cq_ring == MAP_FAILED || iouring_sqes == MAP_FAILED) {
        if (iouring_sq_ring != MAP_FAILED)
            munmap(iouring_sq_ring, iouring_sq_ring_size);
        if (iouring_cq_ring != MAP_FAILED)
            munmap(iouring_cq_ring, iouring_cq_ring_size);
        if (iouring_sqes != MAP_FAILED)
            munmap(iouring_sqes, iouring_sqes_size);
        iouring_sq_ring = iouring_cq_ring = iouring_sqes = MAP_FAILED;
        close(iouring_fd);
        iouring_fd = -1;
        return 0;
    }

    iouring_sq_head      = (unsigned *) (void *) ((char *) iouring_sq_ring + p.sq_off.head);
    iouring_sq_tail      = (unsigned *) (void *) ((char *) iouring_sq_ring + p.sq_off.tail);
    iouring_sq_ring_mask = (unsigned *) (void *) ((char *) iouring_sq_ring + p.sq_off.ring_mask);
    iouring_sq_array     = (unsigned *) (void *) ((char *) iouring_sq_ring + p.sq_off.array);
    iouring_sq_flags     = (unsigned *) (void *) ((char *) iouring_sq_ring + p.sq_off.flags);

    iouring_cq_head      = (unsigned *) (void *) ((char *) iouring_cq_ring + p.cq_off.head);
    iouring_cq_tail      = (unsigned *) (void *) ((char *) iouring_cq_ring + p.cq_off.tail);
    iouring_cq_ring_mask = (unsigned *) (void *) ((char *) iouring_cq_ring + p.cq_off.ring_mask);
    iouring_cq_cqes      = p.cq_off.cqes;

    /* EV_MONOTONIC_CLOCK, the clock get_clock() reads when the loop has it: the timerfd is armed ABSOLUTE on the loop's
       time, and only then (iouring_tfd_on_loop_clock(): built without a monotonic clock, or refused one at run time,
       the loop reads the wall clock, and poll(2)'s timeout is the wake -- qb Huly QB-1283) */
    iouring_tfd = timerfd_create(EV_MONOTONIC_CLOCK, TFD_NONBLOCK | TFD_CLOEXEC);
    /* The backend's own two calls beside the ring's setup and the timerfd's creation are asked once here, as
     * epoll_init asks for epoll_pwait2, and the backend serves only if both WORKED: io_uring_enter with nothing to
     * submit and nothing to wait for, and timerfd_settime, the timerfd disarmed. Refused, whatever the errno -- a
     * seccomp filter that lets io_uring_setup and timerfd_create through and not these --, the backend is not
     * available and the loop takes the next one it was asked for: a pass that meets the refusal is fatal (ev_syserr).
     * A call that worked here and is refused later makes the loop an epoll one (iouring_refused()). */
    if (iouring_tfd >= 0) {
        struct itimerspec its;

        memset(&its, 0, sizeof(its));
        if (sys_io_uring_enter(iouring_fd, 0, 0, 0, 0, 0) < 0 || timerfd_settime(iouring_tfd, 0, &its, 0) < 0) {
            close(iouring_tfd);
            iouring_tfd = -1;
        }
    }
    if (iouring_tfd < 0) {
        munmap(iouring_sq_ring, iouring_sq_ring_size);
        munmap(iouring_cq_ring, iouring_cq_ring_size);
        munmap(iouring_sqes, iouring_sqes_size);
        iouring_sq_ring = iouring_cq_ring = iouring_sqes = MAP_FAILED;
        close(iouring_fd);
        iouring_fd = -1;
        return 0;
    }

    iouring_tfd_to = EV_TSTAMP_HUGE;

    ev_io_init(&iouring_tfd_w, iouring_tfd_cb, iouring_tfd, EV_READ);
    ev_set_priority(&iouring_tfd_w, EV_MINPRI);
    ev_io_start(EV_A_ & iouring_tfd_w);
    ev_unref(EV_A);

    iouring_to_submit = 0;

    backend_fd      = (uintptr_t) (unsigned) iouring_fd;
    backend_modify  = iouring_modify;
    backend_poll    = iouring_poll;
    backend_mintime = EV_TS_CONST(1e-3);

    return EVBACKEND_IOURING;
}

inline_size void
iouring_destroy(EV_P) {
    ev_io_stop(EV_A_ & iouring_tfd_w);
    if (iouring_sq_ring != MAP_FAILED)
        munmap(iouring_sq_ring, iouring_sq_ring_size);
    if (iouring_cq_ring != MAP_FAILED)
        munmap(iouring_cq_ring, iouring_cq_ring_size);
    if (iouring_sqes != MAP_FAILED)
        munmap(iouring_sqes, iouring_sqes_size);
    iouring_sq_ring = iouring_cq_ring = iouring_sqes = MAP_FAILED;
    if (iouring_fd >= 0)
        close(iouring_fd);
    iouring_fd = -1;
    if (iouring_tfd >= 0)
        close(iouring_tfd);
    iouring_tfd = -1;
}

#if EV_USE_EPOLL
/* qev (qb Huly QB-1284): the loop goes on as an epoll loop (iouring_refused()). The epoll set is made first, so that
 * its descriptor is never the ring's number: a loop embedded in another is watched through backend_fd, and its
 * embedder moves its watcher when that changes (embed_prepare_cb()). Then the timerfd's watcher is stopped with the
 * reference iouring_init gave up for it taken back, as in iouring_fork(), the ring is released, and every descriptor
 * is armed again: the next reify adds each to the set, what was ready is told again -- a poll's completion left in the
 * ring, or held back by the kernel, is of a descriptor that is still ready --, and a descriptor epoll refuses, a
 * regular file, is told at every pass as epoll tells it. Returns 0 with the loop as it was when no epoll set can be
 * made (errno says why). */
ecb_cold static int
iouring_becomes_epoll(EV_P) {
    uintptr_t const ring_fd = backend_fd;

    if (!epoll_init(EV_A_ 0)) {
        backend_fd = ring_fd;
        return 0;
    }

    ev_ref(EV_A);
    iouring_destroy(EV_A);
    backend = EVBACKEND_EPOLL;
    fd_rearm_all(EV_A);
    return 1;
}

/* The first poll after the refusal: the change, and no wait -- the descriptors enter the epoll set with the next
 * reify, and the pass after this one waits on them. Without an epoll set to go on with -- a filter that refuses
 * epoll_create too -- the loop ends as it did: the error, at every pass. */
ecb_cold static void
iouring_poll_refused(EV_P_ ev_tstamp timeout) {
    (void) timeout;

    if (!iouring_becomes_epoll(EV_A))
        ev_syserr("(libev) io_uring refused, and no epoll set to go on with");
}
#endif

ecb_cold static void
iouring_fork(EV_P) {
    /* qev (qb Huly QB-1284): the reference iouring_init gave up for the timerfd's watcher is taken back before
     * iouring_destroy stops that watcher; iouring_init starts it and gives the reference up again. Without it every
     * fork left the loop's count of active watchers one short: a child's run over one timer ended at once, the timer
     * unfired.
     * A child that gets no ring -- under a filter put on since the loop came up, iouring_init's own questions are
     * refused -- goes on as an epoll loop, as a loop that meets the refusal in a pass does; with no epoll set either,
     * the error it was. */
    ev_ref(EV_A);
    iouring_destroy(EV_A);
    while (!iouring_init(EV_A_ 0)) {
#if EV_USE_EPOLL
        if (epoll_init(EV_A_ 0)) {
            backend = EVBACKEND_EPOLL;
            break;
        }
#endif
        ev_syserr("io_uring_setup (fork recovery)");
    }
    fd_rearm_all(EV_A);
}
