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
# qb-io UNIT tests — pure logic: NO daemon, NO socket, NO qb::Main. The coroutine
# scheduler/event-loop pump is part of the SUT (driven with no socket → still unit).
# REQUIRES ssl compile-gates on QB_HAS_SSL (crypto needs OpenSSL to LINK, not a TLS socket
# → labelled ssl, never network/live).
# Run: ctest -L 'tier:unit' -L 'module:qb-io' --parallel "$(nproc)"
# -----------------------------------------------------------------------------

# --- core (uri / json-pipe / allocator / endpoint / udp-identity / cpu / raii / uuid) ---
qb_add_test(MODULE qb-io TIER unit NAME uri-parse         SOURCES core/uri-parse.cpp         DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME uri-static-storage SOURCES core/uri-static-storage.cpp DEPENDS ${PROJECT_NAME}) # Huly QB-1284
qb_add_test(MODULE qb-io TIER unit NAME json-pipe         SOURCES core/json-pipe.cpp         DEPENDS ${PROJECT_NAME})
# One source, two programs (Huly QB-1284): each says in its own way how a json fills a pipe, for the whole program.
qb_add_test(MODULE qb-io TIER unit NAME json-pipe-own-from-json  SOURCES core/json-pipe-own-from-json.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME json-pipe-own-serializer SOURCES core/json-pipe-own-from-json.cpp DEFINES QB_TEST_OWN_SERIALIZER=1 DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME pipe-allocator    SOURCES core/pipe-allocator.cpp    DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME segmented-pipe    SOURCES core/segmented-pipe.cpp    DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME endpoint-address  SOURCES core/endpoint-address.cpp  DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME udp-identity      SOURCES core/udp-identity.cpp      DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME cpu-topology      SOURCES core/cpu-topology.cpp      DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME raii-helpers      SOURCES core/raii-helpers.cpp      DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME uuid-threadsafety SOURCES core/uuid-threadsafety.cpp DEPENDS ${PROJECT_NAME})
# The test compiles nanolog.cpp privately to pause at the rollover and inside a replacement of the logger (Huly
# QB-1207); abi.cpp supplies the fingerprint symbols without pulling qb-io's amalgamated copy of nanolog into the test.
qb_add_test(MODULE qb-io TIER unit NAME guaranteed-logger-buffer
            SOURCES core/guaranteed-logger-buffer.cpp ${QB_SOURCE_DIR}/io/abi.cpp
            INCLUDES ${QB_INCLUDE_DIR} TIMEOUT 300)

# The quic label selects every entry that runs QUIC code (Huly QB-1284). An entry with cases for a build without QUIC
# stays registered there and carries the label only where QUIC is built; one with none REQUIRES quic.
set(_qb_quic_label "")
set(_qb_quic_label_tail "")
if (QB_HAS_QUIC)
    set(_qb_quic_label quic)
    set(_qb_quic_label_tail ";quic") # the build contracts' label lists
endif ()
# --- protocol (buffered-io / base framing / json depth / json-session-parse / quic state) ---
qb_add_test(MODULE qb-io TIER unit NAME buffered-io-session      SOURCES protocol/buffered-io-session.cpp      DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME protocol-list-storage    SOURCES protocol/protocol-list-storage.cpp    DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME protocol-base-framing    SOURCES protocol/protocol-base-framing.cpp protocol/protocol-base-framing-portable.cpp protocol/protocol-base-program-namespaces.cpp protocol/protocol-base-library-namespaces.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME json-depth-guard         SOURCES protocol/json-depth-guard.cpp         DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME json-session-parse       SOURCES protocol/json-session-parse.cpp       DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME quic-protocol-statemachine SOURCES protocol/quic-protocol-statemachine.cpp DEPENDS ${PROJECT_NAME} LABELS ${_qb_quic_label})
qb_add_test(MODULE qb-io TIER unit NAME varint-netstring-framing  SOURCES protocol/varint-netstring-framing.cpp  DEPENDS ${PROJECT_NAME}) # Huly QB-80
qb_add_test(MODULE qb-io TIER unit NAME protocol-handler-throws   SOURCES protocol/protocol-handler-throws.cpp   DEPENDS ${PROJECT_NAME}) # Huly QB-1283

# --- stream (templates over scripted transport / file-backed / limits) ---
qb_add_test(MODULE qb-io TIER unit NAME stream-templates SOURCES stream/stream-templates.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME stream-file-io   SOURCES stream/stream-file-io.cpp   DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME stream-limits    SOURCES stream/stream-limits.cpp    DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME stream-drain-cost SOURCES stream/stream-drain-cost.cpp DEPENDS ${PROJECT_NAME})

# --- file (sys::file / pipe transfer / self-locate) ---
qb_add_test(MODULE qb-io TIER unit NAME file-sys           SOURCES file/file-sys.cpp           DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME file-error-paths   SOURCES file/file-error-paths.cpp   DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME file-pipe-transfer SOURCES file/file-pipe-transfer.cpp DEPENDS ${PROJECT_NAME})
# Isolated file.cpp copy with a test-local short-write syscall, like the logger
# and crypto refill witnesses. Do not link the qb-io amalgamation into this target.
qb_add_test(MODULE qb-io TIER unit NAME file-short-writes
            SOURCES file/file-short-writes.cpp ${QB_SOURCE_DIR}/io/abi.cpp
            INCLUDES ${QB_INCLUDE_DIR})
qb_add_test(MODULE qb-io TIER unit NAME self-locate        SOURCES file/self-locate.cpp        DEPENDS ${PROJECT_NAME})

# --- crypto ---
# NOT ssl-gated on purpose: crypto-nossl-core covers the members of qb::crypto that carry
# no OpenSSL (hex codec, xor_bytes, constant_time_compare) and that qbm-pgsql's bytea codec
# needs in a QB_WITH_SSL=OFF build. Every other crypto test below is REQUIRES ssl, i.e. NOT
# REGISTERED without OpenSSL, so this is the only crypto coverage the feature-gates preset
# gets. Keep it first and keep it ungated.
qb_add_test(MODULE qb-io TIER unit NAME crypto-nossl-core SOURCES crypto/crypto-nossl-core.cpp DEPENDS ${PROJECT_NAME})

# --- crypto (OpenSSL link-gated) ---
qb_add_test(MODULE qb-io TIER unit NAME crypto-primitives SOURCES crypto/crypto-primitives.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl)
qb_add_test(MODULE qb-io TIER unit NAME kdf-and-tokens    SOURCES crypto/kdf-and-tokens.cpp    DEPENDS ${PROJECT_NAME} REQUIRES ssl)
qb_add_test(MODULE qb-io TIER unit NAME asymmetric-keys   SOURCES crypto/asymmetric-keys.cpp   DEPENDS ${PROJECT_NAME} REQUIRES ssl)
qb_add_test(MODULE qb-io TIER unit NAME crypto-jwt        SOURCES crypto/crypto-jwt.cpp        DEPENDS ${PROJECT_NAME} REQUIRES ssl)
qb_add_test(MODULE qb-io TIER unit NAME crypto-reachable-edges SOURCES crypto/crypto-reachable-edges.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl)
# openssl-headers (Huly QB-1180): the OpenSSL headers a qb test compiles are the configure's, and the library it runs
# is of their major -- a prefix-wide include directory listed first had them be another installation's. Its first
# dependency is a decoy SYSTEM include directory, where a system GoogleTest's prefix comes in: unless qb_add_test()
# links the found OpenSSL before it, the decoy's opensslv.h (#error) stops the build. A version CMake could not read
# is 999, and fails. The decoy needs the found OpenSSL to have an include flag of its own: one in a directory the
# compiler searches by itself (a distribution's /usr/include) gets none -- CMake drops an implicit include directory
# -- and is read after every -isystem one, so no link order puts it first and the decoy would only prove the
# compiler's search order. There the version check is the contract: a prefix holding another installation's
# headers fails it.
set(_qb_openssl_decoy qb-io-test-openssl-decoy)
foreach (_qb_dir IN LISTS OPENSSL_INCLUDE_DIR)
    file(REAL_PATH "${_qb_dir}" _qb_dir)
    foreach (_qb_implicit IN LISTS CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES)
        file(REAL_PATH "${_qb_implicit}" _qb_implicit)
        if (_qb_dir STREQUAL _qb_implicit)
            set(_qb_openssl_decoy "")
        endif ()
    endforeach ()
endforeach ()
if (QB_HAS_SSL AND NOT _qb_openssl_decoy)
    qb_status_message("qb-io-test-unit-openssl-headers: OpenSSL's ${OPENSSL_INCLUDE_DIR} is a compiler default, no decoy")
