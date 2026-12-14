/**
 * @file qb/tests/io/system/tcp/close-after-peer-posix.cpp
 * @brief The loop's close after the peer at the process's descriptor limit, and over AF_UNIX stream sockets
 *        (Huly QB-1270) -- the cases that need POSIX: fork(), setrlimit(RLIMIT_NOFILE), unix-domain sockets.
 *
 * A connection this side ended leaves its object for the thread's loop, which closes the descriptor after the peer
 * (`detail::close_after_peer`): on the peer's EOF, a socket error, `linger()` or 16 MiB dropped. Those descriptors
 * belong to nobody else, so two things keep them from costing the process the ones it needs:
 *
 *   - a cap: a loop closes at most `closing_sockets_cap()` sockets after their peer at the same time, and one more
 *     closes the oldest at once. Under a descriptor limit of 256, against a peer that never closes, 600 closes in a
 *     row all succeed, the loop never holding more than the cap (without it the 250th connect failed with EMFILE);
 *   - the descriptors themselves: when the system refuses a socket (`tcp::socket::init()`, so every connect) or an
 *     accepted connection (`tcp::listener::accept()`, so every acceptor) for lack of descriptors, the calling
 *     thread's closing sockets are closed at once, oldest first, and the call is made again. A connect at the limit
 *     succeeds, and an acceptor at the limit accepts the connection waiting in its backlog at once -- not when the
 *     closes' bound has elapsed, which is when it would get a descriptor otherwise.
 *
 * And the close is the same over a unix-domain stream socket (qbm-redis and qbm-pgsql connect over them): the peer
 * reads what was sent, then EOF; what it still writes is read and dropped; the descriptor closes when the peer
 * closes, or at `linger()` against a silent one.
 *
 * The descriptor limit is restored, every descriptor taken to reach it closed, and every child reaped, by guards that
 * run however a case ends.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/epoll.h>
#include <sys/eventfd.h>
#endif

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/lingering_close.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>

#include "../../shared/close_after_peer_support.h"
#include "../../shared/coroutine_test_support.h"

#if defined(__APPLE__)
// After the loop's headers: macOS's <sys/sysctl.h> brings <sys/event.h>, whose EV_ERROR macro the loop's enum would meet.
#include <sys/sysctl.h>
#endif

using namespace std::chrono_literals;

namespace close_after_peer_posix_test {

using namespace qb::io::test::close_after_peer;

/// Whether a connection an accept() refused for lack of descriptors is still in the backlog afterwards. Linux keeps
/// it; XNU takes it off the queue before it allocates the descriptor and closes it when that fails (accept_nocancel(),
/// bsd/kern/uipc_syscalls.c). qb-io accepts again only where it stays (tcp/listener.cpp): the two accept cases
/// below assert what each system does, and fail on one that does the other.
constexpr bool kRefusedConnectionStaysQueued =
#if defined(__APPLE__)
    false;
#else
    true;
#endif

/// The descriptors this process has open, by number (`/dev/fd`: Linux and macOS), the listing's own left out.
std::vector<int>
open_descriptor_numbers() {
    std::vector<int> numbers;
    DIR             *dir = ::opendir("/dev/fd");
    if (!dir)
        return numbers;
    const int own = ::dirfd(dir);
    while (const dirent *entry = ::readdir(dir)) {
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9')
            continue;
        const int fd = std::atoi(entry->d_name);
        if (fd != own)
            numbers.push_back(fd);
    }
    ::closedir(dir);
    return numbers;
}

int
highest_descriptor() {
    const auto numbers = open_descriptor_numbers();
    return numbers.empty() ? -1 : *std::max_element(numbers.begin(), numbers.end());
}

class AcceptServer;

/// The session of the async acceptor below: it only has to exist.
class AcceptSession : public qb::io::use<AcceptSession>::tcp::client<AcceptServer> {
public:
    using Protocol = qb::protocol::text::command<AcceptSession>;

    explicit AcceptSession(IOServer &server)
        : client(server) {}

    void
    on(Protocol::message &&) {}
};

class AcceptServer : public qb::io::use<AcceptServer>::tcp::server<AcceptSession> {};

/// Sets this process's soft descriptor limit, and puts the previous one back at its end.
class DescriptorLimit {
    rlimit _saved{};
    bool   _set = false;

public:
    explicit DescriptorLimit(rlim_t soft) {
        if (::getrlimit(RLIMIT_NOFILE, &_saved) != 0)
            return;
        rlimit lowered   = _saved;
        lowered.rlim_cur = std::min(soft, _saved.rlim_max);
        _set             = ::setrlimit(RLIMIT_NOFILE, &lowered) == 0;
    }
    DescriptorLimit(DescriptorLimit const &)            = delete;
    DescriptorLimit &operator=(DescriptorLimit const &) = delete;
    ~DescriptorLimit() {
        if (_set)
            static_cast<void>(::setrlimit(RLIMIT_NOFILE, &_saved));
    }

    [[nodiscard]] bool
    set() const noexcept {
        return _set;
    }
};

/// Takes every descriptor the process has left under its limit (copies of /dev/null), and closes them at its end.
class Hogs {
    std::vector<int> _fds;
    int              _error = 0;

public:
    Hogs() {
        const int first = ::open("/dev/null", O_RDONLY);
        if (first < 0) {
            _error = errno;
            return;
        }
        _fds.push_back(first);
        for (int i = 0; i < 65536; ++i) {
            const int fd = ::dup(first);
            if (fd < 0) {
                _error = errno;
                return;
            }
            _fds.push_back(fd);
        }
    }
    Hogs(Hogs const &)            = delete;
    Hogs &operator=(Hogs const &) = delete;
    ~Hogs() {
        for (const int fd : _fds)
            ::close(fd);
    }

    /// Why the last descriptor could not be had: EMFILE once the table is full.
    [[nodiscard]] int
    error() const noexcept {
        return _error;
    }
};

/// A forked process: killed and reaped at the end, however the case ends.
class Child {
    pid_t _pid;

public:
    explicit Child(pid_t pid) noexcept
        : _pid(pid) {}
    Child(Child const &)            = delete;
    Child &operator=(Child const &) = delete;
    ~Child() {
        if (_pid > 0) {
            static_cast<void>(::kill(_pid, SIGKILL));
            int status = 0;
            static_cast<void>(::waitpid(_pid, &status, 0));
        }
    }
};

/// A unix-domain socket path of this process, removed before and after.
class UnixPath {
public:
    std::string path;

    explicit UnixPath(std::string_view name)
        : path("/tmp/qb-close-after-peer-" + std::to_string(::getpid()) + "-" + std::string(name) + ".sock") {
        static_cast<void>(::unlink(path.c_str()));
    }
    UnixPath(UnixPath const &)            = delete;
    UnixPath &operator=(UnixPath const &) = delete;
    ~UnixPath() {
        static_cast<void>(::unlink(path.c_str()));
    }
};

/// `count` closes the loop holds, each against a peer of `peers` that stays open and silent for `linger`.
void
make_pending_closes(qb::io::tcp::listener &listener, std::vector<qb::io::tcp::socket> &peers, std::size_t count, qb::duration linger) {
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = listener.local_endpoint().port();
    for (std::size_t i = 0; i < count; ++i) {
        auto client = std::make_unique<Client>();
        client->set_linger(linger);
        ASSERT_EQ(client->transport().connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
        peers.emplace_back();
        ASSERT_EQ(listener.accept(peers.back()), qb::io::SocketStatus::Done);
        client->start();
        client->disconnect();
        ASSERT_TRUE(qb::io::test::pump_until([&] { return client->dispose_events == 1u; })) << "close " << i << " never ran";
    } // each client is gone: only the loop holds its descriptor
}

/// A client connected over a unix-domain stream socket to `peer`, its watcher started.
void
connect_unix(Client &client, qb::io::tcp::listener &listener, qb::io::tcp::socket &peer, UnixPath const &path) {
    ASSERT_EQ(listener.listen_un(path.path), qb::io::SocketStatus::Done);
    ASSERT_EQ(client.transport().connect_un(path.path), qb::io::SocketStatus::Done);
    ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
    client.start();
}

class CloseAfterPeerPosix : public ::testing::Test {
protected:
    DescriptorCensus census;

    void
    SetUp() override {
        // listener::current builds its loop on first use (Huly QB-1246): ask for it. The backend's own descriptors
        // (epoll's on Linux, the wake's on the first run) live as long as the process: the census starts after them.
        (void) qb::io::async::listener::current.loop();
        qb::io::async::run(EVRUN_NOWAIT);
        expect_the_backend_asked_for(); // QB_EV_BACKEND, when it pins one: a run on another backend proves nothing of it
        census.start();
    }

    void
    TearDown() override {
        qb::io::async::listener::current.clear();
        EXPECT_EQ(closing(), 0u) << "listener::clear() left a closing socket";
        expect_no_descriptor_left(census); // named, and another thread's told apart (DescriptorCensus)
    }
};

/// The system's own limit on a listen() backlog -- Linux's net.core.somaxconn, macOS's kern.ipc.somaxconn --, or 0 where
/// it cannot be read: a backlog asked past it is cut to it.
[[nodiscard]] inline int
system_backlog_limit() {
#if defined(__linux__)
    std::ifstream limit("/proc/sys/net/core/somaxconn");
    int           value = 0;
    return limit >> value && value > 0 ? value : 0;
#elif defined(__APPLE__)
    int         value  = 0;
    std::size_t length = sizeof value;
    return ::sysctlbyname("kern.ipc.somaxconn", &value, &length, nullptr, 0) == 0 && value > 0 ? value : 0;
#else
    return 0;
#endif
}

/// What `/dev/null`, opened here, is called by the census: its number, and that it is a character device.
std::string
named(int fd) {
    return "fd " + std::to_string(fd) + " (character device";
}

/// A pipe's read end, its write end closed: a descriptor the census tells from any other at its number, and whose text
/// names it whole -- the pipe's inode (Linux's `pipe:[inode]`, macOS's inode) --, where `/dev/null` made again at its
/// number by another thread is the same file and the same text (review 55 d2). -1 when no pipe could be made.
int
pipe_end() {
    int ends[2];
    if (::pipe(ends) != 0)
        return -1;
    ::close(ends[1]);
    static_cast<void>(::fcntl(ends[0], F_SETFD, FD_CLOEXEC));
    return ends[0];
}

} // namespace close_after_peer_posix_test

using namespace close_after_peer_posix_test;

// =============================================================================
// THE CENSUS ITSELF (Huly QB-1283, review 51, m1): each case gives it a list of "the process's own descriptors" of its
// own, so that the first census of that list is one the case makes. No fixture: what a case opens and closes here
// lies between two censuses of the process's list, which never see it.
// =============================================================================

/**
 * @test A descriptor every census of the process saw, closed under a case, fails that case, named -- once.
 * @brief It read as nothing: one descriptor fewer at the end had failed until the census told another thread's
 *        descriptors apart, and from then on a close of a wrong number, or of the loop's own descriptor, was a line
 *        on a passing test's output.
 */
