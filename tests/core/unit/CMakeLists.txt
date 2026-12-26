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
# qb-core UNIT tests — pure logic, no qb::Main engine, daemon-free, parallel-safe.
# Registered through the shared tiered helper (qb_add_test MODULE/TIER/...), which
# applies the tier:unit + module:qb-core labels, the unit TIMEOUT, and the IDE folder.
# Run just this lane: ctest -L 'tier:unit' --parallel "$(nproc)"
# -----------------------------------------------------------------------------

qb_add_test(MODULE qb-core TIER unit NAME string         SOURCES container/string.cpp        DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME unordered-map-contract SOURCES container/unordered-map-contract.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME jsonb-wrapper  SOURCES json/jsonb-wrapper.cpp      DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME actor-id                SOURCES core/actor-id.cpp                 DEPENDS ${PROJECT_NAME} TIMEOUT 300)
qb_add_test(MODULE qb-core TIER unit NAME coreset-edges           SOURCES core/coreset-edges.cpp            DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME type-id-identity        SOURCES core/type-id-identity.cpp         DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME actor-name-lifetime     SOURCES core/actor-name-lifetime.cpp      DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME service-index-uniqueness SOURCES core/service-index-uniqueness.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME event-header   SOURCES core/event-header.cpp        DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME event-field-shadow      SOURCES core/event-field-shadow.cpp       DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME mailbox-park-handshake  SOURCES core/mailbox-park-handshake.cpp   DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME event-traits   SOURCES type/event-traits.cpp       DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME spinlock-basic SOURCES lockfree/spinlock-basic.cpp DEPENDS ${PROJECT_NAME} LABELS lockfree)
qb_add_test(MODULE qb-core TIER unit NAME ring-wrap-batching SOURCES lockfree/ring-wrap-batching.cpp DEPENDS ${PROJECT_NAME} LABELS lockfree)
qb_add_test(MODULE qb-core TIER unit NAME spsc-cached-index SOURCES lockfree/spsc-cached-index.cpp DEPENDS ${PROJECT_NAME} LABELS lockfree)
qb_add_test(MODULE qb-core TIER unit NAME mpsc-unbounded-queue SOURCES lockfree/mpsc-unbounded-queue.cpp DEPENDS ${PROJECT_NAME} LABELS lockfree)
qb_add_test(MODULE qb-core TIER unit NAME mpsc-dequeue-parity SOURCES lockfree/mpsc-dequeue-parity.cpp DEPENDS ${PROJECT_NAME} LABELS lockfree)
qb_add_test(MODULE qb-core TIER unit NAME time           SOURCES system/time.cpp             DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME time-edge      SOURCES system/time-edge.cpp        DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME parse          SOURCES system/parse.cpp            DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME event-router   SOURCES system/event-router.cpp     DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER unit NAME event-router-dense SOURCES system/event-router-dense.cpp DEPENDS ${PROJECT_NAME})
# first-use-race: what a process does once per event type, by several threads at once -- under ThreadSanitizer too, where the
# binaries that replace the global allocation functions are not registered (Huly QB-1284).
qb_add_test(MODULE qb-core TIER unit NAME first-use-race SOURCES system/first-use-race.cpp DEPENDS ${PROJECT_NAME})

# ordered-table pins what no user of qb::detail::ordered_table shows (Huly QB-1284): a value whose destructor calls the
# table back while it is erased or replaced, and the cost and the room of entries that leave in the order they came.
qb_add_test(MODULE qb-core TIER unit NAME ordered-table SOURCES core/ordered-table.cpp DEPENDS ${PROJECT_NAME})

