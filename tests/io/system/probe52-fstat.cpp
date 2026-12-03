// PROBE ONLY (QB-1283 round 52, review 51 d5; never merged): what fstat() reports for each kind of descriptor -- the
// identity the descriptor census compares (Descriptor::same_file_as: st_dev, st_ino, the type bits of st_mode) -- and
// whether a descriptor made again at a freed number reads as the one that was there. Prints; always exits 0.
#if defined(_WIN32)
int
main() {
    return 0;
}
#else
#include <cstdio>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__) || defined(__FreeBSD__)
#include <sys/event.h>
#endif
#if defined(__linux__)
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#endif

namespace {

const char *
type_of(mode_t mode) {
    switch (mode & S_IFMT) {
        case S_IFREG:
            return "file";
        case S_IFDIR:
            return "directory";
        case S_IFCHR:
            return "character device";
        case S_IFBLK:
            return "block device";
        case S_IFIFO:
            return "fifo";
        case S_IFSOCK:
            return "socket";
        case S_IFLNK:
            return "link";
        case 0:
            return "no type";
        default:
            return "other";
    }
}

void
show(const char *what, int fd) {
    struct stat st{};
    if (fd < 0) {
        std::printf("PROBE52-FSTAT %-28s fd %d: not made\n", what, fd);
        return;
    }
    if (::fstat(fd, &st) != 0) {
        std::printf("PROBE52-FSTAT %-28s fd %d: fstat failed\n", what, fd);
        return;
    }
    std::printf("PROBE52-FSTAT %-28s fd %d: dev %llu ino %llu mode %o (%s) rdev %llu\n", what, fd, static_cast<unsigned long long>(st.st_dev),
                static_cast<unsigned long long>(st.st_ino), static_cast<unsigned>(st.st_mode), type_of(st.st_mode),
                static_cast<unsigned long long>(st.st_rdev));
}

struct identity {
    unsigned long long dev = 0, ino = 0;
    unsigned           type = 0;
};

identity
identity_of(int fd) {
    struct stat st{};
    identity    id;
    if (fd >= 0 && ::fstat(fd, &st) == 0) {
        id.dev  = static_cast<unsigned long long>(st.st_dev);
        id.ino  = static_cast<unsigned long long>(st.st_ino);
        id.type = static_cast<unsigned>(st.st_mode & S_IFMT);
    }
    return id;
}

/// A descriptor of `make()` closed and made again at the same number: does it read as the same file?
template <typename Make>
void
remade(const char *what, Make make) {
    const int first = make();
    if (first < 0) {
        std::printf("PROBE52-FSTAT remade %-21s: not made\n", what);
        return;
    }
    const identity before = identity_of(first);
    ::close(first);
    const int      second = make();
    const identity after  = identity_of(second);
    std::printf("PROBE52-FSTAT remade %-21s: fd %d -> fd %d, %s\n", what, first, second,
                second == first && before.dev == after.dev && before.ino == after.ino && before.type == after.type
                    ? "THE SAME FILE to the census (same number, dev, ino, type)"
                    : (second == first ? "another file to the census" : "another number"));
    if (second >= 0)
        ::close(second);
}

} // namespace

int
main() {
    const int tcp1 = ::socket(AF_INET, SOCK_STREAM, 0);
    const int tcp2 = ::socket(AF_INET, SOCK_STREAM, 0);
    const int udp  = ::socket(AF_INET, SOCK_DGRAM, 0);
    int       unix_pair[2]{-1, -1};
    static_cast<void>(::socketpair(AF_UNIX, SOCK_STREAM, 0, unix_pair));
    int pipe_ends[2]{-1, -1};
    static_cast<void>(::pipe(pipe_ends));
    const int null1 = ::open("/dev/null", O_RDONLY);
    const int null2 = ::open("/dev/null", O_RDONLY);
    show("tcp socket", tcp1);
    show("tcp socket, another", tcp2);
    show("udp socket", udp);
    show("unix socketpair end 0", unix_pair[0]);
    show("unix socketpair end 1", unix_pair[1]);
    show("pipe read end", pipe_ends[0]);
    show("pipe write end", pipe_ends[1]);
    show("/dev/null", null1);
    show("/dev/null, again", null2);
#if defined(__APPLE__) || defined(__FreeBSD__)
    const int kq1 = ::kqueue();
    const int kq2 = ::kqueue();
    show("kqueue", kq1);
    show("kqueue, another", kq2);
    remade("kqueue", [] { return ::kqueue(); });
#endif
#if defined(__linux__)
    show("epoll set", ::epoll_create1(0));
    show("eventfd", ::eventfd(0, 0));
    show("timerfd", ::timerfd_create(CLOCK_MONOTONIC, 0));
#endif
    remade("tcp socket", [] { return ::socket(AF_INET, SOCK_STREAM, 0); });
    remade("udp socket", [] { return ::socket(AF_INET, SOCK_DGRAM, 0); });
    remade("/dev/null", [] { return ::open("/dev/null", O_RDONLY); });
    remade("pipe read end", [] {
        int ends[2]{-1, -1};
        if (::pipe(ends) != 0)
            return -1;
        ::close(ends[1]);
        return ends[0];
    });
    std::fflush(stdout);
    return 0;
}
#endif
