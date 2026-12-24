/**
 * @file shared/wrapped_tls_socket.h
 * @brief A transport's socket of a program's own that holds qb's TLS socket as a member: what one has to have.
 *
 * It is not qb's TLS socket and none of its bases is: qb serves it as it serves a plain one. `wrapped_tls_socket` says
 * that it is a TLS one, and nothing of what TLS recorded. `wrapped_tls_socket_with_record` is the complete wrapper of the documentation
 * (readme/3_qb_io/ssl_transport.md): the line `using tls_failure_type = qb::io::ssl::error;` says that its two members
 * are the record's.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#ifndef QB_IO_TESTS_SHARED_WRAPPED_TLS_SOCKET_H
#define QB_IO_TESTS_SHARED_WRAPPED_TLS_SOCKET_H

#include <cstddef>
#include <string>
#include <system_error>
#include <utility>

#include <qb/io/stream.h>
#include <qb/io/tcp/ssl/error.h>
#include <qb/io/tcp/ssl/socket.h>

namespace qb::io::test {

class wrapped_tls_socket {
protected:
    qb::io::tcp::ssl::socket _tls;

public:
    static constexpr bool
    is_secure() noexcept {
        return true;
    }
    wrapped_tls_socket() = default;
    wrapped_tls_socket &
    operator=(qb::io::tcp::ssl::socket &&taken) noexcept {
        _tls = std::move(taken);
        return *this;
    }
    [[nodiscard]] qb::io::tcp::ssl::socket &
    tls() noexcept {
        return _tls;
    }
    [[nodiscard]] int
    read(void *data, std::size_t size) noexcept {
        return _tls.read(data, size);
    }
    [[nodiscard]] int
    write(void const *data, std::size_t size) noexcept {
        return _tls.write(data, size);
    }
    int
    disconnect() noexcept {
        return _tls.disconnect();
    }
    void
    close() noexcept {
        static_cast<void>(_tls.close());
    }
    [[nodiscard]] bool
    is_open() const noexcept {
        return _tls.is_open();
    }
    [[nodiscard]] auto
    native_handle() const noexcept {
        return _tls.native_handle();
    }
    int
    set_nonblocking(bool on) noexcept {
        return _tls.set_nonblocking(on);
    }
};

class wrapped_tls_socket_with_record : public wrapped_tls_socket {
public:
    using wrapped_tls_socket::operator=;
    using tls_failure_type = qb::io::ssl::error;
    [[nodiscard]] std::error_code
    tls_failure() const noexcept {
        return _tls.tls_failure();
    }
    [[nodiscard]] std::string
    tls_failure_message() const {
        return _tls.tls_failure_message();
    }
};

/// The transport on such a socket: it is a TLS one, and says so.
template <typename Socket>
class tls_transport_of : public qb::io::stream<Socket> {
public:
    static constexpr bool
    is_secure() noexcept {
        return true;
    }
};

} // namespace qb::io::test

#endif // QB_IO_TESTS_SHARED_WRAPPED_TLS_SOCKET_H