# --- patterns (pure-logic helpers: resilience math, dedup map, worker-pool) --
qb_add_test(MODULE qb-core TIER unit NAME circuit-breaker        SOURCES patterns/circuit-breaker.cpp        DEPENDS ${PROJECT_NAME} LABELS patterns)
qb_add_test(MODULE qb-core TIER unit NAME resilience-jitter      SOURCES patterns/resilience-jitter.cpp      DEPENDS ${PROJECT_NAME} LABELS patterns)
qb_add_test(MODULE qb-core TIER unit NAME resilience-rate-limiter SOURCES patterns/resilience-rate-limiter.cpp DEPENDS ${PROJECT_NAME} LABELS patterns)
qb_add_test(MODULE qb-core TIER unit NAME resilience-bulkhead    SOURCES patterns/resilience-bulkhead.cpp    DEPENDS ${PROJECT_NAME} LABELS patterns)
qb_add_test(MODULE qb-core TIER unit NAME idempotency-dedup-map  SOURCES patterns/idempotency-dedup-map.cpp  DEPENDS ${PROJECT_NAME} LABELS patterns)
qb_add_test(MODULE qb-core TIER unit NAME routing-worker-pool    SOURCES patterns/routing-worker-pool.cpp    DEPENDS ${PROJECT_NAME} LABELS patterns)
# thread-arena pins the per-thread size-class arena the actor object lives in (QB-212): rounding,
# LIFO reuse per class, the large and over-aligned fall-throughs, chunk growth into slab_cache
# slabs, and the thread-exit teardown that returns the slabs only when nothing is live.
qb_add_test(MODULE qb-core TIER unit NAME thread-arena SOURCES system/thread-arena.cpp DEPENDS ${PROJECT_NAME})
# growable-ring pins the FIFO ring that replaced the std::deques of the stream buffer, the channel and the coroutine
# sync waiter lists (QB-215): order across wrap-around and growth, one live element per held item (moved on growth,
# destroyed on pop / erase_at / with the ring), 64-byte slots, the ordered erase.
qb_add_test(MODULE qb-core TIER unit NAME growable-ring SOURCES system/growable-ring.cpp DEPENDS ${PROJECT_NAME})
# ring-buffer pins qb::ring_buffer, the fixed-capacity circular FIFO, untested until 3.3: a full ring builds the
# replacement before it evicts the oldest element (a throwing constructor leaves it untouched, push_back(front()) is
# valid — Huly QB-278), the evict-first fallback for a move that may throw, Overwrite=false, the wrap, clear().
qb_add_test(MODULE qb-core TIER unit NAME ring-buffer SOURCES container/ring-buffer.cpp DEPENDS ${PROJECT_NAME})
# Cross every insert and lookup form on both icase aliases (Huly QB-1284). A trait that keeps its base's fold() and
# redeclares convert() converts on every path. Every other trait keeps the 3.3.0 buffer fold.
qb_add_test(MODULE qb-core TIER unit NAME icase-map-trait SOURCES container/icase-map-trait.cpp DEPENDS ${PROJECT_NAME})
# Check release overload selection, array bounds and iterator erase, including templates with deduced return types.
qb_add_test(MODULE qb-core TIER unit NAME icase-map-compat SOURCES container/icase-map-compat.cpp DEPENDS ${PROJECT_NAME})
# endian pins qb::byteswap (qb/utility/compat.h) and the qb::endian conversions, untested until 3.3: one-byte types
# -- bool included, which the C++20 fallback did not compile (Huly QB-358) -- swap to themselves on both the
# std::byteswap (C++23) and the portable (C++20) path, wider integers and enums reverse their bytes, floating point
# reverses its representation, and the to/from conversions swap on the opposite-order host only.
qb_add_test(MODULE qb-core TIER unit NAME endian SOURCES system/endian.cpp DEPENDS ${PROJECT_NAME})
# mpsc-ring-allocation pins the runtime-producer mpsc::ringbuffer's rings (Huly QB-203): none at construction and none from
# a consumer's walk, a producer's own on its first enqueue (each producing form, ringOf too) and no other, and rings
# published while the consumer walks deliver every item once and in order; engine-sized rings start at their own offsets
# in their pages, in one region_cache region per buffer (POSIX) or one per ring (Windows, QB-1012), the next buffer reuses
# them without mapping any, and a race for one ring constructs it once. The engine side is mailbox-footprint and
# engine-restart-mailboxes.
qb_add_test(MODULE qb-core TIER unit NAME mpsc-ring-allocation SOURCES lockfree/mpsc-ring-allocation.cpp DEPENDS ${PROJECT_NAME} LABELS lockfree)
# mpsc-block-ring pins mpsc::block_ringbuffer, the engine's mailbox (Huly QB-203): every ring built at construction at one
# stride in one block, drained in index order; the CLOSED protocol on every platform (built closed on request on POSIX,
# where ThreadSanitizer runs it): a closed ring is empty to its consumer and opened by its producer's first write, each
# producing form and write_room through ringOf alike, producers opening rings while the consumer walks deliver every item
# once and in order with nothing read from a closed ring, round-robin writers open one ring under its lock; the engine's
# Mailbox built closed on Windows only; on Windows the block commits its rings' header pages at rest and a ring's slot
# pages on its first write, exactly (VirtualQuery), and the next mailbox reuses the block with what it had committed.
qb_add_test(MODULE qb-core TIER unit NAME mpsc-block-ring SOURCES lockfree/mpsc-block-ring.cpp DEPENDS ${PROJECT_NAME} LABELS lockfree)
# metrics-text pins qb::metrics (Huly QB-154): the Prometheus text exposition 0.0.4 byte for byte (escaping, exact
# integers past 2^53, shortest doubles, +Inf/-Inf/NaN, cumulated histogram buckets, _sum only when known), the names
# and shapes refused before anything is printed, the merge (one series summed in any label order, conflicts dropped
# and counted) and describe(CoreStats).
qb_add_test(MODULE qb-core TIER unit NAME metrics-text SOURCES metrics/metrics-text.cpp DEPENDS ${PROJECT_NAME})
# monotonic-wait pins qb::detail::wait_for_monotonic (Huly QB-1227), the timed wait of a core's mailbox park and of
# TestKit's watchdog: wait_for's contract (a predicate true on entry, a non-positive timeout, a timeout, a notify) and a
# duration::max() timeout that waits rather than overflowing into an immediate timeout.
qb_add_test(MODULE qb-core TIER unit NAME monotonic-wait SOURCES core/monotonic-wait.cpp DEPENDS ${PROJECT_NAME})
# actor-header-closure holds what <qb/core/Actor.h> pulls: no <qb/io/config.h> and no system socket header, so no
# <windows.h> and its macros (far, near, min, max...) in a user's translation unit (Huly QB-1284; root run 48443537651).
qb_add_test(MODULE qb-core TIER unit NAME actor-header-closure SOURCES core/actor-header-closure.cpp DEPENDS ${PROJECT_NAME})

