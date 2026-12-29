cmake_minimum_required(VERSION 3.22)
project(qev
        VERSION 5.2.0
        DESCRIPTION "A modernized, cross-platform fork of libev (source-compatible ev_* API)"
        HOMEPAGE_URL "https://github.com/isndev/qev"
        LANGUAGES C)

# Detect whether we are the top-level project (standalone) or consumed as a
# subdirectory (e.g. by qb-io via add_subdirectory). Used to gate standalone-only
# conveniences without changing behaviour for embedding projects.
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(QB_EV_STANDALONE ON)
else ()
    set(QB_EV_STANDALONE OFF)
endif ()

# ----------------------------------------------------------------------------
# Header namespace
# ----------------------------------------------------------------------------
# An embedding project sets QB_EV_EMBED_INCLUDE_DIR to name the directory ITS include root exposes
# these headers under -- qb sets it to "qb/ev", so a qb consumer writes <qb/ev/ev++.h>. In that
# mode this project publishes NO include directory of its own for its headers and installs NO loose
# ev.h / ev++.h / event.h / event_compat.h: dropping those four generic names into a consumer's
# include root is exactly the shadowing this variable exists to stop (a consumer with its own
# event.h had qb's silently win).
#
# Unset/empty is the STANDALONE build -- the isndev/qev repo itself, or add_subdirectory() by a
# project that did not opt in. There the headers install under include/qev/, never loose at the
# include root: `include/ev.h` and `include/event.h` at a prefix root are how this fork used to
# collide with a real libev and a real libevent installed beside it.
#
# This file is byte-shared with the standalone repo (dev/agent/check-qev-identity.py asserts it),
# which is why the variable is spelled after this project and not after its embedder.
if (DEFINED QB_EV_EMBED_INCLUDE_DIR AND NOT QB_EV_EMBED_INCLUDE_DIR STREQUAL "")
    set(QB_EV_HEADER_DIR "${QB_EV_EMBED_INCLUDE_DIR}")
    set(QB_EV_EMBEDDED ON)
else ()
    # "qev", NOT "qb/ev". Sharing qb's include namespace was tried and is WRONG: the two builds
    # are not the same library. qb compiles the reduced watcher profile and the standalone compiles
    # every available type. The profiles disagree on EV_IDLE_ENABLE and EV_EMBED_ENABLE,
    # for example, so the layout of `struct ev_loop` differs. Installing both into one prefix would
    # have let the second overwrite the first's header while `libqb-io.a`, compiled against the
    # other layout, kept linking. Same-named files with different content is the collision class
    # this whole fork exists to close; it does not get an exception for being ours.
    set(QB_EV_HEADER_DIR "qev")
    set(QB_EV_EMBEDDED OFF)
endif ()

# ----------------------------------------------------------------------------
# Versioning (keep in sync with ev.h EV_VERSION_MAJOR / EV_VERSION_MINOR)
# ----------------------------------------------------------------------------
# LIBEV_VERSION is what config.h.cmakein stamps into EV_VERSION. The shared object carries
# the project version itself (libqev.so.MAJOR.MINOR.PATCH, SONAME libqev.so.MAJOR): the
# libtool-style current.age.revision this block used to derive pinned age and revision to 0,
# so every release in a major line produced a libqev.so.MAJOR.0.0 -- a 5.1.0 archive would
# have carried a file named 5.0.0. Makefile.am's VERSION_INFO derives the same file name
# for the autotools build (current = MAJOR + MINOR, revision = PATCH, age = MINOR).
set(LIBEV_VERSION ${PROJECT_VERSION})

# ----------------------------------------------------------------------------
# Options
# ----------------------------------------------------------------------------
option(BUILD_STATIC_LIBS "Build qev as a static library" ON)
# Default ON: the bundled qev is consumed by qb-io, which may itself be built as a
# shared library (QB_BUILD_SHARED_LIBS=ON). A non-PIC static qev cannot be linked
# into a shared object on Linux. This also keeps the explicit target property
# below from overriding the project-wide CMAKE_POSITION_INDEPENDENT_CODE.
option(BUILD_PIC_STATIC_LIBS "Build static lib as PIC" ON)

# Library kind. When embedded (e.g. by qb-io via add_subdirectory) the `qev` target
# MUST be static: qb-io DEPENDS on it and links it directly. When built standalone
# we honour the conventional BUILD_SHARED_LIBS so packagers can produce a shared
# libqev. (BUILD_STATIC_LIBS is retained for backward compatibility.)
if (QB_EV_STANDALONE AND BUILD_SHARED_LIBS)
    set(EV_LIBRARY_TYPE SHARED)
else ()
    set(EV_LIBRARY_TYPE STATIC)
    # Force the static target to exist even if a parent set BUILD_STATIC_LIBS=OFF.
    set(BUILD_STATIC_LIBS ON)
endif ()
# Default OFF: matches legacy ev_config.h (#define EV_USE_TIMERFD 0). Enabling makes
# ev_run use MAX_BLOCKTIME2 when timerfd is active and timercnt==0, which stalls
# epoll_wait (regression #1 on event I/O tests). Opt in with -D QB_EV_USE_TIMERFD=ON.
option(QB_EV_USE_TIMERFD "Enable qev timerfd (time-jump detection; affects idle waittime)" OFF)
# Default OFF, as upstream libev: the aio backend is experimental there, never recommended by
# ev_recommended_backends(), and the mere presence of <linux/aio_abi.h> used to compile it in.
option(QB_EV_USE_LINUXAIO "Compile the Linux aio backend in (opt-in, as in libev)" OFF)
option(QB_EV_STRICT_WARNINGS "Build bundled qev with strict compiler warnings" ON)
# Default OFF. event.c is libev's libevent compatibility layer, and it exports libevent's
# unprefixed event_* API. The native qev library separately preserves libev's ev_* API, so qev
# cannot be linked with libev; enabling this layer additionally means it cannot be linked with
# a real libevent. The compatibility source and headers are retained for explicit opt-in use.
option(QB_EV_LIBEVENT_COMPAT
       "Build and install libev's libevent compatibility layer (exports 24 unprefixed libevent C symbols)"
       OFF)
option(QB_EV_WARNING_AUDIT "Enable extra noisy qev warning diagnostics for modernization audits" OFF)

# The audit diagnostics layer on top of the strict baseline (the strict block
# below is what applies them). Enabling the audit without the baseline would
# silently apply no warnings at all, so make the dependency explicit.
if (QB_EV_WARNING_AUDIT AND NOT QB_EV_STRICT_WARNINGS)
    message(STATUS "[qev] QB_EV_WARNING_AUDIT=ON forces QB_EV_STRICT_WARNINGS=ON")
    set(QB_EV_STRICT_WARNINGS ON)
endif ()

# ----------------------------------------------------------------------------
# Feature Detection
# ----------------------------------------------------------------------------
include(CheckIncludeFile)
include(CheckSymbolExists)
include(CheckCSourceCompiles)

# ------------------------------
# Header Checks
# ------------------------------
check_include_file(dlfcn.h HAVE_DLFCN_H)
check_include_file(inttypes.h HAVE_INTTYPES_H)
check_include_file(linux/aio_abi.h HAVE_LINUX_AIO_ABI_H)
check_include_file(linux/fs.h HAVE_LINUX_FS_H)
check_include_file(memory.h HAVE_MEMORY_H)
check_include_file(poll.h HAVE_POLL_H)
check_include_file(port.h HAVE_PORT_H)
check_include_file(signal.h HAVE_SIGNAL_H)
check_include_file(stdint.h HAVE_STDINT_H)
check_include_file(stdlib.h HAVE_STDLIB_H)
check_include_file(strings.h HAVE_STRINGS_H)
check_include_file(string.h HAVE_STRING_H)
check_include_file(sys/epoll.h HAVE_SYS_EPOLL_H)
check_include_file(sys/event.h HAVE_SYS_EVENT_H)
check_include_file(sys/eventfd.h HAVE_SYS_EVENTFD_H)
check_include_file(sys/inotify.h HAVE_SYS_INOTIFY_H)
check_include_file(sys/select.h HAVE_SYS_SELECT_H)
check_include_file(sys/signalfd.h HAVE_SYS_SIGNALFD_H)
check_include_file(sys/stat.h HAVE_SYS_STAT_H)
check_include_file(sys/timerfd.h HAVE_SYS_TIMERFD_H)
check_include_file(sys/types.h HAVE_SYS_TYPES_H)
check_include_file(unistd.h HAVE_UNISTD_H)

