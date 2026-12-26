#
# qb - C++ Actor Framework
# Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
#
# Resolves GoogleTest and Google Benchmark before any test/benchmark targets are
# defined.
#
# Resolution policy (per dependency):
#   QB_USE_SYSTEM_GTEST / QB_USE_SYSTEM_BENCHMARK = ON
#       -> find_package(... CONFIG REQUIRED): require a system package, never fetch.
#   else, QB_DEPS_FETCH_FALLBACK = ON (default)
#       -> FetchContent with FIND_PACKAGE_ARGS: use the system package if present,
#          otherwise build the pinned tag from source ("system if present, else git").
#          Never the system package under QB_SANITIZE, nor in a Debug build with Microsoft's library.
#   else, QB_DEPS_FETCH_FALLBACK = OFF
#       -> always build the pinned tag from source (reproducible, ignores the system).
#
# FIND_PACKAGE_ARGS requires CMake >= 3.24 (the framework's minimum).
#
# Both FIND_PACKAGE_ARGS lists below spell QUIET and GLOBAL out explicitly. That is not
# style -- it is what keeps this file configurable on CMake 3.24 through 3.28, i.e. on
# every CMake older than 3.29, which includes the stock cmake of Ubuntu 24.04 LTS (3.28.3),
# Debian 12 (3.25.1) and RHEL 9 (3.26.5). See the note above each list; do not remove them.
#
# Include after project(), qbCompiler.cmake, qbDependencies.cmake, and qbFunctions.cmake,
# and before add_subdirectory(qb/src/qb/io).
# -----------------------------------------------------------------------------

if(QB_FETCH_GOOGLE_DEPS_INCLUDED)
    return()
endif()
set(QB_FETCH_GOOGLE_DEPS_INCLUDED TRUE)

if(NOT QB_BUILD_TESTS AND NOT QB_BUILD_BENCHMARKS)
    set(QB_HAS_GTEST FALSE)
    set(QB_HAS_BENCHMARK FALSE)
    return()
endif()

include(FetchContent)

# When GTest/benchmark resolve to a *system* package (find_package, e.g. a
# locally-installed GoogleTest), the imported targets (GTest::gtest_main, ...)
# are created in THIS directory scope and are NOT visible to sibling module
# subdirectories (qbm/*), which are added from the project root. That makes
# qb_add_test's `if(TARGET GTest::gtest_main)` false inside modules and fails
# with "no GTest target". Promote find_package imported targets to GLOBAL so
# module tests can see and link them. (CMAKE_FIND_PACKAGE_TARGETS_GLOBAL: CMake >= 3.24)
set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL TRUE)

