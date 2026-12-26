/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/io/logger-library-load.h
 * @brief What the two libraries of logger-library-load.cpp export (Huly QB-1331).
 */

#ifndef QB_IO_TEST_LOGGER_LIBRARY_LOAD_H
#define QB_IO_TEST_LOGGER_LIBRARY_LOAD_H

#if defined(_WIN32)
#define QB_TEST_LIBRARY_EXPORT extern "C" __declspec(dllexport)
#else
#define QB_TEST_LIBRARY_EXPORT extern "C" __attribute__((visibility("default")))
#endif

/// The directory of the logs, in the environment of the process that loads the libraries.
#define QB_TEST_LOG_DIRECTORY "QB_TEST_LOG_DIRECTORY"
/// Set there too: the first library replaces its log twice from the constructor of a global object.
#define QB_TEST_LOG_FROM_CONSTRUCTOR "QB_TEST_LOG_FROM_CONSTRUCTOR"

/// Logs `line`; 1 once the log's file holds it, which its writer thread wrote.
QB_TEST_LIBRARY_EXPORT int qb_test_log_and_wait(char const *line);
/// Logs `line`, then opens `<next>.1.log` in the directory; 1 when the replaced log's file held the line as init() returned.
QB_TEST_LIBRARY_EXPORT int qb_test_replace_log(char const *line, char const *next);
/// How many of the logs replaced while the library was loaded held their line as init() returned.
QB_TEST_LIBRARY_EXPORT int qb_test_complete_logs();

#endif