TEST(TheDescriptorCensus, ADescriptorOfTheProcessClosedUnderACaseFailsNamed) {
    if (!scan_descriptors())
        GTEST_SKIP() << "this process cannot list its descriptors";
    ProcessDescriptors process;
    const int          kept = pipe_end(); // open before this list's first census, and through it
    ASSERT_GE(kept, 0);
    const std::string kept_text = look_at(kept).text; // what the census calls it, its inode with it
    DescriptorCensus  first(process);
    first.start();
    ASSERT_TRUE(process.taken);
    const auto quiet = first.end();
    EXPECT_TRUE(quiet.left.empty()) << quiet.left;
    EXPECT_TRUE(quiet.closed.empty()) << quiet.closed;

    DescriptorCensus second(process);
    second.start();
    ASSERT_EQ(::close(kept), 0); // the case closes what is not its own
    const auto verdict = second.end();
    EXPECT_NE(verdict.closed.find("closed under the case: " + kept_text), std::string::npos)
        << "closed: [" << verdict.closed << "] note: [" << verdict.note << ']';
    EXPECT_NE(verdict.closed.find("open at every census of this process since its first"), std::string::npos) << verdict.closed;
    EXPECT_TRUE(verdict.left.empty()) << verdict.left;
    // Judged once (review 52, d3): a census ended twice -- a case that ends its fixture's census and the TearDown that
    // ends it again (close-after-peer.cpp) -- fails the close once; its second end finds the list without it. And says
    // nothing of it (review 53, d1): it called the descriptor its first end failed "open at the case's start and closed
    // since, another thread's".
    const auto again = second.end();
    EXPECT_TRUE(again.closed.empty()) << "a descriptor closed under the case was judged twice: " << again.closed;
    EXPECT_TRUE(again.left.empty()) << again.left;
    // what its first end told, never again: `kept` named whole, its inode with it -- another thread's descriptor caught
    // by this end is a note of its own, at `kept`'s number too, the lowest free one (review 54 d7, review 55 d2)
    EXPECT_EQ(again.note.find(kept_text), std::string::npos) << "a census ended twice said again what its first end told: " << again.note;
    EXPECT_EQ(again.note.find("gone between two censuses"), std::string::npos) << again.note;

    DescriptorCensus third(process); // the list no longer holds it: its start says nothing of it either
    third.start();
    const auto after = third.end();
    EXPECT_TRUE(after.closed.empty()) << after.closed;
    EXPECT_TRUE(after.left.empty()) << after.left;
    EXPECT_EQ(after.note.find("gone between two censuses"), std::string::npos)
        << "the next census said again what this one judged: " << after.note;
}

