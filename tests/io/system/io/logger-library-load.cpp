/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/io/logger-library-load.cpp
 * @brief `qb::io::log::init()` replaces the log from the constructor of a global object of a library that is being
 *        loaded (Huly QB-1331).
 *
 * init() stops the log it replaces, whose writer thread writes what is left. While Windows loads a library -- the
 * constructors of its global objects run then -- no other thread starts, and none ends: init() waited for ever there, and
 * the program with it. Twice from a constructor: for a writer that could not start, the first call's. Once, when the log
 * was open and its writer at work: for a writer that could not end. Elsewhere a thread does both, and the same cases hold.
 *
 * This program links no qb-io: the library it loads carries it. Each case is a child process, which says so and ends
 * when the library is not loaded in time.
 */

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>

#include <gtest/gtest.h>

#include "logger-library-load.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace logger_library_load_test {

#if defined(_WIN32)
using library = HMODULE;

[[nodiscard]] library
load(char const *const path) {
    return ::LoadLibraryA(path);
}

template <typename Function>
[[nodiscard]] Function *
find(library const from, char const *const name) {
    return reinterpret_cast<Function *>(reinterpret_cast<void (*)()>(::GetProcAddress(from, name)));
}

void
set(char const *const name, char const *const value) {
    ::_putenv_s(name, value); // an empty value removes it
}

[[noreturn]] void
end_now() {
    ::TerminateProcess(::GetCurrentProcess(), 3); // ExitProcess() waits for the library too
    std::abort();
}
#else
using library = void *;

[[nodiscard]] library
load(char const *const path) {
    return ::dlopen(path, RTLD_NOW | RTLD_LOCAL);
}

template <typename Function>
[[nodiscard]] Function *
find(library const from, char const *const name) {
    return reinterpret_cast<Function *>(::dlsym(from, name));
}

void
set(char const *const name, char const *const value) {
    if (*value == '\0')
        ::unsetenv(name);
    else
        ::setenv(name, value, 1);
}

[[noreturn]] void
end_now() {
    std::_Exit(3);
}
#endif

/// Loads a library, or ends the process.
[[nodiscard]] library
load_in_time(char const *const path) {
    static std::atomic<int> loading{0};
    static std::atomic<int> watched{0};
    const int               mine = ++loading;
    std::thread([mine] {
        watched = mine;
        std::this_thread::sleep_for(std::chrono::seconds(20));
        if (loading == mine) {
            std::fputs("a global object's constructor did not return\n", stderr);
            std::fflush(stderr);
            end_now();
        }
    }).detach();
    while (watched != mine) // on Windows this thread too would not start during the load
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const library loaded = load(path);
    ++loading;
    if (loaded == nullptr) {
        std::fputs("the library was not loaded\n", stderr);
        std::exit(2);
    }
    return loaded;
}

void
say_and_exit(int const complete) {
    std::fprintf(stderr, "complete logs: %d\n", complete);
    std::fflush(stderr);
    std::exit(0);
}

class LoggerLibraryLoad : public ::testing::Test {
protected:
    std::filesystem::path directory; ///< of the logs: made by the parent, found in its environment by the child

    void
    SetUp() override {
        GTEST_FLAG_SET(death_test_style, "threadsafe"); // a child is this binary again, with no library loaded
        if (char const *const parents = std::getenv(QB_TEST_LOG_DIRECTORY); parents != nullptr) {
            directory = parents;
            return;
        }
        directory = std::filesystem::temp_directory_path()
                    / ("qb-library-log-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(directory);
        set(QB_TEST_LOG_DIRECTORY, directory.string().c_str());
    }

    void
    TearDown() override {
        set(QB_TEST_LOG_DIRECTORY, "");
        set(QB_TEST_LOG_FROM_CONSTRUCTOR, "");
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }
};

TEST_F(LoggerLibraryLoad, AConstructorReplacesTheLogTwice) {
    set(QB_TEST_LOG_FROM_CONSTRUCTOR, "1");
    EXPECT_EXIT(
        {
            const library loaded = load_in_time(QB_TEST_LIBRARY);
            // The two it replaced, then the one it left, whose writer starts once the library is loaded.
            int complete = find<decltype(qb_test_complete_logs)>(loaded, "qb_test_complete_logs")();
            complete += find<decltype(qb_test_log_and_wait)>(loaded, "qb_test_log_and_wait")("the third line");
            complete += find<decltype(qb_test_replace_log)>(loaded, "qb_test_replace_log")("the last line", "fourth");
            say_and_exit(complete);
        },
        ::testing::ExitedWithCode(0), "complete logs: 4");
}

TEST_F(LoggerLibraryLoad, AConstructorReplacesALogWhoseWriterIsAtWork) {
    EXPECT_EXIT(
        {
            const library loaded   = load_in_time(QB_TEST_LIBRARY);
            int           complete = find<decltype(qb_test_replace_log)>(loaded, "qb_test_replace_log")("the first line", "second");
            complete += find<decltype(qb_test_log_and_wait)>(loaded, "qb_test_log_and_wait")("the second line");
            const library plugin = load_in_time(QB_TEST_PLUGIN);
            complete += find<int()>(plugin, "qb_test_plugin_complete_logs")();
            complete += find<decltype(qb_test_log_and_wait)>(loaded, "qb_test_log_and_wait")("the last line");
            say_and_exit(complete);
        },
        ::testing::ExitedWithCode(0), "complete logs: 4");
}

} // namespace logger_library_load_test
