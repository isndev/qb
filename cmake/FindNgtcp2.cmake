#
# Find libngtcp2 and its OpenSSL crypto helper.
#
# Result variables:
#   Ngtcp2_FOUND
#   Ngtcp2_VERSION
#   Ngtcp2_OPENSSL_MAJOR    the OpenSSL major libngtcp2_crypto_ossl links (3, 4, ...), read from the shared
#                           library's own dependency list -- on Windows the list of the DLL its import library names
#                           (Huly QB-1184); empty for a static archive, an import library whose DLL is not found, or
#                           when no tool can read it (Huly QB-1179)
#   Ngtcp2_OPENSSL_LIBRARY  the libssl that list names, where it gives a path (Mach-O); empty otherwise
#   Ngtcp2_OPENSSL_CRYPTO_MAJOR, Ngtcp2_OPENSSL_CRYPTO_LIBRARY
#                           the same two for the libcrypto it links (Huly QB-1185)
#   Ngtcp2_VANISHED         when libngtcp2 is not found: "<entry> (<path>)" per path an earlier search of this build
#                           directory found that is gone -- once that build directory has found libngtcp2: a stray
#                           header or library it never found libngtcp2 with is no loss (Huly QB-1192)
#
# Imported targets:
#   Ngtcp2::ngtcp2
#   Ngtcp2::crypto_ossl
#
# A path the search found, which existed then and is gone now -- a package manager removed the version this build
# directory found, as a Homebrew cleanup removes the old keg -- is searched again (Huly QB-1185), an include directory
# being gone when the header its search looked for is (a shared prefix, Huly QB-1192); a path set by hand or by a
# parent project is kept. Both are said, QUIET or not: they change what the cache holds, or keep a stale path.
#
# With NGTCP2_FIND_FUNCTIONS_ONLY set, including this file defines its functions and finds nothing: the dependency-list
# reader's test (qb-io-test-unit-ngtcp2-openssl-listing) reads it that way.
#

# The OpenSSL library lib<name> -- libssl or libcrypto -- a dependency listing names: `otool -L` (Mach-O), `readelf -d`
# or `objdump -p` (ELF), of a library that links it or of that library itself; `objdump -p` or `dumpbin /DEPENDENTS`
# (PE), of a DLL that imports it (Huly QB-1184). The major its first lib<name> entry carries in its file name
# (libssl.4.dylib, libcrypto.so.3, libssl-3-x64.dll; libssl.so.1.1 and libssl-1_1-x64.dll are 1) goes into <major_var>,
# and the path when the listing gives one (Mach-O) into <path_var>; both empty when it names no versioned lib<name>.
# Read line by line, and not as a CMake list, where an unbalanced '[' in a path would join lines: an ELF listing's
# NEEDED and SONAME entries only, a Mach-O one's entries without their "(compatibility version ...)", a PE one's DLL
# names -- a line of its own in dumpbin's list, after "DLL Name: " in objdump's import tables (LLVM's export table says
# "DLL name:" of the DLL itself, which imports nothing), in any case, as Windows names files -- so neither a heading (it
# names the file read) nor a path with spaces misleads it.
function(_ngtcp2_openssl_in_listing listing name major_var path_var)
    set(_major "")
    set(_path "")
    set(_rest "${listing}")
    while(NOT "${_rest}" STREQUAL "")
        string(FIND "${_rest}" "\n" _end)
        if(_end EQUAL -1)
            set(_line "${_rest}")
            set(_rest "")
        else()
            string(SUBSTRING "${_rest}" 0 ${_end} _line)
            math(EXPR _end "${_end} + 1")
            string(SUBSTRING "${_rest}" ${_end} -1 _rest)
        endif()
        if("${_line}" MATCHES "(NEEDED|SONAME).*[[ \t/]lib${name}\\.so\\.([0-9]+)")
            set(_major "${CMAKE_MATCH_2}")
            break()
        endif()
        string(STRIP "${_line}" _entry)
        string(REGEX REPLACE " \\(compatibility version.*$" "" _entry "${_entry}")
        if("${_entry}" MATCHES "(^|/)lib${name}\\.([0-9]+)(\\.[0-9]+)*\\.dylib$")
            set(_major "${CMAKE_MATCH_2}")
            set(_path "${_entry}")
            break()
        endif()
        string(REGEX REPLACE "^DLL Name: " "" _entry "${_entry}")
        string(TOLOWER "${_entry}" _entry)
        if("${_entry}" MATCHES "^lib${name}-([0-9]+)(_[0-9]+)*(-[a-z0-9]+)?\\.dll$")
            set(_major "${CMAKE_MATCH_1}")
            break()
        endif()
    endwhile()
    set(${major_var} "${_major}" PARENT_SCOPE)
    set(${path_var} "${_path}" PARENT_SCOPE)