/**
 * @test Another thread's descriptor, open as the process's first census starts and closed 100 ms later, is none of the
 *       process's own: gone at the end, it is a line, never a failure.
 * @brief The settle window of the first start. The other thread opens before the start and closes 100 ms later: the
 *        scan must come within those, and the close within the window's 255 ms -- a host that stalled past either
 *        makes the try no witness, and it is made again, three tries at most.
 */
TEST(TheDescriptorCensus, AnotherThreadsDescriptorAtTheFirstCensusIsNoneOfTheProcessOwn) {
    if (!scan_descriptors())
        GTEST_SKIP() << "this process cannot list its descriptors";
    std::string last;
    for (int tries = 1; tries <= 3; ++tries) {
        ProcessDescriptors process;
        std::atomic<int>   transient{-1};
        std::thread        other([&transient] {
            const int fd = ::open("/dev/null", O_RDONLY);
            transient.store(fd);
            std::this_thread::sleep_for(100ms);
            static_cast<void>(::close(fd));
        });
        while (transient.load() < 0)
            std::this_thread::yield();
        DescriptorCensus census(process);
        census.start();
        other.join();
        const auto verdict = census.end();
        if (verdict.closed.empty() && verdict.left.empty()
            && verdict.note.find("open at the case's start and closed since") != std::string::npos
            && verdict.note.find(named(transient.load())) != std::string::npos)
            return; // seen by the first start's scan, gone at the end, and none of the process's own
        last = "closed: [" + verdict.closed + "] left: [" + verdict.left + "] note: [" + verdict.note + ']';
        std::cout << "[   NOTE   ] try " << tries << " of 3: " << last << std::endl;
    }
    ADD_FAILURE() << "another thread's descriptor, open for 100 ms as the first census started, was not told from the process's own in "
                     "one of 3 tries; the last -- "
                  << last;
}

/**
 * @test What the rule cannot see, pinned: a descriptor opened after the process's first census and closed under a later
 *       case is a line, judged by no one -- nothing tells it from another thread's, caught open by that case's start.
 */
