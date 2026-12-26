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
# qb Framework - Compiler Configuration Module
#
# This file configures compiler flags, optimizations, and performance settings
# for the qb framework. It provides high-performance compilation settings
# tailored to different platforms and compilers.
# -----------------------------------------------------------------------------

if(QB_COMPILER_INCLUDED)
    return()
endif()
set(QB_COMPILER_INCLUDED TRUE)

# Include required modules
include(CheckCXXCompilerFlag)
include(CheckCXXSourceCompiles)

# -----------------------------------------------------------------------------
# Compiler Detection and Information
# -----------------------------------------------------------------------------
qb_debug_message("Configuring compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")

# Set compiler-specific variables
set(QB_COMPILER_MSVC FALSE)
set(QB_COMPILER_GCC FALSE)
set(QB_COMPILER_CLANG FALSE)
set(QB_COMPILER_CLANG_CL FALSE)
set(QB_COMPILER_INTEL FALSE)

if(CMAKE_CXX_COMPILER_ID MATCHES "MSVC")
    set(QB_COMPILER_MSVC TRUE)
    set(QB_COMPILER_NAME "MSVC")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    set(QB_COMPILER_GCC TRUE)
    set(QB_COMPILER_NAME "GCC")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl: Clang behind MSVC's command line, ABI, CRT and STL. It takes the MSVC flag set
    # below, not the GCC/Clang one -- measured the other way round (Huly QB-201): `-Wall` is
    # clang-cl's spelling of `/Wall`, i.e. `-Weverything` (17 919 warnings on this tree), and
    # `-fPIC` / `-fomit-frame-pointer` / `-ffunction-sections` are ignored with a warning each.
    # The MSVC set it does understand, with the few clang-only exemptions added where the set
    # is built. Worth having: on the same host, the same tree and the same CRT, clang-cl 22 ran
    # qb's dispatch 10-18 % faster than MSVC 19.51 (qb-vs-others, QB-46).
    set(QB_COMPILER_MSVC TRUE)
    set(QB_COMPILER_CLANG_CL TRUE)
    set(QB_COMPILER_NAME "clang-cl")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(QB_COMPILER_CLANG TRUE)
    set(QB_COMPILER_NAME "Clang")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Intel")
    set(QB_COMPILER_INTEL TRUE)
    set(QB_COMPILER_NAME "Intel")
else()
    set(QB_COMPILER_NAME "Unknown")
    qb_warning_message("Unknown compiler: ${CMAKE_CXX_COMPILER_ID}")
endif()

# -----------------------------------------------------------------------------
# Base Compiler Flags
# -----------------------------------------------------------------------------
# Initialize to an empty STRING (not a bare `set(VAR)`): these are re-published
# to CACHE INTERNAL below, and a bare unset would let the later `list(APPEND)`
# read through to the stale cache and accumulate flags across reconfigures. An
# empty-string normal variable shadows the cache so each configure rebuilds
# cleanly (same idiom as QB_SANITIZE_*/QB_COVERAGE_* opts).
set(QB_CXX_FLAGS_BASE "")
set(QB_CXX_FLAGS_DEBUG "")
set(QB_CXX_FLAGS_RELEASE "")
set(QB_CXX_FLAGS_RELWITHDEBINFO "")
set(QB_CXX_FLAGS_MINSIZEREL "")