endfunction()

# The file the dynamic loader opens for the shared library <library>, into <out_var>. A Mach-O binary records the install
# name of the library it linked (`otool -D`) and dyld loads that file: Homebrew's search finds a Cellar path whose install
# name is the opt/ link, so after an upgrade that keeps the old keg the two are different files, and the install name is
# the one that runs. On Windows the library found is an import library (.lib, MinGW's .dll.a), which records the name
# of the DLL a binary linked through it imports -- read from the import library itself, since MinGW's carries a suffix
# its .dll.a lacks (libngtcp2_crypto_ossl-0.dll) -- and that DLL is the bin directory's beside its lib directory, where
# vcpkg and MSYS2 install it (Huly QB-1184), or one beside the import library; a DLL given is itself. Elsewhere, when
# the install name is not an absolute path to a file (@rpath), and for a static library, which names no DLL, or an
# import library whose DLL is in neither place, the library itself.
function(_ngtcp2_loaded_file library out_var)
    set(_loaded "${library}")
    string(TOLOWER "${library}" _lower)
    if(WIN32 AND EXISTS "${library}" AND NOT IS_DIRECTORY "${library}" AND "${_lower}" MATCHES "\\.(lib|a)$")
        file(STRINGS "${library}" _dll REGEX "^[A-Za-z0-9_.+-]+\\.[dD][lL][lL]$" LIMIT_COUNT 1)
        if(NOT "${_dll}" STREQUAL "")
            get_filename_component(_dir "${library}" DIRECTORY)
            foreach(_candidate IN ITEMS "${_dir}/../bin/${_dll}" "${_dir}/${_dll}")
                if(EXISTS "${_candidate}" AND NOT IS_DIRECTORY "${_candidate}")
                    get_filename_component(_loaded "${_candidate}" ABSOLUTE)
                    break()
                endif()
            endforeach()
        endif()
    elseif(APPLE AND NOT WIN32 AND EXISTS "${library}" AND NOT "${library}" MATCHES "\\.a$")
        find_program(NGTCP2_OTOOL_EXECUTABLE otool)
        mark_as_advanced(NGTCP2_OTOOL_EXECUTABLE)
        if(NGTCP2_OTOOL_EXECUTABLE)
            execute_process(COMMAND "${NGTCP2_OTOOL_EXECUTABLE}" -D "${library}"
                            OUTPUT_VARIABLE _id ERROR_QUIET RESULT_VARIABLE _rc)
            # `otool -D` prints the file it read, then the install name on a line of its own when there is one.
            if(_rc EQUAL 0 AND "${_id}" MATCHES "\n(/[^\n]+)\n*$")
                if(EXISTS "${CMAKE_MATCH_1}") # its own if(): an argument is expanded before MATCHES sets it
                    set(_loaded "${CMAKE_MATCH_1}")
                endif()
            endif()
        endif()
    endif()
    set(${out_var} "${_loaded}" PARENT_SCOPE)
endfunction()