TEST(TheDescriptorCensus, ADescriptorOpenedAfterTheFirstCensusAndClosedUnderACaseIsNotedNotJudged) {
    if (!scan_descriptors())
        GTEST_SKIP() << "this process cannot list its descriptors";
    ProcessDescriptors process;
    DescriptorCensus   first(process);
    first.start();
    static_cast<void>(first.end());
    const int later = ::open("/dev/null", O_RDONLY); // after the first census: a library's, kept since an earlier case
    ASSERT_GE(later, 0);
    DescriptorCensus second(process);
    second.start();
    ASSERT_EQ(::close(later), 0);
    const auto verdict = second.end();
    EXPECT_TRUE(verdict.closed.empty()) << verdict.closed;
    EXPECT_TRUE(verdict.left.empty()) << verdict.left;
    EXPECT_NE(verdict.note.find(named(later)), std::string::npos) << verdict.note;
}

/**
 * @test One of the process's own descriptors gone BETWEEN two censuses is said, by the next census's note, and judged
 *       by no one (review 52, d2).
 * @brief Closed where no census looked -- a plain TEST of the binary, a fixture member's destructor after TearDown, a
 *        case that failed before its own end --, it was dropped from the process's list by the next start in silence.
 *        That start's drop is now the note's, which qb's CI counts; the census after it finds the list without it.
 */
TEST(TheDescriptorCensus, ADescriptorOfTheProcessGoneBetweenTwoCensusesIsNoted) {
    if (!scan_descriptors())
        GTEST_SKIP() << "this process cannot list its descriptors";
    ProcessDescriptors process;
    const int          kept = pipe_end(); // open before this list's first census, and through it
    ASSERT_GE(kept, 0);
    const std::string kept_text = look_at(kept).text; // what the census calls it, its inode with it
    DescriptorCensus  first(process);
    first.start();
    ASSERT_TRUE(process.taken);
    static_cast<void>(first.end());
    ASSERT_EQ(::close(kept), 0); // between two censuses: no case's
    DescriptorCensus second(process);
    second.start();
    const auto verdict = second.end();
    EXPECT_TRUE(verdict.closed.empty()) << verdict.closed;
    EXPECT_TRUE(verdict.left.empty()) << verdict.left;
    EXPECT_NE(verdict.note.find("gone between two censuses"), std::string::npos) << "note: [" << verdict.note << ']';
    EXPECT_NE(verdict.note.find(kept_text), std::string::npos) << verdict.note;
    const auto again = second.end(); // said once by this census too (review 53, d1): a TearDown that ends it again
    // what its first end said, never again: `kept` named whole, its inode with it -- another thread's descriptor caught
    // by this end is a note of its own, at `kept`'s number too, the lowest free one (review 54 d7, review 55 d2)
    EXPECT_EQ(again.note.find("gone between two censuses"), std::string::npos) << "a census ended twice said its note twice: " << again.note;
    EXPECT_EQ(again.note.find(kept_text), std::string::npos) << again.note;
    DescriptorCensus third(process); // said once: the list no longer holds it
    third.start();
    const auto after = third.end();
    EXPECT_EQ(after.note.find("gone between two censuses"), std::string::npos) << after.note;
}

#if defined(__linux__)
/**
 * @test An epoll set closed under a case and an eventfd that took its number are two descriptors (review 52, d1).
 * @brief On Linux an epoll set, an eventfd and a timerfd report one anonymous inode and no type: a teardown that
 *        closed the loop's backend and a wake made at its number read as "nothing changed". Their kind, which
 *        `/proc/self/fd` names, tells them apart: the set the process's list holds is closed under the case, named, and
 *        the eventfd left open, named.
 */
TEST(TheDescriptorCensus, AnEpollSetClosedUnderACaseAndAnEventfdMadeAtItsNumberAreTwoDescriptors) {
    if (!scan_descriptors())
        GTEST_SKIP() << "this process cannot list its descriptors";
    ProcessDescriptors process;
    const int          set = ::epoll_create1(EPOLL_CLOEXEC); // before the first census of this list, and through it
    ASSERT_GE(set, 0);
    DescriptorCensus first(process);
    first.start();
    static_cast<void>(first.end());
    DescriptorCensus second(process);
    second.start();
    ASSERT_EQ(::close(set), 0);
    const int wake = ::eventfd(0, EFD_CLOEXEC);
    ASSERT_EQ(wake, set) << "the case proves nothing: the eventfd did not take the epoll set's number";
    const auto verdict = second.end();
    ::close(wake);
    const std::string number = "fd " + std::to_string(set) + " (no file type";
    EXPECT_NE(verdict.closed.find("closed under the case: " + number), std::string::npos) << "closed: [" << verdict.closed << ']';
    EXPECT_NE(verdict.closed.find("anon_inode:[eventpoll]"), std::string::npos) << verdict.closed;
    EXPECT_NE(verdict.left.find("opened: " + number), std::string::npos) << "left: [" << verdict.left << ']';
    EXPECT_NE(verdict.left.find("anon_inode:[eventfd]"), std::string::npos) << verdict.left;
}
#endif