# A Debug package of the system is compiled at the default iterator level of Microsoft's library, 2, and qb and its
# tests at level 0 (QB_ENABLE_MSVC_ITERATOR_DEBUG in qbConfig.cmake). A static one does not link, LNK2038; a DLL links
# without a word, and a std::string or a std::vector that crosses it corrupts memory (Huly QB-1303). So that package is
# not a candidate where a Debug build may be made: the pinned tag is built with the level of every other target.
# QB_USE_SYSTEM_GTEST=ON and QB_USE_SYSTEM_BENCHMARK=ON still force it, and say what it takes.
set(_qb_google_other_iterator_level FALSE)
if((MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC") AND NOT QB_ENABLE_MSVC_ITERATOR_DEBUG
   AND (CMAKE_BUILD_TYPE STREQUAL "Debug" OR "Debug" IN_LIST CMAKE_CONFIGURATION_TYPES))
    set(_qb_google_other_iterator_level TRUE)
endif()

# -----------------------------------------------------------------------------
# GoogleTest
# -----------------------------------------------------------------------------
# A sanitized build instruments its test framework too. A system GoogleTest is compiled without
# the sanitizer, and libc++'s container annotations then disagree between the library's TUs and
# ours: `GTestIsInitialized()` copies the argv vector that `GetArgvs()` built inside the library,
# and AddressSanitizer reports a container-overflow that is not one -- measured on macOS 26.6 /
# AppleClang 21 with Homebrew googletest: 3 of 372 root `sanitize` tests aborted, intermittently
# (heap layout decides), and the same binaries pass with detect_container_overflow=0. Under
# QB_SANITIZE the system package is therefore not offered as a candidate: FetchContent builds the
# pinned tag with the same flags as every other target. QB_USE_SYSTEM_GTEST=ON still forces the
# system package, and says what that buys.
if(QB_BUILD_TESTS OR QB_BUILD_BENCHMARKS)
    if(QB_USE_SYSTEM_GTEST)
        find_package(GTest CONFIG REQUIRED)
        if(QB_SANITIZE)
            qb_warning_message("QB_USE_SYSTEM_GTEST=ON under QB_SANITIZE='${QB_SANITIZE}': the system GoogleTest is not instrumented, expect sanitizer false positives at the library boundary")
        endif()
        if(_qb_google_other_iterator_level)
            qb_warning_message("QB_USE_SYSTEM_GTEST=ON in a Debug build with Microsoft's library: the system GoogleTest must be compiled with _ITERATOR_DEBUG_LEVEL=0, as qb is; one at the default level does not link (LNK2038), or corrupts memory as a DLL")
        endif()
        qb_status_message("Google Test: system package (QB_USE_SYSTEM_GTEST=ON)")
    else()
        if(MSVC)
            set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        endif()
        set(BUILD_GMOCK ON CACHE BOOL "" FORCE)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        set(gtest_build_tests OFF CACHE BOOL "" FORCE)
        set(gmock_build_tests OFF CACHE BOOL "" FORCE)

        # QUIET and GLOBAL are spelled out on purpose -- omitting them makes CMake < 3.29
        # emit a SYNTAX ERROR from inside its own FetchContent module, before any download:
        #
        #   CMake Error at .../Modules/FetchContent.cmake:1202:EVAL:1:
        #     Syntax Error in cmake code at column 107
        #     Argument not separated from preceding token by whitespace.
        #
        # Mechanism (FetchContent.cmake, 3.24.0 - 3.28.x). __FetchContent_declareDetails
        # accumulates the post-FIND_PACKAGE_ARGS items into __findPackageArgs as a
        # SPACE-separated string of bracket-quoted tokens (" [==[NAMES]==] [==[GTest]==]"),
        # then re-serialises it through cmake_language(EVAL). But it adds the two implicit
        # keywords with LIST commands, which join with ';' and not with a space:
        #     if(NOT __sawQuietKeyword)
        #       list(INSERT __findPackageArgs 0 QUIET)
        #     if(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL AND NOT __sawGlobalKeyword)
        #       list(APPEND __findPackageArgs GLOBAL)     <-- produces "...]==];GLOBAL"
        # so the evaluated line ends `[==[GTest]==];GLOBAL)`, and a bracket argument that is
        # not followed by whitespace is a parse error. Column 107 is exactly where the ';'
        # lands for the name `googletest` (116 for `googlebenchmark`). CMake 3.29.0 fixed it
        # by switching both to string(PREPEND/APPEND) -- see its FetchContent.cmake.
        #
        # It needs BOTH ingredients, which is why it stayed invisible: FIND_PACKAGE_ARGS with
        # at least one trailing argument, AND CMAKE_FIND_PACKAGE_TARGETS_GLOBAL true -- which
        # this file sets a few lines above, for a reason unrelated to any of this.
        #
        # Passing the keywords ourselves sets __sawQuietKeyword/__sawGlobalKeyword, so neither
        # list() call runs and the string stays well-formed. The resulting find_package() call
        # is byte-for-byte the one CMake would have built anyway, so this changes no behaviour
        # on 3.29+; it only stops 3.24-3.28 from corrupting it. Verified configuring on
        # 3.24.4 / 3.25.3 / 3.26.6 / 3.27.9 / 3.28.6 / 3.29.0 / 3.30.9 / 3.31.9 / 4.0.3 / 4.1.2.
        set(_gtest_fp_args "")
        if(QB_DEPS_FETCH_FALLBACK AND NOT QB_SANITIZE AND NOT _qb_google_other_iterator_level)
            set(_gtest_fp_args FIND_PACKAGE_ARGS QUIET GLOBAL NAMES GTest)
        elseif(QB_SANITIZE)
            qb_status_message("Google Test: system package not considered under QB_SANITIZE='${QB_SANITIZE}' (it would not be instrumented)")
        elseif(_qb_google_other_iterator_level)
            qb_status_message("Google Test: system package not considered in a Debug build with Microsoft's library (its iterator level is not qb's)")
        endif()

        FetchContent_Declare(
            googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG ${QB_GOOGLETEST_GIT_TAG}
            GIT_SHALLOW TRUE
            ${_gtest_fp_args}
        )
        FetchContent_MakeAvailable(googletest)

        if(DEFINED googletest_SOURCE_DIR)
            qb_status_message("Google Test: built from source (tag ${QB_GOOGLETEST_GIT_TAG})")
        else()
            qb_status_message("Google Test: system package (found via FIND_PACKAGE_ARGS)")
        endif()

        # Clang -Wcharacter-conversion on char8_t printing in gtest-printers.h (third-party).
        # Only present when gtest was built from source. The flag itself only exists on
        # newer Clang/AppleClang, so pair it with -Wno-unknown-warning-option (scoped to
        # these third-party targets) to stay silent on Clang versions that lack it. All FOUR
        # targets include that header, and under clang-cl googletest's own CMake adds `-WX`
        # (CMake reports clang-cl as MSVC): gmock and gmock_main FAILED to compile on clang 22
        # with only gtest exempted, and took the whole suite with them (Huly QB-201).
        foreach(_qb_gt gtest gtest_main gmock gmock_main)
            if(TARGET ${_qb_gt})
                target_compile_options(${_qb_gt} PRIVATE
                    $<$<OR:$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:AppleClang>>:-Wno-unknown-warning-option;-Wno-character-conversion>)
            endif()
        endforeach()
    endif()

    set(QB_HAS_GTEST TRUE)
    include(GoogleTest)
endif()

# -----------------------------------------------------------------------------
# Google Benchmark
# -----------------------------------------------------------------------------
if(QB_BUILD_BENCHMARKS)
    # 1.9.5 is the floor because it is the release where `benchmark::Benchmark` became public --
    # the benchmark sources name that type. Before 1.9.5 the registration object existed only
    # as `benchmark::internal::Benchmark` (measured on v1.9.2/3/4), from 1.9.5 a deprecated alias.
    # The floor equals the pinned tag: on the default path an older system package falls back to
    # the fetch; under the forced switch it is a configure ERROR (Ubuntu 24.04 ships 1.8.3).
    if(QB_USE_SYSTEM_BENCHMARK)
        find_package(benchmark 1.9.5 CONFIG REQUIRED)
        if(_qb_google_other_iterator_level)
            qb_warning_message("QB_USE_SYSTEM_BENCHMARK=ON in a Debug build with Microsoft's library: the system Google Benchmark must be compiled with _ITERATOR_DEBUG_LEVEL=0, as qb is; one at the default level does not link (LNK2038), or corrupts memory as a DLL")
        endif()
        qb_status_message("Google Benchmark: system package (QB_USE_SYSTEM_BENCHMARK=ON)")
    else()
        set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
        set(BENCHMARK_DOWNLOAD_DEPENDENCIES OFF CACHE BOOL "" FORCE)
        set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)

        # QUIET and GLOBAL spelled out for the same reason as GoogleTest above -- without them
        # CMake 3.24-3.28 fails to parse its own generated code (column 116 here, because the
        # offending ';' lands after the longer content name `googlebenchmark`). Full mechanism
        # in the GoogleTest block; do not "simplify" this back.
        set(_benchmark_fp_args "")
        if(QB_DEPS_FETCH_FALLBACK AND NOT QB_SANITIZE AND NOT _qb_google_other_iterator_level)
            set(_benchmark_fp_args FIND_PACKAGE_ARGS 1.9.5 QUIET GLOBAL NAMES benchmark)
        elseif(QB_SANITIZE)
            qb_status_message("Google Benchmark: system package not considered under QB_SANITIZE='${QB_SANITIZE}' (it would not be instrumented)")
        elseif(_qb_google_other_iterator_level)
            qb_status_message("Google Benchmark: system package not considered in a Debug build with Microsoft's library (its iterator level is not qb's)")
        endif()

        FetchContent_Declare(
            googlebenchmark
            GIT_REPOSITORY https://github.com/google/benchmark.git
            GIT_TAG ${QB_GOOGLEBENCHMARK_GIT_TAG}
            GIT_SHALLOW TRUE
            ${_benchmark_fp_args}
        )
        FetchContent_MakeAvailable(googlebenchmark)

        if(DEFINED googlebenchmark_SOURCE_DIR)
            qb_status_message("Google Benchmark: built from source (tag ${QB_GOOGLEBENCHMARK_GIT_TAG})")
        else()
            qb_status_message("Google Benchmark: system package (found via FIND_PACKAGE_ARGS)")
        endif()
    endif()

    set(QB_HAS_BENCHMARK TRUE)
endif()

# Fetched support libraries must compile with the same sanitizer instrumentation as
# their callers. Runtime linkage alone does not instrument their object files.
foreach(_qb_support gtest gtest_main gmock gmock_main benchmark benchmark_main)
    if(TARGET ${_qb_support})
        get_target_property(_qb_support_imported ${_qb_support} IMPORTED)
        if(NOT _qb_support_imported)
            target_compile_options(${_qb_support} PRIVATE ${QB_SANITIZE_COMPILE_OPTS})
            target_link_options(${_qb_support} PRIVATE ${QB_SANITIZE_LINK_OPTS})
        endif()
    endif()
endforeach()