# Common base flags for all compilers
if(QB_COMPILER_MSVC)
    # MSVC specific flags
    list(APPEND QB_CXX_FLAGS_BASE
        "/nologo"           # Suppress startup banner
        "/EHsc"             # Enable C++ exceptions
        "/GR"               # Enable RTTI
        "/permissive-"      # Disable permissive mode
        "/Zc:__cplusplus"   # Enable proper __cplusplus macro
        "/Zc:preprocessor"  # Conformant preprocessor (required for __VA_OPT__)
        "/utf-8"            # Use UTF-8 encoding
        "/bigobj"           # Raise the COFF section-count limit (see below)
    )
    # /bigobj is not optional for this codebase. A COFF object file carries a 16-bit section
    # count (65280 usable); heavy template + coroutine translation units approach it on their
    # own, and AddressSanitizer pushes them over by emitting per-variable instrumentation
    # metadata sections. Without it:
    #   qbm/http/tests/system/http3/http3-loopback.cpp:
    #     fatal error C1128: number of sections exceeded object file format limit
    # under `cmake --preset sanitize -DQB_SANITIZE=address`. ELF and Mach-O have no comparable
    # limit, so neither the Linux nor the macOS toolchain can ever surface this -- it is a pure
    # COFF/Windows constraint. Applied to EVERY target rather than to the one file that tripped
    # first, because the next heavy TU would simply hit it again. The only cost is slightly
    # larger .obj files; there is no codegen or runtime effect.

    # ------------------------------------------------------------------------------------
    # /Ob1 -> /Ob2 in the optimised configurations CMake defaults to /Ob1.
    #
    # A C++20 coroutine's symmetric transfer -- `await_suspend` returning a coroutine_handle --
    # is REQUIRED by the language to be a tail call ([dcl.fct.def.coroutine]/5.2). At MSVC's
    # /Ob1 inline level the compiler cannot perform it, and it says so as an **error**, not a
    # warning, with no /WX anywhere on the command line:
    #
    #   coroutine-resilience.cpp(145,276,339):
    #     error C4737: Unable to perform required tail call. Performance may be degraded.
    #
    # It is right to make it an error: a symmetric transfer that is not a tail call grows the
    # stack on every resume, so a long await chain overflows it. The wording ("Performance may
    # be degraded") badly undersells that.
    #
    # Measured on this file, MSVC 19.51, one flag at a time -- the trigger is /Ob1 alone, not
    # /Zi and not /O2-vs-/O1:
    #     /Zi /O2 /Ob1  (RelWithDebInfo, CMake default) -> 3 errors
    #     /O1 /Ob1      (MinSizeRel,     CMake default) -> 3 errors
    #     /Zi /O2 /Ob2  -> clean      /O1 /Ob2 -> clean      /O2 /Ob2 (Release) -> clean
    #     /Od           (Debug)       -> clean (no optimiser, nothing to fail)
    # So `relwithdebinfo` did not build AT ALL on MSVC, and MinSizeRel would not either.
    #
    # REPLACED rather than appended: MSVC honours the last /Ob on the line, so appending /Ob2
    # does work -- but it also emits `D9025: overriding '/Ob1' with '/Ob2'` on every single
    # translation unit, which is noise in a project that counts its warnings. Replacing touches
    # only the token that is wrong and leaves any other flag the user set alone.
    #
    # For MinSizeRel this trades size for correctness. That is not a close call: the alternative
    # is a configuration that does not compile.
    foreach(_qb_cfg RELWITHDEBINFO MINSIZEREL)
        foreach(_qb_lang C CXX)
            if(CMAKE_${_qb_lang}_FLAGS_${_qb_cfg} MATCHES "/Ob1")
                string(REPLACE "/Ob1" "/Ob2" _qb_fixed "${CMAKE_${_qb_lang}_FLAGS_${_qb_cfg}}")
                # CACHE FORCE, because this must reach qbm/ and examples/ too: they are added
                # from the SUPERPROJECT's scope (CMakeLists.txt:83 qb_load_modules, :93
                # examples), not from qb's, so a directory-scoped set would stop at qb/.
                set(CMAKE_${_qb_lang}_FLAGS_${_qb_cfg} "${_qb_fixed}" CACHE STRING
                    "Flags used by the ${_qb_lang} compiler during ${_qb_cfg} builds." FORCE)
                qb_status_message(
                    "MSVC ${_qb_cfg}: /Ob1 -> /Ob2 (a coroutine symmetric transfer cannot be a tail call at /Ob1; error C4737)")
            endif()
        endforeach()
    endforeach()
    unset(_qb_fixed)

    # Warning configuration
    # /W4 enforces four classes this project deliberately does NOT enforce on GCC/clang, where the
    # set is `-Wall -Wextra -Wpedantic -Wno-unused-parameter` (see below). Because CI promotes
    # warnings to errors, leaving them on meant Windows failing the build on rules no other
    # platform applies -- a policy split, not a code defect. Each suppression below names the
    # GCC/clang decision it mirrors, so the two sets stay comparable when either is changed.
    list(APPEND QB_CXX_FLAGS_BASE
        "/W4"               # Warning level 4
        "/wd4251"           # DLL interface (no GCC/clang equivalent)
        "/wd4275"           # non-DLL interface (no GCC/clang equivalent)
        "/wd4996"           # deprecated functions
        "/wd4100"           # unreferenced parameter -- mirrors -Wno-unused-parameter
        "/wd4244"           # narrowing conversion -- GCC/clang do not enable -Wconversion
        "/wd4267"           # size_t narrowing -- same class as 4244
        "/wd4456"           # local hides local     -- GCC/clang do not enable -Wshadow
        "/wd4457"           # local hides parameter -- same class as 4456
        "/wd4458"           # local hides member    -- same class as 4456
        "/wd4459"           # local hides global    -- same class as 4456
        "/wd4324"           # structure padded due to alignas: that IS the point of alignas, and
                            # the framework over-aligns deliberately (EventBucket, mpsc queues,
                            # nanolog Item). No GCC/clang counterpart exists at any -W level.
        "/wd4702"           # unreachable code -- GCC/clang do not enable -Wunreachable-code. MSVC
                            # reports it per TEMPLATE INSTANTIATION (io.h's `if constexpr` disposal
                            # arms), so it fires on code that is live for other instantiations.
        "/wd4033"           # 'must return a value' on a COROUTINE. MSVC runs its missing-return
                            # analysis over the coroutine body, so a lambda returning task<T> whose
                            # last statement is `throw` is reported even though no path can reach
                            # the end. This is NOT a class the project declines to enforce: GCC and
                            # clang enable -Wreturn-type, the same class, and are correctly silent
                            # on the identical code -- measured with gcc 14.2 over the whole tree,
                            # zero diagnostics for examples/03-coroutines/13-retry-and-single-
                            # flight.cpp:150 and examples/06-modules/pgsql/03-transactions.cpp:214-217,
                            # the two sites MSVC flags. Suppressed here rather than at those sites
                            # because the alternative is an unreachable `co_return` planted in
                            # teaching material, which would teach that one is required. The class
                            # itself stays enforced -- three CI legs compile this tree with
                            # -Wreturn-type and promote warnings to errors.
    )
    if(QB_COMPILER_CLANG_CL)
        list(APPEND QB_CXX_FLAGS_BASE
            # `/Zc:preprocessor`, `/Zc:__cplusplus`, `/RTC1`, `/Ot`, `/Gy` name behaviour clang-cl
            # either always has or does not offer; it accepts them and says so, once per TU.
            "-Wno-unused-command-line-argument"
            # `/W4` above is clang's -Wall -Wextra here, which the GCC/Clang set already tunes:
            # the same exemptions, in clang's spelling (the MSVC `/wd` numbers above are cl's) --
            # and AFTER `/W4` on the line, or -Wextra switches them back on.
            "-Wno-unused-parameter"
            "-Wno-unused-private-field"
            "-Wno-missing-braces"
            "-Wno-deprecated-copy"
            "-Wno-missing-field-initializers"
            "-Wno-unused-but-set-variable"   # `errmsg` kept for a debugger in sys__socket.cpp
        )
    endif()
    
    # Debug flags
    list(APPEND QB_CXX_FLAGS_DEBUG
        "/Od"               # Disable optimization
        "/RTC1"             # Runtime checks
        "/MDd"              # Multi-threaded debug DLL
    )
    
    # Release flags
    list(APPEND QB_CXX_FLAGS_RELEASE
        "/O2"               # Maximize speed
        "/Ob2"              # Inline function expansion
        "/Ot"               # Favor fast code
        "/Gy"               # Enable function-level linking
        # NOTE: /GL is NOT here. Whole-program optimisation belongs to QB_ENABLE_LTO (below),
        # which is OFF by default. Having it unconditionally in the Release set meant MSVC found
        # /GL objects at link time, ABORTED the link and restarted it with /LTCG for every target
        # -- 211 restarts in one CI run -- while QB_ENABLE_LTO advertised the feature as opt-in.
        # Consumers also got LTCG they never asked for, and LTO objects are not portable across
        # compiler versions.
        "/MD"               # Multi-threaded DLL
        "/DNDEBUG"          # Define NDEBUG
    )
    
    # RelWithDebInfo flags
    list(APPEND QB_CXX_FLAGS_RELWITHDEBINFO
        "/O2"               # Maximize speed
        "/Ob2"              # Inline function expansion -- /Ob2, not CMake's default /Ob1:
                            # a coroutine symmetric transfer cannot be a tail call at /Ob1
                            # and MSVC errors (C4737). See the block near the top.
        "/Gy"               # Enable function-level linking
        "/Zi"               # Debug information
        "/MD"               # Multi-threaded DLL
        "/DNDEBUG"          # Define NDEBUG
    )
    
    # MinSizeRel flags
    list(APPEND QB_CXX_FLAGS_MINSIZEREL
        "/O1"               # Minimize size
        "/Ob2"              # Inline function expansion -- /Ob2, not CMake's default /Ob1:
                            # a coroutine symmetric transfer cannot be a tail call at /Ob1
                            # and MSVC errors (C4737). See the block near the top.
        "/Gy"               # Enable function-level linking
        "/MD"               # Multi-threaded DLL
        "/DNDEBUG"          # Define NDEBUG
    )