# The OpenSSL the shared library <library> links -- or is, for a libssl or a libcrypto: the majors and paths of the
# first libssl and libcrypto entries of the dependency list of the file the loader opens for it (_ngtcp2_loaded_file),
# read with the platform's tool (`otool -L`; `readelf -d`, then `objdump -p` when readelf is absent or fails; on Windows
# the DLLs that file imports, Huly QB-1184: `objdump -p` where the toolchain names one, MinGW's, then
# `dumpbin /DEPENDENTS` -- beside the linker, MSVC's, or on PATH -- then `llvm-objdump -p`, beside clang-cl's lld-link
# or on PATH, each when the one before is absent or fails). A static archive has no such list, an import library whose
# DLL is not found gives none, and a missing or failing tool yields nothing: no answer, never a guess. On Windows that
# is only the list of the DLLs a file imports: which file of that name the loader takes is not read (the executable's
# directory first, where qb's tests get vcpkg's), and a DLL a library loads by name at run time is in no list.
function(_ngtcp2_linked_openssl library ssl_major_var ssl_path_var crypto_major_var crypto_path_var)
    set(_listing "")
    set(_rc 1)
    set(_loaded "${library}")
    if(WIN32)
        _ngtcp2_loaded_file("${library}" _loaded)
    endif()
    string(TOLOWER "${_loaded}" _loaded_lower)
    if("${_loaded_lower}" MATCHES "\\.(a|lib)$" OR NOT EXISTS "${_loaded}" OR IS_DIRECTORY "${_loaded}")
        # nothing to read
    elseif(WIN32)
        if(CMAKE_OBJDUMP)
            execute_process(COMMAND "${CMAKE_OBJDUMP}" -p "${_loaded}"
                            OUTPUT_VARIABLE _listing ERROR_QUIET RESULT_VARIABLE _rc)
        endif()
        set(_linker_dir "")
        if(IS_ABSOLUTE "${CMAKE_LINKER}")
            get_filename_component(_linker_dir "${CMAKE_LINKER}" DIRECTORY)
        endif()
        if(NOT _rc EQUAL 0)
            find_program(NGTCP2_DUMPBIN_EXECUTABLE dumpbin HINTS "${_linker_dir}")
            mark_as_advanced(NGTCP2_DUMPBIN_EXECUTABLE)
            if(NGTCP2_DUMPBIN_EXECUTABLE)
                execute_process(COMMAND "${NGTCP2_DUMPBIN_EXECUTABLE}" /NOLOGO /DEPENDENTS "${_loaded}"
                                OUTPUT_VARIABLE _listing ERROR_QUIET RESULT_VARIABLE _rc)
            endif()
        endif()
        if(NOT _rc EQUAL 0)
            find_program(NGTCP2_LLVM_OBJDUMP_EXECUTABLE llvm-objdump HINTS "${_linker_dir}")
            mark_as_advanced(NGTCP2_LLVM_OBJDUMP_EXECUTABLE)
            if(NGTCP2_LLVM_OBJDUMP_EXECUTABLE)
                execute_process(COMMAND "${NGTCP2_LLVM_OBJDUMP_EXECUTABLE}" -p "${_loaded}"
                                OUTPUT_VARIABLE _listing ERROR_QUIET RESULT_VARIABLE _rc)
            endif()
        endif()
    elseif(APPLE)
        _ngtcp2_loaded_file("${library}" _loaded)
        find_program(NGTCP2_OTOOL_EXECUTABLE otool)
        mark_as_advanced(NGTCP2_OTOOL_EXECUTABLE)
        if(NGTCP2_OTOOL_EXECUTABLE)
            execute_process(COMMAND "${NGTCP2_OTOOL_EXECUTABLE}" -L "${_loaded}"
                            OUTPUT_VARIABLE _listing ERROR_QUIET RESULT_VARIABLE _rc)
        endif()
    else()
        if(CMAKE_READELF)
            execute_process(COMMAND "${CMAKE_READELF}" -d "${library}" OUTPUT_VARIABLE _listing ERROR_QUIET RESULT_VARIABLE _rc)
        endif()
        if(NOT _rc EQUAL 0 AND CMAKE_OBJDUMP)
            execute_process(COMMAND "${CMAKE_OBJDUMP}" -p "${library}" OUTPUT_VARIABLE _listing ERROR_QUIET RESULT_VARIABLE _rc)
        endif()
    endif()
    if(NOT _rc EQUAL 0)
        set(_listing "")
    endif()
    _ngtcp2_openssl_in_listing("${_listing}" ssl _ssl_major _ssl_path)
    _ngtcp2_openssl_in_listing("${_listing}" crypto _crypto_major _crypto_path)
    set(${ssl_major_var} "${_ssl_major}" PARENT_SCOPE)
    set(${ssl_path_var} "${_ssl_path}" PARENT_SCOPE)
    set(${crypto_major_var} "${_crypto_major}" PARENT_SCOPE)
    set(${crypto_path_var} "${_crypto_path}" PARENT_SCOPE)