# abi-layout-modes (Huly QB-1284): no build-mode macro (NDEBUG, _DEBUG, DEBUG, the optimizer's level) changes the layout
# of a record of qb's headers -- one TU of every header of src/qb, the five umbrellas first, compiled in seven modes,
# each a build (CMake's four configurations, the debug macros at -O0, -O2 without NDEBUG), with clang's dump of the
# record layouts (canonical types, the enumerations probed) and compared record by record
# (scripts/check-abi-layout-modes.py, cmake/qbAbiLayout.cmake), the compiled fact behind
# scripts/check-abi-macro-split.py. Not the loop's C headers nor the vendored libraries' headers, which qb's own reach
# all the same: their records are compared, and the vendored namespaces are qb's -- uuids::uuid is the public qb::uuid,
# nanolog's NanoLogLine is built in the consumer. Not the headers of a capability this build lacks, which refuse to
# compile without it. A template's body has no layout until a record made from it is laid out, and qb's headers make
# few: build-contracts/abi-layout/instantiations.h, included after them, lays out the others with stub arguments -- a
# class template, a partial specialization by arguments that select it, a member template, a member class through its
# own explicit instantiation, a local class of a templated function through a call of its function --, and the census
# (FLOORS) reads the compiler's AST of the same compile: a body that can hold storage and is laid out in no mode it
# is defined in fails the entry, by its place, unless build-contracts/abi-layout/
# not-laid-out.txt lists it with the reason no record can be made from it (NOT_LAID_OUT; one: a local class in a
# branch every type its template accepts discards). The census reads every namespace: the release mode's AST is dumped
# whole, and so the fifteen class templates type_traits.h's public macros write in the global namespace are bodies too
# (instantiations.h lays out the eleven that hold a base). The FLOORS are MEASURES of this tree, never typed:
# build-contracts/abi-layout/floors.txt holds one row a configuration -- the records of qb, nanolog, ska and uuids the
# compare reaches in every mode and the template bodies the census lays out --, keyed by the facts that move them, which
# the script asks of the compiler and its standard library with the release mode's flags: the standard, QB_HAS_SSL,
# QB_HAS_COMPRESSION, QB_WITH_LOGGING (nanolog's records), the jthread qb uses (`__cpp_lib_jthread`,
# QB_COMPAT_FORCE_THREAD_FALLBACK: qb's own adds records) and the `expected` it uses (`__cpp_lib_expected`: qb's own
# adds the bodies of qb::unexpected, expected_value, expected_error and expected, qb/utility/compat.h); QUIC moves
# nothing, its headers declaring the same classes whether it is built or not. A floor is a lower bound: a sanitizer's
# build lays out one record more (qb/io/async/listener.h under QB_LISTENER_ASAN) and reads the plain build's row.
# `python3 scripts/abi-layout-floors.py --work <an empty directory>` configures the sixteen configurations CMake makes
# of these (the standard by SSL by compression by logging, the features REQUIRED; the jthread and the `expected` are the
# library's), runs this entry in each with its floors at 1 and prints the file. A configuration with no row is not
# checked, said among the run's first lines and in its last (`ctest -V` shows them; a plain ctest shows nothing of a
# passing entry); it fails the entry where QB_ABI_LAYOUT_REQUIRE_FLOORS is ON -- an option of qb's, OFF by default,
# which the cmake workflow's four clang rows turn ON (they read the registered command back; the sanitize workflows'
# clang builds leave it OFF): a packager's or a consumer's build gets no red test for a figure nobody measured. The
# cmake workflow's abi-layout-floors job runs the command on Linux and holds this file to its output: a stale row, a
# missing one, a row of a key it does not make is red there, the measured file printed in its log to commit.
# Neither holds one header that compiles to nothing under a macro -- a header's records are a few of the measure --
# and nothing checks that each header contributes one.
option(QB_ABI_LAYOUT_REQUIRE_FLOORS
       "qb-core-test-unit-abi-layout-modes fails a configuration floors.txt has no row for (qb's own CI lanes)" OFF)