elseif(QB_COMPILER_GCC OR QB_COMPILER_CLANG)
    # GCC and Clang common flags
    list(APPEND QB_CXX_FLAGS_BASE
        "-Wall"                 # Enable all warnings
        "-Wextra"               # Enable extra warnings
        "-Wpedantic"            # Enable pedantic warnings
        "-Wno-unused-parameter" # Disable unused parameter warnings
        "-fPIC"                 # Position independent code
    )
    
    # Platform-specific flags
    if(QB_PLATFORM_LINUX)
        list(APPEND QB_CXX_FLAGS_BASE "-pthread")
    endif()
    
    # Debug flags
    list(APPEND QB_CXX_FLAGS_DEBUG
        "-O0"               # No optimization
        "-g3"               # Full debug information
        "-fstack-protector-strong"  # Stack protection
    )
    
    # Release flags
    list(APPEND QB_CXX_FLAGS_RELEASE
        "-O3"               # Aggressive optimization
        "-DNDEBUG"          # Define NDEBUG
        "-fomit-frame-pointer"  # Omit frame pointer
        "-ffunction-sections"   # Function sections
        "-fdata-sections"       # Data sections
    )
    
    # RelWithDebInfo flags
    list(APPEND QB_CXX_FLAGS_RELWITHDEBINFO
        "-O2"               # Optimize for speed
        "-g"                # Debug information
        "-DNDEBUG"          # Define NDEBUG
        "-ffunction-sections"   # Function sections
        "-fdata-sections"       # Data sections
    )
    
    # MinSizeRel flags
    list(APPEND QB_CXX_FLAGS_MINSIZEREL
        "-Os"               # Optimize for size
        "-DNDEBUG"          # Define NDEBUG
        "-ffunction-sections"   # Function sections
        "-fdata-sections"       # Data sections
    )
    
    # Compiler-specific optimizations
    if(QB_COMPILER_GCC)
        # GCC version-specific flags
        if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "9.0")
            list(APPEND QB_CXX_FLAGS_BASE "-Wno-error=deprecated-copy")
        endif()

        # -Wmissing-field-initializers (from -Wextra) fires on a construct C++ gives NO WAY to
        # satisfy: a designated initializer cannot name a BASE subobject, so every
        # `Quote{.symbol = "BTC"}` over a `qb::Request<T>`-derived event is reported as leaving
        # the base uninitialized -- which it does, deliberately, value-initializing it exactly as
        # intended. `[dcl.init.aggr]` forbids mixing designated and positional initializers, so
        # there is no spelling that both names the field and initializes the base.
        #
        # This is not a judgement call about warning hygiene, it is a measurement. On a full
        # gcc-14.2 build of this tree the diagnostic fired 23 times and **23 of 23** were that
        # base subobject (`Quote`, `SeatOp`, `MoneyOp`, `TicketOp` -- all `qb::Request<int>`):
        # a 0% true-positive rate against a construct the framework's own documentation teaches
        # (`qb/core/patterns/request.h`). Clang does not warn on any of them, so it is not a
        # portability signal either. Measured, not assumed: `D{{}, 1}` -- the base written
        # positionally -- is clean on gcc, and `NoBase{.a = 1}` -- the same fields with no base --
        # is clean too, which is what isolates the cause to the base subobject alone.
        #
        # Scoped to GCC and to GCC only. If a genuine flat-struct case ever appears, this line is
        # what has to be revisited, so leave the reasoning attached to it.
        list(APPEND QB_CXX_FLAGS_BASE "-Wno-missing-field-initializers")
        
    elseif(QB_COMPILER_CLANG)
        # Clang specific flags
        list(APPEND QB_CXX_FLAGS_BASE
            "-Wno-unused-private-field"
            "-Wno-missing-braces"
        )
        
        # Clang version-specific flags
        if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "10.0")
            list(APPEND QB_CXX_FLAGS_BASE "-Wno-deprecated-copy")
        endif()
    endif()
endif()

# -----------------------------------------------------------------------------
# High-Performance Optimizations
# -----------------------------------------------------------------------------
if(QB_ENABLE_OPTIMIZATIONS)
    qb_debug_message("Enabling high-performance optimizations")
    
    if(QB_COMPILER_MSVC)
        # MSVC optimizations (/favor:speed is not a cl.exe switch; /Ot favors fast code)
        list(APPEND QB_CXX_FLAGS_RELEASE
            "/Ot"              # Favor fast code (speed over size within /O2 budget)
        )
        if(QB_ENABLE_FAST_MATH)
            list(APPEND QB_CXX_FLAGS_RELEASE "/fp:fast")
        endif()
        
        # ISA-specific intrinsics only when targeting the host CPU -- an x86 one: /arch:AVX2 names no ARM64 ISA
        if(QB_ENABLE_NATIVE_ARCH AND QB_ARCH_64 AND NOT QB_ARCH_ARM)
            list(APPEND QB_CXX_FLAGS_RELEASE "/arch:AVX2")
        endif()
        
    elseif(QB_COMPILER_GCC OR QB_COMPILER_CLANG)
        # GCC/Clang optimizations
        list(APPEND QB_CXX_FLAGS_RELEASE
            "-funroll-loops"        # Unroll loops
            "-ftree-vectorize"      # Tree vectorization
        )
        if(QB_ENABLE_FAST_MATH)
            list(APPEND QB_CXX_FLAGS_RELEASE
                "-ffast-math"           # Fast math (breaks IEEE-754)
                "-fno-signed-zeros"     # No signed zeros
                "-fno-trapping-math"    # No trapping math
            )
        endif()
        
        # Architecture-specific optimizations. A macOS universal build compiles each TU once per slice,
        # so the baseline is chosen per slice (Huly QB-392): -march given to every slice made
        # "x86_64;arm64" hand -march=x86-64 to the arm64 compile.
        if(QB_OSX_UNIVERSAL)
            if(QB_ENABLE_NATIVE_ARCH)
                qb_warning_message("QB_ENABLE_NATIVE_ARCH ignored: CMAKE_OSX_ARCHITECTURES='${CMAKE_OSX_ARCHITECTURES}' is a universal build, and the host CPU is one slice's")
            endif()
            if("x86_64" IN_LIST CMAKE_OSX_ARCHITECTURES)
                # The x86_64 slice keeps the baseline a single-slice x86_64 build has; arm64 none, as below.
                list(APPEND QB_CXX_FLAGS_RELEASE "SHELL:-Xarch_x86_64 -march=x86-64")
            endif()
        elseif(QB_ENABLE_NATIVE_ARCH)
            # Tune for the build-host CPU. Ask before using it, with the tree's flags (qb_check_build_flag()):
            # older Apple Clang rejects -march=native on arm64, where -mcpu=native is the accepted spelling.
            # A check that fails is SAID as one (qbConfig.cmake) and the build never breaks.
            qb_check_build_flag("-march=native" QB_HAS_MARCH_NATIVE _qb_march_failed)
            if(QB_HAS_MARCH_NATIVE)
                list(APPEND QB_CXX_FLAGS_RELEASE "-march=native")
            else()
                qb_check_build_flag("-mcpu=native" QB_HAS_MCPU_NATIVE _qb_mcpu_failed)
                if(QB_HAS_MCPU_NATIVE)
                    list(APPEND QB_CXX_FLAGS_RELEASE "-mcpu=native")
                else()
                    qb_warn_failed_build_checks("QB_ENABLE_NATIVE_ARCH is ON and neither `-march=native` nor `-mcpu=native` is added, the build keeps the compiler's default target" "${_qb_march_failed}" "${_qb_mcpu_failed}")
                endif()
            endif()
        elseif(QB_ARCH_ARM64 AND NOT APPLE)
            # Generic ARMv8 baseline for non-Apple ARM64 (e.g. Linux servers).
            # On Apple Silicon, do NOT force -march=armv8-a: the toolchain already
            # targets the native apple-mN CPU, and forcing the generic baseline
            # downgrades codegen (loses LSE atomics and other extensions).
            list(APPEND QB_CXX_FLAGS_RELEASE "-march=armv8-a")
        elseif(QB_ARCH_64 AND NOT QB_ARCH_ARM)
            # Portable x86-64 baseline (deliberately conservative for distributable
            # binaries). Use QB_ENABLE_NATIVE_ARCH=ON to target the host CPU.
            list(APPEND QB_CXX_FLAGS_RELEASE "-march=x86-64")
        endif()
    endif()
endif()