// A peer process accepts and holds: it never reads, never closes. Connect, say our last bytes, disconnect and destroy
// the object, 600 times in a row, under a descriptor limit of 256: every close but the cap's worth is closed at once,
// and nothing fails. The peer's accepts are the case's premise, not its subject: a connection the peer has not accepted
// waits in the listener's backlog (SOMAXCONN, 128 on macOS), and a full backlog refuses the next one -- a reset at
// about #130 on a loaded host, where the peer, which slept 1 ms between two empty accepts, fell behind (Huly QB-1284).
// The peer now blocks in accept() and tells each accept through a pipe; this side keeps no more than HALF the backlog
// the system grants the listener -- what it asked (SOMAXCONN), capped by the system's own limit (Linux's
// net.core.somaxconn, macOS's kern.ipc.somaxconn), computed and printed -- of its SUCCESSFUL connects ahead of it: a
// connect that failed is never accepted, so it is never "ahead". The backlog is then never full, and no connect can be
// refused or reset by it: every failed connect fails the case, with its errno -- out of descriptors (EMFILE, ENFILE)
// is the subject, any other an error nobody predicted. What no peer can falsify -- the cap, the descriptors, the
// connects -- is asserted before any skip; a skip comes only after, naming what was not established (Huly QB-1284).
TEST_F(CloseAfterPeerPosix, TheLoopHoldsNoMoreThanItsCapUnderALowDescriptorLimit) {
    constexpr int closes         = 600;
    constexpr int asked          = SOMAXCONN; // the backlog qb's listener asks for (socket::listen()'s default)
    constexpr int could_not_tell = 3;         // the peer's exit status when its write to the pipe failed or was short
    const int     limit          = system_backlog_limit();
    const int     granted        = limit > 0 ? std::min(asked, limit) : asked;
    const int     ahead          = std::max(1, granted / 2); // connections not yet accepted by the peer, at most
    std::cout << "[  PEER    ] the listener asks a backlog of " << asked << ", the system's limit is "
              << (limit > 0 ? std::to_string(limit) : std::string("unread")) << ": " << granted << " granted, this side keeps at most " << ahead
              << " successful connects ahead of the peer\n";
    std::uint16_t port = 0;
    pid_t         pid  = -1;
    int           told[2]{-1, -1}; // the peer's accepts, a byte each
    ASSERT_EQ(::pipe(told), 0);
    {
        qb::io::tcp::listener listener;
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        port = listener.local_endpoint().port();
        std::fflush(nullptr);
        pid = ::fork();
        ASSERT_GE(pid, 0) << "fork failed";
        if (pid == 0) { // the peer: accepts every connection and keeps it, until it is killed
            static_cast<void>(::close(told[0]));
            rlimit limit{};
            if (::getrlimit(RLIMIT_NOFILE, &limit) == 0) {
                limit.rlim_cur = std::min<rlim_t>(limit.rlim_max, 4096);
                static_cast<void>(::setrlimit(RLIMIT_NOFILE, &limit));
            }
            const int listening = static_cast<int>(listener.native_handle());
            if (const int flags = ::fcntl(listening, F_GETFL); flags >= 0) // blocking: no sleep a loaded host stretches
                static_cast<void>(::fcntl(listening, F_SETFL, flags & ~O_NONBLOCK));
            const char accepted = 1;
            for (;;) {
                if (::accept(listening, nullptr, nullptr) < 0)
                    continue;
                ssize_t wrote = -1;
                do // a signal interrupts a write: written again -- one byte to a blocking pipe is never short
                    wrote = ::write(told[1], &accepted, 1);
                while (wrote < 0 && errno == EINTR);
                if (wrote != 1)
                    ::_exit(could_not_tell); // an accept it cannot tell: the parent's count would fall behind for good
            }
        }
        // The child shares the listening socket: this side closes its copy, never shuts it down.
        static_cast<void>(::close(static_cast<int>(listener.release_handle())));
        static_cast<void>(::close(told[1]));
    }
    const Child peer_process(pid);
    int         accepted  = 0;     // what the peer told
    bool        peer_gone = false; // the pipe's end of file: the peer process ended
    const auto  hear      = [&](int timeout_ms) {
        pollfd ready{told[0], POLLIN, 0};
        char   bytes[256];
        while (::poll(&ready, 1, timeout_ms) > 0) {
            const auto n = ::read(told[0], bytes, sizeof bytes);
            if (n == 0)
                peer_gone = true; // its write end closed: only the peer's end closes it
            if (n <= 0)
                break;
            accepted += static_cast<int>(n);
            timeout_ms = 0;
        }
    };
    bool      behind     = false; // the peer did not catch up in 10 s: a stalled peer, a failure
    int       waits      = 0;     // the times this side waited for the peer, and the longest wait
    long long longest_ms = 0;

    std::size_t max_closing = 0;
    int         done = 0, first_failure = -1, first_errno = 0;
    int         out_of_descriptors = -1; // the connect that met EMFILE / ENFILE: the subject, judged at once
    int         unpredicted        = -1; // a connect that failed otherwise: no refusal is reachable, none is the peer's
    {
        const DescriptorLimit limit(256);
        ASSERT_TRUE(limit.set()) << "could not set a descriptor limit of 256";
        for (int i = 0; i < closes; ++i) {
            hear(0);
            if (peer_gone)
                break;
            if (done - accepted >= ahead) { // successful connects only: a failed one is never accepted
                ++waits;
                const auto began = steady::now();
                for (const auto until = began + 10s; !peer_gone && done - accepted >= ahead && steady::now() < until;)
                    hear(100);
                longest_ms =
                    std::max<long long>(longest_ms, std::chrono::duration_cast<std::chrono::milliseconds>(steady::now() - began).count());
            }
            if (peer_gone)
                break;
            if (done - accepted >= ahead) {
                behind = true;
                break;
            }
            auto client = std::make_unique<Client>();
            if (client->transport().connect_v4("127.0.0.1", port) != qb::io::SocketStatus::Done) {
                const int error = errno;
                first_failure   = i;
                first_errno     = error;
                if (qb::io::async::detail::out_of_descriptors(error))
                    out_of_descriptors = i; // the subject: the closes this process asked for are holding its descriptors
                else
                    unpredicted = i; // the backlog is never more than half full: an error nobody predicted
                break;
            }
            client->start();
            client->publish(LAST);
            qb::io::async::run(EVRUN_NOWAIT);
            client->disconnect();
            while (client->disconnected_events == 0u)
                qb::io::async::run(EVRUN_NOWAIT);
            client.reset();
            ++done;
            max_closing = std::max(max_closing, closing());
        }
    }
    hear(0);
    static_cast<void>(::close(told[0]));
    std::cout << "[  PEER    ] the peer accepted " << accepted << " of " << done + (first_failure >= 0 ? 1 : 0) << "; this side waited for it "
              << waits << " times, the longest " << longest_ms << " ms\n";
    // What no peer can falsify, before any skip: the loop's cap, and this process's descriptors.
    EXPECT_LE(max_closing, qb::io::async::detail::closing_sockets_cap())
        << "the loop held more closing sockets than its cap (" << max_closing << " after " << done << " closes)";
    EXPECT_EQ(out_of_descriptors, -1) << "the process ran out of descriptors at connect #" << out_of_descriptors << " (errno " << first_errno
                                      << ", " << done << " closes done, " << max_closing
                                      << " closing): the closes it had asked for were holding them";
    EXPECT_EQ(unpredicted, -1) << "connect #" << unpredicted << " failed with errno " << first_errno << " (" << std::strerror(first_errno)
                               << "), at most " << ahead << " connects waiting in a backlog of " << granted
                               << ": no refusal is reachable, and none is the peer's";
    if (::testing::Test::HasFailure())
        return;
    if (peer_gone) { // its end is read without reaping it: the Child still kills and reaps the same process
        siginfo_t ended{};
        int       waited = -1;
        do
            waited = ::waitid(P_PID, static_cast<id_t>(pid), &ended, WEXITED | WNOWAIT);
        while (waited != 0 && errno == EINTR);
        ASSERT_EQ(waited, 0) << "the peer's end could not be read (errno " << errno << ")";
        // Its write retried on a signal, a 1-byte write to a blocking pipe the parent reads fails for no load: a failure that
        // names the premise, never a skip a host decides.
        if (ended.si_code == CLD_EXITED && ended.si_status == could_not_tell)
            FAIL() << "the peer process could not tell an accept through its pipe (its write failed) and ended after " << accepted
                   << " accepts: the case's premise -- the peer's accepts told as they are made -- is not met";
        FAIL() << "the peer process ended (si_code " << ended.si_code << ", status " << ended.si_status << ") after " << accepted
               << " accepts: the case's premise, its accepts, is gone";
    }
    // The peer is a blocking accept loop with nothing else to do: 10 s without one accept is a stalled peer, a failure that
    // names the premise -- never a skip a loaded host decides.
    if (behind)
        FAIL() << "the cap held and no descriptor ran out, but the peer process accepted " << accepted << " of " << done
               << " connects in 10 s: the case's premise -- the peer's accepts kept ahead of the connects -- is not met";
    EXPECT_EQ(done, closes);
    EXPECT_EQ(max_closing, qb::io::async::detail::closing_sockets_cap())
        << "the peer never closes: the closes must have reached the cap, or the case proves nothing about it";
}

