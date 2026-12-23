#
# qb - C++ Actor Framework
# Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#         http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#

# -----------------------------------------------------------------------------
# qb Core Tests - CMake Configuration
#
# This file configures the test build system for the qb Core component.
# It includes system and unit tests subdirectories, and optionally the
# benchmark tests if benchmarking is enabled in the parent project.
# -----------------------------------------------------------------------------

# This directory is now also entered when only QB_BUILD_BENCHMARKS is on (the benchmarks live
# below it), so the test trees carry their own gate rather than relying on the caller's.
if (QB_BUILD_TESTS)
    # Add system tests for core functionality
    add_subdirectory(system)

    # Add unit tests for specific components
    add_subdirectory(unit)

    # QB_TEST_UNPOOLED_FRAMES=1 in the environment of an AddressSanitizer build's test: every coroutine frame goes back
    # to the allocator as it dies, so that a use of a dead one is reported instead of read on the pool's free list
    # (shared/UnpooledFrames.cpp, Huly QB-1284). One object in every test of the suite, the same binaries with the
    # variable and without it: `QB_TEST_UNPOOLED_FRAMES=1 ctest --preset sanitize -L module:qb-core` is the whole suite
    # with the pool off. system/ registers the tests that always run so. The hook is the sanitizer runtime's, the guard
    # a pthread key: not on Windows.
    if (QB_SANITIZE MATCHES "address" AND NOT WIN32)
        add_library(qb-core-test-unpooled-frames OBJECT shared/UnpooledFrames.cpp)
        _qb_apply_target_properties(qb-core-test-unpooled-frames)
        target_link_libraries(qb-core-test-unpooled-frames PRIVATE ${PROJECT_NAME} qb-test-main)
        qb_apply_test_werror(qb-core-test-unpooled-frames)
        get_property(_qb_core_tests GLOBAL PROPERTY QB_TEST_TARGETS)
        list(FILTER _qb_core_tests INCLUDE REGEX "^qb-core-test-")
        foreach (_qb_core_test IN LISTS _qb_core_tests)
            target_sources(${_qb_core_test} PRIVATE $<TARGET_OBJECTS:qb-core-test-unpooled-frames>)
        endforeach ()
    endif ()
endif ()

# Add performance benchmarks if benchmarking is enabled
if (QB_BUILD_BENCHMARKS)
    add_subdirectory(benchmark)
endif ()