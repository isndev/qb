/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/close_after_peer_support.h
 * @brief What the tests of a connection THIS side ends share (Huly QB-1270): a standalone client that records what
 *        its two teardown hooks saw, a loopback pair, and the observations -- is a descriptor still open, how many
 *        sockets the loop is closing after their peer, what a peer reads and how its stream ends -- and the census
 *        of the process's descriptors every fixture of these files ends its cases with (`DescriptorCensus`).
 *
 * A qb-io object that ends its own connection gives its descriptor to its thread's loop, which closes it after the
 * peer (`qb::io::async::detail::close_after_peer`). What a test can observe of that is on the wire -- what the peer
 * reads, and whether its stream ends with EOF or a reset -- and in the process: `closing_sockets()`, and whether a
 * descriptor number still names a socket. Everything here runs on the test's own thread, which is also the loop's.
 */

#ifndef QB_IO_TEST_CLOSE_AFTER_PEER_SUPPORT_H
#define QB_IO_TEST_CLOSE_AFTER_PEER_SUPPORT_H

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/lingering_close.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

// The census looks at EVERY descriptor of the process, other threads' among them: that is its subject, and a look that
// finds one closed, or naming another file, is an answer, never a use of it. ThreadSanitizer keeps a clock per
// descriptor and reports such a look as a data race with the other thread's close() -- fstat() against close(), nothing
// ordering them: the report the lane would give for the very transient the census exists to tell apart. Under it the
// census's looks are not recorded (`look_at()` brackets them with the runtime's own annotations), so that the lane
// reports the program's races and none of the census's (Huly QB-1283). gcc defines __SANITIZE_THREAD__;
// clang answers __has_feature.
#if defined(__SANITIZE_THREAD__)
#define QB_TEST_CENSUS_UNDER_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define QB_TEST_CENSUS_UNDER_TSAN 1
#endif
#endif
#if defined(QB_TEST_CENSUS_UNDER_TSAN)
extern "C" {
void AnnotateIgnoreReadsBegin(const char *file, int line);
void AnnotateIgnoreReadsEnd(const char *file, int line);
}
#endif

namespace qb::io::test::close_after_peer {

/// What an object says last: 17 octets, the size of an HTTP/2 GOAWAY without debug data.
inline constexpr std::string_view LAST = "LAST-BYTES-GOAWAY";

using steady = std::chrono::steady_clock;

/// The bound of a wait for what must come: one only a hang reaches.
inline constexpr std::chrono::milliseconds kHangBound{30000};

/// The passes a wait still runs once its bound has elapsed, and the least a quiet window runs, whatever the clock says:
/// a thread its host stopped for all of that time has run none in it.
inline constexpr int kPassesAtLeast = 20;

inline double
ms_since(steady::time_point since) {
    return std::chrono::duration<double, std::milli>(steady::now() - since).count();
}

/// Whether `s` still names an open socket of this process.
inline bool
descriptor_open(::socket_type s) {
    int       type = 0;
    socklen_t len  = sizeof(type);
    return ::getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char *>(&type), &len) == 0;
}

/// The sockets this thread's loop is closing after their peer.
inline std::size_t
closing() {
    return qb::io::async::detail::closing_sockets();
}

/// The numbers of the descriptors this process has open, ascending: ONE scan of `/dev/fd`, the scan's own descriptor
/// left out. No value where the process cannot tell -- Windows, or a `/dev/fd` that does not open.
inline std::optional<std::vector<int>>
scan_descriptors() {
    std::optional<std::vector<int>> numbers;
#if !defined(_WIN32)
    DIR *dir = ::opendir("/dev/fd");
    if (!dir)
        return numbers;
    numbers.emplace();
    const int own = ::dirfd(dir);
    while (const dirent *entry = ::readdir(dir)) {
        char      *end = nullptr;
        const long fd  = std::strtol(entry->d_name, &end, 10);
        if (end != entry->d_name && *end == '\0' && fd != own)
            numbers->push_back(static_cast<int>(fd));
    }
    ::closedir(dir);
    std::sort(numbers->begin(), numbers->end());
#endif
    return numbers;
}