// At the descriptor limit, with closes pending against silent peers (each bounded at 20 s), a connect needs a
// descriptor: the thread's closing sockets give theirs, and the connect succeeds.
TEST_F(CloseAfterPeerPosix, AConnectAtTheDescriptorLimitTakesTheDescriptorsOfTheClosingSockets) {
    constexpr std::size_t            pending = 4;
    qb::io::tcp::listener            listener;
    std::vector<qb::io::tcp::socket> peers;
    ASSERT_NO_FATAL_FAILURE(make_pending_closes(listener, peers, pending, 20s));
    EXPECT_EQ(closing(), pending) << "the closes did not go to the loop";
    const auto port = listener.local_endpoint().port();

    Client fresh;
    int    connected = -1, error = 0;
    {
        const DescriptorLimit limit(static_cast<rlim_t>(highest_descriptor() + 1 + 8));
        ASSERT_TRUE(limit.set()) << "could not lower the descriptor limit";
        const Hogs hogs;
        ASSERT_EQ(hogs.error(), EMFILE) << "the descriptor table was not filled";
        connected = fresh.transport().connect_v4("127.0.0.1", port);
        error     = errno;
    }
    EXPECT_EQ(connected, qb::io::SocketStatus::Done)
        << "a connect at the descriptor limit failed (errno " << error << "): the closing sockets kept their descriptors";
    EXPECT_EQ(closing(), 0u) << "the closing sockets were not all closed for the connect";
}

