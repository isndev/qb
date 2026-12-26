/*
 * libev native API header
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

/* Coexistence with a system libev / libevent.
 *
 * The fork-specific include guards and install paths let one translation unit include this
 * header and a system <ev.h> without either header hiding the other. They do not make the two
 * implementations link-compatible: qev deliberately preserves libev's native ev_* C API, so
 * qev and libev export the same symbols. Link exactly one of them into a program.
 *
 * The separate libevent compatibility layer exports libevent's unprefixed event_* API. It is
 * retained but not built or installed by default. Enable QB_EV_LIBEVENT_COMPAT only when that
 * spelling is required, and do not link the resulting library with a real libevent.
 */
#ifndef QB_EV_H_
#define QB_EV_H_
#include <stdint.h>
/* Pull in the build-time config when present. ev.h is self-contained (every
 * config macro it reads has a built-in default), so a missing config header is
 * fine — this just lets a generated config override the defaults. Works under
 * CMake (ev_config.h), autotools (config.h + -DHAVE_CONFIG_H) and when the header
 * is installed and consumed elsewhere (no config available → defaults). */
#if defined QB_EV_CONFIG_H
#include QB_EV_CONFIG_H
#elif defined HAVE_CONFIG_H
#include "config.h"
#elif defined __has_include
#if __has_include("ev_config.h")
#include "ev_config.h"
#endif
#endif
#ifdef __cplusplus
#define EV_CPP(x) x
#if __cplusplus >= 201103L
#define EV_NOEXCEPT noexcept
#else
#define EV_NOEXCEPT
#endif
#else
#define EV_CPP(x)
#define EV_NOEXCEPT
#endif
#define EV_THROW EV_NOEXCEPT /* pre-4.25, do not use in new code */