set(_qb_abi_layout_exclude "^qb/(ev|vendor)/")
if(NOT QB_HAS_SSL)
    list(APPEND _qb_abi_layout_exclude "^qb/io/(tcp/ssl/|transport/s(tcp|accept)\\.h$|crypto_jwt\\.h$)")
endif()
if(NOT QB_HAS_COMPRESSION)
    list(APPEND _qb_abi_layout_exclude "^qb/io/compression\\.h$")
endif()
qb_add_abi_layout_test(MODULE qb-core NAME abi-layout-modes TARGET ${PROJECT_NAME}
                       HEADERS qb/main.h qb/io.h qb/patterns.h qb/testkit.h qb/json.h
                       INCLUDE_ROOT "${QB_INCLUDE_DIR}" TREES qb EXCLUDE ${_qb_abi_layout_exclude}
                       NAMESPACES qb nanolog ska uuids SELF_TEST
                       INSTANTIATIONS "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/abi-layout/instantiations.h"
                       NOT_LAID_OUT "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/abi-layout/not-laid-out.txt"
                       DEFAULT_ARGUMENTS "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/abi-layout/default-arguments.txt"
                       FLOORS "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/abi-layout/floors.txt"
                       REQUIRE_FLOORS ${QB_ABI_LAYOUT_REQUIRE_FLOORS})
