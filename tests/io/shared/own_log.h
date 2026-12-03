/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/own_log.h
 * @brief A log file of a case's own, to read what qb logged (Huly QB-1283, review 28, m4). In tests/io/shared because the
 *        logger is qb-io's; qb-core's tests include it from here.
 */

#ifndef QB_IO_TESTS_SHARED_OWN_LOG_H
#define QB_IO_TESTS_SHARED_OWN_LOG_H

#include <qb/io.h>

#ifdef QB_WITH_LOGGING
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#include <gtest/gtest.h>

namespace qb::io::test {

/// The logger pointed at a file of the case's own, in a directory of its own under the temp directory, at WARN.
/// `drained()` replaces the logger -- which stops the old one: its queue drained to disk, its file closed (as qb-core's
/// engine-io-smoke reads its own) -- and returns everything logged since the case began, so a second call reads the
/// lines the first one did and those logged since. The destructor points the logger at a sink OUTSIDE the directory
/// before it removes the directory (on Windows a file the logger holds open cannot be deleted, nor its directory), and
/// puts the level back (review 29, d2).
class own_log {
public:
    own_log() {
        auto const *info = testing::UnitTest::GetInstance()->current_test_info();
        _dir = std::filesystem::temp_directory_path()
               / ("qb-own-log-" + std::to_string(static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())) + "-"
                  + (info ? info->name() : "anon"));
        std::error_code ec;
        std::filesystem::remove_all(_dir, ec);
        std::filesystem::create_directories(_dir, ec);
        _level = lowest_logged_level();
        point_at(_dir / "log-0");
        qb::io::log::setLevel(qb::io::log::Level::WARN);
    }
    own_log(own_log const &)            = delete;
    own_log &operator=(own_log const &) = delete;
    ~own_log() {
        std::error_code ec;
        auto const      sink = std::filesystem::temp_directory_path() / "qb-own-log-sink";
        std::filesystem::create_directories(sink, ec);
        qb::io::log::init((sink / "sink").string(), 1); // one file per machine, truncated each time
        qb::io::log::setLevel(_level);
        std::filesystem::remove_all(_dir, ec);
    }

    /// Everything logged since the case began.
    [[nodiscard]] std::string
    drained() {
        auto const written = _file;
        point_at(_dir / ("log-" + std::to_string(++_drains)));
        std::ifstream      in(written, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        _text += text.str();
        return _text;
    }

private:
    // The lowest level a line is logged at now: the one to put back.
    static qb::io::log::Level
    lowest_logged_level() noexcept {
        for (auto const level : {qb::io::log::Level::DEBUG, qb::io::log::Level::VERBOSE, qb::io::log::Level::INFO, qb::io::log::Level::WARN})
            if (nanolog::is_logged(level))
                return level;
        return qb::io::log::Level::CRIT;
    }

    // The logger replaced by one writing `<base>.1.log` -- the first roll; a case writes far less than its 16 MiB.
    void
    point_at(std::filesystem::path const &base) {
        qb::io::log::init(base.string(), 16);
        _file = std::filesystem::path(base.string() + ".1.log");
    }

    std::filesystem::path _dir;
    std::filesystem::path _file;
    std::string           _text;
    unsigned              _drains = 0;
    qb::io::log::Level    _level  = qb::io::log::Level::DEBUG;
};

} // namespace qb::io::test
#endif // QB_WITH_LOGGING

#endif // QB_IO_TESTS_SHARED_OWN_LOG_H
