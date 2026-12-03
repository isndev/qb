/* PROBE ONLY (QB-1283 round 53, review 52 m1; never merged): an interposer, loaded by DYLD_INSERT_LIBRARIES into a test
 * binary on macOS, that prints every file opened OFF the main thread -- the log writer's -- as a line the descriptor
 * census's CI step prints (`[   NOTE   ] the descriptor census:`), the path and the open that made it. Apple's
 * strftime() calls tzset() (Libc stdtime/FreeBSD/strftime.c), whose tzload() opens the zone file (localtime.c, `_open`):
 * the open family is interposed whole, as the symbol Libc's `_open` resolves to is not read. */
#if defined(__APPLE__)
#include <cerrno>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PROBE53_INTERPOSE(replacement, replacee) \
    __attribute__((used)) static struct {        \
        const void *r;                           \
        const void *e;                           \
    } probe53_interpose_##replacement __attribute__((section("__DATA,__interpose"))) = {(const void *) &replacement, (const void *) &replacee};

extern "C" int open_nocancel_sym(const char *, int, ...) __asm("_open$NOCANCEL") __attribute__((weak_import));
extern "C" int open_nocancel_private(const char *, int, ...) __asm("___open_nocancel") __attribute__((weak_import));

static void
probe53_note(const char *how, const char *path, int fd) {
    if (pthread_main_np())
        return;
    char      line[1100];
    const int saved = errno;
    const int n     = snprintf(line, sizeof line, "[   NOTE   ] the descriptor census: PROBE53-OPEN %s(\"%s\") = %d on thread %p\n", how,
                               path ? path : "(null)", fd, (void *) pthread_self());
    if (n > 0)
        (void) !write(2, line, (size_t) n < sizeof line ? (size_t) n : sizeof line - 1);
    errno = saved;
}

static int
probe53_open(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t) va_arg(ap, int);
        va_end(ap);
    }
    const int fd = open(path, flags, mode);
    probe53_note("open", path, fd);
    return fd;
}

static int
probe53_openat(int dirfd, const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t) va_arg(ap, int);
        va_end(ap);
    }
    const int fd = openat(dirfd, path, flags, mode);
    probe53_note("openat", path, fd);
    return fd;
}

static int
probe53_open_nocancel(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t) va_arg(ap, int);
        va_end(ap);
    }
    const int fd = open_nocancel_sym(path, flags, mode);
    probe53_note("open$NOCANCEL", path, fd);
    return fd;
}

static int
probe53_open_nocancel_private(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t) va_arg(ap, int);
        va_end(ap);
    }
    const int fd = open_nocancel_private(path, flags, mode);
    probe53_note("__open_nocancel", path, fd);
    return fd;
}

PROBE53_INTERPOSE(probe53_open, open)
PROBE53_INTERPOSE(probe53_openat, openat)
PROBE53_INTERPOSE(probe53_open_nocancel, open_nocancel_sym)
PROBE53_INTERPOSE(probe53_open_nocancel_private, open_nocancel_private)
#endif