endfunction()

# Whether <first> and <second> name two files, into <out_var>: TRUE when both are absolute paths (an @rpath name resolves
# only at run time) that do not resolve to one file.
function(_ngtcp2_two_files first second out_var)
    set(_two FALSE)
    if("${first}" MATCHES "^/" AND "${second}" MATCHES "^/")
        set(_first_real "${first}")
        set(_second_real "${second}")
        if(EXISTS "${first}")
            file(REAL_PATH "${first}" _first_real)
        endif()
        if(EXISTS "${second}")
            file(REAL_PATH "${second}" _second_real)
        endif()
        if(NOT "${_first_real}" STREQUAL "${_second_real}")
            set(_two TRUE)
        endif()
    endif()
    set(${out_var} ${_two} PARENT_SCOPE)
endfunction()

# What libngtcp2's OpenSSL and qb's are to each other in one process, from the majors and paths of the libssl and the
# libcrypto read on each side, into <out_var>: MAJORS when the majors read are not all one -- two OpenSSL majors were
# measured to crash at the first QUIC handshake (Huly QB-1179), and a libcrypto left on another major than its libssl,
# as a half-cleared cache leaves qb's, is two majors too (QB-1185); COPIES for two copies of one major -- a static libssl
# in qb beside the shared one the helper loads, or two absolute paths that resolve to two files (Mach-O lists them);
# empty for one library, or when a side is unknown: no answer, never a guess.
function(_ngtcp2_openssl_conflict ngtcp2_ssl ngtcp2_ssl_path ngtcp2_crypto ngtcp2_crypto_path
                                  qb_ssl qb_ssl_path qb_crypto qb_crypto_path qb_static out_var)
    set(_verdict "")
    set(_majors "")
    foreach(_major IN ITEMS "${ngtcp2_ssl}" "${ngtcp2_crypto}" "${qb_ssl}" "${qb_crypto}")
        if(NOT "${_major}" STREQUAL "")
            list(APPEND _majors "${_major}")
        endif()
    endforeach()
    if(_majors)
        list(REMOVE_DUPLICATES _majors)
    endif()
    list(LENGTH _majors _count)
    if(_count GREATER 1)
        set(_verdict MAJORS)
    elseif(qb_static)
        if(NOT "${ngtcp2_ssl}" STREQUAL "")
            set(_verdict COPIES)
        endif()
    else()
        _ngtcp2_two_files("${ngtcp2_ssl_path}" "${qb_ssl_path}" _two_ssl)
        _ngtcp2_two_files("${ngtcp2_crypto_path}" "${qb_crypto_path}" _two_crypto)
        if(_two_ssl OR _two_crypto)
            set(_verdict COPIES)
        endif()
    endif()
    set(${out_var} "${_verdict}" PARENT_SCOPE)
endfunction()

if(NGTCP2_FIND_FUNCTIONS_ONLY)
    return()
endif()

