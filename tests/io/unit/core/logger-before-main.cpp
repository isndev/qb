/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/logger-before-main.cpp
 * @brief The constructor of a global object logs before qb-io's own static initialisation (Huly QB-1284).
 *
 * qb-io opens the default log, `./qb.1.log`, from a static object of its own. The order of the objects of two
 * translation units is the linker's -- the program's come first with a static qb-io --, so a program's global object that
 * logged from its constructor went through a null pointer: it crashed before main(). Its first line opens the default
 * log now, and is in it. The level it reads there is the one `main` reads: the build's, or the one it set (Huly QB-1331).
 *
 * Built twice, once for each thing such a constructor may do. Without QB_TEST_OWN_LOG it logs; with it, it sets the
 * level and opens a log of the program's own, which qb-io's static object must leave in place, where it replaced it by
 * the default one. The constructor first goes to a directory of its own: every qb-io test opens a `./qb.1.log`.
 */

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#include <gtest/gtest.h>
#include <qb/io.h>

namespace logger_before_main_test {
struct Component {
    std::filesystem::path before = std::filesystem::current_path();
    std::filesystem::path dir;
    bool                  first; // whether this constructor runs before qb-io's static object, as the case needs
    bool                  debug = nanolog::is_logged(nanolog::log_level_debug); // whether a debug line is logged, asked here
    bool                  info  = false;                                        // ... and an info one, once the level is set

    Component()
        : first(!nanolog::log_file_opened()) {
        dir = std::filesystem::temp_directory_path()
              / ("qb-before-main-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(dir);
        std::filesystem::current_path(dir);
#ifdef QB_TEST_OWN_LOG
        qb::io::log::setLevel(qb::io::log::Level::WARN);
        qb::io::log::init("./own", 64);
        QB_LOG_WARN("logged by the constructor");
#else
        QB_LOG_INFO("logged by the constructor");
#endif
        info = nanolog::is_logged(qb::io::log::Level::INFO);
    }
    ~Component() {
        std::error_code error;
        std::filesystem::current_path(before, error);
        std::filesystem::remove_all(dir, error);
    }
};
Component const component;

std::string
read(char const *const file) {
    std::ifstream      in(component.dir / file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}
} // namespace logger_before_main_test

TEST(LoggerBeforeMain, TheLineOfAGlobalObjectsConstructorIsLogged) {
    using logger_before_main_test::component;
    using logger_before_main_test::read;
    if (!component.first)
        GTEST_SKIP() << "qb-io's static object was initialized before this program's (a shared qb-io)";
#ifdef NDEBUG
    EXPECT_FALSE(component.debug) << "the constructor read a level that is not the build's";
#else
    EXPECT_TRUE(component.debug) << "the constructor read a level that is not the build's";
#endif
    EXPECT_EQ(component.info, nanolog::is_logged(qb::io::log::Level::INFO)) << "the constructor read another level than main";
#ifdef QB_TEST_OWN_LOG
    char const *const file = "own.1.log";
    EXPECT_FALSE(nanolog::is_logged(qb::io::log::Level::INFO)) << "the level the constructor set was set over";
    EXPECT_FALSE(std::filesystem::exists(component.dir / "qb.1.log")) << "the default log was opened over the program's own";
#else
    char const *const file = "qb.1.log";
#endif
    QB_LOG_WARN("logged by the program");
    // Drains and closes the log before it, and leaves no open file in the directory the destructor removes.
    qb::io::log::init((component.before / "qb").string(), 1);
    std::string const text = read(file);
    EXPECT_NE(text.find("logged by the constructor"), std::string::npos) << text;
    EXPECT_NE(text.find("logged by the program"), std::string::npos) << text;
}