# -----------------------------------------------------------------------------
# Link Time Optimization (LTO)
# -----------------------------------------------------------------------------
if(QB_ENABLE_LTO)
    qb_debug_message("Enabling Link Time Optimization")
    
    if(QB_COMPILER_MSVC)
        # /GL lives HERE, not in the unconditional Release set: it is what LTO means on MSVC, and
        # /LTCG below is useless without it. Release-scoped so a Debug build is unaffected.
        list(APPEND QB_CXX_FLAGS_RELEASE "/GL")
        set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} /LTCG")
        set(CMAKE_SHARED_LINKER_FLAGS_RELEASE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE} /LTCG")
        set(CMAKE_STATIC_LINKER_FLAGS_RELEASE "${CMAKE_STATIC_LINKER_FLAGS_RELEASE} /LTCG")
        
    elseif(QB_COMPILER_GCC OR QB_COMPILER_CLANG)
        # GCC/Clang LTO
        qb_check_build_flag("-flto" QB_HAS_LTO_FLAG _qb_lto_failed)
        if(QB_HAS_LTO_FLAG)
            list(APPEND QB_CXX_FLAGS_RELEASE "-flto")
            set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} -flto")
            set(CMAKE_SHARED_LINKER_FLAGS_RELEASE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE} -flto")
            if(QB_COMPILER_GCC)
                list(APPEND QB_CXX_FLAGS_RELEASE "-fuse-linker-plugin")
            endif()
        else()
            qb_warn_failed_build_checks("QB_ENABLE_LTO is ON and `-flto` is not added, the build is not link-time optimized" "${_qb_lto_failed}")
        endif()
    endif()
endif()

# -----------------------------------------------------------------------------
# Profiling Support
# -----------------------------------------------------------------------------
if(QB_WITH_PROFILING)
    qb_debug_message("Enabling profiling support")
    
    if(QB_COMPILER_GCC OR QB_COMPILER_CLANG)
        list(APPEND QB_CXX_FLAGS_BASE
            "-pg"               # Enable profiling
            "-fno-omit-frame-pointer"  # Keep frame pointer for profiling
        )
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -pg")
        set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -pg")
    endif()
endif()

# -----------------------------------------------------------------------------
# Sanitizers (QB_SANITIZE)
# -----------------------------------------------------------------------------
# QB_SANITIZE is a comma-separated list (e.g. "address,undefined", "thread", "memory",
# "leak"). The flags are applied to EVERY qb / qbm / test target and their link step
# via qb_apply_compiler_flags() / qb_apply_linker_flags() — not just to Debug — so the
# whole instrumented set is consistent regardless of CMAKE_BUILD_TYPE.
set(QB_SANITIZE_COMPILE_OPTS "")
set(QB_SANITIZE_LINK_OPTS "")
if(QB_SANITIZE)
    if(QB_WITH_PROFILING)
        qb_warning_message("QB_SANITIZE='${QB_SANITIZE}' is incompatible with QB_WITH_PROFILING (tcmalloc/gperftools intercept the same hooks); disable one")
    endif()

    if(QB_COMPILER_GCC OR QB_COMPILER_CLANG)
        list(APPEND QB_SANITIZE_COMPILE_OPTS
            "-fsanitize=${QB_SANITIZE}"
            "-fno-omit-frame-pointer"   # readable stack traces
            "-fno-sanitize-recover=all" # abort on first error (CI-friendly)
            "-g"                        # symbolized reports
        )
        list(APPEND QB_SANITIZE_LINK_OPTS "-fsanitize=${QB_SANITIZE}")
        include("${CMAKE_CURRENT_LIST_DIR}/qbSanitizerCheck.cmake") # asks the compiler, says what it answers, stops nothing
        if(QB_INSTALL)
            message(STATUS "[qb] Installed qb consumers must pass -fsanitize=${QB_SANITIZE} on the final link line for the matching runtime. The exported targets leave this to the consumer.")
        endif()
    elseif(QB_COMPILER_MSVC)
        # MSVC only ships AddressSanitizer.
        if(QB_SANITIZE MATCHES "address")
            list(APPEND QB_SANITIZE_COMPILE_OPTS "/fsanitize=address")

            # ...and it must reach EVERY object in the link, including third-party ones.
            #
            # With /fsanitize=address the Microsoft STL turns on its container annotations and
            # stamps a `detect_mismatch` record into each object file. Linking an object built
            # WITH the flag against one built WITHOUT it is then a hard error, not a degraded
            # build:
            #   gtest.lib(gtest-all.cc.obj) : error LNK2038: mismatch detected for
            #   'annotate_string': value '0' doesn't match value '1' in pipe-allocator.cpp.obj
            #   (same for 'annotate_vector' and 'annotate_optional')
            # QB_SANITIZE_COMPILE_OPTS is applied per target by qb_apply_compiler_flags(), which
            # covers qb's and qbm's own targets but NOT the googletest/gmock targets FetchContent
            # builds -- so every single test executable failed to link and the `sanitize` preset
            # was completely unusable on Windows. clang and gcc link mixed sanitized/unsanitized
            # objects without complaint, which is exactly why neither reference platform could
            # reveal this.
            #
            # Directory-scope so every target created afterwards inherits it -- this include()
            # runs before qbFetchGoogleDeps.cmake, so googletest is covered. Targets that also
            # receive the flag per-target simply get it twice, which MSVC accepts.
            add_compile_options("/fsanitize=address")
            qb_status_message("Sanitizers enabled (MSVC): address (build-wide: MSVC cannot link mixed ASan/non-ASan objects)")
            if(QB_INSTALL)
                message(STATUS "[qb] Installed qb consumers must build all objects with /fsanitize=address and link with the matching MSVC runtime. The exported targets leave this to the consumer.")
            endif()

            # Name what was DROPPED, not only what was kept. The `sanitize` preset asks for
            # `address,undefined,vptr` and MSVC has no UBSan: only the first of the three is left.
            # The status line above says "address", which IMPLIES it -- and an implication is
            # not a report: GUARDRAILS.md tells an agent to "run sanitize (ASan+UBSan)", so a
            # green Windows run was readable as UBSan coverage that never existed. A leg that
            # quietly drops out while the run still prints green is the exact defect class the
            # verify.sh battery exists for; the same standard belongs here.
            string(REPLACE "," ";" _qb_san_requested "${QB_SANITIZE}")
            list(REMOVE_ITEM _qb_san_requested "address")
            if(_qb_san_requested)
                # ONE argument, and no ';' in it: qb_warning_message() forwards its ARGN, which CMake joins with ';'.
                list(JOIN _qb_san_requested ", " _qb_san_requested)
                qb_warning_message("MSVC has no ${_qb_san_requested} sanitizer — QB_SANITIZE='${QB_SANITIZE}' was honoured as ADDRESS ONLY. Do not report this build as covering them.")
            endif()
            unset(_qb_san_requested)
        else()
            qb_warning_message("MSVC only supports /fsanitize=address; ignoring QB_SANITIZE='${QB_SANITIZE}'")
        endif()
    endif()
endif()