/**
 * @brief A descriptor as the census saw it: whether it was open then, which FILE it named, and what to call it in a
 *        failure.
 * @details The file is what `fstat()` reports of it -- the device, the inode and the type -- and, on Linux, the kind of
 *          an anonymous inode: the system hands a freed number out again at once, and the same number naming another
 *          file is another descriptor. It is an identity of the FILE, as fine as the system makes it, and never of the
 *          descriptor:
 *            - Linux (measured on 6.6): a file, a device, a pipe and a socket have an inode each -- two
 *              pipes, two sockets differ; the two ends of one pipe, and two descriptors of one file (`/dev/null`
 *              opened twice), share theirs --; an epoll set, an eventfd and a timerfd all report ONE anonymous inode
 *              and no type, and are told apart by the kind `/proc/self/fd` names for it (`anon_inode:[eventpoll]`,
 *              `anon_inode:[eventfd]`, `anon_inode:[timerfd]`), read when the type is none: an epoll set made again at
 *              its number as an eventfd is another descriptor, one made again as an epoll set is not (an io_uring
 *              ring has an inode of its own);
 *            - macOS (measured by a probe on qb's macOS CI runner): a TCP socket, a UDP socket and a
 *              kqueue report device 0 and inode 0 -- a socket by its type, a kqueue as a FIFO of mode 10000 --, so a
 *              TCP socket, a UDP socket or a kqueue made again at its number reads as the one that was there, and so
 *              does `/dev/null` opened again there (it is the same file); a unix-domain socket and a pipe end have an
 *              inode each (a unix socket on device 2^64-1; the two ends of a pipe differ), a pipe end made again
 *              reading as another file.
 *          What it cannot tell apart it calls the same -- "nothing changed", never a failure --, and it is never
 *          weaker than the count of descriptors it replaced, which told no two apart. A descriptor made again at its
 *          number that it does tell apart -- a pipe, a socket on Linux, an anonymous inode of another kind -- is one
 *          gone and one opened: the one gone judged as closed under the case when it was the process's own
 *          (`ProcessDescriptors`), the one opened as left open when it stays.
 */
struct Descriptor {
    int           fd     = -1;
    bool          open   = false;
    std::uint64_t device = 0;
    std::uint64_t inode  = 0;
    unsigned      type   = 0;
    std::string   kind; ///< Linux: what `/proc/self/fd` names a descriptor of no type -- an anonymous inode's kind.
    std::string   text;

    [[nodiscard]] bool
    same_file_as(Descriptor const &other) const noexcept {
        return open && other.open && device == other.device && inode == other.inode && type == other.type && kind == other.kind;
    }
};

/**
 * @brief Descriptor `fd` now: which file it names and, with `described`, what to call it -- a socket by its type,
 *        whether it listens and its two ends, with their ports; anything else by its type and, where the system tells
 *        it, its path (on macOS, where it tells none, its inode); every one with the mode `fstat()` reports, in octal.
 * @details The mode is printed always: on macOS `fstat()` reports a kqueue as a FIFO (XNU's `kqueue_stat()` sets
 *          `S_IFIFO`), which the type alone reads as a pipe; on Linux an epoll set and an eventfd have no file type at
 *          all. A socket without a peer says why `getpeername()` refused: not connected (never, a listener, or a
 *          connection that ended), or shut down -- XNU answers EINVAL for a socket shut down both ways, the state of
 *          one closed after its peer, which read as a listener.
 */
inline Descriptor
look_at(int fd, bool described = true) {
    Descriptor seen;
    seen.fd   = fd;
    seen.text = "fd " + std::to_string(fd);
#if !defined(_WIN32)
#if defined(QB_TEST_CENSUS_UNDER_TSAN)
    struct Unrecorded { // a look is no use of the descriptor: see the top of this file
        Unrecorded() noexcept {
            AnnotateIgnoreReadsBegin(__FILE__, __LINE__);
        }
        ~Unrecorded() {
            AnnotateIgnoreReadsEnd(__FILE__, __LINE__);
        }
    } const unrecorded;
#endif
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
        seen.text += " (closed as it was looked at)";
        return seen;
    }
    seen.open   = true;
    seen.device = static_cast<std::uint64_t>(st.st_dev);
    seen.inode  = static_cast<std::uint64_t>(st.st_ino);
    seen.type   = static_cast<unsigned>(st.st_mode & S_IFMT);