# A path the search below found, which existed then and is gone now, is searched again: kept, the build would link a
# file that no longer exists, and the configure its removal re-runs (qb makes the libraries it reads inputs of the
# configure, cmake/qbOpenSSL.cmake) would read nothing; found nowhere else, libngtcp2 is gone. pkg-config's answer,
# which FindPkgConfig keeps cached until __pkg_config_checked_<prefix> is gone, is asked again with it. A path the
# search did not produce -- set by hand or by a parent project, as a superbuild names a library it builds, or cached
# before this module recorded its searches -- is never recorded, so kept, as before.
set(_ngtcp2_cache_entries NGTCP2_INCLUDE_DIR NGTCP2_LIBRARY NGTCP2_CRYPTO_OSSL_LIBRARY NGTCP2_CRYPTO_INCLUDE_DIR
                          NGTCP2_CRYPTO_OSSL_INCLUDE_DIR)
set(_ngtcp2_probe_NGTCP2_INCLUDE_DIR "/ngtcp2/ngtcp2.h") # an include directory holds what its search looked for
set(_ngtcp2_probe_NGTCP2_CRYPTO_INCLUDE_DIR "/ngtcp2/ngtcp2_crypto.h")
set(_ngtcp2_probe_NGTCP2_CRYPTO_OSSL_INCLUDE_DIR "/ngtcp2/ngtcp2_crypto_ossl.h")
# The file an include entry is checked by: <dir><probe>, or, <dir> being the framework find_path() returns for a header
# it holds (ngtcp2.framework, any case), <dir>/Headers/<file>.
function(_ngtcp2_held_file path probe out_var)
    set(_file "${path}${probe}")
    get_filename_component(_last "${path}" NAME)
    string(TOLOWER "${_last}" _last)
    if(NOT "${probe}" STREQUAL "" AND _last STREQUAL "ngtcp2.framework")
        string(REGEX REPLACE "^/ngtcp2/" "/Headers/" _file "${probe}")
        set(_file "${path}${_file}")
    endif()
    set(${out_var} "${_file}" PARENT_SCOPE)
endfunction()
# This module recorded each entry its search found, not whether it found libngtcp2, before it recorded that too: a
# build directory such a search configured had libngtcp2 when every entry finding it needs was there, each recorded or
# set (by hand, by a parent project), one at least recorded -- read before this search records its own.
set(_ngtcp2_recorded FALSE)
set(_ngtcp2_complete TRUE)
foreach(_ngtcp2_cached IN LISTS _ngtcp2_cache_entries)
    if(DEFINED CACHE{_NGTCP2_FOUND_${_ngtcp2_cached}})
        set(_ngtcp2_recorded TRUE)
    elseif(NOT IS_ABSOLUTE "$CACHE{${_ngtcp2_cached}}")
        set(_ngtcp2_complete FALSE)
    endif()
endforeach()
if(NOT _ngtcp2_complete)
    set(_ngtcp2_recorded FALSE)