# -----------------------------------------------------------------------------
# Coverage instrumentation
# -----------------------------------------------------------------------------
# Coverage must be applied per target. Setting global CMAKE_*_FLAGS after the
# source tree has already created targets does not retrofit existing targets.
set(QB_COVERAGE_COMPILE_OPTS "")
set(QB_COVERAGE_LINK_OPTS "")
if(QB_BUILD_COVERAGE)
    if(WIN32)
        qb_warning_message("QB_BUILD_COVERAGE is not supported on Windows")
    elseif(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        qb_warning_message("QB_BUILD_COVERAGE is intended for Debug builds")
    elseif(QB_COMPILER_CLANG)
        # clang: LLVM source-based coverage (precise region/line mapping, native
        # `llvm-cov` reporting). Report via llvm-profdata + llvm-cov (see the root
        # CMakeLists coverage section). This is the right path on macOS, where gcc's
        # gcov cannot read clang .gcno.
        list(APPEND QB_COVERAGE_COMPILE_OPTS
            "-g"
            "-O0"
            "-fprofile-instr-generate"
            "-fcoverage-mapping"
        )
        list(APPEND QB_COVERAGE_LINK_OPTS "-fprofile-instr-generate")
        set(QB_COVERAGE_KIND "llvm" CACHE INTERNAL "coverage instrumentation kind")
        qb_status_message("Coverage instrumentation enabled (LLVM source-based)")
    elseif(QB_COMPILER_GCC)
        # gcc: gcov-style instrumentation (the reference toolchain; matches CI).
        # -fprofile-update=atomic: the counters are bumped from EVERY VirtualCore thread at once, and a
        # plain increment races. It went unnoticed while ev.c was outside the instrumented set; the day
        # it joined (Huly QB-192) lcov refused the report -- "Unexpected negative count '-5' for
        # ev.c:2925" (get_clock, the hottest cross-thread line there is) -- and gcov's own advice is
        # this flag. Correct counts, not --ignore-errors negative, which would keep the corruption.
        list(APPEND QB_COVERAGE_COMPILE_OPTS
            "-g"
            "-O0"
            "-fprofile-arcs"
            "-ftest-coverage"
            "-fprofile-update=atomic"
        )
        list(APPEND QB_COVERAGE_LINK_OPTS "--coverage")
        set(QB_COVERAGE_KIND "gcov" CACHE INTERNAL "coverage instrumentation kind")
        qb_status_message("Coverage instrumentation enabled (gcov)")
    endif()
endif()

# -----------------------------------------------------------------------------
# Thread Support
# -----------------------------------------------------------------------------
find_package(Threads REQUIRED)
if(NOT CMAKE_USE_PTHREADS_INIT AND NOT WIN32)
    qb_error_message("pthreads not found but required for qb framework")
endif()

# -----------------------------------------------------------------------------
# Helper Functions
# -----------------------------------------------------------------------------
function(qb_apply_compiler_flags target)
    set_property(TARGET ${target} PROPERTY QB_COMPILER_FLAGS_APPLIED ON) # read by qb_require_tree_flags()
    # Apply base flags
    target_compile_options(${target} PRIVATE ${QB_CXX_FLAGS_BASE})
    
    # Apply configuration-specific flags
    if(QB_CXX_FLAGS_DEBUG)
        target_compile_options(${target} PRIVATE $<$<CONFIG:Debug>:${QB_CXX_FLAGS_DEBUG}>)
    endif()
    if(QB_CXX_FLAGS_RELEASE)
        target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:${QB_CXX_FLAGS_RELEASE}>)
    endif()
    if(QB_CXX_FLAGS_RELWITHDEBINFO)
        target_compile_options(${target} PRIVATE $<$<CONFIG:RelWithDebInfo>:${QB_CXX_FLAGS_RELWITHDEBINFO}>)
    endif()
    if(QB_CXX_FLAGS_MINSIZEREL)
        target_compile_options(${target} PRIVATE $<$<CONFIG:MinSizeRel>:${QB_CXX_FLAGS_MINSIZEREL}>)
    endif()

    # Sanitizer flags last so -fno-omit-frame-pointer wins over Release's
    # -fomit-frame-pointer on the command line.
    if(QB_SANITIZE_COMPILE_OPTS)
        target_compile_options(${target} PRIVATE ${QB_SANITIZE_COMPILE_OPTS})
    endif()

    if(QB_COVERAGE_COMPILE_OPTS)
        target_compile_options(${target} PRIVATE ${QB_COVERAGE_COMPILE_OPTS})
    endif()

    # Link threads if needed
    if(CMAKE_USE_PTHREADS_INIT)
        target_link_libraries(${target} PRIVATE Threads::Threads)
    endif()
endfunction()

