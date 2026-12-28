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
# qb-io SYSTEM tests — in-process event loop bound to kernel objects (fds, signals,
# loopback socket pair, local TLS/QUIC). NO external daemon.
# REQUIRES ssl|quic compile-gate on QB_HAS_*; REQUIRES network labels loopback tests;
# WINDOWS_EXCLUDE skips POSIX-only raw-syscall harnesses on Windows.
# -----------------------------------------------------------------------------

# --- async-bases (input/output/io CRTP framing over a local loopback socket pair) ---
# Portable: the probes drive the async bases over qb::io::tcp loopback sockets (ephemeral port),
# not raw POSIX pipe()/socketpair() — so it builds and runs on Windows too (was WINDOWS_EXCLUDE).
qb_add_test(MODULE qb-io TIER system NAME async-bases-framing SOURCES async-bases/async-bases-framing.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
# two-io-bases (Huly QB-1284): one object on two io bases -- a file it tails or watches and a socket, an input<> and an output<>.
qb_add_test(MODULE qb-io TIER system NAME two-io-bases        SOURCES async/two-io-bases.cpp              DEPENDS ${PROJECT_NAME} REQUIRES network)
# io-base-not-public (Huly QB-1284): one whose io base is private or protected, built with warnings as errors as a program may be.
qb_add_test(MODULE qb-io TIER system NAME io-base-not-public  SOURCES async/io-base-not-public.cpp        DEPENDS ${PROJECT_NAME} REQUIRES network
            COMPILE_OPTIONS $<IF:$<BOOL:${MSVC}>,/WX,-Werror>)

# --- async (timers / callbacks / event loop / kernel events / connect timeout) ---
qb_add_test(MODULE qb-io TIER system NAME timer-timeout          SOURCES async/timer-timeout.cpp          DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER system NAME callback-dispatch      SOURCES async/callback-dispatch.cpp      DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER system NAME timer-stress           SOURCES async/timer-stress.cpp           DEPENDS ${PROJECT_NAME} LABELS slow)
qb_add_test(MODULE qb-io TIER system NAME event-loop-lifecycle   SOURCES async/event-loop-lifecycle.cpp   DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER system NAME kernel-events          SOURCES async/kernel-events.cpp          DEPENDS ${PROJECT_NAME} LABELS signal)
# closed-descriptor-pass (Huly QB-1283): a pass after a watched descriptor was closed reports what is ready, and waits
# -- on kqueue a kevent() whose changes met an error returned that error alone. POSIX descriptor numbers:
# WINDOWS_EXCLUDE.
qb_add_test(MODULE qb-io TIER system NAME closed-descriptor-pass SOURCES async/closed-descriptor-pass.cpp DEPENDS ${PROJECT_NAME} WINDOWS_EXCLUDE)
# refused-syscall (Huly QB-1284): under a seccomp filter that refuses a call the loop can do without -- epoll_pwait2,
# io_uring_enter --, the loop takes the path it has for a kernel without it, whatever the errno. A seccomp filter is
# Linux's: registered there alone, never as a tick on a system that has none.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    qb_add_test(MODULE qb-io TIER system NAME refused-syscall SOURCES async/refused-syscall.cpp DEPENDS ${PROJECT_NAME})
endif ()
# Huly QB-1283: what the loop contains -- a deferred callable's, a callback's, a pipeline transform's --
# is logged.
if (QB_WITH_LOGGING) # a line to read only with a logger: without one the case would skip, and ctest call it passed
    qb_add_test(MODULE qb-io TIER system NAME contained-exception-log SOURCES async/contained-exception-log.cpp DEPENDS ${PROJECT_NAME})
endif ()
# timer-resolution (Huly QB-1283): a process no one sees -- one with no window, a CI job -- waits the millisecond qb-io's
# static initialisation asks for (Windows 11 ignores an invisible process's request unless it opts out of that power
# throttling), its other throttling kept. A Windows property, registered there alone; serial: a measured wait.
if (WIN32)
    qb_add_test(MODULE qb-io TIER system NAME timer-resolution SOURCES async/timer-resolution.cpp DEPENDS ${PROJECT_NAME} LABELS serial)
endif ()
# event-combined couples signal + FILE-CHANGE (ev::stat/inotify) events and delivers SIGINT via
# `system("kill -2")` (POSIX); the file watcher has no reliable Windows equivalent. Signal handling
# on Windows is already covered by kernel-events (above, not excluded). Hence WINDOWS_EXCLUDE.
qb_add_test(MODULE qb-io TIER system NAME event-combined         SOURCES async/event-combined.cpp         DEPENDS ${PROJECT_NAME} LABELS signal slow WINDOWS_EXCLUDE)
qb_add_test(MODULE qb-io TIER system NAME async-io-plan-contracts SOURCES async/async-io-plan-contracts.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME async-connect-timeout  SOURCES async/async-connect-timeout.cpp  DEPENDS ${PROJECT_NAME} REQUIRES network)
# coroutine runtime split outputs (live in async/ — driven by the scheduler/runners)
qb_add_test(MODULE qb-io TIER system NAME cancellation-awaiters   SOURCES async/cancellation-awaiters.cpp   DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME deadline-combinator     SOURCES async/deadline-combinator.cpp     DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME retry-runner            SOURCES async/retry-runner.cpp            DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME scheduler-runtime       SOURCES async/scheduler-runtime.cpp       DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME scheduler-stress        SOURCES async/scheduler-stress.cpp        DEPENDS ${PROJECT_NAME} LABELS coroutine slow)
qb_add_test(MODULE qb-io TIER system NAME loop-turn-fairness    SOURCES async/loop-turn-fairness.cpp    DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME coroutine-capture-safety SOURCES async/coroutine-capture-safety.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME coroutine-memory-pressure SOURCES async/coroutine-memory-pressure.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine slow)

# --- coroutine (channel async/lifetime / stream sources / timer-sleep / tcp loopback) ---
qb_add_test(MODULE qb-io TIER system NAME coro-timer-sleep       SOURCES coroutine/coro-timer-sleep.cpp       DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME channel-async          SOURCES coroutine/channel-async.cpp          DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME channel-lifetime       SOURCES coroutine/channel-lifetime.cpp       DEPENDS ${PROJECT_NAME} LABELS coroutine asan)
qb_add_test(MODULE qb-io TIER system NAME stream-async-sources   SOURCES coroutine/stream-async-sources.cpp   DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME tcp-connector-loopback SOURCES coroutine/tcp-connector-loopback.cpp DEPENDS ${PROJECT_NAME} REQUIRES network LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME offload                SOURCES coroutine/offload.cpp                DEPENDS ${PROJECT_NAME} LABELS coroutine)
# queued-wake-teardown: a coroutine of a program's own type destroyed at each step of each wait (Huly QB-1292).
qb_add_test(MODULE qb-io TIER system NAME queued-wake-teardown   SOURCES coroutine/queued-wake-teardown.cpp   DEPENDS ${PROJECT_NAME} REQUIRES network LABELS coroutine asan)

# --- tcp (loopback socket surface / connector state machine / async connector / TLS loopback) ---
qb_add_test(MODULE qb-io TIER system NAME tcp-socket-loopback        SOURCES tcp/tcp-socket-loopback.cpp        DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME socket-error-paths         SOURCES tcp/socket-error-paths.cpp         DEPENDS ${PROJECT_NAME} REQUIRES network)
# Huly QB-1284: what a socket call refuses is told as that refusal. ${CMAKE_DL_LIBS}: its own connect() and getaddrinfo() reach the system's through dlsym().
qb_add_test(MODULE qb-io TIER system NAME socket-refusals            SOURCES tcp/socket-refusals.cpp            DEPENDS ${PROJECT_NAME} ${CMAKE_DL_LIBS} REQUIRES network)
if (NOT WIN32) # what is counted is the shutdown() this binary puts before the system's
    qb_add_test(MODULE qb-io TIER system NAME stream-close-calls     SOURCES tcp/stream-close-calls.cpp         DEPENDS ${PROJECT_NAME} ${CMAKE_DL_LIBS} REQUIRES network)
endif ()
qb_add_test(MODULE qb-io TIER system NAME transport-accept-loopback  SOURCES tcp/transport-accept-loopback.cpp  DEPENDS ${PROJECT_NAME} REQUIRES network)
# What qb asks of a TLS session is asked of its own TLS socket: a transport of the program's with members of those names.
qb_add_test(MODULE qb-io TIER system NAME program-transport-names    SOURCES tcp/program-transport-names.cpp    DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME secure-transport-loopback  SOURCES tcp/secure-transport-loopback.cpp  DEPENDS ${PROJECT_NAME} REQUIRES ssl network) # teardown already ordered (client reads the echo, joins, THEN closes); its exclusion mirrored ssl-socket-loopback's and lifts with it (2026-08-29, Huly QB-5) — Windows confirms at the 3.1 validation
qb_add_test(MODULE qb-io TIER system NAME tcp-connector-state-machine SOURCES tcp/tcp-connector-state-machine.cpp DEPENDS ${PROJECT_NAME} REQUIRES network LABELS coroutine)
qb_add_test(MODULE qb-io TIER system NAME connector-async            SOURCES tcp/connector-async.cpp            DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME ssl-socket-loopback        SOURCES tcp/ssl-socket-loopback.cpp        DEPENDS ${PROJECT_NAME} REQUIRES ssl network) # exclusion LIFTED 2026-08-29 (Huly QB-5): the Windows failure was a TEARDOWN RACE, not the busy-poll — the client disconnect()ed while the server thread still sat in the handshake poll (WSAECONNRESET, reported loudly by the de-flaked harness), and a server-side close can RST-purge bytes the client had not drained. Every race-prone case now ends through shared/ssl_fixtures' teardown_rendezvous (both directions, released by the join guard so a fatal ASSERT cannot wedge a join). Proven 30x release + 10x TSan clean on macOS; Windows confirms at the 3.1 validation.
qb_add_test(MODULE qb-io TIER system NAME ssl-context-handshake      SOURCES tcp/ssl-context-handshake.cpp      DEPENDS ${PROJECT_NAME} REQUIRES ssl network) # teardown already ordered (every test joins its server before the client socket destructs); its exclusion mirrored ssl-socket-loopback's and lifts with it (2026-08-29, Huly QB-5)
qb_add_test(MODULE qb-io TIER system NAME ssl-first-connect-errno    SOURCES tcp/ssl-first-connect-errno.cpp    DEPENDS ${PROJECT_NAME} REQUIRES ssl network) # ONE test, alone in its binary: the process's first TLS n_connect must report its errno (Windows: the first SSL_CTX_new cleared WSAGetLastError, so connector::run() read 0 and failed the connect). A single test is the only order --gtest_shuffle cannot change.
qb_add_test(MODULE qb-io TIER system NAME accept-transient-errors        SOURCES tcp/accept-transient-errors.cpp        DEPENDS ${PROJECT_NAME} REQUIRES network WINDOWS_EXCLUDE) # POSIX-only: setrlimit(RLIMIT_NOFILE)/dup to force EMFILE remap
# Huly QB-1383: which errors of an accept() end an acceptor, plain or TLS, and what it does until there is a descriptor
# again. ${CMAKE_DL_LIBS}: its own accept() reaches the system's through dlsym().
qb_add_test(MODULE qb-io TIER system NAME accept-goes-on             SOURCES tcp/accept-goes-on.cpp             DEPENDS ${PROJECT_NAME} ${CMAKE_DL_LIBS} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME io-handler-broadcast-reentrancy SOURCES tcp/io-handler-broadcast-reentrancy.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)

# --- udp (socket options / transport datagram / datagram loopback) ---
qb_add_test(MODULE qb-io TIER system NAME socket-options    SOURCES udp/socket-options.cpp    DEPENDS ${PROJECT_NAME} ${CMAKE_DL_LIBS} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME transport-datagram SOURCES udp/transport-datagram.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME udp-datagram      SOURCES udp/udp-datagram.cpp      DEPENDS ${PROJECT_NAME} REQUIRES network)
# Huly QB-1284: ONE source, three binaries -- its cases wait on purpose, and one binary ran them in 57 s under the sanitizers and 61 s on macOS, half this tier's 120 s. QB_DATAGRAM_CASES names the part each registers (the file's head says which).
qb_add_test(MODULE qb-io TIER system NAME datagram-own-errors SOURCES udp/datagram-own-errors.cpp DEFINES QB_DATAGRAM_CASES=1 DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME datagram-expression SOURCES udp/datagram-own-errors.cpp DEFINES QB_DATAGRAM_CASES=2 DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME datagram-loop       SOURCES udp/datagram-own-errors.cpp DEFINES QB_DATAGRAM_CASES=3 DEPENDS ${PROJECT_NAME} REQUIRES network)
# Huly QB-1284: every spelling the texts give for a datagram object's publish() compiles in the classes they name -- a BUILD witness.
qb_add_test(MODULE qb-io TIER system NAME datagram-spellings SOURCES udp/datagram-spellings.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
# Huly QB-1284: the async headers and what a datagram object's publish(data, x) takes for a
# count, compiled in the DIALECTS that lack a character type -- `char8_t` is no keyword under -fno-char8_t (g++, clang,
# Apple clang) and /Zc:char8_t- (cl, clang-cl), and `wchar_t` is `unsigned short` under MSVC's /Zc:wchar_t-. In the
# default dialect of every tree the guarded `reads_as_a_character` and the unguarded one are the same tokens: without
# these units no suite and no lane reads either guard. Each is an OBJECT library of udp/dialects/{io-alone,dialects}.cpp
# -- compile only: nothing links it, nothing runs it, and it is no test of CTest's --, built with the tests in every
# tree (a target of ALL), with the tests' own warnings. A unit is told its dialect (QB_TEST_DIALECT_*) and does not
# compile in another: a switch that did nothing is no witness. The switch is asked of the compiler first, at qb's
# language level and ALONE (`_qb_io_compiler_takes()`, below). The four compilers of the list below take their switches
# -- g++, clang and clang-cl, Apple clang, cl (`CMAKE_CXX_COMPILER_ID` GNU, Clang, AppleClang, MSVC: the four qb is
# built and tested with, not every compiler cmake/qbCompiler.cmake has a branch for -- Intel's is none of them) --, so
# a check that fails there is a regression of the toolchain or of the check, and FAILS the configure: as a warning it
# left the lane with the witness gone and nothing red, since no lane reads a configure's warnings.
# The error says what is known -- the check failed, asked at this configure or read from the cache --, names
# the log that holds the compiler's own lines and the way through, `-D<the entry>=ON` once that log is read.
# Any other compiler builds that unit in NO dialect, and the configure says so. The answer is CACHED
# (QB_TEST_CXX_TAKES_*), as every check of a configure is, and CMake does not see a compiler changed in place: the id
# and the version it prints are those it identified, and a tree keeps the answers of that compiler until a fresh
# configure (`cmake --fresh`) asks again. A stale answer is never silent, in its three cases: a switch the compiler no
# longer takes stops the build of its unit (its own refusal, or dialect.h where it ignores the switch); a refusal
# cached for one of the four stops the configure, saying how to ask again; and a refusal cached for any other compiler
# is the warning again at every configure -- which a person reads and a lane does not: the reason the four fail.
#
# `_qb_io_compiler_takes(<switch> <cache entry> <asked>)` asks the compiler about ONE switch and about nothing else
# and `<asked>` receives whether THIS configure asked or read the entry from the cache.
# `check_cxx_compiler_flag` answers no for ANY diagnostic its patterns find in the output of its try-compile, and that
# try-compile is given, with the switch, what the user put in the tree's global flags: CMAKE_CXX_FLAGS (CXXFLAGS, a
# toolchain file's), the flags of the configuration it is built in (the one CMAKE_TRY_COMPILE_CONFIGURATION names;
# Debug's under a multi-configuration generator), CMAKE_REQUIRED_FLAGS and CMAKE_REQUIRED_LINK_OPTIONS where a parent
# project left them set, and, since it links, the linker's (CMAKE_EXE_LINKER_FLAGS, LDFLAGS). So a flag of the USER's
# that the compiler warns about read as the SWITCH refused, and the configure stopped on it:
# `-DCMAKE_CXX_FLAGS=-falign-jumps=64` under clang ("optimization flag '-falign-jumps=64' is not supported": the
# performance protocol's own flag), `-Wstrict-prototypes` under g++ ("valid for C/ObjC but not for C++"). Here the
# compiler's flags are empty for the one call -- in this function's scope: nothing of the tree's moves --, and the
# probe is COMPILED, not linked (CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY): the units the answer is for are
# compiled with the switch and nothing is linked for its sake, and a toolchain that links only with the user's flags
# (a sysroot, a linker) answers all the same, where a probe linked without them would fail for the link.
# CMAKE_REQUIRED_FLAGS is one space, not nothing: CMake 4.5's module unsets an empty one and then reads a cache entry
# of that name; CMAKE_REQUIRED_LINK_OPTIONS is empty: a probe that does not link hands it to its archiver. What no
# scope of CMake empties still reaches the probe -- an option in the compiler's own command (`CXX="clang++
# -falign-jumps=64"`) or in its environment (clang's CCC_OVERRIDE_OPTIONS; cl's CL and _CL_), what a toolchain file
# adds with `add_compile_options()` or `add_definitions()` (the file is run again inside the try-compile's own
# project: measured), and, by CMake's documentation alone, the compile options of an imported target a parent
# project left in CMAKE_REQUIRED_LIBRARIES --, which is why a check that fails is reported as a check that failed,
# never as the compiler's refusal.
function(_qb_io_compiler_takes flag accepted asked)
    if (DEFINED ${accepted})
        set(${asked} FALSE PARENT_SCOPE)
    else ()
        set(${asked} TRUE PARENT_SCOPE)
    endif ()
    set(CMAKE_CXX_STANDARD ${QB_CXX_STANDARD}) # the probe at qb's language level (CMP0067), as qb_check_cpp_features()
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    set(CMAKE_CXX_FLAGS "")
    foreach (_configuration IN ITEMS Debug ${CMAKE_TRY_COMPILE_CONFIGURATION}) # the one a try-compile is built in
        string(TOUPPER "${_configuration}" _configuration)
        set(CMAKE_CXX_FLAGS_${_configuration} "")
    endforeach ()
    set(CMAKE_REQUIRED_FLAGS " ")
    set(CMAKE_REQUIRED_LINK_OPTIONS "")
    check_cxx_compiler_flag("${flag}" ${accepted})
endfunction()
# What a failed check of `_qb_io_compiler_takes()` is said with: `qb_failed_flag_check()`'s words (cmake/qbConfig.cmake)
# -- the one function every failed check of a switch in this tree is said with: QB_ENABLE_NATIVE_ARCH's and
# QB_ENABLE_LTO's, in cmake/qbCompiler.cmake, too.
if (TARGET qb-io-test-system-datagram-spellings)
    set(_qb_io_dialect_compilers GNU Clang AppleClang MSVC)
    function(_qb_io_dialect_witness name flag accepted definition)
        _qb_io_compiler_takes("${flag}" ${accepted} _asked)
        if (NOT ${accepted})
            qb_failed_flag_check(_failed "${flag}" ${accepted} ${_asked})
            if (CMAKE_CXX_COMPILER_ID IN_LIST _qb_io_dialect_compilers)
                string(REPLACE ";" ", " _compilers "${_qb_io_dialect_compilers}")
                qb_error_message("${_failed}. The compilers qb builds with (${_compilers}) take the switch, and ${name}, which compiles the async headers in that dialect, would be left out of the tests' build (Huly QB-1284)")
            endif ()
            qb_warning_message("${_failed}. ${name} is NOT built -- nothing in this tree compiles the async headers in that dialect (Huly QB-1284)")
            return()
        endif ()
        add_library(${name} OBJECT udp/dialects/io-alone.cpp udp/dialects/dialects.cpp)
        _qb_apply_target_properties(${name})
        _qb_link_openssl_first(${name})
        _qb_apply_dependencies(${name} "${PROJECT_NAME}")
        target_compile_options(${name} PRIVATE ${flag})
        target_compile_definitions(${name} PRIVATE ${definition})
        set_target_properties(${name} PROPERTIES FOLDER "Tests/qb-io/system")
        qb_apply_test_werror(${name})
        qb_status_message("Dialect witness ${name}: the async headers are compiled with ${flag}")
    endfunction()
    if (MSVC)
        _qb_io_dialect_witness(qb-io-test-dialect-no-char8-t "/Zc:char8_t-" QB_TEST_CXX_TAKES_ZC_CHAR8_T_OFF QB_TEST_DIALECT_NO_CHAR8_T)
        _qb_io_dialect_witness(qb-io-test-dialect-no-wchar-t "/Zc:wchar_t-" QB_TEST_CXX_TAKES_ZC_WCHAR_T_OFF QB_TEST_DIALECT_NO_WCHAR_T)
    else ()
        _qb_io_dialect_witness(qb-io-test-dialect-no-char8-t "-fno-char8_t" QB_TEST_CXX_TAKES_FNO_CHAR8_T QB_TEST_DIALECT_NO_CHAR8_T)
    endif ()
    unset(_qb_io_dialect_compilers)
endif ()
# Huly QB-1284: ONE binary whose translation units DISAGREE on NDEBUG -- a datagram builder is checked against its own pass or not at all, whichever unit's members the linker kept. Two of its units say their own mode, whatever the tree's: debug-unit.cpp undefines NDEBUG before its first header (its members of the builder keep and check a pass), release-unit.cpp defines it -- and must be OPTIMIZED, so that its constructor and its destructor are inlined: the options below, where the tree's mode has none (MSVC's Debug configuration cannot optimize one source -- /RTC1 refuses /O2 --, and the test skips there). The order of SOURCES is the link's: the Debug unit first, so that what the Release unit left out of line is the Debug unit's. The test's probes read what the toolchain made of the two, and it SKIPS, with the reason, where that is not the program it names.
qb_add_test(MODULE qb-io TIER system NAME datagram-mixed-ndebug SOURCES udp/mixed-ndebug/debug-unit.cpp udp/mixed-ndebug/release-unit.cpp udp/datagram-mixed-ndebug.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
if (TARGET qb-io-test-system-datagram-mixed-ndebug)
    set(_qb_release_unit_options "")
    if (NOT MSVC)
        list(APPEND _qb_release_unit_options -O2)
    endif ()
    if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # clang's [[gnu::flatten]] does not reach the builder's constructor through publish() (clang 19 and clang-cl
        # 22: the test skipped); its inliner, asked for more on this one unit, does. An `-mllvm` option is LLVM's own,
        # no interface: clang ends on one it does not know. So it is asked of the compiler first: a clang
        # that does not take it builds the unit as the tree builds it, and the test's probes say what that
        # gave -- it skips, saying so --, where the option given unasked stopped the build of the whole suite. The
        # answer is cached as the dialect switches' is (above): in a tree whose clang took it, a clang changed in place
        # for one that does not is given it all the same -- the build of this unit stops, the compiler naming it --
        # until a fresh configure asks again. And it is asked ALONE, as they are:
        # under `-DCMAKE_CXX_FLAGS=-falign-jumps=64` the check answered no for the user's flag, the unit lost the option
        # and the line below said that clang "refuses" what it took.
        set(_qb_release_unit_inliner -mllvm -inline-threshold=100000)
        string(REPLACE ";" " " _qb_release_unit_inliner_flag "${_qb_release_unit_inliner}")
        _qb_io_compiler_takes("${_qb_release_unit_inliner_flag}" QB_TEST_CXX_TAKES_MLLVM_INLINE_THRESHOLD _qb_release_unit_asked)
        if (QB_TEST_CXX_TAKES_MLLVM_INLINE_THRESHOLD)
            list(APPEND _qb_release_unit_options ${_qb_release_unit_inliner})
        else ()
            qb_failed_flag_check(_qb_release_unit_failed "${_qb_release_unit_inliner_flag}" QB_TEST_CXX_TAKES_MLLVM_INLINE_THRESHOLD ${_qb_release_unit_asked})
            qb_status_message("datagram-mixed-ndebug: ${_qb_release_unit_failed}. Its Release unit is built as the tree builds it")
            unset(_qb_release_unit_failed)
        endif ()
        unset(_qb_release_unit_inliner)
        unset(_qb_release_unit_inliner_flag)
        unset(_qb_release_unit_asked)
    endif ()
    if (_qb_release_unit_options)
        set_source_files_properties(udp/mixed-ndebug/release-unit.cpp PROPERTIES COMPILE_OPTIONS "${_qb_release_unit_options}")
    endif ()
    unset(_qb_release_unit_options)
    # The test's skip is CTest's too, by its exit code: its one case skipped, no case ran, qb's main() exits the
    # no-case-ran code and the entry reads Skipped (its SKIP_RETURN_CODE) -- never by its words, which would read a
    # failure printed beside them as Skipped (Huly QB-1284).
endif ()

# --- tls (loopback TLS text / peer verification / starttls upgrade) ---
qb_add_test(MODULE qb-io TIER system NAME tls-text-roundtrip    SOURCES tls/tls-text-roundtrip.cpp    DEPENDS ${PROJECT_NAME} REQUIRES ssl network)
qb_add_test(MODULE qb-io TIER system NAME tls-peer-verification SOURCES tls/tls-peer-verification.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl network)
qb_add_test(MODULE qb-io TIER system NAME tls-starttls-upgrade  SOURCES tls/tls-starttls-upgrade.cpp  DEPENDS ${PROJECT_NAME} REQUIRES ssl network)
qb_add_test(MODULE qb-io TIER system NAME tls-worker-deadline SOURCES tls/tls-worker-deadline.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl network)
# tls-accept-queue (Huly QB-1284): the thread's OpenSSL error queue around an accept, served or refused; a census of the
# TLS calls that succeed; an accept, and a client's set-up, with each of OpenSSL's allocations refused in turn. Alone in
# its binary: OpenSSL is given the binary's allocator before it allocates. TIMEOUT: 47 s with TSan and OpenSSL 3.0 (QB-1457).
qb_add_test(MODULE qb-io TIER system NAME tls-accept-queue SOURCES tls/tls-accept-queue.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl network TIMEOUT 300)
# tls-client-setup-queue (Huly QB-1284): what a program left in the thread's OpenSSL error queue, read back after each
# door of a client's set-up, served and refused. It calls nothing 3.3.0 lacks: the same file is run on 3.3.0.
qb_add_test(MODULE qb-io TIER system NAME tls-client-setup-queue SOURCES tls/tls-client-setup-queue.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl network)

# --- session (text/binary command loopback / json / text protocol roundtrip) ---
# Every suite that runs a native QUIC server links qb-io's hooks variant INSTEAD of qb-io (src/qb/io's CMakeLists.txt,
# Huly QB-1284): the server's oracle checks each listener call of theirs in every build type, and the two that call a
# hook (quic-handshake, quic-native-alloc-failure) run every case wherever QUIC and the tests are built. The six are
# those a listener holding connections is checked in (a probe of the oracle, run on every suite of QUIC code):
# quic-handshake, quic-native-alloc-failure, quic-endpoint-loop, quic-endpoint-static-exit, session-json and
# text-session-loopback. quic-adapter's endpoints run on mock backends: it links qb-io.
set(_qb_io_with_hooks ${PROJECT_NAME})
if (TARGET qb-io-quic-test-hooks)
    set(_qb_io_with_hooks qb-io-quic-test-hooks)
endif ()
qb_add_test(MODULE qb-io TIER system NAME text-session-loopback SOURCES session/text-session-loopback.cpp DEPENDS ${_qb_io_with_hooks} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME session-json          SOURCES session/session-json.cpp          DEPENDS ${_qb_io_with_hooks} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME read-suspension       SOURCES session/read-suspension.cpp       DEPENDS ${PROJECT_NAME} REQUIRES network)
# Huly QB-1284: output a write pass leaves queued is watched for on a stream transport too -- a handler's raw out() build past the socket's send buffer arrives whole, the peer only reading (over TCP, and over TLS as pins).
qb_add_test(MODULE qb-io TIER system NAME raw-output-drains     SOURCES session/raw-output-drains.cpp     DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME own-end               SOURCES session/own-end.cpp               DEPENDS ${PROJECT_NAME} REQUIRES network) # Huly QB-1424
qb_add_test(MODULE qb-io TIER system NAME text-protocol-roundtrip SOURCES session/text-protocol-roundtrip.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME program-operations SOURCES session/program-operations.cpp DEPENDS ${PROJECT_NAME} REQUIRES network) # Huly QB-1284
qb_add_test(MODULE qb-io TIER system NAME program-registry      SOURCES session/program-registry.cpp      DEPENDS ${PROJECT_NAME} REQUIRES network) # Huly QB-1284
qb_add_test(MODULE qb-io TIER system NAME varint-netstring-roundtrip SOURCES session/varint-netstring-roundtrip.cpp DEPENDS ${PROJECT_NAME} REQUIRES network) # Huly QB-80
# --- io (blocking + async file ops, the logger at a fork's exit) / quic (native + loopback handshake) ---
qb_add_test(MODULE qb-io TIER system NAME file-blocking-io SOURCES io/file-blocking-io.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER system NAME logger-fork-exit SOURCES io/logger-fork-exit.cpp DEPENDS ${PROJECT_NAME})
# A library that carries qb-io replaces its log from the constructor of a global object, while it is loaded (Huly QB-1331).
if (QB_WITH_LOGGING)
    qb_add_test(MODULE qb-io TIER system NAME logger-library-load SOURCES io/logger-library-load.cpp)
    set(_qb_log_test qb-io-test-system-logger-library-load)
    add_library(${_qb_log_test}-library SHARED io/logger-library-load-library.cpp)
    add_library(${_qb_log_test}-plugin SHARED io/logger-library-load-plugin.cpp)
    foreach (_qb_log_library IN ITEMS ${_qb_log_test}-library ${_qb_log_test}-plugin)
        _qb_apply_target_properties(${_qb_log_library}) # the tree's flags: compile and link
        qb_apply_test_werror(${_qb_log_library})
        _qb_set_runtime_output_dir(${_qb_log_library} "${CMAKE_BINARY_DIR}/bin/tests") # beside the DLLs qb-io needs
        add_dependencies(${_qb_log_test} ${_qb_log_library})
    endforeach ()
    target_link_libraries(${_qb_log_test}-library PRIVATE ${PROJECT_NAME})
    target_link_libraries(${_qb_log_test}-plugin PRIVATE ${_qb_log_test}-library)
    target_compile_definitions(${_qb_log_test} PRIVATE QB_TEST_LIBRARY="$<TARGET_FILE:${_qb_log_test}-library>"
                                                       QB_TEST_PLUGIN="$<TARGET_FILE:${_qb_log_test}-plugin>")
    target_link_libraries(${_qb_log_test} PRIVATE ${CMAKE_DL_LIBS})
endif ()
qb_add_test(MODULE qb-io TIER system NAME descriptor-inheritance SOURCES io/descriptor-inheritance.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME socket-static-storage SOURCES io/socket-static-storage.cpp DEPENDS ${PROJECT_NAME} REQUIRES network) # Huly QB-1331
if (WIN32)
    qb_add_test(MODULE qb-io TIER system NAME winsock-extensions SOURCES io/winsock-extensions.cpp DEPENDS ${PROJECT_NAME} REQUIRES network) # Huly QB-1357
endif ()
# The quic label selects every entry that runs QUIC code (Huly QB-1284). An entry with cases for a build without QUIC
# stays registered there and carries the label only where QUIC is built; one with none REQUIRES quic.
set(_qb_quic_label "")
if (QB_HAS_QUIC)
    set(_qb_quic_label quic)
endif ()
# quic-handshake: without QUIC, its two availability cases (the build says no QUIC; connect() throws).
qb_add_test(MODULE qb-io TIER system NAME quic-handshake   SOURCES quic/quic-handshake.cpp DEPENDS ${_qb_io_with_hooks} REQUIRES network LABELS ${_qb_quic_label})
qb_add_test(MODULE qb-io TIER system NAME quic-endpoint-loop SOURCES quic/quic-endpoint-loop.cpp DEPENDS ${_qb_io_with_hooks} REQUIRES quic ssl network)
# The same source registered again over qb-io, the target that installs -- no hook, no oracle; it calls no hook: the one
# suite of qb's own that runs a native QUIC server end to end (a handshake, streams both ways, closes told to both sides,
# a listener closed with connections open) over the library a consumer links (Huly QB-1284).
qb_add_test(MODULE qb-io TIER system NAME quic-endpoint-loop-shipped SOURCES quic/quic-endpoint-loop.cpp DEPENDS ${PROJECT_NAME} REQUIRES quic ssl network)
# Huly QB-1246: close() no longer arms its timer, so an endpoint with static storage -- closed after its thread's loop -- ends cleanly at exit.
qb_add_test(MODULE qb-io TIER system NAME quic-endpoint-static-exit SOURCES quic/quic-endpoint-static-exit.cpp DEPENDS ${_qb_io_with_hooks} REQUIRES quic ssl network LABELS coroutine)
# Huly QB-1283: a native send whose allocations fail says what it did -- operator new replaced, in
# memory. Alone in its binary, not under the sanitizers of clang off Apple whose runtime defines those functions: it
# replaces the global allocation functions, each a duplicate definition of that runtime's own (close-after-peer-alloc's
# gate below says which, and why; without it this binary's link failed the sanitize-thread lane's build, none of its
# tests ran).
if (NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT APPLE
         AND (QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address"))))
    qb_add_test(MODULE qb-io TIER system NAME quic-native-alloc-failure SOURCES quic/quic-native-alloc-failure.cpp DEPENDS ${_qb_io_with_hooks} REQUIRES quic ssl)
endif ()
unset(_qb_io_with_hooks)

# -----------------------------------------------------------------------------
# Generate self-signed SSL certificates for the loopback-TLS tests (re-pointed to the
# migrated target names). Tests load cert.pem/key.pem from their bin dir.
# -----------------------------------------------------------------------------
if (QB_HAS_SSL)
    set(SSL_CERT_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/cert.pem")
    set(SSL_KEY_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/key.pem")
    # The openssl command of the OpenSSL qb found, before one on PATH (cmake/qbOpenSSL.cmake, Huly QB-1175); what it was
    # chosen from goes to qb-io-test-unit-openssl-command, which makes the choice again.
    set(_qb_openssl_defined FALSE) # OPENSSL_EXECUTABLE as the choice finds it: a variable or the cache entry, and the
    if(DEFINED OPENSSL_EXECUTABLE) # entry with its help string
        set(_qb_openssl_defined TRUE)
    endif()
    set(_qb_openssl_named "${OPENSSL_EXECUTABLE}")
    set(_qb_openssl_cached_defined FALSE)
    if(DEFINED CACHE{OPENSSL_EXECUTABLE})
        set(_qb_openssl_cached_defined TRUE)
    endif()
    set(_qb_openssl_cached "$CACHE{OPENSSL_EXECUTABLE}")
    get_property(_qb_openssl_help CACHE OPENSSL_EXECUTABLE PROPERTY HELPSTRING)
    set(_qb_openssl_chosen "<none>") # what qb last wrote there
    if(DEFINED CACHE{_QB_OPENSSL_COMMAND_CHOSEN})
        set(_qb_openssl_chosen "$CACHE{_QB_OPENSSL_COMMAND_CHOSEN}")
    endif()
    _qb_openssl_command(OPENSSL_EXECUTABLE _qb_openssl_by_hand)
    if (OPENSSL_EXECUTABLE)
        execute_process(COMMAND ${OPENSSL_EXECUTABLE} version -v
                OUTPUT_VARIABLE OPENSSL_VERSION_OUTPUT ERROR_VARIABLE OPENSSL_VERSION_ERROR
                OUTPUT_STRIP_TRAILING_WHITESPACE)
        string(REGEX MATCH "([0-9]+)\\.([0-9]+)\\.([0-9]+)" _ "${OPENSSL_VERSION_OUTPUT}")
        if ((CMAKE_MATCH_1 GREATER 1) OR (CMAKE_MATCH_1 EQUAL 1 AND CMAKE_MATCH_2 GREATER 1) OR
            (CMAKE_MATCH_1 EQUAL 1 AND CMAKE_MATCH_2 EQUAL 1 AND CMAKE_MATCH_3 GREATER_EQUAL 1))
            set(OPENSSL_CERT_COMMAND ${OPENSSL_EXECUTABLE} req -x509 -newkey rsa:2048
                    -keyout ${SSL_KEY_OUTPUT} -out ${SSL_CERT_OUTPUT} -days 365 -nodes
                    -subj "/CN=localhost/O=QB Tests/C=US" -addext "subjectAltName = DNS:localhost")
        else ()
            set(OPENSSL_CERT_COMMAND ${OPENSSL_EXECUTABLE} req -x509 -newkey rsa:2048
                    -keyout ${SSL_KEY_OUTPUT} -out ${SSL_CERT_OUTPUT} -days 365 -nodes
                    -subj "/CN=localhost/O=QB Tests/C=US")
        endif ()
        add_custom_command(OUTPUT ${SSL_CERT_OUTPUT} ${SSL_KEY_OUTPUT}
                COMMAND ${OPENSSL_CERT_COMMAND}
                COMMENT "Generating self-signed SSL certificate for tests" VERBATIM)
        add_custom_target(generate_ssl_certs DEPENDS ${SSL_CERT_OUTPUT} ${SSL_KEY_OUTPUT})
        set(TEST_CERT_DIR "${CMAKE_BINARY_DIR}/bin/tests")
        file(MAKE_DIRECTORY ${TEST_CERT_DIR})
        # BYPRODUCTS, because this POST_BUILD is the ONLY writer of bin/tests/{cert,key}.pem on
        # a host with openssl (qb_setup_test_resources drops its flat copy when this target
        # exists -- see the single-writer argument in qbFunctions.cmake). Undeclared, those two
        # files were not nodes in the ninja graph: `ninja -t clean` left them, so a certificate
        # from an earlier configuration survived a clean and could satisfy a later SSL run.
        # Declaring them also makes a reintroduced second writer a generate-time error rather
        # than a race that has to be argued about.
        add_custom_command(TARGET generate_ssl_certs POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy ${SSL_CERT_OUTPUT} ${SSL_KEY_OUTPUT} ${TEST_CERT_DIR}/
                BYPRODUCTS "${TEST_CERT_DIR}/cert.pem" "${TEST_CERT_DIR}/key.pem"
                COMMENT "Copying SSL certificates to test binary directory")
        foreach (_ssl_dep qb-io-test-system-ssl-socket-loopback
                qb-io-test-system-secure-transport-loopback
                qb-io-test-system-tls-text-roundtrip
                qb-io-test-system-read-suspension
                qb-io-test-system-raw-output-drains
                qb-io-test-system-own-end
                qb-io-test-system-tls-peer-verification
                qb-io-test-system-tls-starttls-upgrade
                qb-io-test-system-session-json
                qb-io-test-system-tls-worker-deadline
                qb-io-test-system-text-session-loopback
                qb-io-test-system-quic-handshake
                qb-io-test-system-quic-endpoint-loop
                qb-io-test-system-quic-endpoint-loop-shipped
                qb-io-test-system-quic-endpoint-static-exit
                qb-io-test-system-quic-native-alloc-failure
                qb-io-test-system-socket-refused-allocation)
            if (TARGET ${_ssl_dep})
                add_dependencies(${_ssl_dep} generate_ssl_certs)
            endif ()
        endforeach ()
        qb_status_message("SSL certificate generation enabled (${OPENSSL_VERSION_OUTPUT}, ${OPENSSL_EXECUTABLE})")
    else ()
        if(_qb_openssl_by_hand)
            qb_status_message("OPENSSL_EXECUTABLE is set to '${OPENSSL_EXECUTABLE}': skipping certificate generation")
        else()
            qb_status_message("No openssl command that makes a certificate here: skipping certificate generation")
        endif()
    endif ()
    # The command used is the one already set, else the first that makes a certificate of the found OpenSSL's, the
    # default search's and PATH's -- none, generation skipped (Huly QB-1175): the test, registered either way, is handed
    # what the choice was made from -- OPENSSL_EXECUTABLE and its cache entry as they were, qb's own help string and
    # last choice, this configure's own two searches -- not its verdict, and the command the generator runs.
    set(_qb_openssl_generator "")
    if(OPENSSL_CERT_COMMAND)
        list(GET OPENSSL_CERT_COMMAND 0 _qb_openssl_generator)
    endif()
    set(_qb_openssl_where "")
    if(CMAKE_CROSSCOMPILING)
        set(_qb_openssl_where NO_CMAKE_FIND_ROOT_PATH)
    endif()
    find_program(_qb_openssl_default openssl ${_qb_openssl_where} NO_CACHE)
    find_program(_qb_openssl_path openssl NO_CMAKE_PATH NO_CMAKE_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH
                 NO_CMAKE_FIND_ROOT_PATH NO_CACHE)
    add_test(NAME qb-io-test-unit-openssl-command
             COMMAND "${CMAKE_COMMAND}" "-DUSED=${OPENSSL_EXECUTABLE}" "-DBY_HAND=${_qb_openssl_by_hand}"
                     "-DOPENSSL_INCLUDE_DIR=${OPENSSL_INCLUDE_DIR}" "-DVARIABLE=${_qb_openssl_named}"
                     "-DVARIABLE_DEFINED=${_qb_openssl_defined}" "-DCACHED=${_qb_openssl_cached}"
                     "-DCACHED_DEFINED=${_qb_openssl_cached_defined}" "-DCACHED_HELP=${_qb_openssl_help}"
                     "-DOWN_HELP=${_QB_OPENSSL_COMMAND_HELP}" "-DCHOSEN=${_qb_openssl_chosen}"
                     "-DGENERATOR=${_qb_openssl_generator}"
                     "-DDEFAULT=${_qb_openssl_default}" "-DPATH_ONLY=${_qb_openssl_path}"
                     "-DCROSSCOMPILING=${CMAKE_CROSSCOMPILING}"
                     "-DPROBE_DIR=${CMAKE_CURRENT_BINARY_DIR}/openssl-command-probe"
                     -P "${QB_ROOT_DIR}/tests/io/unit/build-contracts/openssl-command.cmake")
    set_tests_properties(qb-io-test-unit-openssl-command PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 240)
    unset(_qb_openssl_where)
    unset(_qb_openssl_default)
    unset(_qb_openssl_path)
    unset(_qb_openssl_by_hand)
    unset(_qb_openssl_named)
    unset(_qb_openssl_generator)
    unset(_qb_openssl_defined)
    unset(_qb_openssl_cached_defined)
    unset(_qb_openssl_cached)
    unset(_qb_openssl_help)
    unset(_qb_openssl_chosen)
endif ()

# A teardown completes when a handler throws, or when an acceptor has none (Huly QB-256).
qb_add_test(MODULE qb-io TIER system NAME teardown-throwing-handlers SOURCES tcp/teardown-throwing-handlers.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
qb_add_test(MODULE qb-io TIER system NAME handler-throws SOURCES tcp/handler-throws.cpp DEPENDS ${PROJECT_NAME} REQUIRES network) # Huly QB-1283

# A connect falls back through a list of addresses (Huly QB-164): the async connector, callback and coroutine
# forms, past a refused address and within an attempt's share of the deadline past a silent one; a socket handed
# over open gets one attempt; TLS falls back on TCP only and a TLS failure is final; the blocking twins. Serial: the
# deadline case connects to a loopback port it closed, which a sibling binding port 0 could be handed meanwhile (Huly
# QB-1284).
qb_add_test(MODULE qb-io TIER system NAME connect-fallback SOURCES tcp/connect-fallback.cpp DEPENDS ${PROJECT_NAME} REQUIRES network LABELS serial)

# A callback connect owns the completion it is given, or does not compile (Huly QB-1284): a callable given by its name is
# copied -- its scope may end before the answer --, a temporary is moved in, std::ref shares the caller's object. Which
# names a door may own, and the refusal of the others: qb-io-test-unit-owned-callable and its build contracts. The six
# doors of tcp/connector.h, the two STARTTLS ones where the build has TLS.
qb_add_test(MODULE qb-io TIER system NAME connect-callable SOURCES tcp/connect-callable.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)

# A listener's TLS context replaced while it serves (Huly QB-205): the next accept presents the new certificate,
# a connection accepted before keeps its own, a context that failed to load is refused.
qb_add_test(MODULE qb-io TIER system NAME tls-context-reload SOURCES tls/tls-context-reload.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl network)

# OCSP through qb::io::ssl::Context's typed callbacks (Huly QB-83): the staple reaches the client check byte for byte,
# the check decides, every typed callback that throws fails closed, a typed callback and its raw setter share one slot.
qb_add_test(MODULE qb-io TIER system NAME tls-ocsp-callbacks SOURCES tls/tls-ocsp-callbacks.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl network)

# SO_REUSEPORT asked for by name (Huly QB-78): reuse_address shares no port any more, reuse_port and the listen option
# share one only when every listener asked, Windows refuses with ENOPROTOOPT, and Linux balances the accept.
qb_add_test(MODULE qb-io TIER system NAME listen-reuse-port SOURCES tcp/listen-reuse-port.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)

# The offload pool's lazy start and its sizing (Huly QB-69), ALONE in its binary: the pool is process-wide and starts
# once, so the case needs a process nothing has offloaded from -- and ctest shuffles a binary's cases (QB_TESTS_SHUFFLE),
# which made "first in offload.cpp" fail whenever another case drew the earlier slot.
qb_add_test(MODULE qb-io TIER system NAME offload-pool SOURCES coroutine/offload-pool.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)

# CoroutineScheduler::dump() and the opt-in suspension tracking (Huly QB-71): off by default the roots by name, on
# every awaiter's kind, chains root -> leaf, records that age and go with their coroutine, names that go with their frame.
qb_add_test(MODULE qb-io TIER system NAME suspension-tracking SOURCES coroutine/suspension-tracking.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)

# A standalone io object's dispose() ends the transport its connection ended with (Huly QB-1060): after a
# disconnect() the peer reads EOF and nothing is reset, unread input included; a peer's EOF leaves no CLOSE_WAIT
# socket; a hook that closes the transport again closes nothing else.
qb_add_test(MODULE qb-io TIER system NAME standalone-dispose-ends-transport SOURCES tcp/standalone-dispose-ends-transport.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
# A standalone io object derived from destructible_in_handlers<T> may be destroyed in any of its handlers: on(message),
# pending_read, eof, eos, pending_write, disconnected, dispose, its own timer, a handler that throws after it --: nothing
# of it is read after the handler that destroyed it (a use-after-free under ASan in 3.3 and before); an object that is
# not derived from it is destroyed in on(event::dispose&&) as before. The TLS places are in tls-read-wants-write.
qb_add_test(MODULE qb-io TIER system NAME destroyed-in-handler SOURCES tcp/destroyed-in-handler.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
# A standalone object that ends its own connection gives its descriptor to its thread's loop, which closes it after
# the peer -- on the peer's EOF, an error, linger() or 16 MiB dropped, at most 64 at a time -- so a peer that keeps
# writing is cut instead of blocked for ever and the object's last bytes survive its destruction or its reconnection;
# a size guard or a linger of zero closes at once; an acceptor and a datagram object keep their socket (Huly QB-1270).
qb_add_test(MODULE qb-io TIER system NAME close-after-peer SOURCES tcp/close-after-peer.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
# The loop's side of that close: a blocking run() returns when the last closing socket is gone, the bound runs on the
# loop, a thread that ends closes what its loop held, and the number the loop closes is heard again by the connection
# that takes it -- the file to run under each QB_EV_BACKEND, which its fixture asserts (Huly QB-1270).
qb_add_test(MODULE qb-io TIER system NAME close-after-peer-loop SOURCES tcp/close-after-peer-loop.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
# A TLS socket that gives its descriptor away detaches its SSL object from it: a write on the transport afterwards
# reaches nothing, where it wrote a TLS record of the ended connection into whichever socket took the number (Huly QB-1270).
qb_add_test(MODULE qb-io TIER system NAME close-after-peer-tls SOURCES tcp/close-after-peer-tls.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl network)
# A TLS connection this side ends tells its peer so: one close_notify before the FIN, never awaited, read by a raw
# OpenSSL peer as a clean end where 3.3 gave it an unexpected EOF -- every own-ended close, a session's lingering close
# included; none when the peer ended it, before the handshake, or when queued output is dropped; a socket that cannot
# take the alert is closed without it; and a saved session resumes after either side closed (Huly QB-1270).
qb_add_test(MODULE qb-io TIER system NAME tls-close-notify SOURCES tls/tls-close-notify.cpp DEPENDS ${PROJECT_NAME} ${CMAKE_DL_LIBS} REQUIRES ssl network)
# A server that refuses a client's TLS handshake lets it read the alert that says why, whatever the client was sending, on
# a loop and outside one; what the loop holds for refused clients keeps its bounds (Huly QB-1414).
qb_add_test(MODULE qb-io TIER system NAME tls-refused-handshake SOURCES tls/tls-refused-handshake.cpp DEPENDS ${PROJECT_NAME} ${CMAKE_DL_LIBS} REQUIRES ssl network)
# The TLS categories read by a static destroyed after OpenSSL's own teardown (a death test's child).
qb_add_test(MODULE qb-io TIER system NAME tls-message-static-exit SOURCES tls/tls-message-static-exit.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl network)
# A module that carries qb-io, loaded with dlopen() and closed: OpenSSL is left nothing of it to call at exit (Huly
# QB-1284). POSIX: the module is a MODULE library of its own, with qb-io linked in, its path given to the case.
if (NOT WIN32)
    qb_add_test(MODULE qb-io TIER system NAME tls-module-unload SOURCES tls/tls-module-unload.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl)
    if (TARGET qb-io-test-system-tls-module-unload)
        add_library(qb-io-test-system-tls-module-unload-module MODULE tls/tls-module-unload-module.cpp)
        _qb_apply_target_properties(qb-io-test-system-tls-module-unload-module) # the tree's flags: compile and link
        qb_apply_test_werror(qb-io-test-system-tls-module-unload-module)
        target_link_libraries(qb-io-test-system-tls-module-unload-module PRIVATE ${PROJECT_NAME})
        add_dependencies(qb-io-test-system-tls-module-unload qb-io-test-system-tls-module-unload-module)
        target_compile_definitions(qb-io-test-system-tls-module-unload
                                   PRIVATE QB_TEST_MODULE="$<TARGET_FILE:qb-io-test-system-tls-module-unload-module>")
        target_link_libraries(qb-io-test-system-tls-module-unload PRIVATE ${CMAKE_DL_LIBS})
    endif ()
endif ()
# A TLS read that must write first -- a ClientHello answering a HelloRequest, a server's answer to a client's
# renegotiation, a post-handshake Certificate -- goes on when the socket can take that write: the io objects watch
# writability for it and read again, where they waited for readability and the connection stalled (Huly QB-1270).
qb_add_test(MODULE qb-io TIER system NAME tls-read-wants-write SOURCES tls/tls-read-wants-write.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl network)
# Where the close after the peer meets the end of a thread's loop (Huly QB-1270 with QB-1246): a connection a coroutine
# frame ends while its thread's listener is destroyed is closed by that teardown, one an object with static storage
# ends after it is closed in the call (a child process), one handed over on a thread with no loop builds it, and
# clear() closes as many closing sockets as a loop may hold.
qb_add_test(MODULE qb-io TIER system NAME close-after-peer-teardown SOURCES tcp/close-after-peer-teardown.cpp DEPENDS ${PROJECT_NAME} REQUIRES network LABELS coroutine)
# Each of the three allocations of a closing socket's node fails in turn: closed at once, nothing left registered.
# Alone in its binary: it replaces the global allocation functions (Huly QB-1270) -- which four of clang's sanitizers
# cannot link off Apple: there each runtime is a static archive that defines every form STRONG (`nm`: T), and each
# replaced one is a duplicate definition -- ThreadSanitizer (clang-22, libclang_rt.tsan_cxx, the sanitize-thread lane),
# MemorySanitizer (clang 19, libclang_rt.msan_cxx), DataFlowSanitizer (libclang_rt.dfsan) and LeakSanitizer alone
# (libclang_rt.lsan, its allocator's own object), the string test meeting the same. With AddressSanitizer
# or its hardware twin, LeakSanitizer is theirs, whose forms are weak (asan_cxx, hwasan_cxx: W): a replacement wins. A
# capability gate, not a skip: g++'s sanitizers and Apple's (shared runtimes, measured: 2 / 2 on the macOS image), ASan
# and every other build run it.
if (NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT APPLE
         AND (QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address"))))
    qb_add_test(MODULE qb-io TIER system NAME close-after-peer-alloc SOURCES tcp/close-after-peer-alloc.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
    # A buffer the system refuses to grow (Huly QB-1284): the read, the publish or the file answers ENOMEM, its session
    # alone ends, one that grows in the same pass is served. It replaces the same functions.
    qb_add_test(MODULE qb-io TIER system NAME refused-growth SOURCES session/refused-growth.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
endif ()
# A server session that ends its own connection with everything written is released at once and its descriptor
# closes after the peer, on the loop; one that lingered, has output queued, was ended by its size guard or has a
# linger of zero closes with the session; close_after_deliver() lingers in time alone (a peer still sending 64 MiB
# reads the reply); a disposed session somebody still holds -- io, input or output -- is not dispatched (Huly QB-1270).
qb_add_test(MODULE qb-io TIER system NAME session-close-after-peer SOURCES tcp/session-close-after-peer.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
# The loop's closes at the descriptor limit -- never above their cap under a limit of 256, given back at once to a
# connect or an accept that EMFILE refuses -- and over AF_UNIX stream sockets (Huly QB-1270).
qb_add_test(MODULE qb-io TIER system NAME close-after-peer-posix SOURCES tcp/close-after-peer-posix.cpp DEPENDS ${PROJECT_NAME} REQUIRES network WINDOWS_EXCLUDE) # POSIX-only: fork, setrlimit(RLIMIT_NOFILE)

# The standalone loop drivers park in the backend instead of sleeping blind (Huly QB-1103): a reply ends
# run_until's and run_sync's idle park at poll latency (the median of 200 loopback round trips awaited on
# the loop is under 500 us, against ~2 ms on the Windows base), and a loop holding one idle io watcher makes
# at most two iterations per millisecond under run_until and run_for (ev_iteration, against ~9 per
# millisecond under the 50 us sleep on Linux and a hot spin under run_for). Serial: medians and wake
# counts are read on a quiet process.
qb_add_test(MODULE qb-io TIER system NAME loop-drivers-park SOURCES async/loop-drivers-park.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine serial REQUIRES network)

# The async connector's deadline is on the monotonic clock (Huly QB-1194): the time of day is injected into the
# connector this file instantiates (its ev_time() reads), never changed on the system; a step forward does not cut
# the deadline short, a step back does not extend it, a timeout past the clock's end is none.
qb_add_test(MODULE qb-io TIER system NAME connector-clock SOURCES tcp/connector-clock.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
# A connect that has ended -- connected, refused, past its deadline -- leaves no timer on the loop.
qb_add_test(MODULE qb-io TIER system NAME connector-timers SOURCES tcp/connector-timers.cpp DEPENDS ${PROJECT_NAME} REQUIRES network LABELS serial)
# Each allocation of a connect's start fails in turn: thrown out of run(), nothing of the connect left on the loop. Alone
# in its binary, it replaces the global allocation functions: uri-alloc's gate (tests/io/unit), its MSVC Debug clause too.
if (NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT APPLE
         AND (QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address")))
    AND NOT (MSVC AND CMAKE_BUILD_TYPE STREQUAL "Debug"))
    qb_add_test(MODULE qb-io TIER system NAME connector-alloc SOURCES tcp/connector-alloc.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
    # Each allocation of a socket's call fails in turn: an error or std::bad_alloc, never the program's end. The same gate.
    qb_add_test(MODULE qb-io TIER system NAME socket-refused-allocation SOURCES tcp/socket-refused-allocation.cpp DEPENDS ${PROJECT_NAME} REQUIRES network)
endif ()
# Huly QB-1284: the loop's kill of the connector's watcher at every moment of a connect.
qb_add_test(MODULE qb-io TIER system NAME connector-kill SOURCES tcp/connector-kill.cpp DEFINES "QB_TEST_EV_SOURCE_DIR=\"${QB_ROOT_DIR}/src/qb/ev\"" DEPENDS ${PROJECT_NAME} REQUIRES ssl network)

# with_timeout's time left is measured on the loop's clock (Huly QB-1194): both times of day it could read -- the
# loop's (through qev's ev_now_set) and the system's (the ev_time() this file compiles) -- are injected, never changed
# on the system; a step back does not lengthen an idle timeout, a step forward does not shorten it.
qb_add_test(MODULE qb-io TIER system NAME timeout-clock SOURCES async/timeout-clock.cpp DEPENDS ${PROJECT_NAME})
# timeout-handler (Huly QB-1284): what with_timeout does around its handler -- an activity whose timeout a fire found
# elapsed is spent before the handler runs, and the catch that arms a server's timer again reads nothing of a server
# its handler ended (the listener says whether it lives).
qb_add_test(MODULE qb-io TIER system NAME timeout-handler SOURCES async/timeout-handler.cpp DEPENDS ${PROJECT_NAME})

# -----------------------------------------------------------------------------
# Per-backend libev event-loop test matrix (OPT-IN: QB_IO_EV_TEST_BACKENDS), re-pointed to
# the migrated target names. See the original block for rationale + valid backend values.
# Kept LAST in this file: it re-registers targets declared above it, and `if (TARGET ...)`
# passes over a target declared below it without a word, as it does over one whose REQUIRES
# gate is off.
# -----------------------------------------------------------------------------
if (QB_IO_EV_TEST_BACKENDS)
    # event-loop-lifecycle carries the matrix's anti-vacuity guard (Huly QB-81): its
    # ResolveBackendFlagsHonoursTheMatrixEnvironment case reads the QB_EV_BACKEND this variant
    # sets and FAILS if the named backend is not compiled in or did not come up at runtime --
    # the sensitive binaries never check, so without it a variant whose backend fell back
    # to auto would pass while testing another backend than the one its name promises.
    # connector-clock and timeout-clock (Huly QB-1194) hold a connect deadline and a timeout's
    # time left on the monotonic clock: each runs under every backend's wait.
    # A binary of this file is here when its cases RUN on the loop an object that moves its watcher to writability and
    # back -- a datagram object (`transport::udp` under async::io, input or output), which for an AF_UNIX head also
    # feeds its loop a pass and keeps a later try on a timer, or a QUIC endpoint, which keeps one after a failed drain
    # (Huly QB-1284) --: each backend must serve those moves. Of the binaries of a datagram socket, those named in below
    # for that reason (close-after-peer, in for another, runs a datagram object too); measured on macOS by a select
    # backend that tells each move to writability. CI runs the matrix on the Linux rows (epoll, io_uring) and on the
    # macOS row (select, poll: kqueue is its default) of the `cmake` lane; the QUIC members on the macOS row alone, the
    # one that builds QUIC.
    #   datagram-own-errors, datagram-expression, datagram-loop (one source, three parts): in, each part runs them.
    #   datagram-spellings: in, what each spelling publishes leaves through the loop.
    #   text-session-loopback: in, its TextSessionUdp cases run a udp::server and client that answer through a publish.
    #   quic-endpoint-loop, quic-native-alloc-failure: in, an endpoint's flush past its batch budget and a drain that
    #     failed wait for writability; REQUIRES quic ssl gates each, and its variants with it: no target, no variant.
    #   quic-handshake, quic-endpoint-static-exit: out, no case of theirs moves an endpoint's watcher to writability.
    #   transport-datagram, udp-datagram, socket-options: out, they drive the transport or the socket themselves and
    #     no case runs a loop (transport-datagram's one async case makes two objects it never starts).
    #   datagram-mixed-ndebug: out, as it was when a variant could not carry its skip; a variant carries the
    #     no-case-ran code now (below), and whether it joins is not decided here.
    #   qb-core's actor-udp-datagrams runs a datagram object on a core's loop: this file's matrix reaches no other's.
    # close-after-peer, close-after-peer-loop and session-close-after-peer (Huly QB-1270): the loop closes a
    # descriptor number that the system hands out again at once, and a second watcher is started on a number
    # whose first watcher was stopped in the same pass -- each backend must hear the new socket.
    # tls-close-notify (Huly QB-1270): the alert is written before the descriptor goes to the loop, and the
    # loop then reads what a TLS peer answers as bytes -- each backend must hear that socket to its EOF.
    # tls-read-wants-write (Huly QB-1270): a TLS read that must write first moves its watcher from readability to
    # writability and back, and is fed the read again in the pass it modified it -- each backend must hear the change.
    # closed-descriptor-pass (Huly QB-1283): a watcher stopped and its descriptor closed, or its number taken again,
    # before the next pass -- each backend must still report what is ready in that pass, and wait in a blocking one.
    set(QB_IO_BACKEND_SENSITIVE_TESTS
            qb-io-test-system-tcp-socket-loopback
            qb-io-test-system-async-bases-framing
            qb-io-test-system-async-connect-timeout
            qb-io-test-system-session-json
            qb-io-test-system-tls-worker-deadline
            qb-io-test-system-offload
            qb-io-test-system-connector-clock
            qb-io-test-system-timeout-clock
            qb-io-test-system-datagram-own-errors
            qb-io-test-system-datagram-expression
            qb-io-test-system-datagram-loop
            qb-io-test-system-datagram-spellings
            qb-io-test-system-text-session-loopback
            qb-io-test-system-quic-endpoint-loop
            qb-io-test-system-quic-native-alloc-failure
            qb-io-test-system-close-after-peer
            qb-io-test-system-close-after-peer-loop
            qb-io-test-system-session-close-after-peer
            qb-io-test-system-tls-close-notify
            qb-io-test-system-tls-read-wants-write
            qb-io-test-system-closed-descriptor-pass
            qb-io-test-system-event-loop-lifecycle)
    foreach (_qb_tgt ${QB_IO_BACKEND_SENSITIVE_TESTS})
        if (TARGET ${_qb_tgt})
            set(_qb_lock "evmx_${_qb_tgt}")
            set_tests_properties(${_qb_tgt} PROPERTIES RESOURCE_LOCK "${_qb_lock}")
            get_test_property(${_qb_tgt} LABELS _qb_base_labels)
            get_test_property(${_qb_tgt} TIMEOUT _qb_base_timeout)
            foreach (_qb_be ${QB_IO_EV_TEST_BACKENDS})
                add_test(NAME ${_qb_tgt}-ev-${_qb_be} COMMAND ${_qb_tgt})
                _qb_test_verdict(${_qb_tgt}-ev-${_qb_be}) # its verdict properties, as its base entry's (qbTestMain.cmake)
                set_tests_properties(${_qb_tgt}-ev-${_qb_be} PROPERTIES
                        ENVIRONMENT "QB_EV_BACKEND=${_qb_be}"
                        WORKING_DIRECTORY "$<TARGET_FILE_DIR:${_qb_tgt}>"
                        RESOURCE_LOCK "${_qb_lock}"
                        LABELS "${_qb_base_labels};ev-backend;ev-backend-${_qb_be}"
                        TIMEOUT "${_qb_base_timeout}")
            endforeach ()
        endif ()
    endforeach ()
    qb_status_message("Per-backend ev test matrix ENABLED: [${QB_IO_EV_TEST_BACKENDS}]")
endif ()