endif()
set(Ngtcp2_VANISHED "")
foreach(_ngtcp2_cached IN LISTS _ngtcp2_cache_entries)
    set(_ngtcp2_path "$CACHE{${_ngtcp2_cached}}")
    set(_ngtcp2_found "$CACHE{_NGTCP2_FOUND_${_ngtcp2_cached}}")
    set(_ngtcp2_probe "${_ngtcp2_probe_${_ngtcp2_cached}}")
    _ngtcp2_held_file("${_ngtcp2_found}" "${_ngtcp2_probe}" _ngtcp2_found_file)
    _ngtcp2_held_file("${_ngtcp2_path}" "${_ngtcp2_probe}" _ngtcp2_path_file)
    if(("${_ngtcp2_path}" STREQUAL "" OR "${_ngtcp2_path}" MATCHES "(^|-)NOTFOUND$") AND IS_ABSOLUTE "${_ngtcp2_found}"
       AND NOT EXISTS "${_ngtcp2_found_file}")
        # searched again by an earlier configure, which found nothing: still gone, until a search finds it
        list(APPEND Ngtcp2_VANISHED "${_ngtcp2_cached} (${_ngtcp2_found})")
        unset(__pkg_config_checked_PC_NGTCP2 CACHE)
        unset(__pkg_config_checked_PC_NGTCP2_CRYPTO_OSSL CACHE)
    elseif(IS_ABSOLUTE "${_ngtcp2_path}" AND NOT EXISTS "${_ngtcp2_path_file}")
        set(_ngtcp2_lost "no longer exists")
        set(_ngtcp2_kept "does not exist")
        if(NOT "${_ngtcp2_probe}" STREQUAL "" AND EXISTS "${_ngtcp2_path}")
            string(SUBSTRING "${_ngtcp2_probe}" 1 -1 _ngtcp2_lost)
            set(_ngtcp2_kept "does not hold ${_ngtcp2_lost}")
            set(_ngtcp2_lost "no longer holds ${_ngtcp2_lost}")
        endif()
        if("${_ngtcp2_path}" STREQUAL "${_ngtcp2_found}")
            message(STATUS "${_ngtcp2_cached} (${_ngtcp2_path}) ${_ngtcp2_lost}: searched again")
            list(APPEND Ngtcp2_VANISHED "${_ngtcp2_cached} (${_ngtcp2_path})")
            unset(${_ngtcp2_cached} CACHE)
            unset(__pkg_config_checked_PC_NGTCP2 CACHE)
            unset(__pkg_config_checked_PC_NGTCP2_CRYPTO_OSSL CACHE)
        elseif(NOT "${_ngtcp2_kept_said_${_ngtcp2_cached}}" STREQUAL "${_ngtcp2_path}") # once: an installed qb's
            # qbConfig.cmake runs this module twice
            message(STATUS "${_ngtcp2_cached} (${_ngtcp2_path}) ${_ngtcp2_kept}; this build directory's search did not "
                           "find it (set by hand, by a parent project, or before this module recorded its searches): "
                           "kept as given")
            set(_ngtcp2_kept_said_${_ngtcp2_cached} "${_ngtcp2_path}")
        endif()
    endif()
    set(_ngtcp2_before_${_ngtcp2_cached} "$CACHE{${_ngtcp2_cached}}")
endforeach()

find_package(PkgConfig QUIET)

if(PKG_CONFIG_FOUND)
    pkg_check_modules(PC_NGTCP2 QUIET libngtcp2)
    pkg_check_modules(PC_NGTCP2_CRYPTO_OSSL QUIET libngtcp2_crypto_ossl)
endif()

find_path(NGTCP2_INCLUDE_DIR
    NAMES ngtcp2/ngtcp2.h
    HINTS ${PC_NGTCP2_INCLUDEDIR} ${PC_NGTCP2_INCLUDE_DIRS}
    PATHS /opt/homebrew/opt/libngtcp2 /usr/local/opt/libngtcp2
    PATH_SUFFIXES include
)

find_library(NGTCP2_LIBRARY
    NAMES ngtcp2
    HINTS ${PC_NGTCP2_LIBDIR} ${PC_NGTCP2_LIBRARY_DIRS}
    PATHS /opt/homebrew/opt/libngtcp2 /usr/local/opt/libngtcp2
    PATH_SUFFIXES lib
)

find_library(NGTCP2_CRYPTO_OSSL_LIBRARY
    NAMES ngtcp2_crypto_ossl
    HINTS ${PC_NGTCP2_CRYPTO_OSSL_LIBDIR} ${PC_NGTCP2_CRYPTO_OSSL_LIBRARY_DIRS}
    PATHS /opt/homebrew/opt/libngtcp2 /usr/local/opt/libngtcp2
    PATH_SUFFIXES lib
)