#if defined(__linux__)
    if (seen.type == 0) { // an anonymous inode, one for every epoll set, eventfd and timerfd: its kind tells them apart
        char proc_entry[64], kind[256] = {};
        std::snprintf(proc_entry, sizeof proc_entry, "/proc/self/fd/%d", fd);
        const auto n   = ::readlink(proc_entry, kind, sizeof kind - 1);
        const int  why = n < 0 ? errno : 0;
        // `/proc/self/fd` names every open one: this one closed between the two reads when the readlink
        // answers ENOENT, procfs's own answer for a number that is not open -- the descriptor fstat() saw is gone, even
        // if another thread's open takes its number the next instant. Any other failure says nothing of
        // it: fcntl() asks the number again, and EBADF is the same answer, a number not open; its
        // success says only that the number is open -- this descriptor, or one made at its number since, which no
        // read here tells apart: open, its kind unread, said in its text.
        if ((n < 0 && why == ENOENT) || (n <= 0 && why != ENOENT && ::fcntl(fd, F_GETFD) == -1 && errno == EBADF)) {
            seen.open = false;
            seen.text += " (closed as it was looked at)";
            return seen;
        }
        if (n > 0)
            seen.kind.assign(kind, static_cast<std::size_t>(n));
        else // open, its entry unreadable -- an LSM's denial, ENOMEM: a kind of its own, said in its text
            seen.kind = "its kind unread: readlink " + (why ? "errno " + std::to_string(why) : std::string("read nothing"));
    }
#endif
    if (!described)
        return seen;
    char mode[24];
    std::snprintf(mode, sizeof mode, ", mode %o", static_cast<unsigned>(st.st_mode));
    const auto name_of = [](sockaddr_storage const &a, socklen_t len) -> std::string {
        char text[INET6_ADDRSTRLEN] = {};
        if (len == 0)
            return "unnamed";
        if (a.ss_family == AF_INET) {
            auto const &in = reinterpret_cast<sockaddr_in const &>(a);
            ::inet_ntop(AF_INET, &in.sin_addr, text, sizeof text);
            return std::string(text) + ':' + std::to_string(ntohs(in.sin_port));
        }
        if (a.ss_family == AF_INET6) {
            auto const &in6 = reinterpret_cast<sockaddr_in6 const &>(a);
            ::inet_ntop(AF_INET6, &in6.sin6_addr, text, sizeof text);
            return '[' + std::string(text) + "]:" + std::to_string(ntohs(in6.sin6_port));
        }
        if (a.ss_family == AF_UNIX)
            return "unix:" + std::string(reinterpret_cast<sockaddr_un const &>(a).sun_path);
        return "family " + std::to_string(a.ss_family);
    };
    const auto refusal = [](int error) -> std::string {
        if (error == ENOTCONN)
            return "not connected (ENOTCONN)";
        if (error == EINVAL)
            return "shut down (EINVAL)";
        return "errno " + std::to_string(error);
    };
    if (S_ISSOCK(st.st_mode)) {
        sockaddr_storage local{}, peer{};
        socklen_t        local_len = sizeof local, peer_len = sizeof peer;
        int              type = 0, listening = 0;
        socklen_t        type_len = sizeof type, listening_len = sizeof listening;
        ::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_len);
        if (::getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &listening_len) != 0)
            listening = 0;
        const std::string local_name =
            ::getsockname(fd, reinterpret_cast<sockaddr *>(&local), &local_len) == 0 ? name_of(local, local_len) : "no name: " + refusal(errno);
        const std::string peer_name =
            ::getpeername(fd, reinterpret_cast<sockaddr *>(&peer), &peer_len) == 0 ? name_of(peer, peer_len) : "no peer: " + refusal(errno);
        seen.text += std::string(" (socket") + mode + ", "
                     + (type == SOCK_STREAM  ? "stream"
                        : type == SOCK_DGRAM ? "datagram"
                                             : "type " + std::to_string(type))
                     + (listening ? ", listening, " : ", ") + local_name + " -> " + peer_name + ')';
        return seen;
    }
    seen.text += std::string(" (")
                 + (S_ISREG(st.st_mode)    ? "file"
                    : S_ISDIR(st.st_mode)  ? "directory"
                    : S_ISCHR(st.st_mode)  ? "character device"
                    : S_ISBLK(st.st_mode)  ? "block device"
                    : S_ISFIFO(st.st_mode) ? "pipe"
                                           : "no file type")
                 + mode;
#if defined(__APPLE__)
    char path[PATH_MAX] = {};
    if (::fcntl(fd, F_GETPATH, path) == 0 && path[0] != '\0')
        seen.text += std::string(", ") + path;
    else // named by no path (a pipe end): its inode, as Linux names a pipe `pipe:[inode]`
        seen.text += ", inode " + std::to_string(seen.inode);