function(qb_apply_linker_flags target)
    set_property(TARGET ${target} PROPERTY QB_LINKER_FLAGS_APPLIED ON) # read by qb_require_tree_flags()
    # Sanitizer runtime must be on the link line of every instrumented target.
    if(QB_SANITIZE_LINK_OPTS)
        target_link_options(${target} PRIVATE ${QB_SANITIZE_LINK_OPTS})
    endif()

    if(QB_COVERAGE_LINK_OPTS)
        target_link_options(${target} PRIVATE ${QB_COVERAGE_LINK_OPTS})
    endif()

    if(QB_COMPILER_MSVC)
        # Give Windows the stack POSIX already gives.
        #
        # A PE image reserves 1 MiB of stack by default; Linux and macOS give 8 MiB, and
        # std::thread inherits the image's reserve, so every VirtualCore worker gets it too.
        # qb's recursion budgets were calibrated on the POSIX figure -- concretely,
        # kJsonMaxNestingDepth = 512 in qb/io/protocol/json.h bounds a recursive-descent parse.
        # Measured max survivable nesting on this toolchain, one process per depth, parsing on a
        # thread created with an explicit reserve:
        #
        #                              1 MiB stack        8 MiB stack
        #   json::parse   (text)       ~32760  (64x)      -            <- text frames are tiny
        #   from_msgpack  /O2          ~2208   (4.3x)     -
        #   from_msgpack  /Od          ~1144   (2.2x)     -
        #   from_msgpack  ASan         ~492    (1.0x)     ~3988 (7.8x)
        #
        # The binary reader's frames are ~30x the text parser's, so at 1 MiB the accepted limit
        # (512) sits exactly ON the cliff (492) under ASan -- which is precisely the
        # `AddressSanitizer: stack-overflow` that killed qb-io-test-unit-json-depth-guard. At
        # 8 MiB the margin is 7.8x, i.e. the margin the constant was chosen for.
        #
        # Reserving is not committing: this costs address space, not RAM. On x64 that is free.
        # Preferred over lowering the depth limit because it changes NO accepted input and fixes
        # the whole class rather than the one path that happened to be measured. INTERFACE so an
        # application linking qb inherits it; MSVC honours the LAST /STACK, so a consumer that
        # wants a different size just passes its own.
        #
        # 64-BIT ONLY, deliberately. A 32-bit process has ~2 GiB of user address space, so an
        # 8 MiB *reserve* per thread caps it at ~256 threads -- an actor framework can plausibly
        # want more, and exhausting address space is a worse failure than a deep parse. qb does
        # support 32-bit (QB_ARCH_32), so on that target the right lever is a lower nesting limit
        # for the binary path, not a bigger stack. Left as a stated gap rather than traded away
        # silently.
        if(CMAKE_SIZEOF_VOID_P EQUAL 8)
            target_link_options(${target} PRIVATE /STACK:8388608)
            get_target_property(_qb_type ${target} TYPE)
            if(NOT _qb_type STREQUAL "EXECUTABLE")
                target_link_options(${target} INTERFACE /STACK:8388608)
            endif()
        endif()

        # MSVC linker optimizations
        target_link_options(${target} PRIVATE 
            $<$<CONFIG:Release>:/OPT:REF>
            $<$<CONFIG:RelWithDebInfo>:/OPT:REF>
            $<$<CONFIG:MinSizeRel>:/OPT:REF>
        )
        
    elseif(QB_PLATFORM_MACOS AND (QB_COMPILER_GCC OR QB_COMPILER_CLANG))
        # macOS/Apple ld64 linker optimizations
        target_link_options(${target} PRIVATE 
            $<$<CONFIG:Release>:-Wl,-dead_strip>
            $<$<CONFIG:RelWithDebInfo>:-Wl,-dead_strip>
            $<$<CONFIG:MinSizeRel>:-Wl,-dead_strip>
        )
        
        # Strip symbols in release builds (macOS style)
        target_link_options(${target} PRIVATE 
            $<$<CONFIG:Release>:-Wl,-x>
            $<$<CONFIG:MinSizeRel>:-Wl,-x>
        )
        
    elseif(QB_PLATFORM_LINUX AND (QB_COMPILER_GCC OR QB_COMPILER_CLANG))
        # Linux/GNU ld linker optimizations
        target_link_options(${target} PRIVATE 
            $<$<CONFIG:Release>:-Wl,--gc-sections>
            $<$<CONFIG:RelWithDebInfo>:-Wl,--gc-sections>
            $<$<CONFIG:MinSizeRel>:-Wl,--gc-sections>
        )
        
        # Strip debug symbols in release builds (GNU style)
        target_link_options(${target} PRIVATE 
            $<$<CONFIG:Release>:-Wl,--strip-all>
            $<$<CONFIG:MinSizeRel>:-Wl,--strip-all>
        )
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Feature Detection
# -----------------------------------------------------------------------------
function(qb_check_cpp_features)
    # Probe AT qb's language level, not at the compiler's default one.
    #
    # qbConfig.cmake only writes the global CMAKE_CXX_STANDARD when qb is top-level (deliberately
    # -- see the long note there about leaking qb's standard into a parent). Nothing else set it,
    # and check_cxx_source_compiles() with no -std= compiles at the COMPILER's default: C++14 on
    # Apple clang / GCC. So in every embedded build -- which includes this superproject and every
    # FetchContent consumer -- six of the seven probes below failed for want of an -std= flag, not
    # for want of the feature:
    #     src.cxx:2:28: error: no member named 'optional' in namespace 'std'
    # The one survivor, QB_HAS_STRING_VIEW (libc++ exposes <string_view> pre-C++17), then reached
    # consumers inside qbTargets.cmake's INTERFACE_COMPILE_DEFINITIONS. Two hosts with different
    # default standards therefore produced packages with different public compile definitions --
    # package nondeterminism, exit 0, and the only trace is an ordinary
    # "-- Performing Test QB_HAS_OPTIONAL - Failed" status line.
    #
    # Function scope, so this does not leak: CMP0067 (NEW under cmake_minimum_required(3.24))
    # makes try_compile honour these.
    set(CMAKE_CXX_STANDARD ${QB_CXX_STANDARD})
    set(CMAKE_CXX_STANDARD_REQUIRED ON)

    # Check for C++17 features (guaranteed by the C++20 baseline)
    check_cxx_source_compiles(
        "#include <optional>
         int main() { std::optional<int> opt; return 0; }"
        QB_HAS_OPTIONAL
    )

    check_cxx_source_compiles(
        "#include <string_view>
         int main() { std::string_view sv; return 0; }"
        QB_HAS_STRING_VIEW
    )

    check_cxx_source_compiles(
        "#include <variant>
         int main() { std::variant<int, double> v; return 0; }"
        QB_HAS_VARIANT
    )

    check_cxx_source_compiles(
        "#include <concepts>
         template<typename T>
         concept Integral = std::is_integral_v<T>;
         int main() { return 0; }"
        QB_HAS_CONCEPTS
    )

    # Check for C++23 features
    check_cxx_source_compiles(
        "#include <expected>
         int main() { std::expected<int, int> e; return 0; }"
        QB_HAS_EXPECTED
    )

    check_cxx_source_compiles(
        "#include <format>
         int main() { std::format_args args; return 0; }"
        QB_HAS_FORMAT
    )

    check_cxx_source_compiles(
        "#include <print>
         int main() { std::print(\"Hello\"); return 0; }"
        QB_HAS_PRINT
    )

    # Set compile definitions based on feature availability
    if(QB_HAS_OPTIONAL)
        list(APPEND QB_COMPILE_DEFINITIONS "QB_HAS_OPTIONAL=1")
    endif()
    if(QB_HAS_STRING_VIEW)
        list(APPEND QB_COMPILE_DEFINITIONS "QB_HAS_STRING_VIEW=1")
    endif()
    if(QB_HAS_VARIANT)
        list(APPEND QB_COMPILE_DEFINITIONS "QB_HAS_VARIANT=1")
    endif()
    if(QB_HAS_CONCEPTS)
        list(APPEND QB_COMPILE_DEFINITIONS "QB_HAS_CONCEPTS=1")
    endif()
    if(QB_HAS_EXPECTED)
        list(APPEND QB_COMPILE_DEFINITIONS "QB_HAS_EXPECTED=1")
    endif()
    if(QB_HAS_FORMAT)
        list(APPEND QB_COMPILE_DEFINITIONS "QB_HAS_FORMAT=1")
    endif()
    if(QB_HAS_PRINT)
        list(APPEND QB_COMPILE_DEFINITIONS "QB_HAS_PRINT=1")
    endif()

    # Update parent scope
    set(QB_COMPILE_DEFINITIONS ${QB_COMPILE_DEFINITIONS} PARENT_SCOPE)
endfunction()

# Run feature detection
qb_check_cpp_features()

# Suppress Windows.h min/max macros — added to QB_COMPILE_DEFINITIONS so they
# propagate as PUBLIC compile definitions to every target that links against qb,
# including third-party modules (qbm, examples, tests). This guarantees
# NOMINMAX is on the compiler command line before any header is parsed.
if(QB_COMPILER_MSVC)
    list(APPEND QB_COMPILE_DEFINITIONS "NOMINMAX" "WIN32_LEAN_AND_MEAN")
endif()

# The iterator checks of Microsoft's library: see QB_ENABLE_MSVC_ITERATOR_DEBUG in qbConfig.cmake. By the library, not
# the driver: clang++ on an MSVC target uses it too. Public, as the two above, for the targets that link qb; and for the
# directory, which reaches the googletest and benchmark targets built here, whose objects the linker would refuse
# beside qb's (LNK2038). This file is included before qbFetchGoogleDeps.cmake.
# With the option, the definition says so to qb/utility/abi.h, which refuses a source compiled at another level than qb.
if(MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
    if(QB_ENABLE_MSVC_ITERATOR_DEBUG)
        set(_qb_msvc_stl_definitions "QB_MSVC_ITERATOR_DEBUG=1")
    else()
        set(_qb_msvc_stl_definitions "_ITERATOR_DEBUG_LEVEL=0" "$<$<CONFIG:Debug>:_MSVC_STL_HARDENING=1>")
    endif()
    list(APPEND QB_COMPILE_DEFINITIONS ${_qb_msvc_stl_definitions})
    add_compile_definitions(${_qb_msvc_stl_definitions})
    unset(_qb_msvc_stl_definitions)
endif()

# -----------------------------------------------------------------------------
# Compiler Configuration Summary
# -----------------------------------------------------------------------------
function(qb_print_compiler_info)
    qb_debug_message("Compiler Configuration:")
    qb_debug_message("  Compiler: ${QB_COMPILER_NAME} ${CMAKE_CXX_COMPILER_VERSION}")
    qb_debug_message("  Base flags: ${QB_CXX_FLAGS_BASE}")
    qb_debug_message("  Release flags: ${QB_CXX_FLAGS_RELEASE}")
    qb_debug_message("  Debug flags: ${QB_CXX_FLAGS_DEBUG}")
    qb_debug_message("  Optimizations: ${QB_ENABLE_OPTIMIZATIONS}")
    qb_debug_message("  LTO: ${QB_ENABLE_LTO}")
    qb_debug_message("  Native arch: ${QB_ENABLE_NATIVE_ARCH}")
endfunction()

# -----------------------------------------------------------------------------
# Utility Functions for Special Cases
# -----------------------------------------------------------------------------
function(config_compiler_with_no_warning)
    # Temporarily disable warnings for problematic external modules
    if(QB_COMPILER_MSVC)
        add_compile_options(/w)
    elseif(QB_COMPILER_GCC OR QB_COMPILER_CLANG)
        add_compile_options(-w)
    endif()
    qb_debug_message("Disabled warnings for external modules")
endfunction()

function(config_compiler_and_linker)
    # This function is kept for compatibility but the real configuration
    # is now handled automatically by qb_apply_compiler_flags()
    qb_debug_message("Compiler configuration handled automatically")
endfunction()

# -----------------------------------------------------------------------------
# AddressSanitizer on Windows: what cl and clang-cl need beyond the flag (Huly QB-1283)
# -----------------------------------------------------------------------------
# cl warns C5072 for every object compiled with /fsanitize=address and no debug information -- an error in
# GoogleTest's own targets, which build with /WX: with QB_SANITIZE=address a Release build stopped there,
# nothing linked (measured, MSVC 19.51). Debug information is what the warning asks for: /Z7 (kept in the
# object, no PDB server) where the configuration has none. A report names its frames from the link's PDB, and
# Release and MinSizeRel link without one (/INCREMENTAL:NO, no /DEBUG): their reports read module+offset for
# every frame of qb's -- so the link writes one there too, under the sanitizer, with /OPT:REF and
# /OPT:ICF beside it: /DEBUG alone turns the linker's defaults to /OPT:NOREF /OPT:NOICF, qb's targets restate
# /OPT:REF alone and GoogleTest's neither, so a binary would be laid out unfolded. Folded, a frame in
# a function /OPT:ICF merged with an identical one may name that twin.
if(QB_COMPILER_MSVC AND NOT QB_COMPILER_CLANG_CL AND QB_SANITIZE MATCHES "address")
    add_compile_options($<$<CONFIG:Release,MinSizeRel>:/Z7>)
    list(APPEND QB_SANITIZE_COMPILE_OPTS $<$<CONFIG:Release,MinSizeRel>:/Z7>)
    foreach(_qb_asan_link IN ITEMS /DEBUG /OPT:REF /OPT:ICF)
        add_link_options($<$<CONFIG:Release,MinSizeRel>:${_qb_asan_link}>)
        list(APPEND QB_SANITIZE_LINK_OPTS $<$<CONFIG:Release,MinSizeRel>:${_qb_asan_link}>)
    endforeach()
endif()
# clang-cl takes the MSVC branch of the sanitizers above -- /fsanitize=address, build-wide -- and its binaries do not
# run clean: QB_SANITIZE=address is refused with clang-cl, with the reason (measured with clang-cl 22.1 and its own
# runtime). Nothing names the runtime at the link -- cl stamps an /INFERASANLIBS directive into each object, from
# which link.exe pulls the runtime, and the clang-cl DRIVER adds it when IT links; CMake links with the linker
# directly, and every instrumented binary failed on undefined __asan_* symbols. Named by hand as the driver names it
# (clang_rt.asan_dynamic and, whole, the thunk of the C runtime), they link; lld-link's tail merging must then be off
# (/OPT:NOLLDTAILMERGE): it lays a string literal inside another whose last bytes are the same, an instrumented
# literal's last bytes being its redzone, and GoogleTest's static initialization read a "" laid in another literal's
# redzone, a global-buffer-overflow before main. With both, a binary that starts no thread ran clean, but
# close-after-peer-alloc met the MSVC C runtime's thread-local teardown (__dyn_tls_dtor), which has clang's runtime
# poison an exiting thread's thread_local storage: a later thread's thread_local initializer (listener::current's)
# wrote into it, a use-after-poison; and uri-alloc's allocation-failure cases took access violations (the mechanism
# not established). The debug C runtime clang-cl refuses outright with -fsanitize=address. cl's own
# AddressSanitizer runs the same binaries clean, in Release and in Debug. The refusal names what was set: QB_SANITIZE,
# or QB_DEBUG_MEMORY -- the legacy alias qbConfig.cmake turns into QB_SANITIZE=address,undefined when QB_SANITIZE is
# empty, the cache entry left empty.
if(QB_COMPILER_CLANG_CL AND QB_SANITIZE MATCHES "address")
    if(QB_DEBUG_MEMORY AND "$CACHE{QB_SANITIZE}" STREQUAL "" AND QB_SANITIZE STREQUAL "address,undefined")
        set(_qb_asan_asked "QB_DEBUG_MEMORY=ON (the legacy alias of QB_SANITIZE='${QB_SANITIZE}')")
        set(_qb_asan_unset "QB_DEBUG_MEMORY")
    else()
        set(_qb_asan_asked "QB_SANITIZE='${QB_SANITIZE}'")
        set(_qb_asan_unset "QB_SANITIZE")
    endif()
    message(FATAL_ERROR "${_qb_asan_asked} is not supported with clang-cl: CMake links its objects without "
                        "AddressSanitizer's runtime, and with the runtime named by hand its binaries meet the MSVC C "
                        "runtime's thread-local teardown (a use-after-poison in a later thread's thread_local "
                        "initializer). Build an AddressSanitizer configuration with cl (MSVC's /fsanitize=address), or "
                        "configure clang-cl without ${_qb_asan_unset}.")
endif()

# -----------------------------------------------------------------------------
# clang's vptr check: said, never added (Huly QB-1284)
# -----------------------------------------------------------------------------
# clang's `undefined` group held `vptr` -- a cast or a member call on an object of another dynamic type -- through clang
# 20, and clang 21 took it out ("-fsanitize=vptr is no longer a part of -fsanitize=undefined", its release notes): one
# QB_SANITIZE checks less from one clang to the next. The configure says so, and qb gives its targets no sanitizer that
# QB_SANITIZE does not name. On ELF systems clang links the check's runtime into a program only when the program's OWN
# link line names vptr: a library built with it stops every program over it that was linked with
# -fsanitize=address,undefined alone, at `__ubsan_vptr_type_cache` (clang 22, Linux) -- an executable, a shared library
# of the application's, a plugin its host opens. A usage requirement of qb's targets would reach the first only, and
# clang refuses the option on a line that has -fno-rtti or -fsanitize-minimal-runtime. Whoever wants the check names it
# on both sides, as qb's sanitize lane does. g++ keeps `vptr` in its group.
if(QB_SANITIZE AND QB_COMPILER_CLANG AND NOT "${CMAKE_CXX_SIMULATE_ID}" STREQUAL "MSVC"
   AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 21)
    string(REPLACE "," ";" _qb_san_asked "${QB_SANITIZE}")
    if("undefined" IN_LIST _qb_san_asked AND NOT "vptr" IN_LIST _qb_san_asked)
        qb_status_message("Sanitizers: `undefined` has no vptr check since clang 21. QB_SANITIZE=${QB_SANITIZE},vptr asks for it; a program that links qb's libraries then needs -fsanitize=vptr too")
    endif()
    unset(_qb_san_asked)
endif()

# -----------------------------------------------------------------------------
# Publish compiler state to CACHE INTERNAL (cross-scope visibility)
# -----------------------------------------------------------------------------
# qb_apply_compiler_flags() / qb_apply_linker_flags() are invoked from foreign
# directory scopes (qbm/* modules, examples — added by the top-level project, not by
# qb). Plain directory-scoped variables are invisible there, which previously left
# qbm targets without qb's warning/optimization flags (no -march=native, -Wall, etc.).
# Freezing the finalized flag set into the cache makes it visible everywhere.
foreach(_v
    QB_COMPILER_MSVC QB_COMPILER_GCC QB_COMPILER_CLANG QB_COMPILER_INTEL QB_COMPILER_NAME
    QB_CXX_FLAGS_BASE QB_CXX_FLAGS_DEBUG QB_CXX_FLAGS_RELEASE
    QB_CXX_FLAGS_RELWITHDEBINFO QB_CXX_FLAGS_MINSIZEREL
    QB_SANITIZE_COMPILE_OPTS QB_SANITIZE_LINK_OPTS
    QB_COVERAGE_COMPILE_OPTS QB_COVERAGE_LINK_OPTS)
    set(${_v} "${${_v}}" CACHE INTERNAL "")
endforeach()

# Mark compiler configuration as loaded
set(QB_COMPILER_LOADED TRUE CACHE INTERNAL "qb compiler configuration loaded")

# Every target a test tree declares is built with the tree's flags, compile and link, as qb_add_test() builds its own
# (Huly QB-1284): a raw add_library() / add_executable() escapes both helpers -- its sources compiled without the
# sanitizers and warnings, its link without the sanitizer runtime, which a MODULE linking the instrumented qb-io needs
# on macOS (a bundle resolves it at link; a Linux module leaves it to the executable). Called after a test tree is
# added: a target of it, or of a directory under it, that compiles or links and went through
# qb_apply_compiler_flags() and qb_apply_linker_flags() -- directly, or by _qb_apply_target_properties() -- passes;
# any other stops the configure, named.
function(qb_require_tree_flags dir)
    set(_qb_dirs "${dir}")
    set(_qb_missing "")
    while(_qb_dirs)
        list(POP_FRONT _qb_dirs _qb_dir)
        get_property(_qb_subdirs DIRECTORY "${_qb_dir}" PROPERTY SUBDIRECTORIES)
        list(APPEND _qb_dirs ${_qb_subdirs})
        get_property(_qb_targets DIRECTORY "${_qb_dir}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(_qb_target IN LISTS _qb_targets)
            get_target_property(_qb_type ${_qb_target} TYPE)
            if(NOT _qb_type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY)$")
                continue() # an INTERFACE or a utility target compiles and links nothing
            endif()
            get_target_property(_qb_compiled ${_qb_target} QB_COMPILER_FLAGS_APPLIED)
            get_target_property(_qb_linked ${_qb_target} QB_LINKER_FLAGS_APPLIED)
            if(NOT _qb_compiled OR NOT _qb_linked)
                list(APPEND _qb_missing "${_qb_target}")
            endif()
        endforeach()
    endwhile()
    if(_qb_missing)
        string(REPLACE ";" ", " _qb_missing "${_qb_missing}")
        message(FATAL_ERROR "qb: built without the tree's flags (qb_apply_compiler_flags() and qb_apply_linker_flags(), "
                            "or _qb_apply_target_properties()): ${_qb_missing}")
    endif()
endfunction()

# qb_require_one_qb_io(<dir>) -- qb-io holds no test hook, and no target of the tree under <dir> links qb-io and its
# hooks variant both (Huly QB-1284): the variant (qb-io-quic-test-hooks, src/qb/io) is the same library with the native
# QUIC backend's test hooks, and a link that reaches both takes each symbol from whichever archive comes first,
# silently. Every library a target links is followed through its own links (aliases resolved, $<LINK_ONLY:> unwrapped;
# an item under another generator expression is not followed); the configure stops on a target that reaches both,
# named, and on qb-io -- or its directory -- defining the hooks' macro.
function(qb_require_one_qb_io dir)
    if(TARGET qb-io)
        get_target_property(_oi_defs qb-io COMPILE_DEFINITIONS)
        get_target_property(_oi_source_dir qb-io SOURCE_DIR)
        get_property(_oi_dir_defs DIRECTORY "${_oi_source_dir}" PROPERTY COMPILE_DEFINITIONS)
        if("${_oi_defs};${_oi_dir_defs}" MATCHES "QB_IO_QUIC_TEST_HOOKS")
            message(FATAL_ERROR "qb: qb-io defines QB_IO_QUIC_TEST_HOOKS: the test hooks belong to its variant "
                                "qb-io-quic-test-hooks alone, and qb-io is the library that ships")
        endif()
    endif()
    if(NOT TARGET qb-io-quic-test-hooks)
        return()
    endif()
    set(_oi_dirs "${dir}")
    set(_oi_targets "")
    while(_oi_dirs)
        list(POP_FRONT _oi_dirs _oi_dir)
        get_property(_oi_subs DIRECTORY "${_oi_dir}" PROPERTY SUBDIRECTORIES)
        list(APPEND _oi_dirs ${_oi_subs})
        get_property(_oi_here DIRECTORY "${_oi_dir}" PROPERTY BUILDSYSTEM_TARGETS)
        list(APPEND _oi_targets ${_oi_here})
    endwhile()
    set(_oi_both "")
    foreach(_oi_target IN LISTS _oi_targets)
        set(_oi_seen "")
        set(_oi_work ${_oi_target})
        while(_oi_work)
            list(POP_FRONT _oi_work _oi_item)
            if(_oi_item MATCHES "^\\$<LINK_ONLY:([^>]+)>$")
                set(_oi_item "${CMAKE_MATCH_1}")
            endif()
            if(NOT TARGET "${_oi_item}")
                continue()
            endif()
            get_target_property(_oi_aliased "${_oi_item}" ALIASED_TARGET)
            if(_oi_aliased)
                set(_oi_item "${_oi_aliased}")
            endif()
            if("${_oi_item}" IN_LIST _oi_seen)
                continue()
            endif()
            list(APPEND _oi_seen "${_oi_item}")
            get_target_property(_oi_type "${_oi_item}" TYPE)
            set(_oi_links "")
            if(NOT _oi_type STREQUAL "INTERFACE_LIBRARY") # its own links, PRIVATE ones included: a superset of the line
                get_target_property(_oi_links "${_oi_item}" LINK_LIBRARIES)
            endif()
            get_target_property(_oi_interface "${_oi_item}" INTERFACE_LINK_LIBRARIES)
            foreach(_oi_list IN ITEMS _oi_links _oi_interface)
                if(${_oi_list})
                    list(APPEND _oi_work ${${_oi_list}})
                endif()
            endforeach()
        endwhile()
        if("qb-io" IN_LIST _oi_seen AND "qb-io-quic-test-hooks" IN_LIST _oi_seen)
            list(APPEND _oi_both "${_oi_target}")
        endif()
    endforeach()
    if(_oi_both)
        list(JOIN _oi_both ", " _oi_names)
        message(FATAL_ERROR "qb: links qb-io and its hooks variant qb-io-quic-test-hooks both (link one: the variant for "
                            "a suite that calls a test hook, qb-io for every other): ${_oi_names}")
    endif()
endfunction()
