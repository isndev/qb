/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/io/logger-library-load-library.cpp
 * @brief The library logger-library-load loads: qb-io linked in, its log replaced twice by the constructor of a global
 *        object when the process asks for it (Huly QB-1331).
 */

#include "logger-library-load.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include <qb/io.h>

namespace logger_library_load_test {

std::string current; ///< the log's file, as named to init(): empty before the first call

[[nodiscard]] std::string
path_of(std::string const &name) {
    char const *const directory = std::getenv(QB_TEST_LOG_DIRECTORY);
    return (std::filesystem::path(directory == nullptr ? "." : directory) / name).string();
}

[[nodiscard]] bool
current_log_holds(char const *const line) {
    std::ifstream      in(current + ".1.log", std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str().find(line) != std::string::npos;
}

struct component {
    int complete = 0;

    component() {
        if (std::getenv(QB_TEST_LOG_FROM_CONSTRUCTOR) == nullptr)
            return;
        complete += qb_test_replace_log("the first line", "second");
        complete += qb_test_replace_log("the second line", "third");
    }
};
component const global_object;

} // namespace logger_library_load_test

int
qb_test_replace_log(char const *const line, char const *const next) {
    using namespace logger_library_load_test;
    if (current.empty()) {
        current = path_of("first");
        qb::io::log::init(current, 64);
    }
    QB_LOG_WARN(std::string(line));
    std::string const opened = path_of(next);
    qb::io::log::init(opened, 64);
    const bool complete = current_log_holds(line);
    current             = opened;
    return complete ? 1 : 0;
}

int
qb_test_log_and_wait(char const *const line) {
    using namespace logger_library_load_test;
    QB_LOG_CRIT(std::string(line)); // a critical line is written at once: any other waits for more, or for the end of the log
    for (int i = 0; i < 2000; ++i) {
        if (current_log_holds(line))
            return 1;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return 0;
}

int
qb_test_complete_logs() {
    return logger_library_load_test::global_object.complete;
}