# The crypto helper HEADERS that src/qb/io/quic.cpp actually includes:
#   <ngtcp2/ngtcp2_crypto.h>      (generic crypto API)
#   <ngtcp2/ngtcp2_crypto_ossl.h> (OpenSSL backend)
# These ship separately from the core dev package and from each other on some
# distros (e.g. Debian splits libngtcp2-dev / libngtcp2-crypto-ossl-dev, and a
# version-mismatched pair can leave the generic ngtcp2_crypto.h missing). Validate
# them explicitly so AUTO-detection matches what the code needs: this keeps the
# single preset set working on every platform — QUIC ON where ngtcp2 is complete
# (vcpkg on Windows, a coherent system install on Linux/macOS), and a clean
# fallback-OFF (rather than a hard compile error) where the install is partial.
find_path(NGTCP2_CRYPTO_INCLUDE_DIR
    NAMES ngtcp2/ngtcp2_crypto.h
    HINTS ${PC_NGTCP2_CRYPTO_OSSL_INCLUDEDIR} ${PC_NGTCP2_CRYPTO_OSSL_INCLUDE_DIRS} ${NGTCP2_INCLUDE_DIR}
    PATHS /opt/homebrew/opt/libngtcp2 /usr/local/opt/libngtcp2
    PATH_SUFFIXES include
)

find_path(NGTCP2_CRYPTO_OSSL_INCLUDE_DIR
    NAMES ngtcp2/ngtcp2_crypto_ossl.h
    HINTS ${PC_NGTCP2_CRYPTO_OSSL_INCLUDEDIR} ${PC_NGTCP2_CRYPTO_OSSL_INCLUDE_DIRS} ${NGTCP2_INCLUDE_DIR}
    PATHS /opt/homebrew/opt/libngtcp2 /usr/local/opt/libngtcp2
    PATH_SUFFIXES include
)

# The version the headers carry (ngtcp2/version.h) -- what qb compiles against, and the only one a search without
# pkg-config (vcpkg, Windows) has --; pkg-config's when they carry none (Huly QB-1284).
set(Ngtcp2_VERSION "${PC_NGTCP2_VERSION}")
if(NGTCP2_INCLUDE_DIR AND EXISTS "${NGTCP2_INCLUDE_DIR}/ngtcp2/version.h")
    file(STRINGS "${NGTCP2_INCLUDE_DIR}/ngtcp2/version.h" _ngtcp2_version_line REGEX "^#define NGTCP2_VERSION \"[^\"]+\"")
    if(_ngtcp2_version_line MATCHES "\"([^\"]+)\"")
        set(Ngtcp2_VERSION "${CMAKE_MATCH_1}")
    endif()
    unset(_ngtcp2_version_line)
endif()
set(Ngtcp2_OPENSSL_MAJOR "")
set(Ngtcp2_OPENSSL_LIBRARY "")
set(Ngtcp2_OPENSSL_CRYPTO_MAJOR "")
set(Ngtcp2_OPENSSL_CRYPTO_LIBRARY "")

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(Ngtcp2
    REQUIRED_VARS
        NGTCP2_INCLUDE_DIR
        NGTCP2_LIBRARY
        NGTCP2_CRYPTO_OSSL_LIBRARY
        NGTCP2_CRYPTO_INCLUDE_DIR
        NGTCP2_CRYPTO_OSSL_INCLUDE_DIR
    VERSION_VAR Ngtcp2_VERSION
)

# What was searched again and found -- an upgrade, not a removal -- is no longer reported, even beside another miss;
# nothing is, before this build directory has found libngtcp2.
if(Ngtcp2_FOUND)
    set(_NGTCP2_HAD TRUE CACHE INTERNAL "")
elseif(NOT DEFINED CACHE{_NGTCP2_HAD})
    set(_NGTCP2_HAD ${_ngtcp2_recorded} CACHE INTERNAL "")
