/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/io/logger-library-load-plugin.cpp
 * @brief A second library, whose global object's constructor replaces the log of the first one (Huly QB-1331).
 */

#include "logger-library-load.h"

namespace logger_library_load_plugin_test {

struct component {
    int complete = qb_test_replace_log("the plugin's line", "plugin");
};
component const global_object;

} // namespace logger_library_load_plugin_test

QB_TEST_LIBRARY_EXPORT int
qb_test_plugin_complete_logs() {
    return logger_library_load_plugin_test::global_object.complete;
}