#else
    if (!seen.kind.empty()) {
        seen.text += ", " + seen.kind;
    } else {
        char proc_entry[64], target[4096] = {};
        std::snprintf(proc_entry, sizeof proc_entry, "/proc/self/fd/%d", fd);
        const auto n = ::readlink(proc_entry, target, sizeof target - 1);
        if (n > 0)
            seen.text += ", " + std::string(target, static_cast<std::size_t>(n));
    }
#endif
    seen.text += ')';
#else
    (void) described;
#endif
    return seen;
}

/**
 * @brief THE PROCESS'S OWN descriptors, as far as a census can tell: those every census of the process has seen.
 * @details The list is made by the process's FIRST census start -- what its scan saw, and still saw, the same file,
 *          through a settle window: looked at again 1 ms later and twice as long each time, 255 ms in all, paid once
 *          per process, so that another thread's descriptor caught open by that scan is not taken for the process's
 *          own (the window the end of a census gives one before calling it left open). Every census since, at its
 *          start and at its end, keeps of it only what it saw, the same file -- what a start drops went between two
 *          censuses, and that census's note says it. One of them gone at a case's end was
 *          closed under the case: a failure (`DescriptorCensus`). What the list cannot hold is a descriptor opened
 *          after that first census -- a library's, kept from an earlier case on: closed under a later case, it is
 *          noted and judged by no one.
 */
struct ProcessDescriptors {
    bool                    taken = false; ///< A first census start made the list.
    std::vector<Descriptor> own;           ///< Ascending.

    /// Keeps of the list what `still(descriptor)` says a census saw, the same file.
    template <typename Still>
    void
    keep(Still &&still) {
        std::erase_if(own, [&still](Descriptor const &descriptor) { return !still(descriptor); });
    }

    /// Whether `seen`, a descriptor as a census's start saw it, is one of the list.
    [[nodiscard]] bool
    holds(Descriptor const &seen) const noexcept {
        const auto at =
            std::lower_bound(own.begin(), own.end(), seen.fd, [](Descriptor const &descriptor, int number) { return descriptor.fd < number; });
        return at != own.end() && at->fd == seen.fd && at->same_file_as(seen);
    }
};

/// The list of this process -- of this test binary: an inline variable --, which every fixture's census judges against.
inline ProcessDescriptors process_descriptors;

/**
 * @brief The descriptor census of a case: what the process had open at its start, and at its end what the case left
 *        open -- and what it closed that was not its own.
 * @details A descriptor more at the end has three causes, and the census tells them apart as far as a process can:
 *            - the case's own -- a socket it opened and never closed, or that the loop was to close after its peer:
 *              the failure this census is for;
 *            - a library's, opened once for the process and kept: it stays, so it fails too, charged to whichever
 *              case first made the library open it (the cases run shuffled) -- named, it says whose it is;
 *            - ANOTHER THREAD's, open for an instant: the log writer formats the process's first line on its own
 *              thread, and a C library may open and close a file there -- macOS's `strftime()` opened
 *              `/etc/localtime` and `/var/db/timezone/zoneinfo/posixrules` on another thread than the main one, once a
 *              process, seen by an `open()` interposer in qb's macOS CI in each of the 18 processes of 20 whose lines
 *              the CI step printed, and in none of 20 once nanolog stopped calling it: three reds of the
 *              CI, each at the first case that logged. Not the case's, and never a failure.
 *          So each moment is ONE scan -- a count from one scan and the numbers from the next disagreed whenever a
 *          descriptor closed between the two, and the failure named nothing -- and a descriptor is looked at as it is
 *          first seen, at the start too: one gone by the end still has its name. A descriptor more at the end is
 *          looked at again, 1 ms later and twice as long each time, for a quarter of a second: one that closed
 *          meanwhile was another thread's, said in a line; one that stays is left open, and fails.
 *          A descriptor open at the start and closed at the end is no descriptor left open. It is one of two things,
 *          and the process's own descriptors tell them apart (`ProcessDescriptors`): one that every
 *          census of the process saw since its first was CLOSED UNDER THE CASE -- a close of a wrong number, 0 from
 *          an empty handle; a teardown that closes the loop's wake or backend descriptor, or the log's file -- and
 *          fails, named; one that only later censuses saw may be another thread's, caught open by a start's scan --
 *          said in the line, with its name, and judged by no one. The cost is the first start's settle window, 255 ms
 *          once per process; what the rule cannot see is a descriptor opened after the process's first census and
 *          closed under a later case: noted, not judged. One of the process's own gone BETWEEN two censuses -- a plain
 *          test of the binary, a fixture member's destructor after the end, a case that failed first -- is said by the
 *          next census's note, and judged by no one.
 *          A number is not a descriptor: the same number naming another file at the end (`Descriptor::same_file_as`)
 *          is one gone and one opened -- a descriptor another thread closed frees the lowest number, which the case's
 *          next socket takes.
 */