unset(_qb_abi_layout_exclude)
# debug-macro-sources (Huly QB-1284): every unit of every library target defined under src/qb -- the loop, qb-io,
# qb-core, and one added later, found at the end of the configure, never listed -- checked for syntax with its own
# flags, DEBUG=1 defined and NDEBUG taken off, as a parent that embeds qb with a directory-scope DEBUG compiles them
# (cmake/qbAbiLayout.cmake, qb_add_debug_macro_build_test). Under every compiler; no code is generated.
qb_add_debug_macro_build_test(MODULE qb-core NAME debug-macro-sources LIBRARIES_UNDER "${QB_SOURCE_DIR}")
# debug-macro-scope (Huly QB-1284): that check reads a unit's compiler and its kind where the
# unit's language is enabled -- C in src/qb/ev alone when qb is configured on its own -- never where it is registered: a
# fixture with C in a subdirectory, configured as it is, with that C compiler of the other kind than the C++ compiler's
# and with no id (a stop); each unit's option is the one its kind takes, -Zs under cl and clang-cl; the derivation's
# shapes (objects through an ALIAS, a generated unit, a SHARED library's export symbol, an IMPORTED library's objects, a
# compiler behind a launcher) and a compiler that refuses any definition of NDEBUG. Its C compiler is
# read where C is enabled too (the qev target's directory): here, on qb alone, C is the cache's bare name. Each
# configure of the fixture gets what this build has: the compilers with their argument (`ccache clang++`), the
# toolchain file, sysroot, generator platform and toolset. Six configures and five checks: TIMEOUT 300 (4.3 s with
# Ninja on macOS; 28 s with the Xcode generator for three configures, measured).
if(QB_BUILD_TESTS)
    get_target_property(_qb_scope_c_dir qev SOURCE_DIR)
    get_directory_property(_qb_scope_c_compiler DIRECTORY "${_qb_scope_c_dir}" DEFINITION CMAKE_C_COMPILER)
    get_directory_property(_qb_scope_c_arg1 DIRECTORY "${_qb_scope_c_dir}" DEFINITION CMAKE_C_COMPILER_ARG1)
    add_test(NAME qb-core-test-unit-debug-macro-scope
             COMMAND "${CMAKE_COMMAND}" "-DQB_CMAKE_MODULE_DIR=${QB_ROOT_DIR}/cmake" "-DGENERATOR=${CMAKE_GENERATOR}"
                     "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/debug-macro-scope" "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                     "-DC_COMPILER=${_qb_scope_c_compiler}" "-DC_COMPILER_ARG1=${_qb_scope_c_arg1}"
                     "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}" "-DCXX_COMPILER_ARG1=${CMAKE_CXX_COMPILER_ARG1}"
                     "-DTOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}" "-DSYSROOT=${CMAKE_SYSROOT}"
                     "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}" "-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/debug-macro-scope/check.cmake")
    set_tests_properties(qb-core-test-unit-debug-macro-scope PROPERTIES LABELS "tier:unit;module:qb-core" TIMEOUT 300)
    unset(_qb_scope_c_dir)
    unset(_qb_scope_c_compiler)
    unset(_qb_scope_c_arg1)