EV_CPP(extern "C" {)

/*****************************************************************************/

/* pre-4.0 compatibility */
#ifndef EV_COMPAT3
#define EV_COMPAT3 1
#endif

#ifndef EV_FEATURES
#if defined __OPTIMIZE_SIZE__
#define EV_FEATURES 0x7c
#else
#define EV_FEATURES 0x7f
#endif
#endif

#define EV_FEATURE_CODE ((EV_FEATURES) & 1)
#define EV_FEATURE_DATA ((EV_FEATURES) & 2)
#define EV_FEATURE_CONFIG ((EV_FEATURES) & 4)
#define EV_FEATURE_API ((EV_FEATURES) & 8)
#define EV_FEATURE_WATCHERS ((EV_FEATURES) & 16)
#define EV_FEATURE_BACKENDS ((EV_FEATURES) & 32)
#define EV_FEATURE_OS ((EV_FEATURES) & 64)

/* these priorities are inclusive, higher priorities will be invoked earlier */
#ifndef EV_MINPRI
#define EV_MINPRI (EV_FEATURE_CONFIG ? -2 : 0)
#endif
#ifndef EV_MAXPRI
#define EV_MAXPRI (EV_FEATURE_CONFIG ? +2 : 0)
#endif
/* number of priority levels, i.e. the entry count of ev_pending_count_addr () */
#define EV_NUMPRI (EV_MAXPRI - EV_MINPRI + 1)

#ifndef EV_MULTIPLICITY
#define EV_MULTIPLICITY EV_FEATURE_CONFIG
#endif

/* The watcher-family defaults below are libev's: every family follows EV_FEATURE_WATCHERS unless
 * the configuration header included above says otherwise. The generated ev_config.h always does
 * (qb's embedded profile keeps seven families; the standalone library builds every one), so these
 * fallbacks only decide for a build that carries NO configuration header -- an autotools build, or
 * a consumer that lost the define -- and such a build must get libev, not a reduced qb profile.
 * Until 5.1 the seven families qb does not use were pinned to 0 here, which shipped an autotools
 * libqev without idle, prepare, check, fork, child, async and embed. */
#ifndef EV_PERIODIC_ENABLE
#define EV_PERIODIC_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_STAT_ENABLE
#define EV_STAT_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_PREPARE_ENABLE
#define EV_PREPARE_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_CHECK_ENABLE
#define EV_CHECK_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_IDLE_ENABLE
#define EV_IDLE_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_FORK_ENABLE
#define EV_FORK_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_CLEANUP_ENABLE
#define EV_CLEANUP_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_SIGNAL_ENABLE
#define EV_SIGNAL_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_CHILD_ENABLE
#ifdef _WIN32
#define EV_CHILD_ENABLE 0
#else
#define EV_CHILD_ENABLE EV_FEATURE_WATCHERS
#endif
#endif

#ifndef EV_ASYNC_ENABLE
#define EV_ASYNC_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_EMBED_ENABLE
#define EV_EMBED_ENABLE EV_FEATURE_WATCHERS
#endif

#ifndef EV_WALK_ENABLE
#define EV_WALK_ENABLE 0 /* not yet */
#endif

    /*****************************************************************************/

#if EV_CHILD_ENABLE && !EV_SIGNAL_ENABLE
#undef EV_SIGNAL_ENABLE
#define EV_SIGNAL_ENABLE 1
#endif

    /*****************************************************************************/

#ifndef EV_TSTAMP_T
#define EV_TSTAMP_T double
#endif
typedef EV_TSTAMP_T ev_tstamp;

#include <stddef.h> /* for offsetof */
#include <string.h> /* for memmove */

#ifndef EV_ATOMIC_T
#include <signal.h>
#define EV_ATOMIC_T sig_atomic_t volatile
#endif

#if EV_STAT_ENABLE
#ifdef _WIN32
#include <time.h>
#include <sys/types.h>
#endif
#include <sys/stat.h>
#endif

/* support multiple event loops? */
#if EV_MULTIPLICITY
    struct ev_loop;
#define EV_P struct ev_loop *loop           /* a loop as sole parameter in a declaration */
#define EV_P_ EV_P,                         /* a loop as first of multiple parameters */
#define EV_A loop                           /* a loop as sole argument to a function call */
#define EV_A_ EV_A,                         /* a loop as first of multiple arguments */
#define EV_DEFAULT_UC ev_default_loop_uc_() /* the default loop, if initialised, as sole arg */
#define EV_DEFAULT_UC_ EV_DEFAULT_UC,       /* the default loop as first of multiple arguments */
#define EV_DEFAULT ev_default_loop(0)       /* the default loop as sole arg */
#define EV_DEFAULT_ EV_DEFAULT,             /* the default loop as first of multiple arguments */
#else
#define EV_P void
#define EV_P_
#define EV_A
#define EV_A_
#define EV_DEFAULT
#define EV_DEFAULT_
#define EV_DEFAULT_UC
#define EV_DEFAULT_UC_
#undef EV_EMBED_ENABLE
#endif

/* EV_INLINE is used for functions in header files */
#if defined(__cplusplus) || (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L) || (defined(__GNUC__) && __GNUC__ >= 3)
#define EV_INLINE static inline
#else
#define EV_INLINE static
#endif

#ifdef EV_API_STATIC
#define EV_API_DECL static
#else
#define EV_API_DECL extern
#endif

/* qev: the two exported DATA symbols, ev_default_loop_ptr and ev_rt_now. A translation unit that
   links the shared library on Windows reaches an exported variable only through
   __declspec(dllimport): an exported function imports by itself through its thunk, a variable does
   not, and CMake's WINDOWS_EXPORT_ALL_SYMBOLS exports it without telling the importing side (the
   5.2.0 Windows archive job failed exactly there, LNK2019 on EV_DEFAULT_UC in the libevent layer).
   The shared `qev` target carries QEV_DLL as an INTERFACE definition; the library's own translation
   units (QB_EV_BUILDING_LIBRARY) and every static or EV_API_STATIC build keep EV_API_DECL. */
#if defined(_WIN32) && defined(QEV_DLL) && !defined(QB_EV_BUILDING_LIBRARY) && !defined(EV_API_STATIC)
#define EV_API_DATA_DECL __declspec(dllimport) extern
#else
#define EV_API_DATA_DECL EV_API_DECL
#endif

/* qev: how each name this header exports is declared: its type, its name, its parameters, and those parameters as
   arguments. Standalone that is the declaration and nothing else. In the copy embedded in qb (QB_EV_EMBEDDED, from the
   generated ev_config.h) each name links as `qb_` + itself, so that a program may also link a real libev, and is no
   macro in a program's C++ unit: an asm label gives the link name; cl has none, and there a function is an inline C++
   one that calls the linked one, and the variable a reference bound at compile time (a C unit cl compiles reads one
   #define per name in ev_config.h). cl reads that reference from memory at each use, so what this header reads itself
   is EV_LINKED_, the variable. CMakeLists.txt and the tests read the names from these lines, one to a line. */
#define EV_LINKED_(name) name
#if !defined(QB_EV_EMBEDDED) || (!defined(__GNUC__) && !defined(__clang__) && !defined(__cplusplus))
#define EV_DECLARE_(type, name, params, args) EV_API_DECL type name params
#define EV_DECLARE_DATA_(type, name) EV_API_DATA_DECL type name
#elif defined(__GNUC__) || defined(__clang__)
#define EV_LABEL_STR_(prefix) #prefix
#define EV_LABEL_(prefix, name) __asm__(EV_LABEL_STR_(prefix) "qb_" name)
#define EV_DECLARE_(type, name, params, args) EV_API_DECL type name params EV_LABEL_(__USER_LABEL_PREFIX__, #name)
#define EV_DECLARE_DATA_(type, name) EV_API_DATA_DECL type name EV_LABEL_(__USER_LABEL_PREFIX__, #name)
#else
#undef EV_LINKED_
#define EV_LINKED_(name) qb_##name
#define EV_DECLARE_(type, name, params, args) \
    EV_API_DECL type qb_##name params;        \
    extern "C++" inline type name params { return qb_##name args; }
#define EV_DECLARE_DATA_(type, name)   \
    EV_API_DATA_DECL type qb_##name; \
    static constexpr type &name = qb_##name
#endif

/* EV_PROTOTYPES can be used to switch of prototype declarations */
#ifndef EV_PROTOTYPES
#define EV_PROTOTYPES 1
#endif

    /*****************************************************************************/

#define EV_VERSION_MAJOR 5
#define EV_VERSION_MINOR 2

    /* eventmask, revents, events... */
    enum {
        EV_UNDEF    = (int) 0xFFFFFFFF, /* guaranteed to be invalid */
        EV_NONE     = 0x00,             /* no events */
        EV_READ     = 0x01,             /* ev_io detected read will not block */
        EV_WRITE    = 0x02,             /* ev_io detected write will not block */
        EV__IOFDSET = 0x80,             /* internal use only */
        EV_IO       = EV_READ,          /* alias for type-detection */
        EV_TIMER    = 0x00000100,       /* timer timed out */
#if EV_COMPAT3
        EV_TIMEOUT = EV_TIMER, /* pre 4.0 API compatibility */
#endif
        EV_PERIODIC = 0x00000200,      /* periodic timer timed out */
        EV_SIGNAL   = 0x00000400,      /* signal was received */
        EV_CHILD    = 0x00000800,      /* child/pid had status change */
        EV_STAT     = 0x00001000,      /* stat data changed */
        EV_IDLE     = 0x00002000,      /* event loop is idling */
        EV_PREPARE  = 0x00004000,      /* event loop about to poll */
        EV_CHECK    = 0x00008000,      /* event loop finished poll */
        EV_EMBED    = 0x00010000,      /* embedded event loop needs sweep */
        EV_FORK     = 0x00020000,      /* event loop resumed in child */
        EV_CLEANUP  = 0x00040000,      /* event loop resumed in child */
        EV_ASYNC    = 0x00080000,      /* async intra-loop signal */
        EV_CUSTOM   = 0x01000000,      /* for use by user code */
        EV_ERROR    = (int) 0x80000000 /* sent when an error occurs */
    };

/* can be used to add custom fields to all watchers, while losing binary compatibility */
#ifndef EV_COMMON
#define EV_COMMON void *data;
#endif

#ifndef EV_CB_DECLARE
#define EV_CB_DECLARE(type) void (*cb)(EV_P_ struct type * w, int revents);
#endif
#ifndef EV_CB_INVOKE
#define EV_CB_INVOKE(watcher, revents) (watcher)->cb(EV_A_(watcher), (revents))
#endif

/* not official, do not use */
#define EV_CB(type, name) void name(EV_P_ struct ev_##type *w, int revents)

    /*
     * struct member types:
     * private: you may look at them, but not change them,
     *          and they might not mean anything to you.
     * ro: can be read anytime, but only changed when the watcher isn't active.
     * rw: can be read and modified anytime, even when the watcher is active.
     *
     * some internal details that might be helpful for debugging:
     *
     * active is either 0, which means the watcher is not active,
     *           or the array index of the watcher (periodics, timers)
     *           or the array index + 1 (most other watchers)
     *           or simply 1 for watchers that aren't in some array.
     * pending is either 0, in which case the watcher isn't,
     *           or the array index + 1 in the pendings array.
     */

#if EV_MINPRI == EV_MAXPRI
#define EV_DECL_PRIORITY
#elif !defined(EV_DECL_PRIORITY)
#define EV_DECL_PRIORITY int priority;
#endif

/* shared by all watchers */
#define EV_WATCHER(type)                  \
    int active;             /* private */ \
    int pending;            /* private */ \
    EV_DECL_PRIORITY        /* private */ \
        EV_COMMON           /* rw */      \
        EV_CB_DECLARE(type) /* private */

#define EV_WATCHER_LIST(type) \
    EV_WATCHER(type)          \
    struct ev_watcher_list *next; /* private */

#define EV_WATCHER_TIME(type) \
    EV_WATCHER(type)          \
    ev_tstamp at; /* private */

    /* base class, nothing to see here unless you subclass */
    typedef struct ev_watcher {
        EV_WATCHER(ev_watcher)
    } ev_watcher;

    /* base class, nothing to see here unless you subclass */
    typedef struct ev_watcher_list {
        EV_WATCHER_LIST(ev_watcher_list)
    } ev_watcher_list;

    /* base class, nothing to see here unless you subclass */
    typedef struct ev_watcher_time {
        EV_WATCHER_TIME(ev_watcher_time)
    } ev_watcher_time;

    EV_INLINE int *ev_watcher_active_(void *w) EV_NOEXCEPT {
        return (int *) (void *) ((char *) w + offsetof(ev_watcher, active));
    }

    EV_INLINE const int *ev_watcher_active_const_(const void *w) EV_NOEXCEPT {
        return (const int *) (const void *) ((const char *) w + offsetof(ev_watcher, active));
    }

    EV_INLINE int *ev_watcher_pending_(void *w) EV_NOEXCEPT {
        return (int *) (void *) ((char *) w + offsetof(ev_watcher, pending));
    }

    EV_INLINE const int *ev_watcher_pending_const_(const void *w) EV_NOEXCEPT {
        return (const int *) (const void *) ((const char *) w + offsetof(ev_watcher, pending));
    }

#if EV_MINPRI != EV_MAXPRI
    EV_INLINE int *ev_watcher_priority_(void *w) EV_NOEXCEPT {
        return (int *) (void *) ((char *) w + offsetof(ev_watcher, priority));
    }

    EV_INLINE const int *ev_watcher_priority_const_(const void *w) EV_NOEXCEPT {
        return (const int *) (const void *) ((const char *) w + offsetof(ev_watcher, priority));
    }
#endif

    /* invoked when fd is either EV_READable or EV_WRITEable */
    /* revent EV_READ, EV_WRITE */
    typedef struct ev_io {
        EV_WATCHER_LIST(ev_io)

        int fd;     /* ro */
        int events; /* ro */
#if defined _WIN32
        uintptr_t handle; /* ro: native win32 socket/handle for fd mapping */
#endif
    } ev_io;

    /* invoked after a specific time, repeatable (based on monotonic clock) */
    /* revent EV_TIMEOUT */
    typedef struct ev_timer {
        EV_WATCHER_TIME(ev_timer)

        ev_tstamp repeat; /* rw */
    } ev_timer;

    /* invoked at some specific time, possibly repeating at regular intervals (based on UTC) */
    /* revent EV_PERIODIC */
    typedef struct ev_periodic {
        EV_WATCHER_TIME(ev_periodic)

        ev_tstamp offset;                                                             /* rw */
        ev_tstamp interval;                                                           /* rw */
        ev_tstamp (*reschedule_cb)(struct ev_periodic *w, ev_tstamp now) EV_NOEXCEPT; /* rw */
    } ev_periodic;

    /* invoked when the given signal has been received */
    /* revent EV_SIGNAL */
    typedef struct ev_signal {
        EV_WATCHER_LIST(ev_signal)

        int signum; /* ro */
    } ev_signal;

    /* invoked when sigchld is received and waitpid indicates the given pid */
    /* revent EV_CHILD */
    /* does not support priorities */
    typedef struct ev_child {
        EV_WATCHER_LIST(ev_child)

        int flags;   /* private */
        int pid;     /* ro */
        int rpid;    /* rw, holds the received pid */
        int rstatus; /* rw, holds the exit status, use the macros from sys/wait.h */
    } ev_child;

#if EV_STAT_ENABLE
/* st_nlink = 0 means missing file or other error */
#ifdef _WIN32
    typedef struct _stati64 ev_statdata;
#else
typedef struct stat ev_statdata;
#endif

    /* invoked each time the stat data changes for a given path */
    /* revent EV_STAT */
    typedef struct ev_stat {
        EV_WATCHER_LIST(ev_stat)

        ev_timer    timer;    /* private */
        ev_tstamp   interval; /* ro */
        const char *path;     /* ro */
        ev_statdata prev;     /* ro */
        ev_statdata attr;     /* ro */

        int wd; /* wd for inotify, fd for kqueue */
    } ev_stat;
#endif

    /* invoked when the nothing else needs to be done, keeps the process from blocking */
    /* revent EV_IDLE */
    typedef struct ev_idle {
        EV_WATCHER(ev_idle)
    } ev_idle;

    /* invoked for each run of the mainloop, just before the blocking call */
    /* you can still change events in any way you like */
    /* revent EV_PREPARE */
    typedef struct ev_prepare {
        EV_WATCHER(ev_prepare)
    } ev_prepare;

    /* invoked for each run of the mainloop, just after the blocking call */
    /* revent EV_CHECK */
    typedef struct ev_check {
        EV_WATCHER(ev_check)
    } ev_check;

    /* the callback gets invoked before check in the child process when a fork was detected */
    /* revent EV_FORK */
    typedef struct ev_fork {
        EV_WATCHER(ev_fork)
    } ev_fork;

    /* is invoked just before the loop gets destroyed */
    /* revent EV_CLEANUP */
    typedef struct ev_cleanup {
        EV_WATCHER(ev_cleanup)
    } ev_cleanup;

#if EV_EMBED_ENABLE
    /* used to embed an event loop inside another */
    /* the callback gets invoked when the event loop has handled events, and can be 0 */
    typedef struct ev_embed {
        EV_WATCHER(ev_embed)

        struct ev_loop *other; /* ro */
#undef EV_IO_ENABLE
#define EV_IO_ENABLE 1
        ev_io io; /* private */
#undef EV_PREPARE_ENABLE
#define EV_PREPARE_ENABLE 1
        ev_prepare  prepare;  /* private */
        ev_check    check;    /* unused */
        ev_timer    timer;    /* unused */
        ev_periodic periodic; /* unused */
        ev_idle     idle;     /* unused */
        ev_fork     fork;     /* private */
        ev_cleanup  cleanup;  /* unused */
    } ev_embed;
#endif

#if EV_ASYNC_ENABLE
    /* invoked when somebody calls ev_async_send on the watcher */
    /* revent EV_ASYNC */
    typedef struct ev_async {
        EV_WATCHER(ev_async)

        EV_ATOMIC_T sent; /* private */
    } ev_async;

#define ev_async_pending(w) (+EV_ASYNC_SENT_LOAD_(&(w)->sent)) /* an acquire load: see EV_ASYNC_SENT_LOAD_ */
#endif

    /* the presence of this union forces similar struct layout */
    union ev_any_watcher {
        struct ev_watcher      w;
        struct ev_watcher_list wl;

        struct ev_io       io;
        struct ev_timer    timer;
        struct ev_periodic periodic;
        struct ev_signal   signal;
        struct ev_child    child;
#if EV_STAT_ENABLE
        struct ev_stat stat;
#endif
#if EV_IDLE_ENABLE
        struct ev_idle idle;
#endif
        struct ev_prepare prepare;
        struct ev_check   check;
#if EV_FORK_ENABLE
        struct ev_fork fork;
#endif
#if EV_CLEANUP_ENABLE
        struct ev_cleanup cleanup;
#endif
#if EV_EMBED_ENABLE
        struct ev_embed embed;
#endif
#if EV_ASYNC_ENABLE
        struct ev_async async;
#endif
    };

    /* flag bits for ev_default_loop and ev_loop_new */
    enum {
        /* the default */
        EVFLAG_AUTO = 0x00000000U, /* not quite a mask */
        /* flag bits */
        EVFLAG_NOENV     = 0x01000000U, /* do NOT consult environment */
        EVFLAG_FORKCHECK = 0x02000000U, /* check for a fork in each iteration */
        /* debugging/feature disable */
        EVFLAG_NOINOTIFY = 0x00100000U, /* do not attempt to use inotify */
#if EV_COMPAT3
        EVFLAG_NOSIGFD = 0, /* compatibility to pre-3.9 */
#endif
        EVFLAG_SIGNALFD  = 0x00200000U, /* attempt to use signalfd */
        EVFLAG_NOSIGMASK = 0x00400000U, /* avoid modifying the signal mask */
        EVFLAG_NOTIMERFD = 0x00800000U  /* avoid creating a timerfd */
    };

    /* method bits to be ored together */
    enum {
        EVBACKEND_SELECT  = 0x00000001U, /* available just about anywhere */
        EVBACKEND_POLL    = 0x00000002U, /* !win, !aix, broken on osx */
        EVBACKEND_EPOLL   = 0x00000004U, /* linux */
        EVBACKEND_KQUEUE  = 0x00000008U, /* bsd, broken on osx */
        EVBACKEND_DEVPOLL = 0x00000010U,
        /* solaris 8 */                   /* NYI */
        EVBACKEND_PORT     = 0x00000020U, /* solaris 10 */
        EVBACKEND_LINUXAIO = 0x00000040U, /* linux AIO, 4.19+ */
        EVBACKEND_IOURING  = 0x00000080U, /* linux io_uring, 5.1+ */
        EVBACKEND_ALL      = 0x000000FFU, /* all known backends */
        EVBACKEND_MASK     = 0x0000FFFFU  /* all future backends */
    };

#if EV_PROTOTYPES
    EV_DECLARE_(int, ev_version_major, (void) EV_NOEXCEPT, ());
    EV_DECLARE_(int, ev_version_minor, (void) EV_NOEXCEPT, ());

    EV_DECLARE_(unsigned int, ev_supported_backends, (void) EV_NOEXCEPT, ());
    EV_DECLARE_(unsigned int, ev_recommended_backends, (void) EV_NOEXCEPT, ());
    EV_DECLARE_(unsigned int, ev_embeddable_backends, (void) EV_NOEXCEPT, ());

    EV_DECLARE_(ev_tstamp, ev_time, (void) EV_NOEXCEPT, ());
    EV_DECLARE_(ev_tstamp, ev_clock_now, (void) EV_NOEXCEPT, ()); /* qev: the monotonic clock the loop's timers run on, for ev_now_set / ev_timer_next */
    EV_DECLARE_(void, ev_sleep, (ev_tstamp delay) EV_NOEXCEPT, (delay)); /* sleep for a while */

    /* Sets the allocation function to use, works like realloc.
     * It is used to allocate and free memory.
     * If it returns zero when memory needs to be allocated, the library might abort
     * or take some potentially destructive action.
     * The default is your system realloc function.
     */
    EV_DECLARE_(void, ev_set_allocator, (void *(*cb)(void *ptr, long size) EV_NOEXCEPT) EV_NOEXCEPT, (cb));

    /* set the callback function to call on a
     * retryable syscall error
     * (such as failed select, poll, epoll_wait)
     */
    EV_DECLARE_(void, ev_set_syserr_cb, (void (*cb)(const char *msg) EV_NOEXCEPT) EV_NOEXCEPT, (cb));

#if EV_MULTIPLICITY

    /* the default loop is the only one that handles signals and child watchers */
    /* you can call this as often as you like */
    EV_DECLARE_(struct ev_loop *, ev_default_loop, (unsigned int flags EV_CPP(= 0)) EV_NOEXCEPT, (flags));

    /* qev: declared once at file scope, not as libev's block-scope `extern` inside the inline below --
       a dllimport declaration has no block-scope form, and the one declaration serves every mode
       (static API, static library, shared library). */
    EV_DECLARE_DATA_(struct ev_loop *, ev_default_loop_ptr);

    EV_INLINE struct ev_loop *ev_default_loop_uc_(void) EV_NOEXCEPT {
        return EV_LINKED_(ev_default_loop_ptr);
    }

    EV_INLINE int ev_is_default_loop(EV_P) EV_NOEXCEPT {
        return EV_A == EV_DEFAULT_UC;
    }

    /* create and destroy alternative loops that don't handle signals */
    EV_DECLARE_(struct ev_loop *, ev_loop_new, (unsigned int flags EV_CPP(= 0)) EV_NOEXCEPT, (flags));

    EV_DECLARE_(ev_tstamp, ev_now, (EV_P) EV_NOEXCEPT, (EV_A)); /* time w.r.t. timers and the eventloop, updated after each poll */

#else

EV_API_DECL int ev_default_loop (unsigned int flags EV_CPP (= 0)) EV_NOEXCEPT; /* returns true when successful */

EV_API_DATA_DECL ev_tstamp ev_rt_now;

EV_INLINE ev_tstamp
ev_now (void) EV_NOEXCEPT
{
  return ev_rt_now;
}

/* looks weird, but ev_is_default_loop (EV_A) still works if this exists */
EV_INLINE int
ev_is_default_loop (void) EV_NOEXCEPT
{
  return 1;
}

#endif /* multiplicity */

    /* destroy event loops, also works for the default loop: made again, that one keeps its user data and its
     * release/acquire callbacks until they are set again, and nothing else (qev) */
    EV_DECLARE_(void, ev_loop_destroy, (EV_P), (EV_A));

    /* this needs to be called after fork, to duplicate the loop */
    /* when you want to re-use it in the child */
    /* you can call it in either the parent or the child */
    /* you can actually call it at any time, anywhere :) */
    EV_DECLARE_(void, ev_loop_fork, (EV_P) EV_NOEXCEPT, (EV_A));

    /* backend in use by loop -- now: an io_uring or linux aio loop refused one of its calls goes on as an epoll loop and
       answers EVBACKEND_EPOLL once it has changed, so the answer can change during a loop's life */
    EV_DECLARE_(unsigned int, ev_backend, (EV_P) EV_NOEXCEPT, (EV_A));

    EV_DECLARE_(void, ev_now_update, (EV_P) EV_NOEXCEPT, (EV_A)); /* update event loop time */
    EV_DECLARE_(void, ev_now_set, (EV_P_ ev_tstamp mono) EV_NOEXCEPT, (EV_A_ mono)); /* qev: supply this pass's time (an ev_clock_now reading); the next EVRUN_NOWAIT pass reads no clock */

#if EV_WALK_ENABLE
    /* walk (almost) all watchers in the loop of a given type, invoking the */
    /* callback on every such watcher. The callback might stop the watcher, */
    /* but do nothing else with the loop */
    EV_DECLARE_(void, ev_walk, (EV_P_ int types, void (*cb)(EV_P_ int type, void *w)) EV_NOEXCEPT, (EV_A_ types, cb));
#endif

#endif /* prototypes */

    /* ev_run flags values */
    enum {
        EVRUN_NOWAIT = 1, /* do not block/wait */
        EVRUN_ONCE   = 2, /* block *once* only */
        EVRUN_NOPOLL = 4  /* qev: with EVRUN_NOWAIT, skip the backend poll this pass -- timers, periodics and
                             pending events are handled as usual; the embedder owns the io cadence */
    };

    /* ev_break how values */
    enum {
        EVBREAK_CANCEL = 0, /* undo unloop */
        EVBREAK_ONE    = 1, /* unloop once */
        EVBREAK_ALL    = 2  /* unloop all loops */
    };

#if EV_PROTOTYPES
    EV_DECLARE_(int, ev_run, (EV_P_ int flags EV_CPP(= 0)), (EV_A_ flags));
    EV_DECLARE_(void, ev_break, (EV_P_ int how EV_CPP(= EVBREAK_ONE)) EV_NOEXCEPT, (EV_A_ how)); /* break out of the loop */
    EV_DECLARE_(int, ev_break_state, (EV_P) EV_NOEXCEPT, (EV_A)); /* the break the loop holds: EVBREAK_CANCEL, _ONE or _ALL */

    /*
     * ref/unref can be used to add or remove a refcount on the mainloop. every watcher
     * keeps one reference. if you have a long-running watcher you never unregister that
     * should not keep ev_loop from running, unref() after starting, and ref() before stopping.
     */
    EV_DECLARE_(void, ev_ref, (EV_P) EV_NOEXCEPT, (EV_A));
    EV_DECLARE_(void, ev_unref, (EV_P) EV_NOEXCEPT, (EV_A));

    /*
     * One-shot: register temporary I/O and/or a timer, invoke cb once, then tear down.
     * - fd >= 0 and (events & EV_READ|EV_WRITE): watch that fd; otherwise skip I/O.
     * - timeout >= 0.: one-shot timer after that delay; timeout < 0. skips the timer (no "wait forever" here).
     * - If cb is NULL, or both I/O and timer are skipped, the call does nothing.
     */
    EV_DECLARE_(void, ev_once, (EV_P_ int fd, int events, ev_tstamp timeout, void (*cb)(int revents, void *arg), void *arg) EV_NOEXCEPT, (EV_A_ fd, events, timeout, cb, arg));

    EV_DECLARE_(void, ev_invoke_pending, (EV_P), (EV_A)); /* invoke all pending watchers */

#if EV_FEATURE_API
    EV_DECLARE_(unsigned int, ev_iteration, (EV_P) EV_NOEXCEPT, (EV_A)); /* number of loop iterations */
    EV_DECLARE_(unsigned int, ev_depth, (EV_P) EV_NOEXCEPT, (EV_A));     /* #ev_loop enters - #ev_loop leaves */
    EV_DECLARE_(void, ev_verify, (EV_P) EV_NOEXCEPT, (EV_A));    /* abort if loop data corrupted */

    EV_DECLARE_(void, ev_set_io_collect_interval, (EV_P_ ev_tstamp interval) EV_NOEXCEPT, (EV_A_ interval));      /* sleep at least this time, default 0 */
    EV_DECLARE_(void, ev_set_timeout_collect_interval, (EV_P_ ev_tstamp interval) EV_NOEXCEPT, (EV_A_ interval)); /* sleep at least this time, default 0 */

    /* advanced stuff for threading etc. support, see docs */
    EV_DECLARE_(void, ev_set_userdata, (EV_P_ void *data) EV_NOEXCEPT, (EV_A_ data));
    EV_DECLARE_(void *, ev_userdata, (EV_P) EV_NOEXCEPT, (EV_A));
    typedef void (*ev_loop_callback)(EV_P);
    EV_DECLARE_(void, ev_set_invoke_pending_cb, (EV_P_ ev_loop_callback invoke_pending_cb) EV_NOEXCEPT, (EV_A_ invoke_pending_cb));
    /* C++ doesn't allow the use of the ev_loop_callback typedef here, so we need to spell it out */
    EV_DECLARE_(void, ev_set_loop_release_cb, (EV_P_ void (*release)(EV_P) EV_NOEXCEPT, void (*acquire)(EV_P) EV_NOEXCEPT) EV_NOEXCEPT, (EV_A_ release, acquire));

    EV_DECLARE_(unsigned int, ev_pending_count, (EV_P) EV_NOEXCEPT, (EV_A)); /* number of pending events, if any */
    EV_DECLARE_(unsigned int, ev_active_count, (EV_P) EV_NOEXCEPT, (EV_A));  /* number of referenced active watchers (what keeps ev_run looping) */
    /* embedder fast path: read-only aliases of the two counters above, valid for the loop's
     * lifetime, so a scheduler that gates every EVRUN_NOWAIT pass on "is there anything to
     * do" reads them inline instead of paying two calls per pass. *ev_active_count_addr is
     * the raw referenced-active count -- it can read -1 between an ev_unref and the start it
     * pairs with, so test it with > 0 -- and ev_pending_count_addr has EV_NUMPRI entries, one
     * per priority, whose sum is ev_pending_count. Owner thread only, like any loop read. */
    EV_DECLARE_(const int *, ev_active_count_addr, (EV_P) EV_NOEXCEPT, (EV_A));
    EV_DECLARE_(const int *, ev_pending_count_addr, (EV_P) EV_NOEXCEPT, (EV_A)); /* EV_NUMPRI entries */
    EV_DECLARE_(unsigned int, ev_io_count, (EV_P) EV_NOEXCEPT, (EV_A)); /* active ev_io watchers, the loop's own wake pipe, timerfds and aio epoll fd excluded; 0 = ev_run skips a non-blocking poll */
    EV_DECLARE_(const int *, ev_io_count_addr, (EV_P) EV_NOEXCEPT, (EV_A)); /* the same count, read inline; valid until ev_loop_destroy */
    EV_DECLARE_(const unsigned int *, ev_io_fed_addr, (EV_P) EV_NOEXCEPT, (EV_A)); /* ready fds the backend reported so far (grows, wraps), read inline: an io cadence stays hot on it */
    EV_DECLARE_(const int *, ev_timer_count_addr, (EV_P) EV_NOEXCEPT, (EV_A)); /* qev: active ev_timer watchers, read inline */
    EV_DECLARE_(ev_tstamp, ev_timer_next, (EV_P) EV_NOEXCEPT, (EV_A)); /* qev: the earliest timer (or periodic) deadline on ev_clock_now's scale -- with a periodic, no later than the loop's next wall-clock read; EV_TSTAMP_HUGE when none */
    EV_DECLARE_(const EV_ATOMIC_T *, ev_wake_pending_addr, (EV_P) EV_NOEXCEPT, (EV_A)); /* qev: a cross-thread wake (ev_async_send, a signal) no pass has delivered yet, read inline */

    /*
     * stop/start the timer handling.
     */
    EV_DECLARE_(void, ev_suspend, (EV_P) EV_NOEXCEPT, (EV_A));
    EV_DECLARE_(void, ev_resume, (EV_P) EV_NOEXCEPT, (EV_A));
#endif

#endif

/* these may evaluate ev multiple times, and the other arguments at most once */
/* either use ev_init + ev_TYPE_set, or the ev_TYPE_init macro, below, to first initialise a watcher */
#define ev_init(ev, cb_)                                        \
    do {                                                        \
        *ev_watcher_active_(ev) = *ev_watcher_pending_(ev) = 0; \
        ev_set_priority((ev), 0);                               \
        ev_set_cb((ev), cb_);                                   \
    } while (0)

/* ev_io_modify() is a real function (see ev.c): it must notify the backend via
 * fd_change() so the kernel registration is updated in place (EPOLL_CTL_MOD),
 * instead of the old macro that only touched w->events and relied on callers
 * doing a stop/start cycle. Declared with the other ev_io_* prototypes below. */
#if defined _WIN32
    EV_DECLARE_(int, ev_win32_socket_fd, (uintptr_t handle) EV_NOEXCEPT, (handle));
#define ev_io_set(ev, fd_, events_)             \
    do {                                        \
        (ev)->fd     = (fd_);                   \
        (ev)->events = (events_) | EV__IOFDSET; \
        (ev)->handle = 0;                       \
    } while (0)
#define ev_io_set_sock(ev, sock_, events_)      \
    do {                                        \
        (ev)->fd     = -1;                      \
        (ev)->events = (events_) | EV__IOFDSET; \
        (ev)->handle = (uintptr_t) (sock_);     \
    } while (0)
#else
#define ev_io_set(ev, fd_, events_)             \
    do {                                        \
        (ev)->fd     = (fd_);                   \
        (ev)->events = (events_) | EV__IOFDSET; \
    } while (0)
#endif
#ifdef __cplusplus
#define ev_timer_set(ev, after_, repeat_) \
    do {                                  \
        (ev)->at     = (after_);          \
        (ev)->repeat = (repeat_);         \
    } while (0)
#else
#define ev_timer_set(ev, after_, repeat_) \
    do {                                  \
        (ev)->at     = (after_);          \
        (ev)->repeat = (repeat_);         \
    } while (0)
#endif
#define ev_periodic_set(ev, ofs_, ival_, rcb_) \
    do {                                       \
        (ev)->offset        = (ofs_);          \
        (ev)->interval      = (ival_);         \
        (ev)->reschedule_cb = (rcb_);          \
    } while (0)
#define ev_signal_set(ev, signum_) \
    do {                           \
        (ev)->signum = (signum_);  \
    } while (0)
#define ev_child_set(ev, pid_, trace_) \
    do {                               \
        (ev)->pid   = (pid_);          \
        (ev)->flags = !!(trace_);      \
    } while (0)
#define ev_stat_set(ev, path_, interval_) \
    do {                                  \
        (ev)->path     = (path_);         \
        (ev)->interval = (interval_);     \
        (ev)->wd       = -2;              \
    } while (0)
#define ev_idle_set(ev)    /* nop, yes, this is a serious in-joke */
#define ev_prepare_set(ev) /* nop, yes, this is a serious in-joke */
#define ev_check_set(ev)   /* nop, yes, this is a serious in-joke */
#define ev_embed_set(ev, other_) \
    do {                         \
        (ev)->other = (other_);  \
    } while (0)
#define ev_fork_set(ev)    /* nop, yes, this is a serious in-joke */
#define ev_cleanup_set(ev) /* nop, yes, this is a serious in-joke */
#define ev_async_set(ev)   /* nop, yes, this is a serious in-joke */

#define ev_io_init(ev, cb, fd, events)   \
    do {                                 \
        ev_init((ev), (cb));             \
        ev_io_set((ev), (fd), (events)); \
    } while (0)
#if defined _WIN32
#define ev_io_init_sock(ev, cb, sock, events)   \
    do {                                        \
        ev_init((ev), (cb));                    \
        ev_io_set_sock((ev), (sock), (events)); \
    } while (0)
#endif
#define ev_timer_init(ev, cb, after, repeat)   \
    do {                                       \
        ev_init((ev), (cb));                   \
        ev_timer_set((ev), (after), (repeat)); \
    } while (0)
#define ev_periodic_init(ev, cb, ofs, ival, rcb)     \
    do {                                             \
        ev_init((ev), (cb));                         \
        ev_periodic_set((ev), (ofs), (ival), (rcb)); \
    } while (0)
#define ev_signal_init(ev, cb, signum) \
    do {                               \
        ev_init((ev), (cb));           \
        ev_signal_set((ev), (signum)); \
    } while (0)
#define ev_child_init(ev, cb, pid, trace)   \
    do {                                    \
        ev_init((ev), (cb));                \
        ev_child_set((ev), (pid), (trace)); \
    } while (0)
#define ev_stat_init(ev, cb, path, interval)   \
    do {                                       \
        ev_init((ev), (cb));                   \
        ev_stat_set((ev), (path), (interval)); \
    } while (0)
#define ev_idle_init(ev, cb) \
    do {                     \
        ev_init((ev), (cb)); \
        ev_idle_set((ev));   \
    } while (0)
#define ev_prepare_init(ev, cb) \
    do {                        \
        ev_init((ev), (cb));    \
        ev_prepare_set((ev));   \
    } while (0)
#define ev_check_init(ev, cb) \
    do {                      \
        ev_init((ev), (cb));  \
        ev_check_set((ev));   \
    } while (0)
#define ev_embed_init(ev, cb, other) \
    do {                             \
        ev_init((ev), (cb));         \
        ev_embed_set((ev), (other)); \
    } while (0)
#define ev_fork_init(ev, cb) \
    do {                     \
        ev_init((ev), (cb)); \
        ev_fork_set((ev));   \
    } while (0)
#define ev_cleanup_init(ev, cb) \
    do {                        \
        ev_init((ev), (cb));    \
        ev_cleanup_set((ev));   \
    } while (0)
#define ev_async_init(ev, cb) \
    do {                      \
        ev_init((ev), (cb));  \
        ev_async_set((ev));   \
    } while (0)

#define ev_is_pending(ev) (0 + *ev_watcher_pending_const_(ev)) /* ro, true when watcher is waiting for callback invocation */
#define ev_is_active(ev) (0 + *ev_watcher_active_const_(ev))   /* ro, true when the watcher has been started */

#define ev_cb_(ev) (ev)->cb /* rw */
#define ev_cb(ev) (memmove(&ev_cb_(ev), (const char *) (const void *) (ev) + offsetof(ev_watcher, cb), sizeof(ev_cb_(ev))), (ev)->cb)

#if EV_MINPRI == EV_MAXPRI
#define ev_priority(ev) ((ev), EV_MINPRI)
#define ev_set_priority(ev, pri) ((ev), (pri))
#else
#define ev_priority(ev) (+*ev_watcher_priority_const_(ev))
#define ev_set_priority(ev, pri) (*ev_watcher_priority_(ev) = (pri))
#endif

#define ev_periodic_at(ev) (+(ev)->at)

#ifndef ev_set_cb
/* memmove is used here to avoid strict aliasing violations, and hopefully is optimized out by any reasonable compiler */
#define ev_set_cb(ev, cb_) (ev_cb_(ev) = (cb_), memmove((char *) (void *) (ev) + offsetof(ev_watcher, cb), &ev_cb_(ev), sizeof(ev_cb_(ev))))
#endif

/* stopping (enabling, adding) a watcher does nothing if it is already running */
/* stopping (disabling, deleting) a watcher does nothing unless it's already running */
#if EV_PROTOTYPES

    /* feeds an event into a watcher as if the event actually occurred */
    /* accepts any ev_watcher type */
    EV_DECLARE_(void, ev_feed_event, (EV_P_ void *w, int revents) EV_NOEXCEPT, (EV_A_ w, revents));
    EV_DECLARE_(void, ev_feed_fd_event, (EV_P_ int fd, int revents) EV_NOEXCEPT, (EV_A_ fd, revents));
#if EV_SIGNAL_ENABLE
    EV_DECLARE_(void, ev_feed_signal, (int signum) EV_NOEXCEPT, (signum));
    EV_DECLARE_(void, ev_feed_signal_event, (EV_P_ int signum) EV_NOEXCEPT, (EV_A_ signum));
#endif
    EV_DECLARE_(void, ev_invoke, (EV_P_ void *w, int revents), (EV_A_ w, revents));
    EV_DECLARE_(int, ev_clear_pending, (EV_P_ void *w) EV_NOEXCEPT, (EV_A_ w));

    EV_DECLARE_(void, ev_io_start, (EV_P_ ev_io * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_io_stop, (EV_P_ ev_io * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_io_modify, (EV_P_ ev_io * w, int events) EV_NOEXCEPT, (EV_A_ w, events));

    EV_DECLARE_(void, ev_timer_start, (EV_P_ ev_timer * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_timer_stop, (EV_P_ ev_timer * w) EV_NOEXCEPT, (EV_A_ w));
    /* stops if active and no repeat, restarts if active and repeating, starts if inactive and repeating */
    EV_DECLARE_(void, ev_timer_again, (EV_P_ ev_timer * w) EV_NOEXCEPT, (EV_A_ w));
    /* return remaining time */
    EV_DECLARE_(ev_tstamp, ev_timer_remaining, (EV_P_ ev_timer * w) EV_NOEXCEPT, (EV_A_ w));

#if EV_PERIODIC_ENABLE
    EV_DECLARE_(void, ev_periodic_start, (EV_P_ ev_periodic * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_periodic_stop, (EV_P_ ev_periodic * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_periodic_again, (EV_P_ ev_periodic * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(const int *, ev_periodic_count_addr, (EV_P) EV_NOEXCEPT, (EV_A)); /* qev: active ev_periodic watchers, read inline (as ev_timer_count_addr); valid until ev_loop_destroy */
#endif

/* only supported in the default loop */
#if EV_SIGNAL_ENABLE
    EV_DECLARE_(void, ev_signal_start, (EV_P_ ev_signal * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_signal_stop, (EV_P_ ev_signal * w) EV_NOEXCEPT, (EV_A_ w));
#endif

/* only supported in the default loop */
#if EV_CHILD_ENABLE
    EV_DECLARE_(void, ev_child_start, (EV_P_ ev_child * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_child_stop, (EV_P_ ev_child * w) EV_NOEXCEPT, (EV_A_ w));
#endif

#if EV_STAT_ENABLE
    EV_DECLARE_(void, ev_stat_start, (EV_P_ ev_stat * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_stat_stop, (EV_P_ ev_stat * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_stat_stat, (EV_P_ ev_stat * w) EV_NOEXCEPT, (EV_A_ w));
#endif

#if EV_IDLE_ENABLE
    EV_DECLARE_(void, ev_idle_start, (EV_P_ ev_idle * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_idle_stop, (EV_P_ ev_idle * w) EV_NOEXCEPT, (EV_A_ w));
#endif

#if EV_PREPARE_ENABLE
    EV_DECLARE_(void, ev_prepare_start, (EV_P_ ev_prepare * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_prepare_stop, (EV_P_ ev_prepare * w) EV_NOEXCEPT, (EV_A_ w));
#endif

#if EV_CHECK_ENABLE
    EV_DECLARE_(void, ev_check_start, (EV_P_ ev_check * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_check_stop, (EV_P_ ev_check * w) EV_NOEXCEPT, (EV_A_ w));
#endif

#if EV_FORK_ENABLE
    EV_DECLARE_(void, ev_fork_start, (EV_P_ ev_fork * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_fork_stop, (EV_P_ ev_fork * w) EV_NOEXCEPT, (EV_A_ w));
#endif

#if EV_CLEANUP_ENABLE
    EV_DECLARE_(void, ev_cleanup_start, (EV_P_ ev_cleanup * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_cleanup_stop, (EV_P_ ev_cleanup * w) EV_NOEXCEPT, (EV_A_ w));
#endif

#if EV_EMBED_ENABLE
    /* only supported when loop to be embedded is in fact embeddable */
    EV_DECLARE_(void, ev_embed_start, (EV_P_ ev_embed * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_embed_stop, (EV_P_ ev_embed * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_embed_sweep, (EV_P_ ev_embed * w) EV_NOEXCEPT, (EV_A_ w));
#endif

#if EV_ASYNC_ENABLE
    EV_DECLARE_(void, ev_async_start, (EV_P_ ev_async * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_async_stop, (EV_P_ ev_async * w) EV_NOEXCEPT, (EV_A_ w));
    EV_DECLARE_(void, ev_async_send, (EV_P_ ev_async * w) EV_NOEXCEPT, (EV_A_ w));
#endif

#if EV_COMPAT3
#define EVLOOP_NONBLOCK EVRUN_NOWAIT
#define EVLOOP_ONESHOT EVRUN_ONCE
#define EVUNLOOP_CANCEL EVBREAK_CANCEL
#define EVUNLOOP_ONE EVBREAK_ONE
#define EVUNLOOP_ALL EVBREAK_ALL
#if EV_PROTOTYPES
    EV_INLINE void ev_loop(EV_P_ int flags) {
        ev_run(EV_A_ flags);
    }
    EV_INLINE void ev_unloop(EV_P_ int how) {
        ev_break(EV_A_ how);
    }
    EV_INLINE void ev_default_destroy(void) {
        ev_loop_destroy(EV_DEFAULT);
    }
    EV_INLINE void ev_default_fork(void) {
        ev_loop_fork(EV_DEFAULT);
    }
#if EV_FEATURE_API
    EV_INLINE unsigned int ev_loop_count(EV_P) {
        return ev_iteration(EV_A);
    }
    EV_INLINE unsigned int ev_loop_depth(EV_P) {
        return ev_depth(EV_A);
    }
    EV_INLINE void ev_loop_verify(EV_P) {
        ev_verify(EV_A);
    }
#endif
#endif
#else
  typedef struct ev_loop ev_loop;
#endif

#endif

EV_CPP(
})

/* qev (Huly QB-724): the load behind ev_async_pending (defined with ev_async; a macro expands where
 * it is used, so its helper may follow it). `sent` is set by ev_async_send from any thread with a
 * release store, so the owner's quick check reads it with the matching acquire -- the access
 * ev.c's EV_WAKE_LOAD makes, under the same opt-out (EV_NO_ATOMIC_BUILTINS) and on the same
 * compilers; elsewhere the plain read it always was. It used to be that plain read everywhere,
 * which ThreadSanitizer reports against the sender's store. The layout of ev_async and the C99
 * floor do not change. */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(EV_NO_ATOMIC_BUILTINS)
#define EV_ASYNC_SENT_LOAD_(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#else
#define EV_ASYNC_SENT_LOAD_(p) (*(p))
#endif

#endif