class DescriptorCensus {
public:
    struct Verdict {
        std::string left;   ///< What the case left open: a line per descriptor, for a failure.
        std::string closed; ///< What it closed of the process's own: a line per descriptor, for a failure.
        std::string note;   ///< What was another thread's, closed since the start and not judged, or gone between two
                            ///< censuses: one line.
    };

    DescriptorCensus() = default;

    /// A census that judges against a list of its own: the cases of the census itself (close-after-peer-posix.cpp),
    /// for which a first census of "the process" must be one they make.
    explicit DescriptorCensus(ProcessDescriptors &process) noexcept
        : _process(&process) {}

    /// The start: one scan, every descriptor looked at -- and the process's own kept to what this scan saw, or, at
    /// the process's first census, made from it through the settle window.
    void
    start() {
        _at_start.clear();
        _gone_before.clear();
        _said.clear();
        _gone_before_said  = false;
        const auto numbers = scan_descriptors();
        _known             = numbers.has_value();
        if (!_known)
            return;
        for (const int fd : *numbers)
            if (Descriptor seen = look_at(fd); seen.open) // one closed between the scan and the look: not open here
                _at_start.push_back(std::move(seen));
        if (_process->taken) {
            // one of the list this scan no longer shows, the same file, went where no census looked: said by end()'s
            // note, judged by no one
            _process->keep([this](Descriptor const &own) {
                const Descriptor *const seen = at_start(own.fd);
                if (seen && seen->same_file_as(own))
                    return true;
                _gone_before += "; " + own.text;
                return false;
            });
            return;
        }
        _process->own = _at_start;
        for (int pause_ms = 1; pause_ms <= 128; pause_ms *= 2) {
            std::this_thread::sleep_for(std::chrono::milliseconds(pause_ms));
            _process->keep([](Descriptor const &own) { return look_at(own.fd, false).same_file_as(own); });
        }
        _process->taken = true;
    }