endif()
# program-function-names (Huly QB-1284; qb/utility/part.h): a program's own function template named part or io_base,
# called without a qualifier on its actor, its TCP session and its QUIC session, is the one called -- qb's two are
# objects, which no lookup by argument finds, where a function template of qb's under either name made the call ambiguous.
qb_add_test(MODULE qb-core TIER unit NAME program-function-names SOURCES core/program-function-names.cpp DEPENDS ${PROJECT_NAME})
# A using-directive also finds objects and types. Exercise all eight names at global scope.
qb_add_test(MODULE qb-core TIER unit NAME program-using-names SOURCES core/program-using-names.cpp DEPENDS ${PROJECT_NAME})
# sanitize-refused (Huly QB-1284; cmake/qbSanitizerCheck.cmake): what qb does with a QB_SANITIZE the compiler refuses --
# a warning in the compiler's words, the value on every unit, the build the judge -- and that one a unit takes, alone or
# beside another option of the tree, builds. Each row is a configure and a build of qb's compiler module alone, held to
# what this build's compiler answers by hand. The contract stops itself before TIMEOUT. It is a configure and a build
# after another: 37 to 130 s on a quiet x86-64 host, 267 s, whole, beside another build of qb -- the longest that ended,
# and TIMEOUT stands above three times it.
if(QB_BUILD_TESTS AND (QB_COMPILER_GCC OR QB_COMPILER_CLANG) AND NOT WIN32
   AND CMAKE_GENERATOR MATCHES "^(Ninja|Unix Makefiles)$")
    add_test(NAME qb-core-test-unit-sanitize-refused
             COMMAND "${CMAKE_COMMAND}" "-DQB_CMAKE_MODULE_DIR=${QB_ROOT_DIR}/cmake" "-DGENERATOR=${CMAKE_GENERATOR}"
                     "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sanitize-refused" "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                     "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}" "-DCXX_COMPILER_ARG1=${CMAKE_CXX_COMPILER_ARG1}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/sanitize-refused/check.cmake")
    set_tests_properties(qb-core-test-unit-sanitize-refused PROPERTIES LABELS "tier:unit;module:qb-core" TIMEOUT 900)
endif()
# sanitizer-report-<rule> (Huly QB-1284): in a tree configured with QB_SANITIZE, and in no other, one entry for each rule
# the runtimes of its sanitizers report. A program built with qb's own options breaks the rule, and the entry passes when
# the report ends it: so it says of this tree and of the environment this ctest was started in that a report cannot pass.
# `leak` and the two orders of initialisation are looked for only when the runtime is told to, or can: skipped elsewhere.
# scripts/check-sanitizer-run.py is the sanitizer lanes' reader of them.
if(QB_BUILD_TESTS AND (QB_COMPILER_GCC OR QB_COMPILER_CLANG) AND NOT WIN32 AND QB_SANITIZE
   AND NOT QB_SANITIZE MATCHES "\\$<")
    set(_qb_reports_address address leak init-order strict-init-order)
    set(_qb_reports_undefined undefined)
    set(_qb_reports_vptr vptr)
    set(_qb_reports_thread thread)
    set(_qb_reports "")
    string(REPLACE "," ";" _qb_sanitizers "${QB_SANITIZE}")
    foreach(_qb_sanitizer IN LISTS _qb_sanitizers)
        list(APPEND _qb_reports ${_qb_reports_${_qb_sanitizer}})
    endforeach()
    list(REMOVE_DUPLICATES _qb_reports)
    if(_qb_reports)
        find_package(Threads REQUIRED)
        add_executable(qb-core-sanitizer-report build-contracts/sanitizer-report/report.cpp
                                                build-contracts/sanitizer-report/report_later.cpp)
        qb_apply_compiler_flags(qb-core-sanitizer-report)
        qb_apply_linker_flags(qb-core-sanitizer-report)
        target_link_libraries(qb-core-sanitizer-report PRIVATE Threads::Threads)
    endif()
    foreach(_qb_report IN LISTS _qb_reports)
        add_test(NAME qb-core-test-unit-sanitizer-report-${_qb_report}
                 COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:qb-core-sanitizer-report>" -DREPORT=${_qb_report}
                         -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/sanitizer-report/expect.cmake")
        set_tests_properties(qb-core-test-unit-sanitizer-report-${_qb_report}
                             PROPERTIES LABELS "tier:unit;module:qb-core" TIMEOUT 150
                                        SKIP_REGULAR_EXPRESSION "sanitizer-report [a-z-]+: SKIPPED")
    endforeach()
endif()