// At the descriptor limit, with closes pending against silent peers (each bounded at 20 s), an async acceptor has a
// connection waiting in its backlog. Without a descriptor to accept it into it would retry on every pass until the
// closes' bound gave one back; the closing sockets give theirs at once.
TEST_F(CloseAfterPeerPosix, AnAcceptorAtTheDescriptorLimitTakesTheDescriptorsOfTheClosingSockets) {
    constexpr std::size_t            pending = 4;
    qb::io::tcp::listener            listener;
    std::vector<qb::io::tcp::socket> peers;
    ASSERT_NO_FATAL_FAILURE(make_pending_closes(listener, peers, pending, 20s));
    EXPECT_EQ(closing(), pending) << "the closes did not go to the loop";

    AcceptServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    server.start();
    const auto port = server.transport().local_endpoint().port();
    // A first connection, accepted while descriptors are free: the acceptor is one that has served already. It also
    // keeps UndefinedBehaviorSanitizer quiet below: its first check of a polymorphic type opens a pipe, which a process
    // at its descriptor limit cannot, and it then reports a valid object as one with an invalid vptr.
    qb::io::tcp::socket first;
    ASSERT_EQ(first.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return server.session_count() == 1u; })) << "the first connection was never accepted";
    qb::io::tcp::socket waiting; // connected by the system, in the acceptor's backlog: no loop pass has run since
    ASSERT_EQ(waiting.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);

    int                 passes         = 0;
    std::size_t         closing_after  = 99;
    bool                next_connected = false;
    qb::io::tcp::socket next; // where the system drops the refused connection: the one made after it
    {
        const DescriptorLimit limit(static_cast<rlim_t>(highest_descriptor() + 1 + 8));
        ASSERT_TRUE(limit.set()) << "could not lower the descriptor limit";
        const Hogs hogs;
        ASSERT_EQ(hogs.error(), EMFILE) << "the descriptor table was not filled";
        const auto deadline = steady::now() + 2s;
        // Until the acceptor has taken the connection -- or, where the system dropped it, has released its closing sockets.
        while (server.session_count() == 1u && (kRefusedConnectionStaysQueued || closing() != 0u) && steady::now() < deadline) {
            qb::io::async::run(EVRUN_NOWAIT);
            ++passes;
            std::this_thread::sleep_for(1ms);
        }
        closing_after = closing();
        if (!kRefusedConnectionStaysQueued) {
            // The descriptors the closing sockets gave back serve the next connection, still at the limit.
            next_connected       = next.connect_v4("127.0.0.1", port) == qb::io::SocketStatus::Done;
            const auto next_wait = steady::now() + 2s;
            while (next_connected && server.session_count() == 1u && steady::now() < next_wait) {
                qb::io::async::run(EVRUN_NOWAIT);
                std::this_thread::sleep_for(1ms);
            }
        }
    }
    EXPECT_EQ(closing_after, 0u) << "the closing sockets were not all closed for the accept";
    EXPECT_LE(passes, 10) << "the acceptor took " << passes << " loop passes to answer the shortage";
    if (kRefusedConnectionStaysQueued) {
        EXPECT_EQ(server.session_count(), 2u) << "the acceptor did not accept within 2 s at the descriptor limit (" << passes
                                              << " loop passes): it waits for the closes' bound";
    } else {
        EXPECT_NE(read_all(waiting, 2000ms, false).end, "open") << "the connection the system refused was not ended by it";
        EXPECT_TRUE(next_connected) << "no descriptor for the next connection: the closing sockets kept theirs";
        EXPECT_EQ(server.session_count(), 2u) << "the connection made after the refused one was not accepted at the descriptor limit";
    }
}

