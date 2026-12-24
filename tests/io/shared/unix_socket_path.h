/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/unix_socket_path.h
 * @brief `qb::io::test::unix_socket_path`: where a case binds its Unix socket, on POSIX and on Windows.
 *
 * The path carries the process and a name, so that two binaries never meet on it. Its file is removed before and after:
 * on both systems a server leaves the file when it closes, a second bind to it answers EADDRINUSE, and a connect to a
 * file nobody listens on is refused.
 *
 * On Windows the path names no drive ("/Users/..."): a `unix://` URI has no place for one. It is therefore on the
 * current drive -- in the temporary directory when that is there, else in the current one.
 */

#ifndef QB_IO_TESTS_SHARED_UNIX_SOCKET_PATH_H
#define QB_IO_TESTS_SHARED_UNIX_SOCKET_PATH_H

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include <qb/io/config.h>

namespace qb::io::test {

struct unix_socket_path {
    explicit unix_socket_path(std::string_view name)
        : path(directory() + "qb-" + std::to_string(process()) + "-" + std::string(name) + ".sock") {
        remove();
    }
    unix_socket_path(unix_socket_path const &)            = delete;
    unix_socket_path &operator=(unix_socket_path const &) = delete;
    ~unix_socket_path() {
        remove();
    }

    void
    remove() const noexcept {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }

    /// The same path as a URI's text.
    [[nodiscard]] std::string
    uri() const {
        return "unix://" + path;
    }

    std::string path;

private:
    [[nodiscard]] static long
    process() noexcept {
#ifdef _WIN32
        return static_cast<long>(::GetCurrentProcessId());
#else
        return static_cast<long>(::getpid());
#endif
    }
    [[nodiscard]] static std::string
    directory() {
#ifdef _WIN32
        const auto current   = std::filesystem::current_path();
        const auto temporary = std::filesystem::temp_directory_path();
        return "/" + ((temporary.root_name() == current.root_name() ? temporary : current) / "").relative_path().generic_string();
#else
        return "/tmp/";
#endif
    }
};

} // namespace qb::io::test

#endif // QB_IO_TESTS_SHARED_UNIX_SOCKET_PATH_H