# ------------------------------
# Function/Symbol Checks
# ------------------------------
check_symbol_exists(clock_gettime time.h HAVE_CLOCK_GETTIME)
check_symbol_exists(nanosleep time.h HAVE_NANOSLEEP)
check_symbol_exists(select sys/select.h HAVE_SELECT)
check_symbol_exists(poll poll.h HAVE_POLL)
check_symbol_exists(epoll_ctl sys/epoll.h HAVE_EPOLL_CTL)
check_symbol_exists(epoll_pwait2 sys/epoll.h HAVE_EPOLL_PWAIT2)
check_symbol_exists(eventfd sys/eventfd.h HAVE_EVENTFD)
check_symbol_exists(signalfd sys/signalfd.h HAVE_SIGNALFD)
check_symbol_exists(inotify_init sys/inotify.h HAVE_INOTIFY_INIT)
check_symbol_exists(port_create port.h HAVE_PORT_CREATE)
check_symbol_exists(kqueue sys/event.h HAVE_KQUEUE)
check_symbol_exists(floor math.h HAVE_FLOOR)

# ------------------------------
# Kernel Types / Special Syscalls
# ------------------------------
check_c_source_compiles("
  #include <time.h>
  #include <unistd.h>
  #include <sys/syscall.h>
  int main() {
    struct timespec ts;
    return syscall(SYS_clock_gettime, CLOCK_REALTIME, &ts);
  }
" HAVE_CLOCK_SYSCALL)

check_c_source_compiles("
  #include <linux/fs.h>
  int main() {
    int x = RWF_DSYNC;
    return x;
  }
" HAVE_KERNEL_RWF_T)

# Include directories
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# Reset all backends/helpers
set(EV_USE_SELECT 0)
set(EV_USE_POLL 0)
set(EV_USE_EPOLL 0)
set(EV_USE_EPOLL_PWAIT2 0)
set(EV_USE_KQUEUE 0)
set(EV_USE_PORT 0)
set(EV_USE_LINUXAIO 0)
set(EV_USE_IOURING 0)
set(EV_USE_INOTIFY 0)
set(EV_USE_EVENTFD 0)
set(EV_USE_SIGNALFD 0)
set(EV_USE_TIMERFD 0)

# Detect backend support based on platform
if (WIN32)
    set(HAVE_EPOLL_CTL 1)
    set(HAVE_SYS_EPOLL_H 1)
    set(EV_USE_EPOLL 1)  # We use wepoll on Windows as epoll backend
    # No select backend here: ev.c compiles ev_select.c only with <sys/select.h>, and forced the 1 once set here to 0.
    list(APPEND PLATFORM_LIBS ws2_32)
elseif (APPLE)
    if (HAVE_KQUEUE)
        set(EV_USE_KQUEUE 1)
    endif ()
    if (HAVE_SELECT AND HAVE_SYS_SELECT_H)
        set(EV_USE_SELECT 1)
    endif ()
    if (HAVE_POLL AND HAVE_POLL_H)
        set(EV_USE_POLL 1)
    endif ()
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if (HAVE_SELECT AND HAVE_SYS_SELECT_H)
        set(EV_USE_SELECT 1)
    endif ()
    if (HAVE_POLL AND HAVE_POLL_H)
        set(EV_USE_POLL 1)
    endif ()
    if (HAVE_EPOLL_CTL AND HAVE_SYS_EPOLL_H)
        set(EV_USE_EPOLL 1)
        # A blocking wait asked for in nanoseconds (Huly QB-196): glibc >= 2.35 declares
        # epoll_pwait2, and the kernel (>= 5.11) is asked at loop init -- an older one keeps the
        # millisecond epoll_wait. Windows compiles the same backend over wepoll and never sets this.
        if (HAVE_EPOLL_PWAIT2)
            set(EV_USE_EPOLL_PWAIT2 1)
        endif ()
    endif ()
    # libev keeps the Linux aio backend off by default (ev.c: "always off by default"; it is
    # experimental upstream and ev_recommended_backends() never picks it), and so does qev: the
    # headers being present used to compile it in, which is not the default a libev user expects.
    if (QB_EV_USE_LINUXAIO AND HAVE_LINUX_AIO_ABI_H AND HAVE_LINUX_FS_H AND HAVE_EPOLL_CTL AND HAVE_SYS_EPOLL_H)
        set(EV_USE_LINUXAIO 1)
    endif ()
    if (HAVE_INOTIFY_INIT AND HAVE_SYS_INOTIFY_H)
        set(EV_USE_INOTIFY 1)
    endif ()
    if (HAVE_EVENTFD AND HAVE_SYS_EVENTFD_H)
        set(EV_USE_EVENTFD 1)
    endif ()
    if (HAVE_SIGNALFD AND HAVE_SYS_SIGNALFD_H)
        set(EV_USE_SIGNALFD 1)
    endif ()
    if (QB_EV_USE_TIMERFD AND HAVE_SYS_TIMERFD_H)
        set(EV_USE_TIMERFD 1)
    endif ()
    # Check for io_uring
    check_include_file(linux/io_uring.h HAVE_LINUX_IO_URING_H)
    if (HAVE_LINUX_IO_URING_H)
        check_c_source_compiles("
        #include <unistd.h>
        #include <sys/syscall.h>
        #include <linux/io_uring.h>
        int main() {
            struct io_uring_params p = {0};
            int fd = syscall(SYS_io_uring_setup, 1, &p);
            return fd >= 0 ? 0 : 1;
        }" HAVE_IO_URING_SYSCALL)
    endif ()
    if (HAVE_LINUX_IO_URING_H AND HAVE_IO_URING_SYSCALL AND EV_USE_EPOLL)
        set(EV_USE_IOURING 1)
    endif ()
elseif (UNIX)
    if (HAVE_SELECT AND HAVE_SYS_SELECT_H)
        set(EV_USE_SELECT 1)
    endif ()
    if (HAVE_POLL AND HAVE_POLL_H)
        set(EV_USE_POLL 1)
    endif ()
    if (HAVE_PORT_CREATE AND HAVE_PORT_H)
        set(EV_USE_PORT 1)
    endif ()
    if (HAVE_KQUEUE AND HAVE_SYS_EVENT_H)
        set(EV_USE_KQUEUE 1)
    endif ()
else ()
    message(FATAL_ERROR "Unsupported platform")
endif ()

# ----------------------------------------------------------------------------
# Watcher families
# ----------------------------------------------------------------------------
# ON standalone, OFF embedded, and the asymmetry is the point: an embedder that uses seven watcher
# families should not pay for the optional types, and a library published to strangers must not silently
# ship without half of them. Flip it explicitly if you want the other answer.
option(QB_EV_WATCHERS_FULL
       "Build every libev watcher family (idle, prepare, check, fork, child, embed; async is always on)"
       ${QB_EV_STANDALONE})
if (QB_EV_WATCHERS_FULL)
    set(QB_EV_IDLE_ENABLE 1)
    set(QB_EV_PREPARE_ENABLE 1)
    set(QB_EV_CHECK_ENABLE 1)
    set(QB_EV_FORK_ENABLE 1)
    set(QB_EV_ASYNC_ENABLE 1)
    set(QB_EV_EMBED_ENABLE 1)
    # The child watcher is the one family that is not a choice. It is built on waitpid(),
    # SIGCHLD, WNOHANG and WUNTRACED -- POSIX, none of which Windows has -- so asking for it
    # there is not a reduced feature set, it is a compile error (ev.c:3828, :4690). Upstream
    # libev gates it the same way. "Full" therefore means every family the PLATFORM has.
    if (WIN32)
        set(QB_EV_CHILD_ENABLE 0)
    else ()
        set(QB_EV_CHILD_ENABLE 1)
    endif ()
else ()
    set(QB_EV_IDLE_ENABLE 0)
    set(QB_EV_PREPARE_ENABLE 0)
    set(QB_EV_CHECK_ENABLE 0)
    set(QB_EV_FORK_ENABLE 0)
    set(QB_EV_CHILD_ENABLE 0)
    # The async watcher is the seventh family qb uses: a VirtualCore that owns io watchers
    # parks INSIDE its loop (`ev_run(EVRUN_ONCE)`) and a producer on another thread ends that
    # park with `ev_async_send` -- the one libev entry point that is safe to call against a
    # concurrent `ev_run`. Without it a parked core answered a readable socket only when its
    # latency timeout expired. Three exported symbols (`ev_async_start/stop/send`); the pipe
    # they need is the signal pipe, created on first use.
    set(QB_EV_ASYNC_ENABLE 1)
    set(QB_EV_EMBED_ENABLE 0)
endif ()
message(STATUS "[qev] watcher families: ${QB_EV_WATCHERS_FULL} (full=all platform types, off=qb's seven)")

# ----------------------------------------------------------------------------
# Generate configuration header (public)
# ----------------------------------------------------------------------------
# Generated under a dedicated `include/` root mirroring the header namespace, so the ONE directory
# this project puts on its consumers' include path contains nothing but ${QB_EV_HEADER_DIR}/.
#
# ev.h and ev.c look for this file in three ways:
#     -DQB_EV_CONFIG_H=<path>  >  HAVE_CONFIG_H + "config.h"  >  __has_include("ev_config.h")
# The last one is quote-relative to ev.h: it only works when ev_config.h sits NEXT TO ev.h --
# true in an installed tree, never true in a build tree (generated file, source-tree header). And
# because it is guarded by __has_include, a miss is SILENT: ev.h falls back to its own defaults and
# quietly disagrees with the compiled libqev.a (measured: EV_MULTIPLICITY 4 instead of 1). So the
# define below is what actually carries the configuration, and it is deliberately PUBLIC: it must
# reach every translation unit that includes ev.h, not just this library's own sources.
# One layout, both modes. The namespace differs (qb/ev when embedded, qev standalone); the SHAPE
# does not, and that is deliberate -- the standalone used to generate this at the include ROOT,
# which is how `include/ev_config.h` ended up in a prefix beside a real libev's.
set(QB_EV_CONFIG_INCLUDE "<${QB_EV_HEADER_DIR}/ev_config.h>")
set(QB_EV_CONFIG_OUT "${CMAKE_CURRENT_BINARY_DIR}/include/${QB_EV_HEADER_DIR}/ev_config.h")

# Link names of the embedded copy (Huly QB-1139). Embedded, every function and variable this
# library exports links as `qb_` + its libev name -- `ev_run` is `qb_ev_run` in libqb-ev.a -- so a
# program can also link a real libev, or a library that bundles one. Before, the two copies shared
# every name and the link line chose between them without a word: measured on ld64, a foreign
# archive linked first made qb's loop call the foreign ev_loop_new; GNU ld and MSVC refuse the
# second definition. Source does not change, and in a program's C++ unit no libev name is a macro:
# QB_EV_EMBEDDED in the generated ev_config.h is what ev.h's EV_DECLARE_ reads -- an asm label on
# each declaration or, under cl, which has none, an inline C++ function that calls the linked one.
#
# The preprocessor is left with Windows, and the text below: one #define per name for a C unit cl
# compiles, this library's own first, where nothing else gives a definition its link name; and
# wepoll's five functions (ev_epoll.c includes wepoll.c) and ev_win32.c's SIGFPE_REQ, a variable every
# libev defines on Windows, renamed inside the library only: nothing outside it uses them. The names are
# read from ev.h's own EV_DECLARE_ lines, the watcher families this build leaves out included. ev_rt_now
# is not one of them: ev.h exports it only without EV_MULTIPLICITY, which the generated config pins to
# 1, and under multiplicity ev.c defines it as the loop member it reads. qb's
# qb-io-test-unit-embedded-loop-symbols reads the built archive on each toolchain and fails on any
# exported ev_*. Standalone none of it applies: qev's API is libev's.
set(QB_EV_LINK_NAMES "/* nothing on this platform: ev.h gives the link names */")
if (WIN32)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ev.h")
    file(STRINGS ev.h _qb_ev_lines REGEX "^ *EV_DECLARE_")
    string(REGEX MATCHALL "EV_DECLARE_(DATA_)?\\([^,]*, ev_[a-z0-9_]+" _qb_ev_names "${_qb_ev_lines}")
    set(QB_EV_LINK_NAMES "#if !defined(__cplusplus) && !defined(__GNUC__) && !defined(__clang__)\n")
    foreach (_qb_ev_name IN LISTS _qb_ev_names)
        string(REGEX REPLACE "^.*, " "" _qb_ev_name "${_qb_ev_name}")
        string(APPEND QB_EV_LINK_NAMES "#define ${_qb_ev_name} qb_${_qb_ev_name}\n")
    endforeach ()
    string(APPEND QB_EV_LINK_NAMES "#endif\n#ifdef QB_EV_BUILDING_LIBRARY\n")
    foreach (_qb_ev_name IN ITEMS epoll_close epoll_create epoll_create1 epoll_ctl epoll_wait SIGFPE_REQ)
        string(APPEND QB_EV_LINK_NAMES "#define ${_qb_ev_name} qb_ev_${_qb_ev_name}\n")
    endforeach ()
    string(APPEND QB_EV_LINK_NAMES "#endif")
    unset(_qb_ev_lines)
    unset(_qb_ev_names)
    unset(_qb_ev_name)
endif ()

configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/config.h.cmakein
        ${QB_EV_CONFIG_OUT}
        @ONLY
)

# Embedded: the parent project's install(DIRECTORY include/) does NOT cover this file (it is
# generated into the build tree), so it still needs its own rule -- at the namespaced destination,
# next to the ev.h that will look for it.
#
# Gated on QB_INSTALL when qb is the embedder, because this rule was the ONE hole in that gate.
# It is the only install() in the entire embedded-qb subtree that sat outside the guard, so a
# `cmake --install` of a QB_INSTALL=OFF build -- which is every dev preset, and every parent that
# reaches qb via add_subdirectory()/FetchContent -- silently deposited exactly one qb header,
# include/qb/ev/ev_config.h, into the CONSUMER's prefix. Exit 0, no diagnostic. That is
# precisely the leak the QB_INSTALL option exists to prevent (see cmake/qbConfig.cmake), and this
# file is the host-probed generated header, so it is also the worst single file to leak.
# QB_INSTALL is undefined for a standalone qev build; default it ON there so the fork keeps
# behaving on its own.
include(GNUInstallDirs)
if (NOT DEFINED QB_INSTALL)
    set(QB_INSTALL ON)
endif ()
if (QB_INSTALL)
    install(FILES ${QB_EV_CONFIG_OUT}
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/${QB_EV_HEADER_DIR}
            COMPONENT qev_Development)
endif ()

# ----------------------------------------------------------------------------
# Build library
# ----------------------------------------------------------------------------
set(LIBEV_SRCS ev.c)
if (QB_EV_LIBEVENT_COMPAT)
    list(APPEND LIBEV_SRCS event.c)
endif ()

if (BUILD_STATIC_LIBS OR BUILD_SHARED_LIBS)
    add_library(qev ${EV_LIBRARY_TYPE} ${LIBEV_SRCS})

    #   target_compile_definitions(qev PRIVATE
    #     EV_USE_EPOLL=${EV_USE_EPOLL}
    #     EV_USE_KQUEUE=${EV_USE_KQUEUE}
    #     EV_USE_IOURING=${EV_USE_IOURING}
    #     EV_USE_WSAPOLL=${EV_USE_WSAPOLL}
    #     EV_MULTIPLICITY=1
    #     EV_FEATURES=0x7f
    #   )

    # The generated-config root is PUBLIC in both modes: ev.h needs it wherever it is included.
    target_include_directories(qev
            PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )
    target_compile_definitions(qev PUBLIC QB_EV_CONFIG_H=${QB_EV_CONFIG_INCLUDE})
    # PRIVATE, and that is the point: it is what unlocks the HAVE_* half of the generated config
    # for ev.c only. Those 35 unprefixed autoconf names are qb's build-host answers, and the
    # config header is PUBLIC, so without this gate they reached -- and could silently override --
    # every consumer translation unit that includes <qb/io.h>. See config.h.cmakein.
    target_compile_definitions(qev PRIVATE QB_EV_BUILDING_LIBRARY=1)
    if (EV_LIBRARY_TYPE STREQUAL "SHARED")
        # A Windows consumer imports the library's two exported variables (ev_default_loop_ptr,
        # ev_rt_now) only through __declspec(dllimport) -- ev.h's EV_API_DATA_DECL turns on it. The
        # definition travels with the target, so every translation unit that links the DLL gets it:
        # the suites here, a find_package(qev) consumer, the libevent layer compiled on its own.
        target_compile_definitions(qev INTERFACE QEV_DLL=1)
    endif ()

    # The language level is a CONTRACT, not a hope: the sources use C99 designated initialisers and
    # `//` comments, and a consumer compiling with -std=c89 would fail deep inside ev.h instead of
    # at the point of the requirement. INTERFACE, so it propagates to whoever links.
    # PRIVATE, not PUBLIC. This is the standard the loop's own C is COMPILED with; it is not a
    # requirement on whoever links it. PUBLIC propagated a C-language feature through qb::ev ->
    # qb::io -> the consumer, and CMake resolves that in the CONSUMING target's directory scope --
    # so any project whose project() does not enable C died at generate time with
    # "No known features for C compiler \"\" version .", naming a file it had never touched.
    # It went unseen locally because the qb-dev superproject's own project() takes CMake's
    # default languages, C CXX, which enables C for every subdirectory and masks it. qb built
    # standalone -- which is what its CI does, and what a consumer does -- fails immediately.
    target_compile_features(qev PRIVATE c_std_99)

    # A Debug and a Release build must be able to share one prefix. Without a postfix the second
    # install silently overwrites the first with a differently-instrumented archive -- the same
    # same-name-different-content class this fork exists to close.
    set_target_properties(qev PROPERTIES DEBUG_POSTFIX "d")

    # PRIVATE in BOTH modes, and the standalone half of that is a fix. This directory holds
    # ev.h, ev++.h, event.h, event_compat.h, ev_vars.h, ev_wrap.h and wepoll.h. Exporting it
    # PUBLIC is what put all seven bare names on the include path of every target that links qev --
    # transitively, every consumer of qb::io, and every consumer of a standalone libqev. Consumers
    # reach the two public headers through the namespaced root staged just below
    # (<${QB_EV_HEADER_DIR}/ev++.h>); qev's own .c files use quote-relative includes and need
    # nothing but this private entry.
    target_include_directories(qev PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)

    # Stage the public headers into the generated include root under the same namespace the
    # install uses, so <${QB_EV_HEADER_DIR}/ev.h> resolves identically in a build tree and in an
    # installed prefix. Embedded, the parent already exposes them at that path through its own
    # include root and this is a harmless duplicate of two headers; standalone, it is the only
    # thing that makes the namespaced spelling work before `cmake --install`.
    set(_qev_build_headers ev.h ev++.h)
    if (QB_EV_LIBEVENT_COMPAT)
        list(APPEND _qev_build_headers event.h event_compat.h)
    endif ()
    foreach (_qev_public_header IN LISTS _qev_build_headers)
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/${_qev_public_header}"
                       "${CMAKE_CURRENT_BINARY_DIR}/include/${QB_EV_HEADER_DIR}/${_qev_public_header}"
                       COPYONLY)
    endforeach ()

    # clang-cl (Clang behind MSVC's command line) is left out: there `-Wall` is the spelling of
    # `/Wall`, i.e. `-Weverything` -- 1 233 diagnostics on ev.c alone, none of them the strict
    # set below (Huly QB-201). It takes the MSVC path, which is warning-clean.
    if (QB_EV_STRICT_WARNINGS AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang|AppleClang"
            AND NOT CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        # Keep the vendored event loop visible to modern compilers. The baseline is
        # intentionally warning-clean enough for day-to-day builds; the audit option
        # below enables noisier conversion/cast diagnostics for dedicated cleanups.
        target_compile_options(qev PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Wformat=2
                -Wundef
                -Wshadow
                -Wpointer-arith
                -Wcast-align
                -Wstrict-prototypes
                -Wmissing-prototypes
                -Wmissing-declarations
                -Wvla
        )

        if (CMAKE_C_COMPILER_ID STREQUAL "GNU")
            target_compile_options(qev PRIVATE
                    -Walloc-zero
                    -Wduplicated-branches
                    -Wduplicated-cond
                    -Wlogical-op
                    -Wnull-dereference
                    -Wstrict-overflow=2
            )
        elseif (CMAKE_C_COMPILER_ID MATCHES "Clang|AppleClang")
            target_compile_options(qev PRIVATE
                    -Wconditional-uninitialized
                    -Wextra-semi
                    -Wnewline-eof
                    -Wunreachable-code
            )
        endif ()

        if (QB_EV_WARNING_AUDIT)
            target_compile_options(qev PRIVATE
                    -Wcast-qual
                    -Wconversion
                    -Wsign-conversion
            )
        endif ()
    endif ()

    if (CMAKE_C_COMPILER_ID MATCHES "GNU|Clang|AppleClang" AND NOT QB_EV_WARNING_AUDIT)
        target_compile_options(qev PRIVATE
                -Wno-unused-parameter
                -Wno-unused-function
        )
    endif ()

    # qev (Huly QB-192): when EMBEDDED, take the embedder's sanitizer AND coverage flags so the event loop is
    # instrumented like the rest of the tree. This target sets its own compile options and never
    # went through the embedder's qb_apply_compiler_flags(), so ev.c ran UN-instrumented under the
    # superproject's sanitize / sanitize-thread presets -- ThreadSanitizer never saw the wake
    # protocol's cross-thread flags (the __atomic conversion in ev.c is what keeps it race-free once
    # it does). Standalone qev is unaffected (it has no such variables). QB_SANITIZE_*_OPTS / QB_COVERAGE_*_OPTS are set
    # by qbCompiler.cmake, included before this add_subdirectory.
    if (NOT QB_EV_STANDALONE)
        if (QB_SANITIZE_COMPILE_OPTS)
            target_compile_options(qev PRIVATE ${QB_SANITIZE_COMPILE_OPTS})
        endif ()
        if (QB_SANITIZE_LINK_OPTS)
            target_link_options(qev PRIVATE ${QB_SANITIZE_LINK_OPTS})
        endif ()
        if (QB_COVERAGE_COMPILE_OPTS)
            target_compile_options(qev PRIVATE ${QB_COVERAGE_COMPILE_OPTS})
        endif ()
        if (QB_COVERAGE_LINK_OPTS)
            target_link_options(qev PRIVATE ${QB_COVERAGE_LINK_OPTS})
        endif ()
    endif ()

    target_link_libraries(qev PUBLIC ${PLATFORM_LIBS})
    if (WIN32)
        # The CRT deprecates the POSIX spellings (`dup2`, `close`) and `getenv` on every
        # compiler that reads its headers; cl stays silent about it at the level this target
        # builds at, clang-cl does not (four `-Wdeprecated-declarations` on ev.c, Huly QB-201).
        # The names are the ones libev is written in, so the deprecation is declined here rather
        # than the code rewritten -- an ev.c that only Windows's copy of differs from is not
        # byte-shared any more.
        target_compile_definitions(qev PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
    endif ()

    set_target_properties(qev PROPERTIES
            OUTPUT_NAME qev
            POSITION_INDEPENDENT_CODE ${BUILD_PIC_STATIC_LIBS}
            VERSION ${PROJECT_VERSION}
            SOVERSION ${PROJECT_VERSION_MAJOR}
            WINDOWS_EXPORT_ALL_SYMBOLS ON
    )

    # Namespaced aliases. `qb::ev` follows qb's own rule -- the namespace absorbs the prefix,
    # exactly as qb-io becomes qb::io -- so a consumer writes qb::ev beside qb::io and qb::core.
    # `qev::qev` is the standalone idiom (fmt::fmt), for a project that reached this by
    # find_package(qev) and has never heard of qb.
    # EXPORT_NAME is what makes the exported name `qb::ev` while the physical target stays `qev`
    # (so the archive is libqev.a). Without it, install(EXPORT ... NAMESPACE qb::) concatenates the
    # namespace with the TARGET name and produces `qb::qev` -- which then makes the package config's
    # own alias fail, because `qb::ev` never exists in the consumer's scope. Same mechanism qb uses
    # for qb-io -> qb::io.
    set_target_properties(qev PROPERTIES EXPORT_NAME ev)
    # The ARCHIVE is named for the product that ships it, so the two never land on the same path:
    # embedded it is libqb-ev.a, qb's third archive beside libqb-io.a and libqb-core.a, reached as
    # qb::ev; standalone it is libqev.a, reached as find_package(qev) -> qev::qev. The CMake target
    # keeps one name in both modes because the shared CMakeLists has to build the same thing.
    if (QB_EV_EMBEDDED)
        set_target_properties(qev PROPERTIES OUTPUT_NAME qb-ev)
    else ()
        set_target_properties(qev PROPERTIES OUTPUT_NAME qev)
    endif ()
    add_library(qb::ev ALIAS qev)
    if (NOT TARGET qev::qev)
        add_library(qev::qev ALIAS qev)
    endif ()

    # --------------------------------------------------------------------------
    # Install + package config — find_package(qev) (and the qev::qev alias)
    # --------------------------------------------------------------------------
    # Skipped entirely when embedded: the parent owns the install. It installs the `qev` target in
    # its OWN export set and ships these headers through its own install(DIRECTORY include/), at
    # the namespaced path. Running this block as well would (a) re-install ev.h/ev++.h/event.h/
    # event_compat.h at the include ROOT, undoing the namespacing, and (b) drop a
    # lib/cmake/qev/ package next to the parent's own, exporting a second, differently-named
    # imported target for the same static library.
    if (NOT QB_EV_EMBEDDED)
    include(GNUInstallDirs)
    include(CMakePackageConfigHelpers)

    # Components, because a distribution splits one build into two packages: libqev (the shared
    # object a program needs at RUNTIME) and libqev-dev (headers, static archive, CMake package,
    # pkg-config -- needed only to COMPILE against it). NAMELINK_COMPONENT puts the unversioned
    # `libqev.so` symlink on the development side, where it belongs: it exists for the linker, not
    # for the loader. Without this, packagers hand-curate file lists and get it wrong.
    install(TARGETS qev
            EXPORT qevTargets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
                    COMPONENT qev_Development
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
                    COMPONENT qev_Runtime
                    NAMELINK_COMPONENT qev_Development
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
                    COMPONENT qev_Runtime
            INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )

    set(_qev_install_headers ev.h ev++.h)
    if (QB_EV_LIBEVENT_COMPAT)
        # Only shipped with the implementation. Installing the declarations without the bodies
        # would turn a use into an undefined reference -- loud, but pointlessly so; installing
        # them next to a *real* libevent is worse, because the two declare the same names over
        # incompatible struct layouts.
        list(APPEND _qev_install_headers event.h event_compat.h)
    endif ()
    # ${CMAKE_INSTALL_INCLUDEDIR}/qev, never the include ROOT. A prefix that carries a loose
    # `ev.h` / `event.h` is how this fork used to shadow a real libev and a real libevent
    # installed beside it -- the same shadowing the embedded mode has always prevented, applied
    # to the standalone build that actually ships to strangers.
    install(FILES ${_qev_install_headers}
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/${QB_EV_HEADER_DIR}
            COMPONENT qev_Development)

    install(EXPORT qevTargets
            FILE qevTargets.cmake
            NAMESPACE qb::
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/qev
            COMPONENT qev_Development
    )

    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/qevConfig.cmake.in
            "@PACKAGE_INIT@
include(\"\${CMAKE_CURRENT_LIST_DIR}/qevTargets.cmake\")
# Unprefixed alias for projects that link the fork under its own namespace.
if(NOT TARGET qev::qev)
  add_library(qev::qev ALIAS qb::ev)
endif()
")
    configure_package_config_file(
            ${CMAKE_CURRENT_BINARY_DIR}/qevConfig.cmake.in
            ${CMAKE_CURRENT_BINARY_DIR}/qevConfig.cmake
            INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/qev
    )
    write_basic_package_version_file(
            ${CMAKE_CURRENT_BINARY_DIR}/qevConfigVersion.cmake
            VERSION ${PROJECT_VERSION}
            COMPATIBILITY SameMajorVersion
    )
    install(FILES
            ${CMAKE_CURRENT_BINARY_DIR}/qevConfig.cmake
            ${CMAKE_CURRENT_BINARY_DIR}/qevConfigVersion.cmake
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/qev
            COMPONENT qev_Development
    )

    # pkg-config for non-CMake consumers: `pkg-config --cflags --libs qev`. Standalone only, and
    # the template must EXIST -- qb's copy of this tree carries no qev.pc.in because an embedded
    # build ships qb's package config instead. The file is byte-shared, so "it is not there" has
    # to be a supported answer rather than a configure error.
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/qev.pc.in")
        if (WIN32)
            set(QB_EV_PC_PRIVATE_LIBS "-lws2_32")
        else ()
            set(QB_EV_PC_PRIVATE_LIBS "-lm")
        endif ()
        # pcfiledir is <prefix>/<libdir>/pkgconfig; account for nested libdirs.
        set(QB_EV_PC_UP "..")
        string(REPLACE "/" ";" _qev_pc_libdir_parts "${CMAKE_INSTALL_LIBDIR}")
        foreach (_qev_pc_part IN LISTS _qev_pc_libdir_parts)
            if (NOT _qev_pc_part STREQUAL "")
                string(APPEND QB_EV_PC_UP "/..")
            endif ()
        endforeach ()
        set(QB_EV_PC_LIBNAME qev)
        configure_file(${CMAKE_CURRENT_SOURCE_DIR}/qev.pc.in
                ${CMAKE_CURRENT_BINARY_DIR}/qev.pc @ONLY)
        set(QB_EV_PC_LIBNAME qevd)
        configure_file(${CMAKE_CURRENT_SOURCE_DIR}/qev.pc.in
                ${CMAKE_CURRENT_BINARY_DIR}/qev-debug.pc @ONLY)
        if (CMAKE_CONFIGURATION_TYPES)
            install(FILES ${CMAKE_CURRENT_BINARY_DIR}/qev.pc
                    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
                    CONFIGURATIONS Release RelWithDebInfo MinSizeRel
                    COMPONENT qev_Development)
            install(FILES ${CMAKE_CURRENT_BINARY_DIR}/qev-debug.pc
                    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
                    CONFIGURATIONS Debug COMPONENT qev_Development)
        elseif (CMAKE_BUILD_TYPE MATCHES "^[Dd][Ee][Bb][Uu][Gg]$")
            install(FILES ${CMAKE_CURRENT_BINARY_DIR}/qev-debug.pc
                    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
                    COMPONENT qev_Development)
        else ()
            install(FILES ${CMAKE_CURRENT_BINARY_DIR}/qev.pc
                    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
                    COMPONENT qev_Development)
        endif ()
    endif ()

    # The upstream copyright notices, installed with the artefacts they cover.
    #
    # BSD-2 clause 2 requires a redistribution IN BINARY FORM to reproduce the upstream
    # copyright notice, the conditions and the disclaimer "in the documentation and/or
    # other materials provided with the distribution". Nothing installed them until now, and
    # the published v5.0.0 archives proved what that costs: the Runtime tarball carried a
    # shared object derived from libev and wepoll with not one line of attribution in it, and
    # the Development tarball was no better. Only the SOURCE archive was ever compliant,
    # because CPack copies the whole tree into that one.
    #
    # Installed into BOTH components deliberately. CPack packages each component into its own
    # archive and either can be downloaded on its own, so a notice present in only one of them
    # is a notice absent from half the distributions.
    foreach (_qev_notice_component qev_Runtime qev_Development)
        install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
                      "${CMAKE_CURRENT_SOURCE_DIR}/THIRD-PARTY-NOTICES"
                DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/doc/qev"
                COMPONENT ${_qev_notice_component})
    endforeach ()

    # The manual page, when the tool that renders it is available.
    #
    # `qev.3` was an autotools-only artefact: `Makefile.am` has generated and installed it all
    # along, and the CMake build -- the path the README documents FIRST -- shipped no manual
    # page at all, while README and CHANGELOG both name `qev.3` among the things an install
    # puts on disk. pod2man comes with perl and is absent on a plain Windows runner, so this is
    # conditional on finding it rather than a new hard dependency; the .pod is likewise absent
    # from qb's byte-shared copy of this tree, so its existence is a supported answer too.
    find_program(QB_EV_POD2MAN NAMES pod2man)
    set(_qev_pod2man "${QB_EV_POD2MAN}")
    if (WIN32 AND _qev_pod2man AND NOT _qev_pod2man MATCHES "\\.(exe|bat|cmd)$")
        # Git for Windows puts `usr/bin/core_perl/pod2man` on many developers' PATH: a
        # `#!/usr/bin/perl` script with no extension, which find_program accepts and CreateProcess
        # cannot start -- measured 2026-09-11 (Huly QB-211): `cmake --build` died at "Generating
        # qev.3" and took the library and the three test binaries down with it, on a tree that
        # builds and passes 3/3 the moment that directory leaves the PATH (the CI runner's shape).
        # Running the script through the MSYS perl beside it is no answer either: from cmd.exe its
        # @INC is MSYS paths and it stops at "Can't locate Pod/Man.pm". The page is decorative and
        # the library is the deliverable, so on Windows only a native pod2man (Strawberry Perl's
        # `pod2man.bat`, say) renders it; a script is reported and the page skipped.
        message(STATUS "[qev] pod2man at ${_qev_pod2man} is a script, not a Windows executable: the manual page is skipped")
        set(_qev_pod2man "")
    endif ()
    if (_qev_pod2man AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/docs/ev.pod")
        set(_qev_man "${CMAKE_CURRENT_BINARY_DIR}/qev.3")
        add_custom_command(
            OUTPUT  "${_qev_man}"
            COMMAND "${_qev_pod2man}" -n QEV -r "qev-${PROJECT_VERSION}"
                    -c "qev - a modernized libev fork" -s 3
                    "${CMAKE_CURRENT_SOURCE_DIR}/docs/ev.pod" > "${_qev_man}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/docs/ev.pod"
            COMMENT "Generating qev.3"
            VERBATIM)
        add_custom_target(qev-man ALL DEPENDS "${_qev_man}")
        # qev.3, not ev.3: the page is an INSTALLED artefact, and `ev.3` would overwrite a real
        # libev's in a shared prefix -- the same rule the archive and the header directory follow.
        install(FILES "${_qev_man}"
                DESTINATION "${CMAKE_INSTALL_MANDIR}/man3"
                COMPONENT qev_Development)
    endif ()

    endif () # NOT QB_EV_EMBEDDED
endif ()

# ----------------------------------------------------------------------------
# Tests & benchmark (standalone only)
# ----------------------------------------------------------------------------
# This file is byte-shared with qb's copy of the tree (dev/agent/check-qev-identity.py asserts
# it), and qb's copy carries no tests/ or bench/ directory -- it reaches this loop through its own
# suite. So the sources are required to EXIST rather than assumed: guarding on QB_EV_STANDALONE
# alone would be enough today and would break the day somebody add_subdirectory()s this tree as
# the top-level project of something else.
# BUILD_TESTING is the switch every CMake user already knows and every CI already sets; honouring
# it means `-DBUILD_TESTING=OFF` does what it says here too, instead of needing a project-specific
# flag nobody will guess. Defaulted rather than include(CTest), which drags in CDash machinery a
# library this size has no use for.
if (NOT DEFINED BUILD_TESTING)
    set(BUILD_TESTING ON)
endif ()
if (QB_EV_STANDALONE AND BUILD_TESTING)
    set(_qev_tests_default ON)
else ()
    set(_qev_tests_default OFF)
endif ()
option(QB_EV_BUILD_TESTS      "Build the qev watcher coverage tests"  ${_qev_tests_default})
option(QB_EV_BUILD_BENCHMARKS "Build the qev cross-backend benchmark" ${QB_EV_STANDALONE})

if (QB_EV_BUILD_TESTS AND TARGET qev AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-watchers.c")
    enable_testing()
    add_executable(qev-test-watchers tests/test-watchers.c)
    target_link_libraries(qev-test-watchers PRIVATE qev)
    # The suite compiles under both profiles and its per-family cases vanish under the reduced
    # one, so a green run never proved the standalone library was whole. With the full profile
    # asked for, the test refuses to compile against a library missing a family.
    target_compile_definitions(qev-test-watchers PRIVATE QEV_EXPECT_FULL_WATCHERS=$<BOOL:${QB_EV_WATCHERS_FULL}>)
    # PRIVATE source dir: the test is an INTERNAL consumer and includes "ev.h" quote-relative,
    # the same way ev.c does. A public consumer writes <qev/ev.h> instead.
    # No private source-dir include: the test consumes qev through its PUBLIC interface, so it
    # compiles against the same <qev/ev.h> a downstream user does. A test that reached into the
    # source tree would keep passing after an install layout broke.
    add_test(NAME watchers COMMAND qev-test-watchers)
    set_tests_properties(watchers PROPERTIES TIMEOUT 60)
endif ()

# Loop mechanics -- multi-loop isolation, timer ordering/pacing, priorities, the README's
# "NULL if unavailable" backend promise, ev_feed_event, a real fork(), a cross-thread
# ev_async_send, and a thousand concurrent timers. The watcher suite proves each family
# FIRES; this one proves the loop around them BEHAVES.
if (QB_EV_BUILD_TESTS AND TARGET qev AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-loops.c")
    add_executable(qev-test-loops tests/test-loops.c)
    target_link_libraries(qev-test-loops PRIVATE qev)
    if (NOT WIN32)
        find_package(Threads QUIET)
        if (TARGET Threads::Threads)
            target_link_libraries(qev-test-loops PRIVATE Threads::Threads)
        endif ()
    endif ()
    add_test(NAME loops COMMAND qev-test-loops)
    # loops and the two linux-internals builds draw on the kernel's linux aio quota (fs.aio-max-nr, one count for the
    # whole host): the loop suite holds what is left of it on purpose, and the internals' loops would then be refused
    # their io_setup -- one at a time under `ctest -j` (qb Huly QB-1283).
    set_tests_properties(loops PROPERTIES TIMEOUT 60 RESOURCE_LOCK qev-linux-aio-quota)
endif ()

# The wepoll backend -- the fork's headline feature -- gets its own suite, REGISTERED ONLY ON
# WINDOWS: a green "wepoll" tick on a platform that never runs wepoll would be a lie, not a
# skip. Includes the regression test for the interest-set-modification bug that motivated the
# fork (a live watcher widened to READ|WRITE never reached the backend, 87bb2e03).
if (QB_EV_BUILD_TESTS AND TARGET qev AND WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-wepoll.c")
    add_executable(qev-test-wepoll tests/test-wepoll.c)
    target_link_libraries(qev-test-wepoll PRIVATE qev ws2_32)
    add_test(NAME wepoll COMMAND qev-test-wepoll)
    set_tests_properties(wepoll PROPERTIES TIMEOUT 60)
endif ()

# The Windows process-wide state -- the SOCKET <-> fd registry and the clock caches -- is private
# and reached by no public call at the points that matter (an allocation failure, a cold start
# from several threads), so its suite is WHITE-BOX: the test compiles ev.c into itself, with test
# doubles for the allocator and two Win32 calls, and links no qev (it would duplicate every
# symbol). It therefore takes the configuration the qev target compiles ev.c with, here.
if (QB_EV_BUILD_TESTS AND TARGET qev AND WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-win32-internals.c")
    add_executable(qev-test-win32-internals tests/test-win32-internals.c)
    target_include_directories(qev-test-win32-internals PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/include)
    target_compile_definitions(qev-test-win32-internals PRIVATE
            QB_EV_CONFIG_H=${QB_EV_CONFIG_INCLUDE} QB_EV_BUILDING_LIBRARY=1
            _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
    target_link_libraries(qev-test-win32-internals PRIVATE ${PLATFORM_LIBS})
    add_test(NAME win32-internals COMMAND qev-test-win32-internals)
    set_tests_properties(win32-internals PROPERTIES TIMEOUT 60)
endif ()

# Its Linux twin: the realtime timerfd's wakes (EV_USE_TIMERFD, off by default, so the test forces it
# on) come from a wall-clock set or a deadline seventeen days ahead -- nothing a test can produce on
# demand -- so they are driven white-box the same way, ev.c compiled in.
if (QB_EV_BUILD_TESTS AND TARGET qev AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND HAVE_SYS_TIMERFD_H
        AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-linux-internals.c")
    # Built three times: linux-internals, ev.c as this configuration builds it; linux-internals-verify, ev.c with the
    # loop's own checks (EV_VERIFY 3) and assertions on (qb Huly QB-1309); linux-internals-size, ev.c built for size --
    # EV_FEATURES 0x7c, what ev.h makes it under -Os where no configuration pins it (this one pins 0x7f) -- where ev.c
    # makes linux aio's system calls through its own x86-64 asm block, which no other build compiles (qb Huly QB-1283).
    foreach (_qev_internals IN ITEMS linux-internals linux-internals-verify linux-internals-size)
        add_executable(qev-test-${_qev_internals} tests/test-linux-internals.c)
        target_include_directories(qev-test-${_qev_internals} PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/include)
        target_compile_definitions(qev-test-${_qev_internals} PRIVATE
                QB_EV_CONFIG_H=${QB_EV_CONFIG_INCLUDE} QB_EV_BUILDING_LIBRARY=1)
        if (_qev_internals STREQUAL "linux-internals-size")
            target_compile_definitions(qev-test-${_qev_internals} PRIVATE QEV_TEST_SIZE_PROFILE=1)
        elseif (_qev_internals STREQUAL "linux-internals-verify")
            target_compile_definitions(qev-test-${_qev_internals} PRIVATE QEV_TEST_VERIFY_PROFILE=1)
        endif ()
        target_link_libraries(qev-test-${_qev_internals} PRIVATE ${PLATFORM_LIBS})
        # the checks that may make an io_uring ring run on a thread of their own (qb Huly QB-1283)
        find_package(Threads QUIET)
        if (TARGET Threads::Threads)
            target_link_libraries(qev-test-${_qev_internals} PRIVATE Threads::Threads)
        endif ()
        # The test compiles ev.c in, the timerfd and linux aio forced on: held to -Wall -Wextra wherever the library is
        # held to its strict set (QB_EV_STRICT_WARNINGS, GCC / Clang), so each CI build's warning count sees both of its
        # branches -- unused parameters aside, the callbacks' own in what it forces on (qb Huly QB-1283).
        if (QB_EV_STRICT_WARNINGS AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(qev-test-${_qev_internals} PRIVATE -Wall -Wextra -Wno-unused-parameter)
        endif ()
        add_test(NAME ${_qev_internals} COMMAND qev-test-${_qev_internals})
        set_tests_properties(${_qev_internals} PROPERTIES TIMEOUT 60 RESOURCE_LOCK qev-linux-aio-quota) # see loops
    endforeach ()
endif ()

# A loop built without a monotonic clock (EV_USE_MONOTONIC 0, as an embedder may build it) reads the wall clock, which
# steps back: a wait select or kqueue makes again after an interruption is never longer than the whole wait (qb Huly
# QB-1283). ev.c compiled in, gettimeofday() routed to a double the test steps back -- while the pass waits, and in an
# io collect interval's sleep -- and puts before the epoch; and the block ev_run hands time_update() around that sleep,
# one that overran and one not taken (a pass that took long is no clock jump); every host but Windows. On Linux, the
# clock stepped back by another thread: io_uring's poll(2) timeout ends its wait.
if (QB_EV_BUILD_TESTS AND TARGET qev AND NOT WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-wallclock.c")
    add_executable(qev-test-wallclock tests/test-wallclock.c)
    target_include_directories(qev-test-wallclock PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/include)
    target_compile_definitions(qev-test-wallclock PRIVATE QB_EV_CONFIG_H=${QB_EV_CONFIG_INCLUDE} QB_EV_BUILDING_LIBRARY=1)
    target_link_libraries(qev-test-wallclock PRIVATE ${PLATFORM_LIBS})
    # io_uring's leg runs on a thread of its own, and another thread steps the clock (qb Huly QB-1283)
    find_package(Threads QUIET)
    if (TARGET Threads::Threads)
        target_link_libraries(qev-test-wallclock PRIVATE Threads::Threads)
    endif ()
    if (QB_EV_STRICT_WARNINGS AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(qev-test-wallclock PRIVATE -Wall -Wextra -Wno-unused-parameter)
    endif ()
    add_test(NAME wallclock COMMAND qev-test-wallclock)
    set_tests_properties(wallclock PROPERTIES TIMEOUT 60)
endif ()

# The C++ wrapper (ev++.h) and the libevent compatibility layer (event.c) have suites of their own,
# and only scripts/test-build-matrix.sh ran them -- on Linux and macOS: ctest is all the Windows CI
# runs (Huly QB-1071). Registered here, they run wherever the library is tested; the matrix keeps
# its cells, which add what ctest does not (the single-loop profile, a warning-free compile).
# C++ is enabled for this suite alone: the library stays C, and an embedder reaches this only by
# turning QB_EV_BUILD_TESTS on (qb cannot: its copy has no tests/). It builds at C++17, the default
# of current g++ and clang++: below it -- MSVC and clang-cl default to C++14 -- clang-cl warns that
# the noexcept function-pointer parameters of ev.h and ev++.h will mangle differently in C++17.
if (QB_EV_BUILD_TESTS AND TARGET qev AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-cxx.cpp")
    include(CheckLanguage)
    check_language(CXX)
    if (CMAKE_CXX_COMPILER)
        enable_language(CXX)
        add_executable(qev-test-cxx tests/test-cxx.cpp)
        target_link_libraries(qev-test-cxx PRIVATE qev)
        target_compile_features(qev-test-cxx PRIVATE cxx_std_17)
        # A sanitizer reaches the library through the C flags, and this suite links that library:
        # it takes the C flags' sanitizer options -- those alone -- for its own compile and its link,
        # or clang++ links an instrumented archive without the runtime (g++ pulls it in from C's
        # implicit libraries). CMAKE_C_FLAGS, then CMAKE_C_FLAGS_<CONFIG> under $<CONFIG>. cl and
        # clang-cl objects name their runtime themselves, and link.exe has no such option.
        set(_qev_cxx_san "")
        foreach (_qev_cfg IN ITEMS "" ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})
            if (_qev_cfg STREQUAL "")
                set(_qev_cflags "${CMAKE_C_FLAGS}")
            else ()
                string(TOUPPER "${_qev_cfg}" _qev_cfg_upper)
                set(_qev_cflags "${CMAKE_C_FLAGS_${_qev_cfg_upper}}")
            endif ()
            separate_arguments(_qev_cflags NATIVE_COMMAND "${_qev_cflags}")
            foreach (_qev_cflag IN LISTS _qev_cflags)
                if (_qev_cflag MATCHES "^[-/]f(no-)?sanitize")
                    if (_qev_cfg STREQUAL "")
                        list(APPEND _qev_cxx_san "${_qev_cflag}")
                    else ()
                        string(REPLACE "," "$<COMMA>" _qev_cflag "${_qev_cflag}")
                        list(APPEND _qev_cxx_san "$<$<CONFIG:${_qev_cfg}>:${_qev_cflag}>")
                    endif ()
                endif ()
            endforeach ()
        endforeach ()
        if (_qev_cxx_san)
            list(REMOVE_DUPLICATES _qev_cxx_san)
            target_compile_options(qev-test-cxx PRIVATE ${_qev_cxx_san})
            if (NOT MSVC)
                target_link_options(qev-test-cxx PRIVATE ${_qev_cxx_san})
            endif ()
        endif ()
        add_test(NAME cxx COMMAND qev-test-cxx)
        set_tests_properties(cxx PROPERTIES TIMEOUT 60)
        # The names of an embedded copy (qb Huly QB-1139): ev.c built as one (QB_EV_EMBEDDED), in a program that also links
        # this library, which has libev's own names; each unit says which of the two it speaks. An embedded copy is
        # always static: a shared build, whose units import the library's variables, has no such program.
        if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-link-names.cpp" AND NOT EV_LIBRARY_TYPE STREQUAL "SHARED")
            add_library(qev-test-embedded STATIC ev.c)
            target_include_directories(qev-test-embedded PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/include)
            target_compile_definitions(qev-test-embedded PRIVATE QB_EV_EMBEDDED QB_EV_BUILDING_LIBRARY=1
                    QB_EV_CONFIG_H=${QB_EV_CONFIG_INCLUDE} _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
            add_executable(qev-test-link-names tests/test-link-names.cpp tests/test-link-names-libev.cpp
                    tests/test-link-names-embedded.c)
            set_source_files_properties(tests/test-link-names.cpp tests/test-link-names-embedded.c PROPERTIES
                    COMPILE_DEFINITIONS QB_EV_EMBEDDED)
            target_link_libraries(qev-test-link-names PRIVATE qev-test-embedded qev)
            target_compile_features(qev-test-link-names PRIVATE cxx_std_17)
            if (_qev_cxx_san)
                target_compile_options(qev-test-link-names PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${_qev_cxx_san}>)
                if (NOT MSVC)
                    target_link_options(qev-test-link-names PRIVATE ${_qev_cxx_san})
                endif ()
            endif ()
            add_test(NAME link-names COMMAND qev-test-link-names)
            set_tests_properties(link-names PROPERTIES TIMEOUT 60)
        endif ()
    else ()
        message(STATUS "[qev] no C++ compiler found: the ev++.h suite (tests/test-cxx.cpp) is not built")
    endif ()
endif ()

# The layer is in the library only with QB_EV_LIBEVENT_COMPAT=ON. Without it -- the default, and
# every CI configuration but the matrix's opt-in cell -- the suite compiles event.c in itself, and
# finds <qev/event.h> where the opt-in build stages it, so every build checks the layer.
if (QB_EV_BUILD_TESTS AND TARGET qev AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-event-compat.c")
    if (QB_EV_LIBEVENT_COMPAT)
        add_executable(qev-test-event-compat tests/test-event-compat.c)
    else ()
        foreach (_qev_compat_header IN ITEMS event.h event_compat.h ev.h)
            configure_file("${CMAKE_CURRENT_SOURCE_DIR}/${_qev_compat_header}"
                           "${CMAKE_CURRENT_BINARY_DIR}/test-event-compat/qev/${_qev_compat_header}" COPYONLY)
        endforeach ()
        add_executable(qev-test-event-compat tests/test-event-compat.c event.c)
        target_include_directories(qev-test-event-compat PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/test-event-compat)
    endif ()
    target_link_libraries(qev-test-event-compat PRIVATE qev)
    if (WIN32)
        target_compile_definitions(qev-test-event-compat PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
    endif ()
    add_test(NAME event-compat COMMAND qev-test-event-compat)
    set_tests_properties(event-compat PROPERTIES TIMEOUT 60)
endif ()

if (QB_EV_BUILD_BENCHMARKS AND TARGET qev AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bench/bench-backends.c")
    add_executable(qev-bench-backends bench/bench-backends.c)
    target_link_libraries(qev-bench-backends PRIVATE qev)
endif ()
# What one non-blocking pass costs by shape -- the instrument of the qev performance programme
# (qb 3.2.0 milestone): an embedder pays it on every pass of a core that owns a timer or a socket.
if (QB_EV_BUILD_BENCHMARKS AND TARGET qev AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bench/bench-pass.c")
    add_executable(qev-bench-pass bench/bench-pass.c)
    target_link_libraries(qev-bench-pass PRIVATE qev)
endif ()

# ----------------------------------------------------------------------------
# CPack — source and binary archives, standalone only
# ----------------------------------------------------------------------------
# `cpack` from a build tree produces the tarball a packager starts from, and `cpack --config
# CPackSourceConfig.cmake` the source release. Both were absent, so cutting a release meant
# `git archive` plus remembering what to exclude. Component-aware, so a distribution can build
# libqev and libqev-dev from one invocation.
if (QB_EV_STANDALONE)
    set(CPACK_PACKAGE_NAME              "qev")
    set(CPACK_PACKAGE_VENDOR            "isndev")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "A maintained, cross-platform continuation of libev with a modernised backend set")
    set(CPACK_PACKAGE_HOMEPAGE_URL      "https://github.com/isndev/qev")
    set(CPACK_PACKAGE_VERSION           "${PROJECT_VERSION}")
    set(CPACK_RESOURCE_FILE_LICENSE     "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    # README.md is standalone-only -- qb's byte-shared copy of this tree does not carry one, and
    # CPack's check is a hard FATAL_ERROR, not a warning. This is the same rule the tests and
    # benchmark blocks below state for their own sources: a byte-shared file must not assume a
    # sibling that only one of the two trees has.
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
        set(CPACK_RESOURCE_FILE_README  "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
    endif ()
    set(CPACK_GENERATOR                 "TGZ;ZIP")
    set(CPACK_SOURCE_GENERATOR          "TGZ")
    set(CPACK_DEB_COMPONENT_INSTALL     ON)
    set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)
    set(CPACK_COMPONENTS_ALL            qev_Runtime qev_Development)
    set(CPACK_COMPONENT_QEV_RUNTIME_DISPLAY_NAME     "qev runtime")
    set(CPACK_COMPONENT_QEV_DEVELOPMENT_DISPLAY_NAME "qev development files")
    set(CPACK_COMPONENT_QEV_DEVELOPMENT_DEPENDS      qev_Runtime)
    # What must never end up in a source tarball. Anchored, so `build/` at the root goes and a
    # legitimate `src/rebuild.c` stays.
    set(CPACK_SOURCE_IGNORE_FILES
            "/\\.git/" "/\\.github/" "/build.*/" "/b-[a-z]*/" "\\.DS_Store$"
            "/autom4te\\.cache/" "\\.libs/" "\\.deps/" "^${CMAKE_CURRENT_SOURCE_DIR}/Makefile$")
    include(CPack)
endif ()