// The same for the blocking form, accept() with no argument: a connection waiting in the backlog of a plain listener is
// accepted at the descriptor limit once the thread's closing sockets have given their descriptors.
TEST_F(CloseAfterPeerPosix, ABlockingAcceptAtTheDescriptorLimitTakesTheDescriptorsOfTheClosingSockets) {
    constexpr std::size_t            pending = 4;
    qb::io::tcp::listener            listener;
    std::vector<qb::io::tcp::socket> peers;
    ASSERT_NO_FATAL_FAILURE(make_pending_closes(listener, peers, pending, 20s));
    EXPECT_EQ(closing(), pending) << "the closes did not go to the loop";

    qb::io::tcp::socket waiting; // connected by the system, in the listener's backlog
    ASSERT_EQ(waiting.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    qb::io::tcp::socket accepted, next, accepted_next;
    int                 error          = 0;
    std::size_t         closing_after  = 99;
    bool                next_connected = false;
    {
        const DescriptorLimit limit(static_cast<rlim_t>(highest_descriptor() + 1 + 8));
        ASSERT_TRUE(limit.set()) << "could not lower the descriptor limit";
        const Hogs hogs;
        ASSERT_EQ(hogs.error(), EMFILE) << "the descriptor table was not filled";
        accepted      = listener.accept();
        error         = errno;
        closing_after = closing();
        if (!kRefusedConnectionStaysQueued && !accepted.is_open()) {
            // The system dropped `waiting`: the accept reported the shortage, and the descriptors the closing sockets
            // gave back serve the next connection, still at the limit. (Made only once the first accept has
            // returned: an accept made again there would wait for this very connection.)
            next_connected = next.connect_v4("127.0.0.1", listener.local_endpoint().port()) == qb::io::SocketStatus::Done;
            if (next_connected)
                accepted_next = listener.accept();
        }
    }
    EXPECT_EQ(closing_after, 0u) << "the closing sockets were not all closed for the accept";
    if (kRefusedConnectionStaysQueued) {
        EXPECT_TRUE(accepted.is_open()) << "an accept at the descriptor limit failed (errno " << error
                                        << "): the closing sockets kept their descriptors";
    } else {
        EXPECT_FALSE(accepted.is_open()) << "this system kept the refused connection in the backlog: qb-io must accept it again here";
        EXPECT_TRUE(qb::io::async::detail::out_of_descriptors(error))
            << "the refused accept did not report the shortage (errno " << error << ")";
        EXPECT_NE(read_all(waiting, 2000ms, false).end, "open") << "the connection the system refused was not ended by it";
        EXPECT_TRUE(next_connected) << "no descriptor for the next connection: the closing sockets kept theirs";
        EXPECT_TRUE(accepted_next.is_open()) << "the connection made after the refused one was not accepted at the descriptor limit";
    }
}

// What "the system has no descriptor left" reads as: the process's limit and the system's, and nothing else.
static_assert(qb::io::async::detail::out_of_descriptors(EMFILE));
static_assert(qb::io::async::detail::out_of_descriptors(ENFILE));
static_assert(!qb::io::async::detail::out_of_descriptors(0));
static_assert(!qb::io::async::detail::out_of_descriptors(EAGAIN));
static_assert(!qb::io::async::detail::out_of_descriptors(ECONNABORTED));
static_assert(!qb::io::async::detail::out_of_descriptors(ENOMEM));

// The peer closes when it reads our EOF: the loop closes at once, not at the bound.
TEST_F(CloseAfterPeerPosix, AnAfUnixPeerThatClosesOnOurEofEndsTheClose) {
    const UnixPath        path("closes");
    qb::io::tcp::listener listener;
    qb::io::tcp::socket   peer;
    Client                client;
    client.set_linger(10s);
    ASSERT_NO_FATAL_FAILURE(connect_unix(client, listener, peer, path));
    const auto handle = client.transport().native_handle();

    client.publish(LAST);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return client.out().size() == 0u; })) << "our last bytes never left";
    client.disconnect();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return client.dispose_events == 1u; })) << "the teardown never ran";
    const Read got = read_all(peer, 1000ms);
    EXPECT_EQ(got.received, LAST);
    EXPECT_EQ(got.end, "EOF") << "error " << got.error;

    peer.close();
    const auto closed_at = steady::now();
    EXPECT_TRUE(qb::io::test::pump_until([&] { return !descriptor_open(handle); }, 5000ms))
        << "the peer closed: the descriptor must close at once, not at the bound or never";
    EXPECT_LT(ms_since(closed_at), 5000.);
    EXPECT_EQ(closing(), 0u);
}

// The peer's bytes are unread when we end, it writes again after our EOF, and only then reads: our last bytes, then EOF
// -- what it wrote is read and dropped, nothing is reset. The descriptor closes when the peer closes.
TEST_F(CloseAfterPeerPosix, AnAfUnixPeerWhoseBytesWeLeftUnreadReadsOurLastBytesThenEof) {
    const UnixPath        path("unread");
    qb::io::tcp::listener listener;
    qb::io::tcp::socket   peer;
    Client                client;
    ASSERT_NO_FATAL_FAILURE(connect_unix(client, listener, peer, path));
    const auto handle = client.transport().native_handle();

    client.publish(LAST);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return client.out().size() == 0u; })) << "our last bytes never left";
    const std::vector<char> unread(4096, 'u');
    ASSERT_EQ(peer.write(unread.data(), unread.size()), 4096); // no loop pass reads it: the disconnect is handled first
    client.disconnect();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return client.dispose_events == 1u; })) << "the teardown never ran";
    pump(100ms);
    EXPECT_EQ(peer.write("again", 5), 5) << "the peer's write after our EOF failed";
    pump(100ms);
    const Read got = read_all(peer, 1000ms);
    EXPECT_EQ(got.received, LAST) << "our last bytes were lost";
    EXPECT_EQ(got.end, "EOF") << "then a clean EOF, not a reset (error " << got.error << ")";

    peer.close();
    EXPECT_TRUE(qb::io::test::pump_until([&] { return !descriptor_open(handle); })) << "nothing may be left once the peer closed";
    EXPECT_EQ(closing(), 0u);
}

// A peer that neither closes nor writes: on(event::dispose&&) runs at once, and the loop closes the descriptor at
// linger().
TEST_F(CloseAfterPeerPosix, AnAfUnixPeerThatStaysSilentIsClosedAtTheLinger) {
    const UnixPath        path("silent");
    qb::io::tcp::listener listener;
    qb::io::tcp::socket   peer;
    Client                client;
    client.set_linger(300ms);
    ASSERT_NO_FATAL_FAILURE(connect_unix(client, listener, peer, path));
    const auto handle = client.transport().native_handle();

    client.disconnect();
    const auto start = steady::now();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return client.dispose_events == 1u; })) << "the teardown never ran";
    EXPECT_TRUE(descriptor_open(handle)) << "the descriptor closed before its peer did or its linger elapsed";
    double closed_ms = -1;
    while (closed_ms < 0 && ms_since(start) < 5000.) {
        qb::io::async::run(EVRUN_NOWAIT);
        if (!descriptor_open(handle))
            closed_ms = ms_since(start);
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_GE(closed_ms, 250.) << "the descriptor was never closed, or closed before its linger of 300 ms";
    EXPECT_LT(closed_ms, 3000.) << "the descriptor outlived its linger of 300 ms";
    EXPECT_EQ(closing(), 0u);
}
