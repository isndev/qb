/**
 * @file qb/tests/io/shared/socket_modes.h
 * @brief A system that refuses to make a socket non-blocking, for a case that asks and on its thread (Huly QB-1414).
 *
 * No system refuses it on demand: this binary's own `ioctl()` -- the import `__imp_ioctlsocket` on Windows -- does, and
 * gives every other call to the system's. Included by ONE source file of a binary linked with `${CMAKE_DL_LIBS}`.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#ifndef QB_IO_TEST_SOCKET_MODES_H
#define QB_IO_TEST_SOCKET_MODES_H

#include <cerrno>
#include <cstdarg>

#include <qb/io/system/sys__socket.h>

#if !defined(_WIN32)
#include <dlfcn.h>
#include <sys/ioctl.h>
#endif

namespace qb::io::test {

/// While one lives, the system refuses to make a socket of this thread non-blocking, with `refusal`.
struct modes_kept {
#if defined(_WIN32)
    static constexpr int refusal = WSAENOBUFS;
#else
    static constexpr int refusal = ENOBUFS;
#endif

    modes_kept() noexcept {
        kept  = true;
        asked = 0;
    }
    ~modes_kept() {
        kept = false;
    }
    modes_kept(modes_kept const &)            = delete;
    modes_kept &operator=(modes_kept const &) = delete;

    static inline thread_local bool kept  = false;
    static inline thread_local int  asked = 0; ///< How many calls were refused.

    /// Whether the call that sets `mode` is refused; it is counted then.
    template <typename Mode>
    static bool
    refuses(Mode const *mode) noexcept {
        if (!kept || *mode == 0)
            return false;
        ++asked;
        return true;
    }
};

/// The mode of one descriptor, whoever sets it: Winsock tells the mode of none.
struct followed_mode {
    static inline thread_local ::socket_type descriptor  = qb::io::invalid_socket;
    static inline thread_local bool          nonblocking = false;

    template <typename Socket>
    static void
    follow(Socket const &socket) noexcept {
        descriptor  = socket.native_handle();
        nonblocking = socket.test_nonblocking() == 1;
    }
    /// Whether a call on the descriptor could wait.
    [[nodiscard]] static bool
    could_wait() noexcept {
#if defined(_WIN32)
        return !nonblocking;
#else
        return qb::io::socket::test_nonblocking(descriptor) != 1;
#endif
    }
};

namespace socket_modes_seam {
#if defined(_WIN32)
inline int WSAAPI
set_mode(SOCKET const socket, long const command, u_long *const value) {
    static auto const windows =
        reinterpret_cast<decltype(&set_mode)>(reinterpret_cast<void (*)()>(::GetProcAddress(::GetModuleHandleW(L"ws2_32.dll"), "ioctlsocket")));
    const bool mode = command == static_cast<long>(FIONBIO);
    if (mode && modes_kept::refuses(value)) {
        ::WSASetLastError(modes_kept::refusal);
        return SOCKET_ERROR;
    }
    const bool nonblocking = mode && *value != 0;
    const int  answer      = windows(socket, command, value);
    if (mode && answer == 0 && socket == followed_mode::descriptor)
        followed_mode::nonblocking = nonblocking;
    return answer;
}
#elif defined(__linux__) && !defined(__GLIBC__)
using request_type = int;
#else
using request_type = unsigned long;
#endif
} // namespace socket_modes_seam

} // namespace qb::io::test

#if defined(_WIN32)
extern "C" {
extern decltype(&qb::io::test::socket_modes_seam::set_mode) const __imp_ioctlsocket;
decltype(&qb::io::test::socket_modes_seam::set_mode) const        __imp_ioctlsocket = &qb::io::test::socket_modes_seam::set_mode;
}
#else
extern "C" int
ioctl(int const descriptor, qb::io::test::socket_modes_seam::request_type const request,
      ...) noexcept(noexcept(::ioctl(0, qb::io::test::socket_modes_seam::request_type{0}))) {
    using qb::io::test::socket_modes_seam::request_type;
    static auto const systems = reinterpret_cast<int (*)(int, request_type, ...)>(::dlsym(RTLD_NEXT, "ioctl"));
    va_list           rest;
    va_start(rest, request);
    void *const value = va_arg(rest, void *);
    va_end(rest);
    if (request == static_cast<request_type>(FIONBIO) && qb::io::test::modes_kept::refuses(static_cast<int const *>(value))) {
        errno = qb::io::test::modes_kept::refusal;
        return -1;
    }
    return systems(descriptor, request, value);
}
#endif

#endif // QB_IO_TEST_SOCKET_MODES_H