endif()
set(_ngtcp2_vanished "${Ngtcp2_VANISHED}")
set(Ngtcp2_VANISHED "")
foreach(_ngtcp2_entry IN LISTS _ngtcp2_vanished)
    string(REGEX MATCH "^[A-Z0-9_]+" _ngtcp2_name "${_ngtcp2_entry}")
    _ngtcp2_held_file("$CACHE{${_ngtcp2_name}}" "${_ngtcp2_probe_${_ngtcp2_name}}" _ngtcp2_path_file)
    if(NOT Ngtcp2_FOUND AND "$CACHE{_NGTCP2_HAD}" AND NOT (IS_ABSOLUTE "$CACHE{${_ngtcp2_name}}"
       AND EXISTS "${_ngtcp2_path_file}"))
        list(APPEND Ngtcp2_VANISHED "${_ngtcp2_entry}")
    endif()
endforeach()
unset(_ngtcp2_vanished)
unset(_ngtcp2_entry)
unset(_ngtcp2_name)

if(Ngtcp2_FOUND)
    if(NOT TARGET Ngtcp2::ngtcp2)
        add_library(Ngtcp2::ngtcp2 UNKNOWN IMPORTED)
        set_target_properties(Ngtcp2::ngtcp2 PROPERTIES
            IMPORTED_LOCATION "${NGTCP2_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${NGTCP2_INCLUDE_DIR}"
        )
    endif()

    if(NOT TARGET Ngtcp2::crypto_ossl)
        # Static archives need their prerequisites after the crypto helper on the link line.
        add_library(Ngtcp2::crypto_ossl UNKNOWN IMPORTED)
        set_target_properties(Ngtcp2::crypto_ossl PROPERTIES
            IMPORTED_LOCATION "${NGTCP2_CRYPTO_OSSL_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${NGTCP2_CRYPTO_INCLUDE_DIR};${NGTCP2_CRYPTO_OSSL_INCLUDE_DIR}"
            INTERFACE_LINK_LIBRARIES "Ngtcp2::ngtcp2;OpenSSL::SSL;OpenSSL::Crypto"
        )
    endif()

    _ngtcp2_linked_openssl("${NGTCP2_CRYPTO_OSSL_LIBRARY}" Ngtcp2_OPENSSL_MAJOR Ngtcp2_OPENSSL_LIBRARY
                           Ngtcp2_OPENSSL_CRYPTO_MAJOR Ngtcp2_OPENSSL_CRYPTO_LIBRARY)
endif()

mark_as_advanced(
    NGTCP2_INCLUDE_DIR
    NGTCP2_LIBRARY
    NGTCP2_CRYPTO_OSSL_LIBRARY
    NGTCP2_CRYPTO_INCLUDE_DIR
    NGTCP2_CRYPTO_OSSL_INCLUDE_DIR
)

# What the search itself found, while it exists: the next search re-runs it only for those.
foreach(_ngtcp2_cached IN LISTS _ngtcp2_cache_entries)
    set(_ngtcp2_path "$CACHE{${_ngtcp2_cached}}")
    _ngtcp2_held_file("${_ngtcp2_path}" "${_ngtcp2_probe_${_ngtcp2_cached}}" _ngtcp2_path_file)
    if(NOT "${_ngtcp2_path}" STREQUAL "${_ngtcp2_before_${_ngtcp2_cached}}" AND IS_ABSOLUTE "${_ngtcp2_path}"
       AND EXISTS "${_ngtcp2_path_file}")
        set(_NGTCP2_FOUND_${_ngtcp2_cached} "${_ngtcp2_path}" CACHE INTERNAL "")
    endif()
    unset(_ngtcp2_before_${_ngtcp2_cached})
    unset(_ngtcp2_probe_${_ngtcp2_cached})
endforeach()
unset(_ngtcp2_cache_entries)
unset(_ngtcp2_cached)
unset(_ngtcp2_path)
unset(_ngtcp2_found)
unset(_ngtcp2_probe)
unset(_ngtcp2_lost)
unset(_ngtcp2_kept)
unset(_ngtcp2_recorded)
unset(_ngtcp2_complete)
unset(_ngtcp2_found_file)
unset(_ngtcp2_path_file)