    /// The end: one scan, and what it shows more than the start looked at again before it is called left open. Ended
    /// twice -- a case that ends its fixture's census, and the TearDown that ends it again --, a census says each of
    /// its notes, and judges each descriptor the start saw gone, once: a later end judges what is left open, and says
    /// only what no end of it said (Huly QB-1283).
    /// @param longest_pause_ms The last of the pauses, each twice the one before, after which a descriptor still open is
    ///        called left open: 255 ms in all by default, for a case that leaves one on purpose.
    [[nodiscard]] Verdict
    end(const int longest_pause_ms = 128) const {
        Verdict verdict;
        if (!_known)
            return verdict;
        const auto numbers = scan_descriptors();
        if (!numbers) {
            verdict.left = " /dev/fd, read at the case's start, no longer opens: " + std::string(std::strerror(errno));
            return verdict;
        }
        std::vector<Descriptor> opened;
        std::string             gone, closed, transient;
        // a descriptor of the start's list the end no longer shows, the same file: the process's own, or not -- and
        // nothing, when an earlier end of this census told it (it was judged there, or said)
        const auto went = [&](Descriptor const &before) {
            if (std::find(_said.begin(), _said.end(), before.fd) != _said.end())
                return;
            _said.push_back(before.fd);
            if (_process->holds(before))
                closed += "\n  closed under the case: " + before.text + ", open at every census of this process since its first";
            else
                gone += "; " + before.text;
        };
        for (const int fd : *numbers) {
            const Descriptor *const before = at_start(fd);
            if (before && look_at(fd, false).same_file_as(*before))
                continue; // the descriptor the start saw
            if (before)
                went(*before); // its number names another file now, or none
            Descriptor seen = look_at(fd);
            if (seen.open)
                opened.push_back(std::move(seen));
            else if (!before)
                transient += "; " + seen.text; // in the scan, closed before the look
        }
        for (Descriptor const &before : _at_start)
            if (!std::binary_search(numbers->begin(), numbers->end(), before.fd))
                went(before);
        // judged once: the process's own are, from here on, what this census saw of them
        _process->keep([&numbers](Descriptor const &own) {
            return std::binary_search(numbers->begin(), numbers->end(), own.fd) && look_at(own.fd, false).same_file_as(own);
        });
        verdict.closed = std::move(closed);
        int waited_ms  = 0;
        for (int pause_ms = 1; !opened.empty() && pause_ms <= longest_pause_ms; pause_ms *= 2) {
            std::this_thread::sleep_for(std::chrono::milliseconds(pause_ms));
            waited_ms += pause_ms;
            for (auto it = opened.begin(); it != opened.end();) {
                if (look_at(it->fd, false).same_file_as(*it)) {
                    ++it;
                    continue;
                }
                transient += "; " + it->text + ", closed within " + std::to_string(waited_ms) + " ms";
                it = opened.erase(it);
            }
        }
        if (!opened.empty()) {
            verdict.left = ' ' + std::to_string(numbers->size()) + " open, " + std::to_string(_at_start.size()) + " at its start";
            for (Descriptor const &seen : opened)
                verdict.left += "\n  opened: " + seen.text + ", still open " + std::to_string(waited_ms) + " ms later";
            if (!gone.empty())
                verdict.left += "\n  gone: " + gone.substr(2);
        }
        const auto add_note = [&verdict](std::string const &line) {
            verdict.note += (verdict.note.empty() ? "" : " -- ") + line;
        };
        if (!_gone_before.empty() && !_gone_before_said)
            add_note("gone between two censuses, one of the process's own closed where no census looked -- a plain test, a"
                     " destructor after a case's end, a case that failed before its own: "
                     + _gone_before.substr(2));
        _gone_before_said = true;
        if (!transient.empty())
            add_note("open as the case ended and closed since, another thread's and not the case's: " + transient.substr(2));
        if (opened.empty() && !gone.empty())
            add_note("open at the case's start and closed since, another thread's caught open by that scan or one opened after"
                     " the process's first census and closed under the case: "
                     + gone.substr(2));
        return verdict;
    }

private:
    [[nodiscard]] const Descriptor *
    at_start(int fd) const {
        const auto at =
            std::lower_bound(_at_start.begin(), _at_start.end(), fd, [](Descriptor const &seen, int number) { return seen.fd < number; });
        return at != _at_start.end() && at->fd == fd ? &*at : nullptr;
    }

    bool                     _known = false;
    std::vector<Descriptor>  _at_start;                       // ascending
    std::string              _gone_before;                    // the process's own this start no longer saw: "; " each
    ProcessDescriptors      *_process = &process_descriptors; // what the end judges a descriptor gone against
    mutable std::vector<int> _said;                           // the start's descriptors an end told gone or closed
    mutable bool             _gone_before_said = false;       // an end said `_gone_before`
};

/// The census's verdict as expectations of the running test: a failure that names every descriptor left open, one that
/// names every descriptor of the process closed under the case, and for what was another thread's -- or closed and not
/// judged -- a line on the output, and in the test's properties, that fails nothing. qb's CI counts those lines after
/// each run of the suite (a passing test's output is in CTest's log alone). Another thread's descriptor has eight seconds
/// to close, looked at as they pass: a host may stop the thread that holds it.
inline void
expect_no_descriptor_left(DescriptorCensus const &census, const char *what = "the case left a descriptor open") {
    const DescriptorCensus::Verdict verdict = census.end(4096);
    if (!verdict.note.empty()) {
        std::cout << "[   NOTE   ] the descriptor census: " << verdict.note << std::endl;
        ::testing::Test::RecordProperty("descriptor_census", verdict.note);
    }
    EXPECT_TRUE(verdict.left.empty()) << what << ':' << verdict.left;
    EXPECT_TRUE(verdict.closed.empty()) << "the case closed a descriptor that is not its own:" << verdict.closed;
}

