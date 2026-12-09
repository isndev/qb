/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/debug-macro-consumer.cpp
 * @brief A consumer that defines `DEBUG` compiles qb's headers, and keeps its macro (Huly QB-1284).
 *
 * A Debug build often defines `DEBUG` -- Xcode's Debug configuration defines `DEBUG=1`. Until 3.4 that macro
 * rewrote nanolog's `LogLevel::DEBUG`, and every `QB_LOG_DEBUG` naming it: no translation unit that defined it
 * compiled `<qb/io.h>`, which this unit includes below its own `#define`. nanolog.h now declares the enumeration
 * between `push_macro` and `pop_macro`, and `QB_LOG_DEBUG` names the level through `nanolog::log_level_debug`.
 *
 * What is pinned: this unit compiles, `QB_LOG_DEBUG` included; the consumer's `DEBUG` is still its own after qb's
 * headers (`pop_macro`, not a bare `#undef`); `log_level_debug` is the first level, `qb::io::log::Level`'s (with
 * `QB_WITH_LOGGING`, the build's default). The layout oracle, qb-core-test-unit-abi-layout-modes, compares the
 * `DEBUG` mode's layouts where it runs (clang with the GNU driver); this unit holds the compile under every compiler,
 * GCC, MSVC and clang-cl included.
 */

#include <cstdint>
#include <type_traits>

#include <gtest/gtest.h>

#define DEBUG 1
#include <qb/io.h>

namespace debug_macro_consumer_test {
// Compiled, never called: QB_LOG_DEBUG expanded where DEBUG is a macro.
[[maybe_unused]] void
log_at_the_debug_level() {
    QB_LOG_DEBUG("a consumer's debug line " << 1);
}
} // namespace debug_macro_consumer_test

TEST(DebugMacroConsumer, KeepsTheConsumersMacroAndNamesTheDebugLevel) {
    static_assert(DEBUG == 1, "qb's headers leave the consumer's DEBUG macro as it was");
#ifdef QB_WITH_LOGGING // nanolog is qb/io.h's only under it; QB_LOG_DEBUG is a no-op macro otherwise
    static_assert(std::is_same_v<qb::io::log::Level, nanolog::LogLevel>);
    EXPECT_EQ(static_cast<std::uint8_t>(nanolog::log_level_debug), 0u);
#endif
}