endif ()
add_library(qb-io-test-openssl-decoy INTERFACE)
target_include_directories(qb-io-test-openssl-decoy SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/openssl-decoy")
qb_add_test(MODULE qb-io TIER unit NAME openssl-headers SOURCES crypto/openssl-headers.cpp
            DEPENDS ${_qb_openssl_decoy} ${PROJECT_NAME} REQUIRES ssl)
if (TARGET qb-io-test-unit-openssl-headers)
    set(_qb_found_major 999)
    set(_qb_found_minor 999)
    set(_qb_found_patch 999)
    if ("${OPENSSL_VERSION}" MATCHES "^([0-9]+)\\.([0-9]+)(\\.([0-9]+))?")
        set(_qb_found_major ${CMAKE_MATCH_1})
        set(_qb_found_minor ${CMAKE_MATCH_2})
        set(_qb_found_patch 0)
        if (NOT "${CMAKE_MATCH_4}" STREQUAL "")
            math(EXPR _qb_found_patch "${CMAKE_MATCH_4}")
        endif ()
    endif ()
    target_compile_definitions(qb-io-test-unit-openssl-headers PRIVATE "QB_TEST_OPENSSL_FOUND_VERSION=\"${OPENSSL_VERSION}\""
                               QB_TEST_OPENSSL_FOUND_MAJOR=${_qb_found_major}UL QB_TEST_OPENSSL_FOUND_MINOR=${_qb_found_minor}UL
                               QB_TEST_OPENSSL_FOUND_PATCH=${_qb_found_patch}UL)
endif ()
# openssl-link-order (Huly QB-1180): qb-io links the found OpenSSL first and qb-nlohmann after every dependency with
# an include directory of its own -- read from the target, so a host with one OpenSSL checks it too.
add_test(NAME qb-io-test-unit-openssl-link-order
         COMMAND "${CMAKE_COMMAND}" "-DLINKS=$<JOIN:$<TARGET_PROPERTY:${PROJECT_NAME},LINK_LIBRARIES>,|>"
                 "-DQB_HAS_SSL=${QB_HAS_SSL}" -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/openssl-link-order/check.cmake")
set_tests_properties(qb-io-test-unit-openssl-link-order PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 60)
# Build contracts (Huly QB-1248; qb_add_build_contract(), cmake/qbBuildContract.cmake): a session whose public
# `inactivity_timer_t` names a `with_timeout` io_handler::extractSession() cannot use does not compile where it is
# extracted (stop_inactivity_()'s static_assert). Each refused shape has its unit, beside its control -- the same unit
# with a usable name, the target of the entry's name. A member of that name that names no `with_timeout`, or that the
# session keeps private, is the program's, as in 3.3.0 (session-close-after-peer.cpp holds those).
function(qb_io_build_contract NAME UNIT)
    qb_add_build_contract(MODULE qb-io NAME ${NAME} SOURCE build-contracts/inactivity-timer-name/${UNIT}.cpp
                          LINK ${PROJECT_NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL
                          MESSAGE "inactivity_timer_t must name a public base of the session")
endfunction()
qb_io_build_contract(inactivity-timer-not-a-base not-a-base)  # a type the session only converts to
qb_io_build_contract(inactivity-timer-itself itself)          # a reference to the session itself
# Compile crypto.cpp privately with the test-owned secure_random_fill definition.
# Linking qb-io here would bring its amalgamated sampler and entropy source too.
qb_add_test(MODULE qb-io TIER unit NAME crypto-random-refill
            SOURCES crypto/crypto-random-refill.cpp ${QB_SOURCE_DIR}/io/abi.cpp
            INCLUDES ${QB_INCLUDE_DIR} DEPENDS OpenSSL::Crypto REQUIRES ssl)
# crypto-refused-allocation (Huly QB-1284): qb::crypto with one allocation refused at each place in turn -- OpenSSL's,
# through the allocator OpenSSL is given before it allocates, and the program's, through the replaced global allocation
# functions (tests/shared/qb_test_global_allocation.h). Alone in its binary: it owns both allocators. Where a sanitizer's
# runtime keeps the global forms, or MSVC's Debug standard library allocates in noexcept members, the cases that refuse
# the program's allocations is compiled out; the two that refuse OpenSSL's run everywhere. TIMEOUT: a call of OpenSSL 3.0
# makes some 2500 allocations (its PEM decoder), and a signature is made again for each -- 37 s on a hosted runner, over the
# 60 s of the tier under ThreadSanitizer.
qb_add_test(MODULE qb-io TIER unit NAME crypto-refused-allocation SOURCES crypto/crypto-refused-allocation.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl
            TIMEOUT 300)

# --- compression (zlib gzip/deflate, link-gated on QB_HAS_COMPRESSION) ---
qb_add_test(MODULE qb-io TIER unit NAME compression-codec SOURCES compression/compression-codec.cpp DEPENDS ${PROJECT_NAME} REQUIRES compression)
qb_add_test(MODULE qb-io TIER unit NAME compression-static-storage SOURCES compression/compression-static-storage.cpp DEPENDS ${PROJECT_NAME} REQUIRES compression) # Huly QB-1284
qb_add_test(MODULE qb-io TIER unit NAME compression-exact-buffer SOURCES compression/compression-exact-buffer.cpp DEPENDS ${PROJECT_NAME} REQUIRES compression) # Huly QB-1464
# --- ssl (SSL_CTX config, no socket) / async (transport traits) / quic (FakeBackend adapter) ---
qb_add_test(MODULE qb-io TIER unit NAME ssl-context-config     SOURCES ssl/ssl-context-config.cpp     DEPENDS ${PROJECT_NAME} REQUIRES ssl)
qb_add_test(MODULE qb-io TIER unit NAME ssl-context-value      SOURCES ssl/ssl-context-value.cpp      DEPENDS ${PROJECT_NAME} REQUIRES ssl)
qb_add_test(MODULE qb-io TIER unit NAME ssl-context-guards     SOURCES ssl/ssl-context-guards.cpp     DEPENDS ${PROJECT_NAME} REQUIRES ssl)
# ssl-file-names (Huly QB-1393): a certificate, a key, an authority, a directory of authorities and DH parameters are loaded
# whatever alphabet their name is written in.
qb_add_test(MODULE qb-io TIER unit NAME ssl-file-names         SOURCES ssl/ssl-file-names.cpp         DEPENDS ${PROJECT_NAME} REQUIRES ssl)
# ssl-windows-trust (Huly QB-1284): the authorities a TLS end trusts on Windows when the program names none. It compiles
# src/qb/io/tcp/ssl/windows_trust.cpp itself, Windows' calls replaced, in place of the archive's object: a static qb-io alone.
if (WIN32 AND NOT QB_BUILD_SHARED_LIBS)
    qb_add_test(MODULE qb-io TIER unit NAME ssl-windows-trust SOURCES ssl/ssl-windows-trust.cpp DEPENDS ${PROJECT_NAME} REQUIRES ssl)
endif ()
# ssl-context-alloc (Huly QB-1284): each allocation of Context::client() and Context::server() refused in turn leaves no
# SSL_CTX behind. Alone in its binary: it replaces the global allocation functions
# (tests/shared/qb_test_global_allocation.h), and has uri-alloc's gate (below).
if (NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT APPLE
         AND (QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address")))
    AND NOT (MSVC AND CMAKE_BUILD_TYPE STREQUAL "Debug"))
    qb_add_test(MODULE qb-io TIER unit NAME ssl-context-alloc  SOURCES ssl/ssl-context-alloc.cpp      DEPENDS ${PROJECT_NAME} REQUIRES ssl)
endif ()
qb_add_test(MODULE qb-io TIER unit NAME async-transport-traits SOURCES async/async-transport-traits.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME listener-clear-reentrant-defer SOURCES async/listener-clear-reentrant-defer.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME listener-has-work SOURCES async/listener-has-work.cpp DEPENDS ${PROJECT_NAME})
# listener-defer-nested: a deferred callback that runs the loop opens a new turn inside its own (Huly QB-1246); every
# pump in it is bounded, so against a listener that refuses the nested drain its cases fail, they do not hang.
qb_add_test(MODULE qb-io TIER unit NAME listener-defer-nested SOURCES async/listener-defer-nested.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
# listener-blocking-turn: an EVRUN_ONCE turn that has something to run does not wait first (Huly QB-1349), and run() with
# no flag resumes the coroutines it wakes (Huly QB-1350). A watchdog breaks a run() that would not end, so that its cases
# fail, they do not hang.
qb_add_test(MODULE qb-io TIER unit NAME listener-blocking-turn SOURCES async/listener-blocking-turn.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
# listener-deferred-queue pins the queue those callbacks stand in (Huly QB-1284): order, what a callback finds in its own
# place after it queued, dropped or destroyed the queue's blocks, and that a turn that defers as the last one did
# allocates nothing -- counted by the global allocation functions the binary replaces.
qb_add_test(MODULE qb-io TIER unit NAME listener-deferred-queue SOURCES async/listener-deferred-queue.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME listener-io-cadence SOURCES async/listener-io-cadence.cpp DEPENDS ${PROJECT_NAME})
# listener-timer-gate pins the pass that does not run the loop: nothing pending, no wake, no poll, no timer within reach (QB-190).
# Its timing verdicts are read pass by pass on the loop's own clock, no longer as a 2 ms lateness bound on the test's
# (3.3 ms under ASan in a parallel ctest; Huly QB-975), so it needs no serial slot.
qb_add_test(MODULE qb-io TIER unit NAME listener-timer-gate SOURCES async/listener-timer-gate.cpp DEPENDS ${PROJECT_NAME})
# The thread's listener and its loop at the ends of their life (Huly QB-1246). listener-lazy-loop: `listener::current`
# builds its loop on the first use that needs one, and a thread that uses nothing of qb builds none (MSVC constructs
# every thread_local of a module at each thread's start). listener-teardown-drain: `~listener` ends with nothing
# registered and no scheduler, whatever its own teardown registers or spawns, in sixteen passes at most.
# listener-after-loop: what reaches `listener::current` after its destructor -- from the destructor of an object with
# static storage, each case in a child process -- is dropped, answered "nothing" or stopped on the named line, and a
# coroutine frame destroyed there stops no watcher on a freed loop. loop-destroy-detaches: the loop itself, on every
# backend this build has -- `ev_loop_destroy` leaves none of its watchers started or pending.
qb_add_test(MODULE qb-io TIER unit NAME listener-lazy-loop      SOURCES async/listener-lazy-loop.cpp      DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME listener-teardown-drain SOURCES async/listener-teardown-drain.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME listener-after-loop     SOURCES async/listener-after-loop.cpp     DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME loop-destroy-detaches   SOURCES async/loop-destroy-detaches.cpp   DEPENDS ${PROJECT_NAME})
# session-registry pins io_handler's registry (Huly QB-1284): a session whose destructor reaches its server -- a
# broadcast, a walk of sessions(), its own lookup, a successor under its id -- while the registry erases it, a program
# clears sessions() or the registry is destroyed is destroyed once, and a broadcast sends once to each session the table
# holds, in the order the index lists them. A registration and an erase allocate what they did until a broadcast lists
# the sessions, counted by the global allocation functions the binary replaces (tests/shared/qb_test_global_allocation.h):
# registered under every sanitizer, that case skips where the runtime defines every form.
qb_add_test(MODULE qb-io TIER unit NAME session-registry        SOURCES async/session-registry.cpp        DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME quic-adapter           SOURCES quic/quic-adapter.cpp quic/quic-facade-surface.cpp DEPENDS ${PROJECT_NAME} ${CMAKE_DL_LIBS} LABELS ${_qb_quic_label})
qb_add_test(MODULE qb-io TIER unit NAME quic-disposal-credit   SOURCES quic/quic-disposal-credit.cpp  DEPENDS ${PROJECT_NAME} LABELS ${_qb_quic_label})
# quic-close-alloc (Huly QB-1284): a QUIC registry's closes, refused by the allocator what they ask of it, hold no place
# in the table across a session's release and let go what is theirs. Alone in its binary: it replaces the global
# allocation functions (tests/shared/qb_test_global_allocation.h), registered where a program can replace them and not
# under MSVC's Debug standard library -- uri-alloc's gate (below); its static_assert holds it to the header's own.
if (NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT APPLE
         AND (QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address")))
    AND NOT (MSVC AND CMAKE_BUILD_TYPE STREQUAL "Debug"))
    qb_add_test(MODULE qb-io TIER unit NAME quic-close-alloc SOURCES quic/quic-close-alloc.cpp DEPENDS ${PROJECT_NAME} LABELS ${_qb_quic_label})
endif ()

# quic-registry-positions (Huly QB-1284): a QUIC registry asks its sessions' table for no position it does not read. It
# counts them through an explicit specialisation of a member class private to the table: built with GCC and Clang,
# clang-cl included, and not registered with MSVC's own compiler, on which it was not tried.
if (NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    qb_add_test(MODULE qb-io TIER unit NAME quic-registry-positions SOURCES quic/quic-registry-positions.cpp DEPENDS ${PROJECT_NAME} LABELS ${_qb_quic_label})
endif ()

# --- coroutine (pure: scheduler/awaiter/generator/channel/sync/combinator/scope/etc.) ---
# scheduler-refusal (Huly QB-1292): a coroutine takes the place of its wake when it is made, and no wake asks for memory
# it can be refused. Alone in its binary: it replaces the global allocation functions
# (tests/shared/qb_test_global_allocation.h), registered where a program can replace them -- global-allocation's gate (below).
if (NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT APPLE
         AND (QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address"))))
    qb_add_test(MODULE qb-io TIER unit NAME channel-refusal         SOURCES coroutine/channel-refusal.cpp
                DEPENDS ${PROJECT_NAME} LABELS coroutine)
    qb_add_test(MODULE qb-io TIER unit NAME host-refusal            SOURCES core/host-refusal.cpp                     DEPENDS ${PROJECT_NAME})
    qb_add_test(MODULE qb-io TIER unit NAME scheduler-refusal       SOURCES coroutine/scheduler-refusal.cpp           DEPENDS ${PROJECT_NAME} LABELS coroutine)
    # suspension-tracking-refusal (Huly QB-1284): set_suspension_tracking(true) refused each of its allocations in turn
    # answers false and leaves nothing behind, and the recorder it makes when granted is the coroutine a task's awaiter
    # transfers to. Alone in its binary, for the reason above. Registered under MSVC's Debug standard library too --
    # clang-cl without optimisation is where the recorder was wrong --: there it refuses the allocations a constructor
    # that may throw asks for (can_be_refused, in the file).
    qb_add_test(MODULE qb-io TIER unit NAME suspension-tracking-refusal SOURCES coroutine/suspension-tracking-refusal.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
    # spawn-refusal: spawn(callable) refused any allocation throws in the call, and leaves nothing behind (Huly QB-1306).
    qb_add_test(MODULE qb-io TIER unit NAME spawn-refusal           SOURCES coroutine/spawn-refusal.cpp               DEPENDS ${PROJECT_NAME} LABELS coroutine)
    # wait-refusal: a wait whose start is refused an allocation has not begun, and can be awaited again (Huly QB-1306).
    qb_add_test(MODULE qb-io TIER unit NAME wait-refusal            SOURCES coroutine/wait-refusal.cpp                DEPENDS ${PROJECT_NAME} LABELS coroutine)
endif ()
qb_add_test(MODULE qb-io TIER unit NAME scheduler-lifecycle         SOURCES coroutine/scheduler-lifecycle.cpp         DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME awaiter-protocol            SOURCES coroutine/awaiter-protocol.cpp            DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME over-aligned-promise        SOURCES coroutine/over-aligned-promise.cpp        DEPENDS ${PROJECT_NAME} LABELS coroutine)
# await-suspend-throws: an exception that leaves an await_suspend ends what the coroutine began and nothing else. MSVC gets
# the void form of it wrong, so qb-io's awaiters return bool (Huly QB-1284).
qb_add_test(MODULE qb-io TIER unit NAME await-suspend-throws        SOURCES coroutine/await-suspend-throws.cpp        DEPENDS ${PROJECT_NAME} LABELS coroutine)
# promise-operands: what co_yield and co_return accept and do, for the three promise types (Huly QB-1246).
qb_add_test(MODULE qb-io TIER unit NAME promise-operands            SOURCES coroutine/promise-operands.cpp            DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME scheduler-abandoned-frames  SOURCES coroutine/scheduler-abandoned-frames.cpp  DEPENDS ${PROJECT_NAME} LABELS coroutine)
# scheduler-teardown-orders pins the orders in which a scheduler destroys NOTHING (Huly QB-1246): after its thread's
# loop, on another thread, from inside one of its own coroutines (`exit()` in a coroutine body), and past sixteen
# passes of respawning destructors -- each in a child process, since an abandoned coroutine is a leak by design.
qb_add_test(MODULE qb-io TIER unit NAME scheduler-teardown-orders   SOURCES coroutine/scheduler-teardown-orders.cpp   DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME exception-propagation       SOURCES coroutine/exception-propagation.cpp       DEPENDS ${PROJECT_NAME} LABELS coroutine)
# The counterpart of exception-propagation: the DETACHED path, where nothing awaits the frame so
# nothing can rethrow, and the exception used to be destroyed with the promise in silence.
qb_add_test(MODULE qb-io TIER unit NAME detached-exception-report   SOURCES coroutine/detached-exception-report.cpp   DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME channel-payload-ownership   SOURCES coroutine/channel-payload-ownership.cpp   DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME coroutine-sync-primitives   SOURCES coroutine/coroutine-sync-primitives.cpp   DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME coroutine-combinators       SOURCES coroutine/coroutine-combinators.cpp       DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME scope-structured-concurrency SOURCES coroutine/scope-structured-concurrency.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME shared-task-fanout          SOURCES coroutine/shared-task-fanout.cpp          DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME patterns-idioms             SOURCES coroutine/patterns-idioms.cpp             DEPENDS ${PROJECT_NAME} LABELS coroutine idiom)
qb_add_test(MODULE qb-io TIER unit NAME channel-sync-ops            SOURCES coroutine/channel-sync-ops.cpp            DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME stream-transforms           SOURCES coroutine/stream-transforms.cpp           DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME generator-sync              SOURCES coroutine/generator-sync.cpp              DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME sibling-api-parity         SOURCES coroutine/sibling-api-parity.cpp         DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME generator-async             SOURCES coroutine/generator-async.cpp             DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME cancellation-token          SOURCES coroutine/cancellation-token.cpp          DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME retry-policy                SOURCES coroutine/retry-policy.cpp                DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-io TIER unit NAME handler-detection SOURCES async/handler-detection.cpp DEPENDS ${PROJECT_NAME})
# listener-dispatch-timing pins listener::set_dispatch_timing (Huly QB-165): a timed bare listener shows a slow
# callback as its longest dispatch, an untimed one reports zero, and turning it off leaves the stats alone.
qb_add_test(MODULE qb-io TIER unit NAME listener-dispatch-timing SOURCES async/listener-dispatch-timing.cpp DEPENDS ${PROJECT_NAME})
# constructor-names-derived pins the constructors of qb-io's CRTP bases that name their derived object while it is under
# construction (tcp::client x2, udp::client, udp::server, file, the QUIC stream session, base<>): the protocol they
# attach keeps the complete object and is there before the derived constructor's body; each derived class is polymorphic
# behind a polymorphic first base, the shape clang's -fsanitize=vptr reported in those constructors.
qb_add_test(MODULE qb-io TIER unit NAME constructor-names-derived SOURCES async/constructor-names-derived.cpp DEPENDS ${PROJECT_NAME})

qb_debug_message("Configured qb-io unit tests")

# The opt-in codecs (Huly QB-79): one binary each, built only when the codec is (REQUIRES <codec>).
qb_add_test(MODULE qb-io TIER unit NAME compression-zstd SOURCES compression/compression-zstd.cpp DEPENDS ${PROJECT_NAME} REQUIRES compression zstd)
qb_add_test(MODULE qb-io TIER unit NAME compression-brotli SOURCES compression/compression-brotli.cpp DEPENDS ${PROJECT_NAME} REQUIRES compression brotli)

# find-gperftools checks the contract of qb/cmake/FindGperftools.cmake (Huly QB-390) by CONFIGURING a languageless
# fixture project against fabricated install prefixes -- no compiler, no build: headers alone are not gperftools,
# `COMPONENTS PROFILER` is satisfied by libprofiler and not by tcmalloc alone, tcmalloc alone is gperftools when no
# component is asked. A mismatch fails the configure, which fails the test. --fresh: a stale cache would answer instead.
set(_qb_find_gperftools_args
    -S "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/find-gperftools"
    -B "${CMAKE_CURRENT_BINARY_DIR}/find-gperftools"
    --fresh -G "${CMAKE_GENERATOR}" "-DQB_CMAKE_MODULE_DIR=${QB_ROOT_DIR}/cmake")
if(CMAKE_GENERATOR_PLATFORM)
    list(APPEND _qb_find_gperftools_args -A "${CMAKE_GENERATOR_PLATFORM}")
endif()
if(CMAKE_GENERATOR_TOOLSET)
    list(APPEND _qb_find_gperftools_args -T "${CMAKE_GENERATOR_TOOLSET}")
endif()
if(CMAKE_MAKE_PROGRAM)
    list(APPEND _qb_find_gperftools_args "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
endif()
add_test(NAME qb-io-test-unit-find-gperftools COMMAND "${CMAKE_COMMAND}" ${_qb_find_gperftools_args})
set_tests_properties(qb-io-test-unit-find-gperftools PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 60)
unset(_qb_find_gperftools_args)

# stduuid-standalone checks the vendored stduuid fork the way a user of the fork alone gets it (Huly QB-375, QB-376):
# configured on its own in its default configuration, installed, and found by a consumer asking for a version.
# Configure + install only (the fork is header-only); the configure detects the same C++ compiler as this build.
set(_qb_stduuid_args
    "-DUUID_SOURCE_DIR=${QB_ROOT_DIR}/src/qb/vendor/uuid"
    "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/stduuid-standalone"
    "-DGENERATOR=${CMAKE_GENERATOR}"
    "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}"
    "-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}"
    "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
    "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}")
add_test(NAME qb-io-test-unit-stduuid-standalone
         COMMAND "${CMAKE_COMMAND}" ${_qb_stduuid_args}
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/stduuid-standalone.cmake")
set_tests_properties(qb-io-test-unit-stduuid-standalone PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 120)
unset(_qb_stduuid_args)

# multiconfig-layout (multi-config generators only): a test executable sits in bin/tests/<CONFIG>, where the runtime
# DLL deployer writes -- before Huly QB-391 the per-configuration output directory of qbConfig.cmake put it in bin/.
get_property(_qb_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(_qb_multi_config)
    add_test(NAME qb-io-test-unit-multiconfig-layout
             COMMAND "${CMAKE_COMMAND}" "-DEXE=$<TARGET_FILE:qb-io-test-unit-cpu-topology>"
                     "-DEXPECT_DIR=${CMAKE_BINARY_DIR}/bin/tests/$<CONFIG>"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/multiconfig-layout.cmake")
    set_tests_properties(qb-io-test-unit-multiconfig-layout PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 60)
endif()
unset(_qb_multi_config)
# region-cache pins qb::allocator::region_cache and region_allocator (Huly QB-1012): a released region is the next acquire
# of its rounded size, still mapped; another size is a fresh mapping; the cache holds at most twice the high water of what
# was lent and unmaps the oldest first; trim() unmaps every cached region and never a lent one; the allocator sends a
# request there from 64 KiB and no smaller, and a region_vector lends exactly the buffer it holds. Its size lists
# (Huly QB-203): a size found under hundreds of newer regions of another, newest first per size, the bound cutting the
# oldest region of a size, a table of 200 sizes. A reserved region (QB-203) is lent again as one with what was committed
# in it, and on Windows never for a committed request nor a committed region for a reserved one.
qb_add_test(MODULE qb-io TIER unit NAME region-cache SOURCES core/region-cache.cpp DEPENDS ${PROJECT_NAME})
# uuid-codec pins the stduuid fork's text and name codecs (Huly QB-382, QB-383): operator<< writes the canonical text
# whatever the stream's formatting state and leaves that state as it found it, and the SHA-1 behind UUIDv5 encodes the
# message length on 64 bits -- the 2^29-byte boundary case runs in optimised builds only (see the source). Its hash
# allocates nothing (Huly QB-1284), counted by the global allocation functions the binary replaces
# (tests/shared/qb_test_global_allocation.h): registered under every sanitizer, that case skips where the runtime
# defines every form.
qb_add_test(MODULE qb-io TIER unit NAME uuid-codec SOURCES core/uuid-codec.cpp DEPENDS ${PROJECT_NAME})
# nanolog-record pins nanolog's record and its NonGuaranteedLogger ring (Huly QB-366, QB-367, QB-368): a char array is
# copied into the record, a text field keeps its whole length, a ring of 2^32 items or more is refused, and an overrun
# leaves the newest lines to be written (Huly QB-1284). Like
# guaranteed-logger-buffer it compiles nanolog.cpp privately, with abi.cpp for the fingerprint symbols -- and with
# strftime() and its kin undeclared: a line's timestamp is printed by nanolog itself, a signed count (Huly QB-1283).
# The cases of these two wait without a deadline of their own (Huly QB-1284): TIMEOUT ends a wait that never does, and
# leaves room for g++'s AddressSanitizer on a slow host, where a record costs a hundred times what it does elsewhere.
qb_add_test(MODULE qb-io TIER unit NAME nanolog-record
            SOURCES core/nanolog-record.cpp ${QB_SOURCE_DIR}/io/abi.cpp
            INCLUDES ${QB_INCLUDE_DIR} TIMEOUT 300)
# stdout-log-fallback (Huly QB-1283, QB-1284): the QB_STDOUT_LOGGING fallback's statements keep a std::exception and
# nothing else, and the line writers mark every cut -- the unit sees qb/io.h as such a consumer does (its one build).
qb_add_test(MODULE qb-io TIER unit NAME stdout-log-fallback SOURCES core/stdout-log-fallback.cpp DEPENDS ${PROJECT_NAME})
# logger-startup-diagnostic (Huly QB-327): the default logger's static initialiser warns when ./qb.1.log could not be
# OPENED -- not when the path is missing. Any qb-io executable is a probe; it is started fresh in prepared working
# directories (writable, qb.1.log obstructed by a directory, read-only on an unprivileged POSIX host).
if(QB_WITH_LOGGING)
    add_test(NAME qb-io-test-unit-logger-startup-diagnostic
             COMMAND "${CMAKE_COMMAND}" "-DPROBE=$<TARGET_FILE:qb-io-test-unit-uri-parse>"
                     "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/logger-startup-diagnostic"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/logger-startup-diagnostic.cmake")
    set_tests_properties(qb-io-test-unit-logger-startup-diagnostic PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 60)
endif()
# logger-before-main (Huly QB-1284): a global object of the program logs from its constructor, before qb-io's static object
# opened the default log; and one opens a log of its own there, which stays.
if(QB_WITH_LOGGING)
    qb_add_test(MODULE qb-io TIER unit NAME logger-before-main SOURCES core/logger-before-main.cpp DEPENDS ${PROJECT_NAME})
    qb_add_test(MODULE qb-io TIER unit NAME logger-before-main-own SOURCES core/logger-before-main.cpp DEPENDS ${PROJECT_NAME}
                DEFINES QB_TEST_OWN_LOG)
endif()
# winsock-start (Huly QB-1331): a Winsock that does not start says why to each call that needs it. It answers qb-io's
# WSAStartup() itself, in the import table's place: a static qb-io alone, and the name that entry has on a 64-bit target.
if(WIN32 AND NOT QB_BUILD_SHARED_LIBS AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    qb_add_test(MODULE qb-io TIER unit NAME winsock-start SOURCES core/winsock-start.cpp DEPENDS ${PROJECT_NAME})
endif()
# target-arch (Huly QB-1004): QB_ARCH / QB_ARCH_ARM64 and the definitions follow the COMPILER's target -- an MSVC-family
# compiler's CMAKE_CXX_COMPILER_ARCHITECTURE_ID, else CMAKE_SYSTEM_PROCESSOR -- not the host's processor. A languageless
# fixture CONFIGURED with the toolchain identity fabricated per case, like find-gperftools: no compiler, no build.
set(_qb_target_arch_args
    -S "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/target-arch"
    -B "${CMAKE_CURRENT_BINARY_DIR}/target-arch"
    --fresh -G "${CMAKE_GENERATOR}" "-DQB_CMAKE_MODULE_DIR=${QB_ROOT_DIR}/cmake")
if(CMAKE_GENERATOR_PLATFORM)
    list(APPEND _qb_target_arch_args -A "${CMAKE_GENERATOR_PLATFORM}")
endif()
if(CMAKE_GENERATOR_TOOLSET)
    list(APPEND _qb_target_arch_args -T "${CMAKE_GENERATOR_TOOLSET}")
endif()
if(CMAKE_MAKE_PROGRAM)
    list(APPEND _qb_target_arch_args "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
endif()
add_test(NAME qb-io-test-unit-target-arch COMMAND "${CMAKE_COMMAND}" ${_qb_target_arch_args})
set_tests_properties(qb-io-test-unit-target-arch PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 60)
unset(_qb_target_arch_args)
# embedded-loop-prefix (Huly QB-1139): qb's event loop and ANOTHER libev linked in one program each run their own
# code. The embedded copy links as qb_ + libev's name; the stand-in below defines libev's own names and is linked
# BEFORE qb. Without the renaming this target does not link (two ev_run), or links the stand-in's ev_loop_new into
# qb's loop, depending on the linker. A static archive on purpose, with qb's flags so its runtime matches the test's.
add_library(qb-io-test-unit-embedded-loop-prefix-foreign STATIC
            build-contracts/embedded-loop-prefix/foreign-libev.cpp)
_qb_apply_target_properties(qb-io-test-unit-embedded-loop-prefix-foreign)
qb_add_test(MODULE qb-io TIER unit NAME embedded-loop-prefix
            SOURCES build-contracts/embedded-loop-prefix/witness.cpp build-contracts/embedded-loop-prefix/caller.cpp
            DEPENDS qb-io-test-unit-embedded-loop-prefix-foreign ${PROJECT_NAME})
# embedded-loop-symbols (Huly QB-1139): the census behind that witness -- no symbol libqb-ev DEFINES and exports keeps
# a libev or wepoll name (ev_*, epoll_*, and on Windows libev's SIGFPE_REQ), and some carry qb_ev_
# (cmake/qbSymbolPrefix.cmake picks nm or dumpbin).
qb_add_symbol_prefix_test(NAME qb-io-test-unit-embedded-loop-symbols TARGET qev
                          BANNED ev_ epoll_ SIGFPE_REQ REQUIRED qb_ev_ LABELS tier:unit module:qb-io)
# embedded-loop-names (Huly QB-1139): and a program's source sees none of it. loop-declarations.h is every declaration
# of ev.h under the #if it stands in, which the witness reads with an EV_DECLARE_ of its own that compares each name's
# type with the declared one; then one #error per name that is a macro after qb's headers, wepoll's five included.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${QB_ROOT_DIR}/src/qb/ev/ev.h")
file(READ "${QB_ROOT_DIR}/src/qb/ev/ev.h" _qb_loop_text)
string(REGEX REPLACE "/\\*[^\n]*|;" "" _qb_loop_text "${_qb_loop_text}")
string(REGEX MATCHALL "\n *(#(if|el|endif)|EV_DECLARE_)[^\n]*" _qb_loop_lines "${_qb_loop_text}")
set(_qb_loop_text "#undef QB_EV_H_\n")
set(_qb_loop_names epoll_close epoll_create epoll_create1 epoll_ctl epoll_wait)
foreach(_qb_loop_line IN LISTS _qb_loop_lines)
    string(APPEND _qb_loop_text "${_qb_loop_line}")
    if(_qb_loop_line MATCHES "EV_DECLARE_[A-Z_]*\\([^,]*, (ev_[a-z0-9_]+)")
        list(APPEND _qb_loop_names ${CMAKE_MATCH_1})
    endif()
endforeach()
list(LENGTH _qb_loop_names _qb_loop_count)
if(_qb_loop_count LESS 94)
    message(FATAL_ERROR "ev.h: ${_qb_loop_count} names read, wepoll's five included, at least 94 expected")
endif()
foreach(_qb_loop_name IN LISTS _qb_loop_names)
    string(APPEND _qb_loop_text "\n#ifdef ${_qb_loop_name}\n#error ${_qb_loop_name} is a macro\n#endif")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/embedded-loop-names/loop-declarations.h"
     CONTENT "${_qb_loop_text}\n" @ONLY)
qb_add_test(MODULE qb-io TIER unit NAME embedded-loop-names
            SOURCES build-contracts/embedded-loop-names/witness.cpp build-contracts/embedded-loop-names/with-qb.cpp
                    build-contracts/embedded-loop-names/without-qb.cpp
            DEPENDS ${PROJECT_NAME})
target_include_directories(qb-io-test-unit-embedded-loop-names PRIVATE
                           "${CMAKE_CURRENT_BINARY_DIR}/embedded-loop-names")
unset(_qb_loop_text)
unset(_qb_loop_lines)
unset(_qb_loop_line)
unset(_qb_loop_names)
unset(_qb_loop_name)
unset(_qb_loop_count)
# ngtcp2-openssl-listing (Huly QB-1179, QB-1185, QB-1190): FindNgtcp2.cmake's reading of the OpenSSL
# libngtcp2_crypto_ossl links, on each platform's listing and on the libraries this configure found -- what
# qbOpenSSL.cmake disables QUIC on, and stops the configure on when qb's own headers, libssl and libcrypto are not one
# major. Where the configure ran a comparison, what it read, the verdict it acted on and the inputs it gave the configure
# are passed too, and the test re-derives them. The target's APPLE, WIN32 and system name travel under names of their
# own: script mode defines the host's, and keeps them. qb's libssl and libcrypto are not passed on Windows: never read
# there, and MSVC's FindOpenSSL can make them optimized/debug lists.
#
# On Windows the helper is read from the DLL its import library names (Huly QB-1184), and this build plants real ones:
# for OpenSSL 4 and 3, a libssl and a libcrypto named as OpenSSL names its DLLs (libssl-4-x64.dll), each exporting one
# function, and a libngtcp2_crypto_ossl stand-in importing both, its DLL named apart from its import library as MinGW
# names it (ngtcp2_crypto_ossl-0.dll beside lib/ngtcp2_crypto_ossl.lib), in a vcpkg-shaped bin/ and lib/ of a
# directory of their own -- never beside a test executable, where the loader would take them. Built with the tests,
# loaded by none: the listing test and quic-openssl-verdict read them (PLANTED_PE, <major>=<import library>|...).
set(_qb_planted_pe "")
if(WIN32)
    get_property(_qb_planted_multi GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    foreach(_qb_planted_major 4 3)
        set(_qb_planted_dir "${CMAKE_CURRENT_BINARY_DIR}/ngtcp2-openssl-planted/openssl${_qb_planted_major}")
        set(_qb_planted_openssl "")
        foreach(_qb_planted_name ssl crypto helper)
            set(_qb_planted_target qb-io-test-unit-ngtcp2-openssl-planted-${_qb_planted_name}${_qb_planted_major})
            if(_qb_planted_name STREQUAL "helper")
                add_library(${_qb_planted_target} SHARED build-contracts/ngtcp2-openssl-listing/planted-helper.cpp)
                target_link_libraries(${_qb_planted_target} PRIVATE ${_qb_planted_openssl})
                set_target_properties(${_qb_planted_target} PROPERTIES RUNTIME_OUTPUT_NAME ngtcp2_crypto_ossl-0
                                      ARCHIVE_OUTPUT_NAME ngtcp2_crypto_ossl)
            else()
                add_library(${_qb_planted_target} SHARED build-contracts/ngtcp2-openssl-listing/planted.cpp)
                target_compile_definitions(${_qb_planted_target}
                                           PRIVATE QB_PLANTED_EXPORT=qb_planted_lib${_qb_planted_name})
                set_target_properties(${_qb_planted_target} PROPERTIES
                                      OUTPUT_NAME lib${_qb_planted_name}-${_qb_planted_major}-x64)
                list(APPEND _qb_planted_openssl ${_qb_planted_target})
            endif()
            _qb_apply_target_properties(${_qb_planted_target}) # the tree's flags, as every target of the test tree
            qb_apply_test_werror(${_qb_planted_target})
            set_target_properties(${_qb_planted_target} PROPERTIES PREFIX "" IMPORT_PREFIX ""
                                  RUNTIME_OUTPUT_DIRECTORY "${_qb_planted_dir}/bin"
                                  ARCHIVE_OUTPUT_DIRECTORY "${_qb_planted_dir}/lib"
                                  LIBRARY_OUTPUT_DIRECTORY "${_qb_planted_dir}/lib")
            if(_qb_planted_multi) # qbConfig.cmake's per-configuration directories win over the three above
                foreach(_qb_planted_config IN LISTS CMAKE_CONFIGURATION_TYPES)
                    string(TOUPPER "${_qb_planted_config}" _qb_planted_upper)
                    set_target_properties(${_qb_planted_target} PROPERTIES
                        RUNTIME_OUTPUT_DIRECTORY_${_qb_planted_upper} "${_qb_planted_dir}/${_qb_planted_config}/bin"
                        ARCHIVE_OUTPUT_DIRECTORY_${_qb_planted_upper} "${_qb_planted_dir}/${_qb_planted_config}/lib"
                        LIBRARY_OUTPUT_DIRECTORY_${_qb_planted_upper} "${_qb_planted_dir}/${_qb_planted_config}/lib")
                endforeach()
            endif()
        endforeach()
        list(APPEND _qb_planted_pe "${_qb_planted_major}=$<TARGET_LINKER_FILE:${_qb_planted_target}>")
    endforeach()
    list(JOIN _qb_planted_pe "|" _qb_planted_pe)
    unset(_qb_planted_multi)
    unset(_qb_planted_major)
    unset(_qb_planted_dir)
    unset(_qb_planted_openssl)
    unset(_qb_planted_name)
    unset(_qb_planted_target)
    unset(_qb_planted_config)
    unset(_qb_planted_upper)
endif()
set(_qb_listing_live "")
if(Ngtcp2_FOUND AND DEFINED Ngtcp2_OPENSSL_MAJOR) # qb's own module found the helper: its block must have compared
    list(APPEND _qb_listing_live "-DQB_QUIC_FOUND_BY_QB=TRUE" "-DQB_QUIC_COMPARED=${_qb_quic_compared}")
endif()
if(_qb_quic_compared) # what the configure read, and the verdict it acted on
    list(APPEND _qb_listing_live "-DQB_QUIC_VERDICT=${_qb_quic_conflict}"
         "-DQB_QUIC_NGTCP2_MAJOR=${Ngtcp2_OPENSSL_MAJOR}" "-DQB_QUIC_NGTCP2_PATH=${Ngtcp2_OPENSSL_LIBRARY}"
         "-DQB_QUIC_NGTCP2_CRYPTO_MAJOR=${Ngtcp2_OPENSSL_CRYPTO_MAJOR}"
         "-DQB_QUIC_NGTCP2_CRYPTO_PATH=${Ngtcp2_OPENSSL_CRYPTO_LIBRARY}"
         "-DQB_QUIC_QB_MAJOR=${_qb_ssl_major}" "-DQB_QUIC_QB_PATH=${_qb_ssl_path}"
         "-DQB_QUIC_QB_CRYPTO_MAJOR=${_qb_crypto_major}" "-DQB_QUIC_QB_CRYPTO_PATH=${_qb_crypto_path}")
    list(JOIN _qb_quic_inputs "|" _qb_listing_inputs)
    list(APPEND _qb_listing_live "-DQB_QUIC_INPUTS=${_qb_listing_inputs}")
    unset(_qb_listing_inputs)
endif()
list(APPEND _qb_listing_live "-DQB_OPENSSL_INCLUDE_DIR=${OPENSSL_INCLUDE_DIR}")
if(NOT WIN32)
    list(APPEND _qb_listing_live "-DQB_SSL_LIBRARY=${OPENSSL_SSL_LIBRARY}"
         "-DQB_CRYPTO_LIBRARY=${OPENSSL_CRYPTO_LIBRARY}")
    if(DEFINED _qb_openssl_compared) # qb's OpenSSL check ran (SSL found): whether it compared, and what it read
        list(JOIN _qb_openssl_check_inputs "|" _qb_listing_inputs)
        list(APPEND _qb_listing_live "-DQB_OPENSSL_COMPARED=${_qb_openssl_compared}"
             "-DQB_OPENSSL_SSL_READ=${_qb_openssl_ssl_read}" "-DQB_OPENSSL_CRYPTO_READ=${_qb_openssl_crypto_read}"
             "-DQB_OPENSSL_CHECK_INPUTS=${_qb_listing_inputs}")
        unset(_qb_listing_inputs)
    endif()
endif()
if(DEFINED _qb_openssl_headers_major) # the major the check took the headers as, which QUIC's comparison stands in
    list(APPEND _qb_listing_live "-DQB_OPENSSL_HEADERS_MAJOR=${_qb_openssl_headers_major}")
endif()
add_test(NAME qb-io-test-unit-ngtcp2-openssl-listing
         COMMAND "${CMAKE_COMMAND}" "-DFIND_MODULE=${QB_CMAKE_DIR}/FindNgtcp2.cmake" "-DLIBRARY=${NGTCP2_CRYPTO_OSSL_LIBRARY}"
                 ${_qb_listing_live}
                 "-DQB_OPENSSL_VERSION=${OPENSSL_VERSION}" "-DQB_HAS_SSL=${QB_HAS_SSL}" "-DQB_HAS_QUIC=${QB_HAS_QUIC}"
                 "-DQB_TARGET_APPLE=${APPLE}" "-DQB_TARGET_WIN32=${WIN32}" "-DQB_TARGET_SYSTEM=${CMAKE_SYSTEM_NAME}"
                 "-DCMAKE_READELF=${CMAKE_READELF}" "-DCMAKE_OBJDUMP=${CMAKE_OBJDUMP}" "-DCMAKE_LINKER=${CMAKE_LINKER}"
                 "-DPLANTED_PE=${_qb_planted_pe}"
                 "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/ngtcp2-openssl-listing"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/ngtcp2-openssl-listing/check.cmake")
set_tests_properties(qb-io-test-unit-ngtcp2-openssl-listing PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 60)
# What a user's shell may hold, set for the three tests below that plant libraries and search for them (Huly QB-1484): the
# prefixes this configure found, the remedy qb prints for two OpenSSL majors, and a toolchain file that does not exist.
# Each test takes them out of its environment first; one that steers a search, left in, turns it red.
set(_qb_search_environment "OPENSSL_ROOT_DIR=${CMAKE_CURRENT_BINARY_DIR}/no-such-prefix"
                           "CMAKE_TOOLCHAIN_FILE=${CMAKE_CURRENT_BINARY_DIR}/no-such-toolchain.cmake")
foreach(_qb_search_package IN ITEMS "OPENSSL|OpenSSL" "NGTCP2|Ngtcp2")
    string(REPLACE "|" ";" _qb_search_names "${_qb_search_package}")
    list(GET _qb_search_names 0 _qb_search_name)
    if(${_qb_search_name}_INCLUDE_DIR)
        get_filename_component(_qb_search_prefix "${${_qb_search_name}_INCLUDE_DIR}" DIRECTORY)
        foreach(_qb_search_name IN LISTS _qb_search_names)
            list(APPEND _qb_search_environment "${_qb_search_name}_ROOT=${_qb_search_prefix}")
        endforeach()
    endif()
endforeach()
unset(_qb_search_package)
unset(_qb_search_names)
unset(_qb_search_name)
unset(_qb_search_prefix)
# quic-openssl-verdict (Huly QB-1185, QB-1190, QB-1213): the OpenSSL and QUIC decisions of qbDependencies.cmake
# (cmake/qbOpenSSL.cmake) on libraries planted in a scratch root, through a languageless fixture: qb's headers, libssl
# and libcrypto not one major, or older than 3.0, stop the configure; two OpenSSL majors between libngtcp2's and qb's
# disable QUIC and fail the configure under QB_REQUIRE_FEATURES=ON; two copies and one major do not; and `cmake --build`
# re-runs the configure when a library it read is rewritten, moved or removed, with Ninja and Unix Makefiles where their
# tools are found.
set(_qb_quic_verdict_args
    "-DQB_CMAKE_MODULE_DIR=${QB_ROOT_DIR}/cmake" "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/quic-openssl-verdict"
    "-DGENERATOR=${CMAKE_GENERATOR}" "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}" "-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}"
    "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}" "-DPLANTED_PE=${_qb_planted_pe}" "-DCMAKE_LINKER=${CMAKE_LINKER}"
    "-DCMAKE_OBJDUMP=${CMAKE_OBJDUMP}")
add_test(NAME qb-io-test-unit-quic-openssl-verdict
         COMMAND "${CMAKE_COMMAND}" ${_qb_quic_verdict_args}
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/quic-openssl-verdict/check.cmake")
# Its timeout and found-libraries' below: the tier above three times the longest pass that ended on the slowest host
# that runs them, the hosted macOS runner, where both run beside the whole suite: of nine passes this one read 72.9 to
# 94.7 s in eight and did not end in 110 s in one, found-libraries 51.3 to 95.6 s (on Linux, two copies pinned to one
# core: 19 s here, 6 s there before QB-1201's consumer cases). A bound that a slow pass reaches reports a hang where
# there is none (Huly QB-1284). Not serial: they share no file, port or lock, and contend for the processor only,
# which those passes measure.
set_tests_properties(qb-io-test-unit-quic-openssl-verdict PROPERTIES LABELS "tier:unit;module:qb-io${_qb_quic_label_tail}" TIMEOUT 300
                                                                     ENVIRONMENT "${_qb_search_environment}")
unset(_qb_quic_verdict_args)
# found-libraries (Huly QB-1192): the searches qbDependencies.cmake runs for Argon2, zlib, zstd and brotli
# (cmake/qbFoundLibraries.cmake) on libraries planted in a scratch root, through a languageless fixture: a library found
# is an input of the configure, and `cmake --build` re-runs it when an update removes the version found -- searched
# again, found where the update put it (pkg-config asked again where its tool is found), or found nowhere else and the
# configure stops, naming it -- with Ninja and Unix Makefiles where their tools are found; a path set by hand is kept.
# The consumer of an installed qb too (Huly QB-1201): the qbConfig.cmake an install generates searches its libraries --
# OpenSSL and libngtcp2 as well -- the same way, and reports one lost as the reason qb is not found.
# What this configure's own searches did is passed too, and re-derived: each package qbDependencies.cmake searched went
# through its wrapper (the value each entry had before it), a path the search produced is recorded, and each file
# found is an input of the configure.
set(_qb_found_libraries_args
    "-DQB_CMAKE_MODULE_DIR=${QB_ROOT_DIR}/cmake" "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/found-libraries"
    "-DGENERATOR=${CMAKE_GENERATOR}" "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}" "-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}"
    "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}" "-DC_COMPILER=${CMAKE_C_COMPILER}")
set(_qb_found_searched "") # each package qbDependencies.cmake searched: its feature on, its search not turned off
if(QB_HAS_SSL AND NOT CMAKE_DISABLE_FIND_PACKAGE_Argon2)
    list(APPEND _qb_found_searched argon2)
endif()
if(QB_HAS_COMPRESSION AND NOT CMAKE_DISABLE_FIND_PACKAGE_ZLIB)
    list(APPEND _qb_found_searched zlib)
endif()
if(QB_HAS_ZSTD)
    list(APPEND _qb_found_searched zstd)
endif()
if(QB_HAS_BROTLI)
    list(APPEND _qb_found_searched brotli)
endif()
list(JOIN _qb_found_searched "|" _qb_found_searched)
get_property(_qb_found_inputs DIRECTORY "${QB_ROOT_DIR}" PROPERTY CMAKE_CONFIGURE_DEPENDS)
list(JOIN _qb_found_inputs "|" _qb_found_inputs)
list(APPEND _qb_found_libraries_args "-DLIVE_SEARCHED=${_qb_found_searched}" "-DLIVE_INPUTS=${_qb_found_inputs}")
foreach(_qb_found_entry IN ITEMS ARGON2_INCLUDE_DIR ARGON2_LIBRARY ZLIB_INCLUDE_DIR ZLIB_LIBRARY_RELEASE ZSTD_INCLUDE_DIR
                                 ZSTD_LIBRARY BROTLI_INCLUDE_DIR BROTLI_ENCODER_LIBRARY BROTLI_DECODER_LIBRARY
                                 BROTLI_COMMON_LIBRARY)
    string(REGEX REPLACE "_.*" "" _qb_found_package "${_qb_found_entry}") # ARGON2, ZLIB, ZSTD, BROTLI
    set(_qb_found_wrapper "${_qb_found_package}")
    if(_qb_found_package STREQUAL "ARGON2")
        set(_qb_found_wrapper Argon2)
    elseif(_qb_found_package STREQUAL "ZSTD")
        set(_qb_found_wrapper Zstd)
    elseif(_qb_found_package STREQUAL "BROTLI")
        set(_qb_found_wrapper Brotli)
    endif()
    if(_qb_searched_${_qb_found_wrapper}) # its wrapper ran: the value now, before the search, and the record
        list(APPEND _qb_found_libraries_args "-DLIVE_${_qb_found_entry}=$CACHE{${_qb_found_entry}}|${_qb_before_${_qb_found_entry}}|$CACHE{_QB_FOUND_${_qb_found_entry}}")
    endif()
endforeach()
unset(_qb_found_searched)
unset(_qb_found_package)
unset(_qb_found_wrapper)
unset(_qb_found_inputs)
add_test(NAME qb-io-test-unit-found-libraries
         COMMAND "${CMAKE_COMMAND}" ${_qb_found_libraries_args}
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/found-libraries/check.cmake")
set_tests_properties(qb-io-test-unit-found-libraries PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 300
                                                                ENVIRONMENT "${_qb_search_environment}")
unset(_qb_found_libraries_args)
# installed-quic-openssl (Huly QB-1183, QB-1256): qbConfig.cmake, generated from cmake/qbConfig.cmake.in as an install
# does with a QUIC build's values, reports qb not found to a consumer whose OpenSSL, or whose libngtcp2's, is another
# major than qb's, with a remedy that, run as printed, finds one that is -- and says nothing when they agree; and so for
# a libngtcp2 older than the release qb was built against, or of another major (Huly QB-1284).
add_test(NAME qb-io-test-unit-installed-quic-openssl
         COMMAND "${CMAKE_COMMAND}" "-DQB_CMAKE_MODULE_DIR=${QB_ROOT_DIR}/cmake" "-DGENERATOR=${CMAKE_GENERATOR}"
                 "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/installed-quic-openssl" "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/installed-quic-openssl/check.cmake")
set_tests_properties(qb-io-test-unit-installed-quic-openssl PROPERTIES LABELS "tier:unit;module:qb-io${_qb_quic_label_tail}" TIMEOUT 60
                                                                       ENVIRONMENT "${_qb_search_environment}")
unset(_qb_search_environment)
# installed-windows-trust (Huly QB-1284): a static qb-io asks Windows which authorities it trusts, through crypt32, and
# only its consumer's link can say that library is missing. What the target asks a consumer to link, and what an install
# of qb writes for find_package(qb), both name it; the private header beside that code is not installed.
if(WIN32 AND QB_HAS_SSL)
    set(_qb_windows_trust_args "-DLINKS=$<JOIN:$<TARGET_PROPERTY:${PROJECT_NAME},INTERFACE_LINK_LIBRARIES>,|>")
    if(QB_INSTALL)
        get_directory_property(_qb_windows_trust_build DIRECTORY "${QB_ROOT_DIR}" BINARY_DIR)
        list(APPEND _qb_windows_trust_args "-DBUILD_DIR=${_qb_windows_trust_build}")
        unset(_qb_windows_trust_build)
    endif()
    add_test(NAME qb-io-test-unit-installed-windows-trust
             COMMAND "${CMAKE_COMMAND}" ${_qb_windows_trust_args}
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/installed-windows-trust/check.cmake")
    set_tests_properties(qb-io-test-unit-installed-windows-trust PROPERTIES LABELS "tier:unit;module:qb-io;ssl" TIMEOUT 60)
    unset(_qb_windows_trust_args)
endif()
# reconnect contract (Huly QB-126): the vocabulary every connection-keeping client shares, and the
# backoff arithmetic of qb::io::reconnect_policy that qbm-redis and qbm-http alias.
qb_add_test(MODULE qb-io TIER unit NAME reconnect-contract SOURCES core/reconnect-contract.cpp DEPENDS ${PROJECT_NAME})
# abi.h alone (Huly QB-1271): it pins QB_ABI_RETAIN to ELF, the check CI runs; and it is the header's only qb include,
# so under QB_TESTS_WERROR the warning g++ raised off ELF ("'retain' attribute ignored") fails a g++ build of it.
qb_add_test(MODULE qb-io TIER unit NAME abi-header-alone SOURCES core/abi-header-alone.cpp DEPENDS ${PROJECT_NAME})
# debug-macro-consumer (Huly QB-1284): a unit that defines DEBUG before <qb/io.h> compiles, QB_LOG_DEBUG included, and
# keeps its macro -- under every compiler; the layout oracle (tests/core/unit) compares that mode where clang runs it, and
# qb-core-test-unit-debug-macro-sources (there too) checks every unit of the three libraries with DEBUG defined.
qb_add_test(MODULE qb-io TIER unit NAME debug-macro-consumer SOURCES core/debug-macro-consumer.cpp DEPENDS ${PROJECT_NAME})
# uri-alloc (Huly QB-1248): each allocation of a uri read or parse fails in turn -- the copy of the text, the query map,
# decode() and encode(), normalize_path(): a failed read and an empty invalid uri, or what a std::string throws, never
# std::terminate(). Alone in its binary: it replaces the global allocation functions, which clang's Thread-, Memory- and
# DataFlowSanitizer, and its LeakSanitizer alone, cannot link off Apple -- the gate of
# qb-io-test-system-close-after-peer-alloc (tests/io/system), whose replacement this binary's is. Not under MSVC's
# Debug standard library either: its noexcept std::string constructors and moves allocate a container proxy, and a
# failure injected there terminates in the library (a multi-config build that reaches it anyway skips it in the source,
# on _ITERATOR_DEBUG_LEVEL).
if (NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT APPLE
         AND (QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address")))
    AND NOT (MSVC AND CMAKE_BUILD_TYPE STREQUAL "Debug"))
    qb_add_test(MODULE qb-io TIER unit NAME uri-alloc SOURCES core/uri-alloc.cpp DEPENDS ${PROJECT_NAME})
    # pipe-alloc (Huly QB-1284): what a pipe<char> is refused while it is written or read out reaches the caller.
    qb_add_test(MODULE qb-io TIER unit NAME pipe-alloc SOURCES core/pipe-alloc.cpp DEPENDS ${PROJECT_NAME})
endif ()
# global-allocation (Huly QB-1284): the replacement every test that counts or fails allocations includes
# (tests/shared/qb_test_global_allocation.h) -- the twenty forms each shown to its hook with their size, each block
# given back by its own family, a refused allocation failing as its form does, the standard library's own allocations
# through it. Registered where a program can replace the forms -- uri-alloc's gate without its MSVC Debug clause: no
# allocation the standard library makes is refused here --, which the source's static_assert holds to the header's own.
if (NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT APPLE
         AND (QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address"))))
    qb_add_test(MODULE qb-io TIER unit NAME global-allocation SOURCES core/global-allocation.cpp DEPENDS ${PROJECT_NAME})
endif ()
# build-contract-verdict (Huly QB-1248): the build contracts' verdict (cmake/check_build_contract.cmake) judged on
# outputs planted in a languageless fixture, nothing compiled -- a verdict that accepted a unit that builds, a second
# error, another reason or an output it read nothing of would turn every contract green -- qb-io's five and qbm-http's
# two -- and no contract could tell (build-contracts/contract-verdict/check.cmake). The fixture is built with Ninja or
# GNU make: under another generator, with no Ninja that runs on the PATH, the entry is skipped and says so. The
# contracts' environment: CLICOLOR_FORCE=1.
add_test(NAME qb-io-test-unit-build-contract-verdict
         COMMAND "${CMAKE_COMMAND}" "-DVERDICT=${QB_ROOT_DIR}/cmake/check_build_contract.cmake"
                 "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/build-contract-verdict" "-DGENERATOR=${CMAKE_GENERATOR}"
                 "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}" "-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}"
                 "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}" "-DCONFIG=$<CONFIG>"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/contract-verdict/check.cmake")
set_tests_properties(qb-io-test-unit-build-contract-verdict PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 120
                     ENVIRONMENT "CLICOLOR_FORCE=1" SKIP_REGULAR_EXPRESSION "build-contract-verdict: SKIPPED")
# no-case-ran (Huly QB-1284): the main() of qb's test binaries (cmake/qbTestMain.cmake) tells apart a binary of which no
# case ran -- every case skipped, none registered, every one disabled: its code, the entries' SKIP_RETURN_CODE --, one
# that ran, failed, ended badly after its cases or was asked for a part that holds no case, a list or a help; and a
# binary with its own main() keeps it -- a GoogleTest one that returns RUN_ALL_TESTS() as it is reads Failed under CTest
# when no case passed, the entries' FAIL_REGULAR_EXPRESSION. Five fixtures, built as every test binary is and never
# entries of their own, run by build-contracts/no-case-ran.cmake.
foreach(_qb_ncr fixture own-main none-registered all-disabled own-main-gtest)
    add_executable(qb-io-test-unit-no-case-ran-${_qb_ncr} build-contracts/no-case-ran/${_qb_ncr}.cpp)
    _qb_apply_target_properties(qb-io-test-unit-no-case-ran-${_qb_ncr})
    _qb_set_runtime_output_dir(qb-io-test-unit-no-case-ran-${_qb_ncr} "${CMAKE_BINARY_DIR}/bin/tests")
    _qb_link_test_main(qb-io-test-unit-no-case-ran-${_qb_ncr})
    # CTest runs these helpers from a script. Build them even when coverage is the first target.
    set_property(GLOBAL APPEND PROPERTY QB_BUILD_CONTRACT_TARGETS qb-io-test-unit-no-case-ran-${_qb_ncr})
    qb_apply_test_werror(qb-io-test-unit-no-case-ran-${_qb_ncr})
    if(WIN32)
        qb_ensure_runtime_dll_deployer("${CMAKE_BINARY_DIR}/bin/tests" _qb_ncr_deployer)
        if(_qb_ncr_deployer)
            add_dependencies(qb-io-test-unit-no-case-ran-${_qb_ncr} ${_qb_ncr_deployer})
        endif()
    endif()
endforeach()
get_test_property(qb-io-test-unit-uri-parse SKIP_RETURN_CODE _qb_ncr_code)
# live-registration (Huly QB-1284): a `REQUIRES live` entry as qb_add_test() registers it. In the suite its two cases
# run and pass, none skipped (no row's list moves for it). The no-case-ran contract runs it again under a CTest of its
# own with the properties the function gave this entry, planted to print the phrase the modules' live fixtures print in
# a case that skips: beside a pass, Passed; beside a failure, Failed; every case skipped, Skipped -- by the code; and the
# own-main GoogleTest fixture with the same properties.
qb_add_test(MODULE qb-io TIER unit NAME live-registration SOURCES build-contracts/live-registration/fixture.cpp REQUIRES live)
get_test_property(qb-io-test-unit-live-registration SKIP_RETURN_CODE _qb_ncr_live_code)
get_test_property(qb-io-test-unit-live-registration SKIP_REGULAR_EXPRESSION _qb_ncr_live_regex)
get_test_property(qb-io-test-unit-live-registration FAIL_REGULAR_EXPRESSION _qb_ncr_live_fail)
add_test(NAME qb-io-test-unit-no-case-ran
         COMMAND "${CMAKE_COMMAND}" "-DFIXTURE=$<TARGET_FILE:qb-io-test-unit-no-case-ran-fixture>"
                 "-DOWN_MAIN=$<TARGET_FILE:qb-io-test-unit-no-case-ran-own-main>"
                 "-DNONE_REGISTERED=$<TARGET_FILE:qb-io-test-unit-no-case-ran-none-registered>"
                 "-DALL_DISABLED=$<TARGET_FILE:qb-io-test-unit-no-case-ran-all-disabled>"
                 "-DOWN_MAIN_GTEST=$<TARGET_FILE:qb-io-test-unit-no-case-ran-own-main-gtest>"
                 "-DCODE=${QB_TEST_NO_CASE_RAN_EXIT_CODE}"
                 "-DENTRY_CODES=qb-io-test-unit-uri-parse=${_qb_ncr_code}"
                 "-DLIVE=$<TARGET_FILE:qb-io-test-unit-live-registration>" "-DLIVE_SKIP_CODE=${_qb_ncr_live_code}"
                 "-DLIVE_SKIP_REGEX=${_qb_ncr_live_regex}" "-DLIVE_FAIL_REGEX=${_qb_ncr_live_fail}" "-DCTEST=${CMAKE_CTEST_COMMAND}"
                 "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/no-case-ran-live"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/no-case-ran.cmake")
set_tests_properties(qb-io-test-unit-no-case-ran PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 60)
unset(_qb_ncr)
unset(_qb_ncr_code)
unset(_qb_ncr_live_code)
unset(_qb_ncr_live_regex)
unset(_qb_ncr_live_fail)
unset(_qb_ncr_deployer)

# Build contracts (Huly QB-1284; qb_add_build_contract(), cmake/qbBuildContract.cmake): the opt-in of an io object that
# may be destroyed in its handlers has one spelling -- `class T : public <qb's io base naming T>, public
# destructible_in_handlers<T>`, the base virtual or not -- and each other one does not compile, with a message of the
# base's own: a class derived from the one named to qb's template that names itself, a base that is not public, a mixin
# that opts in beside its client, an io object of a kind the opt-in does not cover, a server's session; and, with the
# compiler's own access error -- its message is the compiler's: `private` and the base's name --, a class derived from
# the base's own base (detail::handler_destructible). Each refused shape has its unit, beside its control -- the same
# unit with the honoured shape, the target of the entry's name. At the end of this file: the lines above it stay where
# the docs cite them.
function(qb_io_destructible_contract NAME UNIT MESSAGE)
    qb_add_build_contract(MODULE qb-io NAME ${NAME} SOURCE build-contracts/destructible-in-handlers/${UNIT}.cpp
                          LINK ${PROJECT_NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL MESSAGE "${MESSAGE}")
endfunction()
qb_io_destructible_contract(destructible-derived-further derived-further "T is not the class named to the io template of qb")
qb_io_destructible_contract(destructible-private-base private-base "destructible_in_handlers<T> is not a public base of T")
qb_io_destructible_contract(destructible-named-twice named-twice "T is not an io object the opt-in covers")
qb_io_destructible_contract(destructible-not-an-io-object not-an-io-object "T is not an io object the opt-in covers")
qb_io_destructible_contract(destructible-server-session server-session "T is a session of a server")
qb_io_destructible_contract(destructible-detail-base detail-base "handler_destructible.*private|private.*handler_destructible")

# qb::detail::part (Huly QB-1284; qb/utility/part.h): the part of a program's class that is one of qb's bases, found among its
# bases -- what qb asks through instead of a name looked up in the class, which is the program's. part pins what it
# finds for a class built on each of those bases and for a class built on none; part-not-public, for one that has the
# base as a private or a protected one, always with warnings as errors: a program that has one builds without a
# warning. The build contracts hold what it refuses, each beside its control (the same unit with a class it finds): a
# class with two of the bases asked for, one with two specializations of ONE of them -- which the compiler refuses, the
# class being asked itself --, and a class -- or a registry's session class -- asked where it is not complete.
qb_add_test(MODULE qb-io TIER unit NAME part SOURCES core/part.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io TIER unit NAME part-not-public SOURCES core/part-not-public.cpp DEPENDS ${PROJECT_NAME}
            COMPILE_OPTIONS $<IF:$<BOOL:${MSVC}>,/WX,-Werror>)
qb_add_build_contract(MODULE qb-io NAME part-two-bases SOURCE build-contracts/part/two-bases.cpp
                      LINK ${PROJECT_NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL
                      MESSAGE "qb::detail::part: the class has more than one of the bases qb asks one of")
qb_add_build_contract(MODULE qb-io NAME part-two-of-one-kind SOURCE build-contracts/part/two-of-one-kind.cpp
                      LINK ${PROJECT_NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL
                      MESSAGE "ambiguous|found in multiple base classes")
qb_add_build_contract(MODULE qb-io NAME part-incomplete SOURCE build-contracts/part/incomplete.cpp
                      LINK ${PROJECT_NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL
                      MESSAGE "qb::detail::part: a class is asked for its bases where it is complete")
qb_add_build_contract(MODULE qb-io NAME part-session-incomplete SOURCE build-contracts/part/session-incomplete.cpp
                      LINK ${PROJECT_NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL
                      MESSAGE "qb::detail::part: a session's class is asked for its io base where it is complete")
# program-names (Huly QB-1284): each name qb asks through qb::detail::part, in a class of the program's that declares it for
# something of its own, and the code of qb's that asks, run: it does what it does for a class that declares nothing.
qb_add_test(MODULE qb-io TIER unit NAME program-names SOURCES async/program-names.cpp DEPENDS ${PROJECT_NAME} LABELS ${_qb_quic_label})
# program-detail (Huly QB-1284): a program's own namespace `detail` beside its `using namespace qb::io;`, which compiles.
qb_add_test(MODULE qb-io TIER unit NAME program-detail SOURCES core/program-detail.cpp DEPENDS ${PROJECT_NAME})
# program-arguments (Huly QB-1284): qb's io bases on a class template over a type that is an error to instantiate, which a call
# or an operator of qb's that looks its name up by argument would instantiate.
qb_add_test(MODULE qb-io TIER unit NAME program-arguments SOURCES async/program-arguments.cpp DEPENDS ${PROJECT_NAME} LABELS ${_qb_quic_label})
# Build contracts (Huly QB-1284): an operation of an io object that a class may not name alone. qb asks the class for the output
# or the input it holds only where the class also supplies what sends the one or brings the other.
function(qb_io_operations_contract NAME MESSAGE)
    qb_add_build_contract(MODULE qb-io NAME operations-${NAME} SOURCE build-contracts/operations/${NAME}.cpp
                          LINK ${PROJECT_NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL MESSAGE "${MESSAGE}")
endfunction()
qb_io_operations_contract(pending-write-alone "this class's pendingWrite.. hides the count of the output that write.. sends")
qb_io_operations_contract(out-alone "this class's out.. takes what publish.. appends, and qb's write.. does not send it")
qb_io_operations_contract(pending-read-alone "this class's pendingRead.. hides the count of the input that read.. brings")
qb_io_operations_contract(another-has-server "has_server says whether a server registered this object, and this class gives it another value")
# A QUIC session's names, each the one its class may not take for its own: one unit, the name a definition gives it.
function(qb_io_session_name_contract NAME MESSAGE)
    string(TOUPPER "${NAME}" _name)
    string(REPLACE "-" "_" _name "${_name}")
    add_library(qb-io-contract-session-name-${NAME} INTERFACE)
    target_compile_definitions(qb-io-contract-session-name-${NAME} INTERFACE QB_CONTRACT_NAMES_${_name})
    qb_add_build_contract(MODULE qb-io NAME operations-session-${NAME} SOURCE build-contracts/operations/session-name.cpp
                          LINK ${PROJECT_NAME} qb-io-contract-session-name-${NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL
                          MESSAGE "${MESSAGE}, and this class declares one of its own: rename it" LABELS ${_qb_quic_label})
endfunction()
qb_io_session_name_contract(id "id.. is the stream a QUIC session serves")
qb_io_session_name_contract(connection-id "connection_id.. is the connection of a QUIC session's stream")
qb_io_session_name_contract(pending-write "pendingWrite.. counts the output queued for a session's stream")
qb_io_session_name_contract(out "out.. is the output queued for a session's stream")
qb_io_session_name_contract(pending-read "pendingRead.. counts the input a session's stream brought")
qb_io_session_name_contract(append "append.. takes what a session's stream brings")
qb_io_session_name_contract(process "process.. frames what a session's stream brought")
qb_io_session_name_contract(dispose "dispose.. ends a QUIC session")
# uri-tables (Huly QB-1284): the constants of uri.cpp hold no pointer, which a loader would have to write before main:
# uri.cpp alone -- the library has it in io.cpp's object -- compiled as the suite is, its object read with readelf, or with
# dumpbin for MSVC and clang-cl, beside a control that holds one (build-contracts/uri-tables/check.cmake). Not registered
# where neither reads the objects -- Mach-O; link-time optimization, whose objects hold no data yet --, nor for a coverage
# build, whose report would count uri.cpp twice. The source has the same tables there.
set(_qb_uri_tables_tool "")
set(_qb_uri_tables_kind "")
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    get_filename_component(_qb_uri_tables_linker_dir "${CMAKE_LINKER}" DIRECTORY)
    find_program(QB_DUMPBIN_EXECUTABLE dumpbin HINTS "${_qb_uri_tables_linker_dir}")
    set(_qb_uri_tables_kind dumpbin)
    set(_qb_uri_tables_tool "${QB_DUMPBIN_EXECUTABLE}")
elseif(UNIX AND NOT APPLE)
    set(_qb_uri_tables_kind readelf)
    set(_qb_uri_tables_tool "${CMAKE_READELF}")
endif()
if(_qb_uri_tables_tool AND NOT QB_ENABLE_LTO AND NOT QB_COVERAGE_COMPILE_OPTS)
    add_library(qb-io-test-unit-uri-tables-object OBJECT "${QB_ROOT_DIR}/src/qb/io/uri.cpp")
    add_library(qb-io-test-unit-uri-tables-control OBJECT build-contracts/uri-tables/control.cpp)
    foreach(_qb_uri_tables_unit object control)
        _qb_apply_target_properties(qb-io-test-unit-uri-tables-${_qb_uri_tables_unit})
        qb_apply_test_werror(qb-io-test-unit-uri-tables-${_qb_uri_tables_unit})
        target_link_libraries(qb-io-test-unit-uri-tables-${_qb_uri_tables_unit} PRIVATE ${PROJECT_NAME})
    endforeach()
    add_test(NAME qb-io-test-unit-uri-tables
             COMMAND "${CMAKE_COMMAND}" "-DOBJECT=$<TARGET_OBJECTS:qb-io-test-unit-uri-tables-object>"
                     "-DCONTROL=$<TARGET_OBJECTS:qb-io-test-unit-uri-tables-control>" "-DTOOL=${_qb_uri_tables_tool}"
                     "-DTOOL_KIND=${_qb_uri_tables_kind}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/uri-tables/check.cmake")
    set_tests_properties(qb-io-test-unit-uri-tables PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 60)
else()
    qb_status_message("qb-io-test-unit-uri-tables not registered: no readelf or dumpbin that reads this build's objects")
endif()
unset(_qb_uri_tables_tool)
unset(_qb_uri_tables_kind)
unset(_qb_uri_tables_linker_dir)
unset(_qb_uri_tables_unit)

# A door that keeps a callable to call it later owns it, or does not compile (Huly QB-1284; qb/utility/owned_callable.h).
# owned-callable pins which callables a door may own, what it keeps and which call operator answers; the build contracts
# hold the refusal of each clause -- its one message, which says what to write --, each beside its control, the same unit
# written as the message says. connect-name-that-changes: a callback connect asks, and about the call it makes.
qb_add_test(MODULE qb-io TIER unit NAME owned-callable SOURCES core/owned-callable.cpp DEPENDS ${PROJECT_NAME})
function(qb_io_owned_callable_contract NAME UNIT MESSAGE)
    qb_add_build_contract(MODULE qb-io NAME ${NAME} SOURCE build-contracts/owned-callable/${UNIT}.cpp
                          LINK ${PROJECT_NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL MESSAGE "${MESSAGE}")
endfunction()
qb_io_owned_callable_contract(owned-callable-does-not-copy does-not-copy
                              "this one does not copy: give std::move.name. to hand it over, or std::ref.name. and keep the object alive")
qb_io_owned_callable_contract(owned-callable-polymorphic polymorphic
                              "of a polymorphic class that is not final, may be a part of the object behind it .std::move would take that part alone too.: give std::ref.name.")
qb_io_owned_callable_contract(owned-callable-crtp-base crtp-base
                              "of a CRTP base, is a part of the object derived from it .std::move would take that part alone too.: give std::ref.name.")
qb_io_owned_callable_contract(owned-callable-shares-itself shares-itself
                              "shares itself, has no owner to share .nor has what std::move makes.: give std::ref.name.")
qb_io_owned_callable_contract(owned-callable-changed-by-its-call changed-by-its-call
                              "a call may change this one, the copy and not your object: give std::ref.name. to keep its state in your object, alive until its last call, or std::move.name. to hand it over")
qb_io_owned_callable_contract(connect-name-that-changes name-that-changes
                              "a call may change this one, the copy and not your object: give std::ref.name.")

# Build contract (Huly QB-1303; qb/utility/abi.h): with Microsoft's library, a source compiled at another
# _ITERATOR_DEBUG_LEVEL than qb is refused, with the setting to give. iterator-level-kept is the other side: the same
# source, with the definition the targets of a qb configured to keep those checks carry, compiles; an object, never
# linked, since its containers are not laid out as qb's.
if((MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC") AND NOT QB_ENABLE_MSVC_ITERATOR_DEBUG)
    qb_add_build_contract(MODULE qb-io NAME iterator-level SOURCE build-contracts/iterator-level/iterator-level.cpp
                          LINK ${PROJECT_NAME} CONTROL_DEFINITION QB_CONTRACT_CONTROL
                          MESSAGE "qb is built with _ITERATOR_DEBUG_LEVEL=0 and this source is not")
    add_library(qb-io-test-unit-iterator-level-kept OBJECT build-contracts/iterator-level/iterator-level.cpp)
    _qb_apply_target_properties(qb-io-test-unit-iterator-level-kept)
    qb_apply_test_werror(qb-io-test-unit-iterator-level-kept)
    target_link_libraries(qb-io-test-unit-iterator-level-kept PRIVATE ${PROJECT_NAME})
    target_compile_definitions(qb-io-test-unit-iterator-level-kept PRIVATE QB_MSVC_ITERATOR_DEBUG=1)
endif()

# read-path (Huly QB-1284, QB-1415): what a client does after each read is not split out of its dispatch as cold code. The
# object of a client that declares every handler, read with readelf beside a control that is split
# (build-contracts/read-path/check.cmake). clang's hot-cold splitting, on by default in Apple's clang alone, is asked for
# here. Registered where that was seen to tell the two apart, clang 19 and 22 on Linux x86-64: not for an instrumented
# build, whose functions clang does not split, nor with link-time optimization, whose objects hold no code yet.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64"
   AND CMAKE_READELF AND NOT QB_SANITIZE AND NOT QB_ENABLE_LTO AND NOT QB_COVERAGE_COMPILE_OPTS)
    add_library(qb-io-test-unit-read-path-object OBJECT build-contracts/read-path/client.cpp)
    add_library(qb-io-test-unit-read-path-control OBJECT build-contracts/read-path/control.cpp)
    foreach(_qb_read_path_unit object control)
        _qb_apply_target_properties(qb-io-test-unit-read-path-${_qb_read_path_unit})
        qb_apply_test_werror(qb-io-test-unit-read-path-${_qb_read_path_unit})
        target_link_libraries(qb-io-test-unit-read-path-${_qb_read_path_unit} PRIVATE ${PROJECT_NAME})
        target_compile_options(qb-io-test-unit-read-path-${_qb_read_path_unit}
                               PRIVATE -O2 -ffunction-sections "SHELL:-mllvm -hot-cold-split=true")
    endforeach()
    unset(_qb_read_path_unit)
    add_test(NAME qb-io-test-unit-read-path
             COMMAND "${CMAKE_COMMAND}" "-DOBJECT=$<TARGET_OBJECTS:qb-io-test-unit-read-path-object>"
                     "-DCONTROL=$<TARGET_OBJECTS:qb-io-test-unit-read-path-control>" "-DREADELF=${CMAKE_READELF}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/build-contracts/read-path/check.cmake")
    set_tests_properties(qb-io-test-unit-read-path PROPERTIES LABELS "tier:unit;module:qb-io" TIMEOUT 60)
endif()