/// Runs the loop without blocking for `how_long`, a millisecond between passes -- and `kPassesAtLeast` passes at least:
/// every caller is a window, "let it happen" or "what must not happen did not", and a window in which no pass ran
/// proves nothing either way. A host that stalled past `how_long` before the first look at the clock ran none
/// (Huly QB-1283).
inline void
pump(std::chrono::milliseconds how_long) {
    const auto until = steady::now() + how_long;
    for (int pass = 0; pass < kPassesAtLeast || steady::now() < until; ++pass) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

/// How many events the loop dispatches in `passes` passes that do not block.
inline std::size_t
events_in(int passes) {
    std::size_t events = 0;
    for (int i = 0; i < passes; ++i) {
        qb::io::async::run(EVRUN_NOWAIT);
        events += qb::io::async::listener::current.nb_invoked_event();
    }
    return events;
}

/// What a peer read: the octets, then how the stream ended within the budget.
struct Read {
    std::string received;
    std::string end   = "open"; ///< "EOF", "reset", or "open" (nothing more within the budget)
    int         error = 0;
};

/**
 * @brief What `peer` reads within `budget`: up to a clean EOF, a reset or the budget -- and `kPassesAtLeast` looks more.
 *        A budget is named for a stream that stays open alone: an end that must come is given `kHangBound`.
 * @param pump_loop Whether the loop runs between the reads. False for a case whose point is that NO loop pass runs.
 */
inline Read
read_all(qb::io::tcp::socket &peer, std::chrono::milliseconds budget = kHangBound, bool pump_loop = true) {
    peer.set_nonblocking(true);
    Read                   out;
    const auto             deadline = steady::now() + budget;
    std::array<char, 4096> buffer{};
    for (int late = 0; late <= kPassesAtLeast;) {
        if (steady::now() >= deadline)
            ++late;
        if (pump_loop)
            qb::io::async::run(EVRUN_NOWAIT);
        const int n = peer.read(buffer.data(), buffer.size());
        if (n > 0) {
            out.received.append(buffer.data(), static_cast<std::size_t>(n));
            continue;
        }
        // tcp::socket::read() reports the peer's clean close as -1 with the error cleared.
        const int error = qb::io::socket::get_last_errno();
        if (error == 0) {
            out.end = "EOF";
            return out;
        }
        if (!qb::io::socket::not_recv_error(error)) {
            out.end   = "reset";
            out.error = error;
            return out;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return out;
}

/// The backend the loop of this thread runs on ("epoll", "iouring", "poll", "select", "kqueue", ...).
inline std::string
backend_name() {
    return qb::io::async::listener::backend_name(qb::io::async::listener::current.backend());
}

/**
 * @brief When `QB_EV_BACKEND` pins a backend, the loop must be running on it: a run "under io_uring" that fell back
 *        to epoll would prove nothing about io_uring. Called by the fixtures; a no-op when the variable is unset.
 */
inline void
expect_the_backend_asked_for() {
    char const *asked = std::getenv("QB_EV_BACKEND");
    if (!asked || !*asked || std::string_view{asked} == "auto")
        return;
    std::string want{asked};
    if (want == "io_uring") // the alias the listener accepts; backend_name() spells it "iouring"
        want = "iouring";
    EXPECT_EQ(backend_name(), want) << "QB_EV_BACKEND=" << asked << " did not come up: this run is not a witness of it";
}

/**
 * @brief A standalone TCP client -- no server: the shape of every client that owns its connection -- that records
 *        what its two teardown hooks saw, IN the hooks: after the pump a closing socket that lived one pass is gone.
 */
class Client : public qb::io::use<Client>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<Client>;

    std::size_t disconnected_events = 0;
    std::size_t dispose_events      = 0;
    std::size_t messages            = 0;
    int         reason              = 0;

    // In on(event::disconnected&&): the transport as the connection left it.
    ::socket_type handle_at_disconnected  = qb::io::invalid_socket;
    bool          open_in_disconnected    = false;
    unsigned      peer_port_at_disconnect = 0;
    // In on(event::dispose&&): after the transport was ended.
    bool        transport_open_in_dispose  = true;
    bool        descriptor_open_in_dispose = true;
    unsigned    peer_port_in_dispose       = 0;
    std::size_t closing_in_dispose         = 99;

    std::function<void()> disconnected_hook; ///< Runs at the end of on(event::disconnected&&).
    std::function<void()> dispose_hook;      ///< Runs at the start of on(event::dispose&&).

    void
    on(Protocol::message &&) {
        ++messages;
    }

    void
    on(qb::io::async::event::disconnected &&event) {
        ++disconnected_events;
        reason                  = event.reason;
        handle_at_disconnected  = this->transport().native_handle();
        open_in_disconnected    = this->transport().is_open();
        peer_port_at_disconnect = this->transport().peer_endpoint().port();
        if (disconnected_hook)
            disconnected_hook();
    }

    void
    on(qb::io::async::event::dispose &&) {
        if (dispose_hook)
            dispose_hook();
        transport_open_in_dispose  = this->transport().is_open();
        descriptor_open_in_dispose = handle_at_disconnected != qb::io::invalid_socket && descriptor_open(handle_at_disconnected);
        peer_port_in_dispose       = this->transport().peer_endpoint().port();
        closing_in_dispose         = closing();
        ++dispose_events;
    }

    /// The reconnecting clients' shape (qbm-http's HTTP/2 client, qbm-redis, qbm-pgsql): clear what the previous
    /// connection left, install the next transport, start.
    void
    reconnect_over(qb::io::tcp::socket &&next) {
        this->reset_for_reconnect();
        this->template switch_protocol<Protocol>(*this);
        this->transport() = std::move(next);
        this->start();
    }

    /// The modules' teardown (qbm-redis, qbm-pgsql): it completes in the call when no dispatch is on the stack.
    void
    drop_now() {
        this->disconnect_now();
    }
};

/// A listener on a port the system chose, and the socket it accepted.
struct Pair {
    qb::io::tcp::listener listener;
    qb::io::tcp::socket   peer;
    std::uint16_t         port = 0;
};

inline void
listen_on(Pair &pair) {
    ASSERT_EQ(pair.listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    pair.port = pair.listener.local_endpoint().port();
    ASSERT_NE(pair.port, 0u);
}

/// `client` connected to `pair.peer` over loopback, and started; the peer holds about `peer_holds` octets unread, or what
/// the system gives it.
inline void
connect_pair(Client &client, Pair &pair, int const peer_holds = 0) {
    ASSERT_NO_FATAL_FAILURE(listen_on(pair));
    if (peer_holds > 0) {
        ASSERT_EQ(pair.listener.set_optval(SOL_SOCKET, SO_RCVBUF, peer_holds), 0); // inherited at accept
    }
    ASSERT_EQ(client.transport().connect_v4("127.0.0.1", pair.port), qb::io::SocketStatus::Done);
    ASSERT_EQ(pair.listener.accept(pair.peer), qb::io::SocketStatus::Done);
    client.start();
}

/// Runs the loop until `pred()` or the budget -- and `kPassesAtLeast` passes more, each looked at, before it is given up.
template <typename Pred>
[[nodiscard]] inline bool
pump_while_not(Pred &&pred, std::chrono::milliseconds budget = kHangBound) {
    const auto deadline = steady::now() + budget;
    for (int late = 0; !pred();) {
        if (steady::now() >= deadline && ++late > kPassesAtLeast)
            return false;
        qb::io::async::run(EVRUN_NOWAIT);
        if (pred())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

/// Runs the loop until `client` has been disposed (both hooks ran: they run in the same `dispose()`).
[[nodiscard]] inline bool
pump_until_disposed(Client const &client) {
    return pump_while_not([&client] { return client.dispose_events != 0u; });
}

/**
 * @brief The fixture of every case: a loop that starts clean and must end with nothing left -- no socket the loop is
 *        still closing once it is cleared, and, where the process can count them, no descriptor.
 * @details The descriptor census starts AFTER the loop's first use: the first loop of a process opens descriptors
 *          it keeps (the backend's own, the wake's), so a census started before would read them as left open by
 *          whichever case ran first -- the order dependence the first witness of the hundred closes had.
 */
class CleanLoop : public ::testing::Test {
protected:
    DescriptorCensus census; // what the process had open at the case's start, and what it tells apart at its end

    void
    SetUp() override {
        (void) qb::io::async::listener::current.loop(); // built on first use (Huly QB-1246): asked for before the count
        qb::io::async::run(EVRUN_NOWAIT);               // the loop's own descriptors exist from here on
        expect_the_backend_asked_for();
#if !defined(_WIN32)
        // The C library reads the local time zone once, from whichever thread asks first, and closes the file: the
        // logger's writer asks at the first line it formats, which a case's handler may log -- that descriptor, open
        // while TearDown counted, failed 41 fresh processes in 600 (Huly QB-1284). Read here, before the count.
        ::tzset();
#endif
        census.start();
    }

    void
    TearDown() override {
        qb::io::async::listener::current.clear();
        EXPECT_EQ(closing(), 0u) << "a cleared loop still holds a closing socket";
        if (!::testing::Test::HasFailure())
            expect_no_descriptor_left(census);
    }
};

} // namespace qb::io::test::close_after_peer

#endif // QB_IO_TEST_CLOSE_AFTER_PEER_SUPPORT_H
