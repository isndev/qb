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
# qb Framework - qb's OpenSSL, and whether libngtcp2's can join it
#
# _qb_find_openssl() finds the OpenSSL qb links, searching again a path its own search found that is gone,
# _qb_check_openssl() stops the configure when its headers, libssl and libcrypto are not one major, older than 3.0, or
# carry no version (BoringSSL's), _qb_openssl_command() finds that OpenSSL's openssl command for the test certificates
# (a function), and _qb_decide_quic(), once find_package(Ngtcp2) has run, decides whether the OpenSSL
# libngtcp2_crypto_ossl links and qb's can share one process, and so whether QUIC is enabled. A file of its own so that
# a fixture drives them with planted libraries (qb-io-test-unit-quic-openssl-verdict, Huly QB-1185, QB-1190); macros so
# that what they find and read stays in the caller's scope -- qbDependencies.cmake's, where tests/io/unit/CMakeLists.txt
# hands it to qb-io-test-unit-ngtcp2-openssl-listing.
# -----------------------------------------------------------------------------

# FindNgtcp2.cmake's library reader, QUIC or not: _qb_check_openssl() reads qb's libssl and libcrypto with it. Its
# functions only (NGTCP2_FIND_FUNCTIONS_ONLY): find_package(Ngtcp2) searches later, when QUIC is wanted.
set(NGTCP2_FIND_FUNCTIONS_ONLY ON)
include("${CMAKE_CURRENT_LIST_DIR}/FindNgtcp2.cmake")
unset(NGTCP2_FIND_FUNCTIONS_ONLY)

# _qb_forget_vanished(), _qb_record_found() and _qb_stop_if_gone(): a path the search itself found that is gone is
# searched again, and found nowhere else stops the configure (Huly QB-1185, QB-1192).
include("${CMAKE_CURRENT_LIST_DIR}/qbFoundLibraries.cmake")

# _qb_find_openssl() -- qbDependencies.cmake's find_package(OpenSSL), with the three entries it caches searched again
# when its own search found them and they are gone (qbFoundLibraries.cmake), and stopping when that search finds
# nothing. FindOpenSSL takes its hints from pkg-config, whose answer FindPkgConfig keeps cached until
# __pkg_config_checked__OPENSSL is gone: it is cleared with them, or the hints would still name the removed directory.
# The files found -- libssl and libcrypto as found and as resolved, and opensslv.h, whose version the configure
# reads -- become inputs of the configure, so that `cmake --build` re-runs it after an OpenSSL update, QUIC or not --
# found or set by hand or by a parent project alike: unlike a path a search only looks for (qbFoundLibraries.cmake),
# these are what the configure reads -- the majors _qb_check_openssl() and _qb_decide_quic() compare, the version
# FindOpenSSL takes from opensslv.h -- and a library a superbuild rebuilds onto another major must be read again, or one
# process loads two OpenSSL majors (Huly QB-1179, QB-1190): a configure re-run per such rebuild is that read's price.
# Not on Windows: MSVC's FindOpenSSL caches its libraries under other names, and nothing is read there.
macro(_qb_find_openssl)
    set(_qb_openssl_entries OPENSSL_INCLUDE_DIR/openssl/ssl.h OPENSSL_SSL_LIBRARY OPENSSL_CRYPTO_LIBRARY)
    set(_qb_openssl_forgot "")
    set(_qb_openssl_zlib_had_before "$CACHE{_QB_HAD_ZLIB}") # set for a zlib this search finds: a refusal puts it back
    # QB-1185's code recorded each entry its search found, and not whether it found OpenSSL: a build directory it
    # configured had an OpenSSL when what FindOpenSSL needs to find one -- the headers and libcrypto -- was there, each
    # recorded or set (by hand, by a parent project), one at least recorded -- read before this configure records its
    # own.
    set(_qb_openssl_recorded FALSE)
    if((DEFINED CACHE{_QB_FOUND_OPENSSL_INCLUDE_DIR} OR IS_ABSOLUTE "$CACHE{OPENSSL_INCLUDE_DIR}")
       AND (DEFINED CACHE{_QB_FOUND_OPENSSL_CRYPTO_LIBRARY} OR IS_ABSOLUTE "$CACHE{OPENSSL_CRYPTO_LIBRARY}")
       AND (DEFINED CACHE{_QB_FOUND_OPENSSL_INCLUDE_DIR} OR DEFINED CACHE{_QB_FOUND_OPENSSL_CRYPTO_LIBRARY}))
        set(_qb_openssl_recorded TRUE)
    endif()
    set(_qb_openssl_searched TRUE) # off Windows, and unless the search is turned off: nothing searched, nothing said
    if(WIN32 OR CMAKE_DISABLE_FIND_PACKAGE_OpenSSL)
        set(_qb_openssl_searched FALSE)
    endif()
    # FindOpenSSL searches zlib itself for an OpenSSL whose libraries name it (a static one, -lz in its pkg-config),
    # before qbDependencies.cmake's own zlib search, which would then take what it found unsearched, and links it
    # (ZLIB::ZLIB in its targets' interface). Unless zlib's search is turned off, its entries are searched again around
    # it, quietly -- whether FindOpenSSL searches zlib is known only after -- and said once a search looks: here where
    # FindOpenSSL's did (it linked zlib), else by _qb_find_zlib() as qb's own begins (compression on); nothing else
    # searches zlib, so nothing else is said. What FindOpenSSL's search finds is recorded, and its files are inputs.
    set(_qb_openssl_zlib "")
    set(_qb_openssl_zlib_forgot "")
    if(_qb_openssl_searched AND NOT CMAKE_DISABLE_FIND_PACKAGE_ZLIB)
        set(_qb_openssl_zlib ZLIB_INCLUDE_DIR/zlib.h ZLIB_LIBRARY_RELEASE ZLIB_LIBRARY_DEBUG)
    endif()
    if(_qb_openssl_searched)
        _qb_forget_vanished(_qb_openssl_forgot ${_qb_openssl_entries})
        if(_qb_openssl_forgot)
            unset(__pkg_config_checked__OPENSSL CACHE)
        endif()
        set(_qb_forget_quiet TRUE) # said below (_qb_forget_tell), once known whether a search looked
        _qb_forget_vanished(_qb_openssl_zlib_forgot ${_qb_openssl_zlib})
        unset(_qb_forget_quiet)
    endif()
    find_package(OpenSSL QUIET)
    if(_qb_openssl_searched)
        # each entry found, OpenSSL found or not: a partial search counts
        _qb_record_found(${_qb_openssl_entries} ${_qb_openssl_zlib})
        set(_qb_openssl_links_zlib FALSE) # read by _qb_find_zlib() too
        foreach(_qb_openssl_target IN ITEMS OpenSSL::Crypto OpenSSL::SSL)
            if(TARGET ${_qb_openssl_target})
                get_target_property(_qb_openssl_link ${_qb_openssl_target} INTERFACE_LINK_LIBRARIES)
                if("ZLIB::ZLIB" IN_LIST _qb_openssl_link)
                    set(_qb_openssl_links_zlib TRUE)
                endif()
            endif()
        endforeach()
        if(_qb_openssl_links_zlib)
            _qb_forget_tell(_qb_openssl_zlib_forgot) # FindOpenSSL's search looked
            if(ZLIB_FOUND) # this build directory has a zlib: qb's own search, compression turned on, stops on its loss
                set(_QB_HAD_ZLIB TRUE CACHE INTERNAL "")
            endif()
            _qb_found_inputs(${_qb_openssl_zlib}) # qbDependencies.cmake's own search may not run (compression off)
            # Lost, and with compression off no search of qb's own follows to stop on it: the generate would fail on
            # the ZLIB::ZLIB OpenSSL links, naming neither.
            if(NOT QB_WITH_COMPRESSION AND NOT TARGET ZLIB::ZLIB)
                string(CONCAT _qb_openssl_zlib_remedy
                       "the OpenSSL found links it: install one, point CMAKE_PREFIX_PATH (or ZLIB_ROOT) at one, "
                       "configure with -DQB_WITH_SSL=OFF, or remove OpenSSL's three entries for one that does not "
                       "link zlib (cmake -U OPENSSL_INCLUDE_DIR -U OPENSSL_SSL_LIBRARY -U OPENSSL_CRYPTO_LIBRARY "
                       "-DOPENSSL_ROOT_DIR=<it> <build directory>)")
                _qb_stop_if_gone("${_qb_openssl_zlib_forgot}" zlib "${_qb_openssl_zlib_remedy}")
            endif()
        endif()
    endif()
    # What was searched again and is not found now stops the configure, whatever OpenSSL_FOUND says (FindOpenSSL
    # requires libcrypto and the headers only, and finds OpenSSL without libssl) -- once this build directory has found
    # an OpenSSL: what it never found one with (stray headers in a shared prefix, libraries without headers) stops
    # nothing, nor does an OpenSSL turned off (CMAKE_DISABLE_FIND_PACKAGE_OpenSSL, as a qb CI lane configures).
    set(_qb_openssl_had_before "${_qb_openssl_recorded}") # "had" without this search's: a refusal puts it back
    if(DEFINED CACHE{_QB_HAD_OpenSSL})
        set(_qb_openssl_had_before "$CACHE{_QB_HAD_OpenSSL}")
    endif()
    if(NOT WIN32 AND OpenSSL_FOUND)
        set(_QB_HAD_OpenSSL TRUE CACHE INTERNAL "")
    elseif(NOT DEFINED CACHE{_QB_HAD_OpenSSL})
        set(_QB_HAD_OpenSSL ${_qb_openssl_recorded} CACHE INTERNAL "")
    endif()
    if("$CACHE{_QB_HAD_OpenSSL}") # turned off, nothing was searched again: _qb_openssl_forgot is empty
        _qb_stop_if_gone("${_qb_openssl_forgot}" OpenSSL
                         "install one, point OPENSSL_ROOT_DIR at one, or configure with -DQB_WITH_SSL=OFF")
    endif()
    set(_qb_openssl_inputs "")
    if(NOT WIN32 AND OpenSSL_FOUND)
        foreach(_qb_openssl_read IN ITEMS "${OPENSSL_SSL_LIBRARY}" "${OPENSSL_CRYPTO_LIBRARY}"
                                          "${OPENSSL_INCLUDE_DIR}/openssl/opensslv.h")
            if(IS_ABSOLUTE "${_qb_openssl_read}" AND EXISTS "${_qb_openssl_read}")
                file(REAL_PATH "${_qb_openssl_read}" _qb_openssl_read_real)
                list(APPEND _qb_openssl_inputs "${_qb_openssl_read}" "${_qb_openssl_read_real}")
            endif()
        endforeach()
        if(_qb_openssl_inputs)
            list(REMOVE_DUPLICATES _qb_openssl_inputs)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_qb_openssl_inputs})
        endif()
    endif()
endmacro()

# One of qb's OpenSSL libraries, for _qb_check_openssl()'s message, into <out_var>: its cache entry, its path and the
# major it was taken as -- read from its file, or its headers' when it was not.
function(_qb_openssl_library_said entry name read out_var)
    set(_said "${entry} (${${entry}}) ")
    set(_as "")
    if(NOT "${_qb_openssl_headers_major}" STREQUAL "")
        set(_as ", taken as major ${_qb_openssl_headers_major} like its headers")
    endif()
    if(NOT "${read}" STREQUAL "")
        string(APPEND _said "is a lib${name} of major ${read}")
    elseif("${${entry}}" MATCHES "\\.a$")
        string(APPEND _said "is a static lib${name}${_as}")
    else()
        string(APPEND _said "was not read${_as}")
    endif()
    set(${out_var} "${_said}" PARENT_SCOPE)
endfunction()

# _qb_check_openssl() -- after _qb_find_openssl() found OpenSSL: its headers, OPENSSL_SSL_LIBRARY and
# OPENSSL_CRYPTO_LIBRARY must be one major, or the configure stops with the remedy (Huly QB-1190). FindOpenSSL caches
# the three apart, so a cache cleared in part re-finds one and keeps the others. Measured on macOS with QUIC off: the
# headers of 3.5.9 with the libssl of 4.1 and the libcrypto of 3.5.9 configured and built green, and both TLS test
# programs crashed (SIGSEGV); the libssl of 3.5.9 with the libcrypto of 4.1 crashed them too (SIGBUS); the headers of
# 4.1 over the libraries of 3.5.9 failed to link. Not a missing dependency but a cache that contradicts itself, which
# one command repairs: an error, not a build without TLS that nobody asked for.
#
# The major compared is the number a library's file name carries (libssl.so.3, libssl.4.dylib, libssl.so.1.1): each
# library's is read as _qb_decide_quic() reads it -- FindNgtcp2.cmake's reader: the dependency list of the file the
# loader opens, its own install name or SONAME first -- and the headers' is the one they name their libraries with,
# OPENSSL_SHLIB_VERSION (3.0 on) or SHLIB_VERSION_NUMBER (1.1), whose first number a build may set apart from the
# release's (quictls names 3.1's libssl.so.81.3); the release's major only when neither is there. A static archive and a
# library no tool reads take their headers' major: no answer, never a guess. Compared on Linux and macOS, where a
# library's file name carries that number; not elsewhere, where a base system may name it otherwise (FreeBSD's
# libssl.so.30 holds OpenSSL 3, with headers that say 3), not on Windows (MSVC's FindOpenSSL can hand optimized/debug
# lists, and nothing is read there), and not for LibreSSL, which numbers its libssl and libcrypto apart. The files read
# -- on macOS the install name each library records and its file -- become inputs of the configure beside those
# _qb_find_openssl() made ones, whoever set the library: `cmake --build` checks again when an update or a superbuild's
# rebuild moves one. Leaves in the caller's scope _qb_openssl_compared, _qb_openssl_headers_major, _qb_openssl_ssl_read
# and _qb_openssl_crypto_read (the majors read, empty when nothing was) and _qb_openssl_check_inputs, which
# tests/io/unit/CMakeLists.txt hands to qb-io-test-unit-ngtcp2-openssl-listing.
#
# qb needs OpenSSL 3.0 or later (_QB_OPENSSL_MINIMUM): src/qb/io/crypto.h declares deleters for EVP_MAC and EVP_MAC_CTX
# and crypto.cpp calls EVP_MAC_fetch() with OSSL_PARAMs, 3.0's API, unguarded. find_package(OpenSSL) asks no version --
# asked one, a 1.1 would be "OpenSSL not found", naming no minimum -- so the check is here, on every platform, with two
# readings: the version FindOpenSSL reports, and the one the header itself says -- OPENSSL_VERSION_NUMBER's 0xMNN..., a
# literal before 3.0 (LibreSSL's says 2.0), an expression from 3.0 that is not read -- the second answering where the
# first reports none (a FindOpenSSL whose own read failed, or a version set otherwise). LibreSSL is refused by its own
# marker too (LIBRESSL_VERSION_NUMBER): its API is OpenSSL 1.1's, whatever its numbers say. Either below the minimum
# stops the configure with the remedy (Huly QB-1213): before, an older OpenSSL whose readings agreed configured and
# failed at its compile, far from its cause. On Windows the remedy removes LIB_EAY* and SSL_EAY*: FindOpenSSL caches the
# libraries there under those names, which removing OPENSSL_SSL_LIBRARY does not reach. An OpenSSL refused for its age
# leaves "had" as it was before this search (_qb_openssl_refused()). One whose readings do not agree is refused
# for being older than qb supports, not as a cache cleared in part: a release that old may number its libraries apart
# from itself -- RHEL 7 and Amazon Linux 2 name 1.0.2k's libssl.so.10, beside headers whose SHLIB_VERSION_NUMBER starts
# with 1 -- and the remedy is another OpenSSL, not the three entries cleared.
set(_QB_OPENSSL_MINIMUM 3.0)
# _qb_openssl_refused() -- an OpenSSL refused for its age leaves "had" (_QB_HAD_OpenSSL) as it was before this
# configure's search: a build directory that never had one still has none, the refused one removed afterwards as one
# never found; one that had one -- an OpenSSL 3 an update removed, this old one found elsewhere in its place -- still
# has it, its loss stopping the configure. So does the zlib that search found for a static OpenSSL (_QB_HAD_ZLIB):
# found for the refused one, it is not had either. _qb_openssl_had_before is unset when no search ran: nothing to put
# back.
macro(_qb_openssl_refused)
    if(DEFINED _qb_openssl_had_before)
        set(_QB_HAD_OpenSSL "${_qb_openssl_had_before}" CACHE INTERNAL "")
        if("${_qb_openssl_zlib_had_before}" STREQUAL "")
            unset(_QB_HAD_ZLIB CACHE)
        else()
            set(_QB_HAD_ZLIB "${_qb_openssl_zlib_had_before}" CACHE INTERNAL "")
        endif()
    endif()
endmacro()
macro(_qb_check_openssl)
    string(REGEX MATCH "^[0-9]+" _qb_openssl_headers_major "${OPENSSL_VERSION}")
    set(_qb_openssl_ssl_read "")
    set(_qb_openssl_crypto_read "")
    set(_qb_openssl_check_inputs "")
    set(_qb_openssl_compared FALSE)
    set(_qb_openssl_libressl FALSE)
    set(_qb_openssl_libressl_version "") # " M.N.P", read from LIBRESSL_VERSION_NUMBER
    set(_qb_openssl_shlib "")
    set(_qb_openssl_said_number "") # OPENSSL_VERSION_NUMBER's 0xMNN... (before 3.0, LibreSSL's 0x20000000L)
    if(EXISTS "${OPENSSL_INCLUDE_DIR}/openssl/opensslv.h")
        string(CONCAT _qb_openssl_wanted "LIBRESSL_VERSION_NUMBER|OPENSSL_SHLIB_VERSION|SHLIB_VERSION_NUMBER|"
                                         "OPENSSL_VERSION_NUMBER")
        file(STRINGS "${OPENSSL_INCLUDE_DIR}/openssl/opensslv.h" _qb_openssl_defines REGEX
             "^[ \t]*#[ \t]*define[ \t]+(${_qb_openssl_wanted})[ \t]")
        foreach(_qb_openssl_define IN LISTS _qb_openssl_defines)
            if(_qb_openssl_define MATCHES "LIBRESSL_VERSION_NUMBER")
                set(_qb_openssl_libressl TRUE)
                if(_qb_openssl_define MATCHES "0[xX]([0-9a-fA-F])([0-9a-fA-F][0-9a-fA-F])([0-9a-fA-F][0-9a-fA-F])")
                    math(EXPR _qb_openssl_libressl_major "0x${CMAKE_MATCH_1}")
                    math(EXPR _qb_openssl_libressl_minor "0x${CMAKE_MATCH_2}")
                    math(EXPR _qb_openssl_libressl_patch "0x${CMAKE_MATCH_3}")
                    set(_qb_openssl_libressl_version
                        " ${_qb_openssl_libressl_major}.${_qb_openssl_libressl_minor}.${_qb_openssl_libressl_patch}")
                endif()
            elseif(_qb_openssl_define MATCHES "OPENSSL_SHLIB_VERSION[ \t]+\"?([0-9]+)")
                set(_qb_openssl_shlib "${CMAKE_MATCH_1}")
            elseif(_qb_openssl_define MATCHES "SHLIB_VERSION_NUMBER[ \t]+\"([0-9]+)")
                if("${_qb_openssl_shlib}" STREQUAL "") # 1.1's; OPENSSL_SHLIB_VERSION wins when both are there
                    set(_qb_openssl_shlib "${CMAKE_MATCH_1}")
                endif()
            elseif(_qb_openssl_define MATCHES "OPENSSL_VERSION_NUMBER[ \t]+0[xX]([0-9a-fA-F])([0-9a-fA-F][0-9a-fA-F])")
                set(_qb_openssl_said_number "${CMAKE_MATCH_1};${CMAKE_MATCH_2}") # from 3.0 an expression: not read
            endif()
        endforeach()
    endif()
    _qb_openssl_carries_version() # no version anywhere: refused (Huly QB-1262)
    set(_qb_openssl_said "") # the header's own reading, MAJOR.MINOR
    if(NOT "${_qb_openssl_said_number}" STREQUAL "")
        list(GET _qb_openssl_said_number 0 _qb_openssl_said_major)
        list(GET _qb_openssl_said_number 1 _qb_openssl_said_minor)
        math(EXPR _qb_openssl_said_major "0x${_qb_openssl_said_major}")
        math(EXPR _qb_openssl_said_minor "0x${_qb_openssl_said_minor}")
        set(_qb_openssl_said "${_qb_openssl_said_major}.${_qb_openssl_said_minor}")
    endif()
    set(_qb_openssl_old "") # each reading below qb's minimum, said
    if(NOT "${OPENSSL_VERSION}" STREQUAL "" AND OPENSSL_VERSION VERSION_LESS _QB_OPENSSL_MINIMUM)
        string(APPEND _qb_openssl_old "FindOpenSSL reports OpenSSL ${OPENSSL_VERSION}")
    endif()
    if(NOT "${_qb_openssl_said}" STREQUAL "" AND _qb_openssl_said VERSION_LESS _QB_OPENSSL_MINIMUM)
        if(NOT "${_qb_openssl_old}" STREQUAL "")
            string(APPEND _qb_openssl_old ", and ")
        endif()
        string(APPEND _qb_openssl_old "${OPENSSL_INCLUDE_DIR}/openssl/opensslv.h says ${_qb_openssl_said}")
    endif()
    if(_qb_openssl_libressl) # whatever its numbers say: LibreSSL's API is OpenSSL 1.1's
        if(NOT "${_qb_openssl_old}" STREQUAL "")
            string(APPEND _qb_openssl_old ", and ")
        endif()
        string(APPEND _qb_openssl_old
               "the header is LibreSSL${_qb_openssl_libressl_version}'s, whose API is OpenSSL 1.1's")
    endif()
    if(NOT "${_qb_openssl_shlib}" STREQUAL "")
        set(_qb_openssl_headers_major "${_qb_openssl_shlib}")
    endif()
    if(WIN32) # nothing is read on Windows
    elseif(NOT CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux)$")
        string(CONCAT _qb_openssl_not_compared
               "OpenSSL majors not compared on ${CMAKE_SYSTEM_NAME}: a library's file name need not carry its "
               "release's major there")
        qb_status_message("${_qb_openssl_not_compared}")
    elseif(_qb_openssl_libressl)
        qb_status_message("OpenSSL majors not compared: LibreSSL numbers its libssl and libcrypto apart")
    else()
        set(_qb_openssl_compared TRUE)
        _ngtcp2_linked_openssl("${OPENSSL_SSL_LIBRARY}" _qb_openssl_ssl_read _qb_openssl_unused _qb_openssl_unused
                               _qb_openssl_unused)
        _ngtcp2_linked_openssl("${OPENSSL_CRYPTO_LIBRARY}" _qb_openssl_unused _qb_openssl_unused _qb_openssl_crypto_read
                               _qb_openssl_unused)
        foreach(_qb_openssl_library IN ITEMS "${OPENSSL_SSL_LIBRARY}" "${OPENSSL_CRYPTO_LIBRARY}")
            if(IS_ABSOLUTE "${_qb_openssl_library}" AND EXISTS "${_qb_openssl_library}")
                _ngtcp2_loaded_file("${_qb_openssl_library}" _qb_openssl_loaded)
                file(REAL_PATH "${_qb_openssl_loaded}" _qb_openssl_loaded_real)
                list(APPEND _qb_openssl_check_inputs "${_qb_openssl_loaded}" "${_qb_openssl_loaded_real}")
            endif()
        endforeach()
        if(_qb_openssl_check_inputs)
            list(REMOVE_DUPLICATES _qb_openssl_check_inputs)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_qb_openssl_check_inputs})
        endif()
    endif()
    set(_qb_openssl_majors "")
    foreach(_qb_openssl_major IN ITEMS "${_qb_openssl_headers_major}" "${_qb_openssl_ssl_read}"
                                       "${_qb_openssl_crypto_read}")
        if(NOT "${_qb_openssl_major}" STREQUAL "")
            list(APPEND _qb_openssl_majors "${_qb_openssl_major}")
        endif()
    endforeach()
    if(_qb_openssl_majors)
        list(REMOVE_DUPLICATES _qb_openssl_majors)
    endif()
    list(LENGTH _qb_openssl_majors _qb_openssl_count)
    if(_qb_openssl_count GREATER 1)
        set(_qb_openssl_headers_said "the headers of OpenSSL ${OPENSSL_VERSION}")
        if("${OPENSSL_VERSION}" STREQUAL "")
            set(_qb_openssl_headers_said "OpenSSL headers whose version FindOpenSSL could not read")
        endif()
        if(NOT "${_qb_openssl_headers_major}" STREQUAL "")
            string(APPEND _qb_openssl_headers_said ", for libraries of major ${_qb_openssl_headers_major}")
        endif()
        _qb_openssl_library_said(OPENSSL_SSL_LIBRARY ssl "${_qb_openssl_ssl_read}" _qb_openssl_ssl_said)
        _qb_openssl_library_said(OPENSSL_CRYPTO_LIBRARY crypto "${_qb_openssl_crypto_read}" _qb_openssl_crypto_said)
        if(NOT "${_qb_openssl_old}" STREQUAL "")
            _qb_openssl_refused() # refused for its age: as the one-major refusal below
            string(CONCAT _qb_openssl_split
                   "qb needs OpenSSL ${_QB_OPENSSL_MINIMUM} or later (${_qb_openssl_old}): OPENSSL_INCLUDE_DIR "
                   "(${OPENSSL_INCLUDE_DIR}) "
                   "holds ${_qb_openssl_headers_said}; ${_qb_openssl_ssl_said}; and ${_qb_openssl_crypto_said}. A "
                   "release that old may number its libraries apart from itself (RHEL 7 names 1.0.2k's libssl.so.10), "
                   "so these majors are no sign of a cache cleared in part. Point OPENSSL_ROOT_DIR at an OpenSSL "
                   "${_QB_OPENSSL_MINIMUM} or later with this one's three entries removed:\n  cmake -U "
                   "OPENSSL_INCLUDE_DIR -U OPENSSL_SSL_LIBRARY -U OPENSSL_CRYPTO_LIBRARY -DOPENSSL_ROOT_DIR=<it> "
                   "<build directory>\nor configure without TLS (-DQB_WITH_SSL=OFF)")
        else()
            string(CONCAT _qb_openssl_split
                   "qb's OpenSSL is not one major: OPENSSL_INCLUDE_DIR (${OPENSSL_INCLUDE_DIR}) holds "
                   "${_qb_openssl_headers_said}; ${_qb_openssl_ssl_said}; and ${_qb_openssl_crypto_said}. A program "
                   "built on them loads two OpenSSL majors -- measured, qb's TLS crashed on that -- or fails to link "
                   "(Huly QB-1190). FindOpenSSL caches the three apart: one removed from the cache, with "
                   "OPENSSL_ROOT_DIR pointed at another OpenSSL, is found there while the other two are kept. Remove "
                   "all three -- cmake -U OPENSSL_INCLUDE_DIR -U OPENSSL_SSL_LIBRARY -U OPENSSL_CRYPTO_LIBRARY "
                   "[-DOPENSSL_ROOT_DIR=<one OpenSSL>] <build directory> -- or configure with --fresh")
        endif()
        qb_error_message("${_qb_openssl_split}")
    elseif(NOT "${_qb_openssl_old}" STREQUAL "") # one major, older than qb's minimum: the compile would fail
        if(WIN32) # FindOpenSSL caches the libraries under other names there: -U OPENSSL_SSL_LIBRARY clears nothing
            string(CONCAT _qb_openssl_old_remedy
                   "Point OPENSSL_ROOT_DIR at an OpenSSL ${_QB_OPENSSL_MINIMUM} or later with this one's entries "
                   "removed:\n  cmake -U OPENSSL_INCLUDE_DIR -U \"LIB_EAY*\" -U \"SSL_EAY*\" "
                   "-DOPENSSL_ROOT_DIR=<it> <build directory>\nFindOpenSSL caches the libraries here as LIB_EAY and "
                   "SSL_EAY, or MSVC's LIB_EAY_DEBUG/_RELEASE and SSL_EAY_DEBUG/_RELEASE, which removing "
                   "OPENSSL_SSL_LIBRARY does not reach. Or configure without TLS (-DQB_WITH_SSL=OFF)")
        else()
            string(CONCAT _qb_openssl_old_remedy
                   "Point OPENSSL_ROOT_DIR at an OpenSSL ${_QB_OPENSSL_MINIMUM} or later with this one's three entries "
                   "removed:\n  cmake -U OPENSSL_INCLUDE_DIR -U OPENSSL_SSL_LIBRARY -U OPENSSL_CRYPTO_LIBRARY "
                   "-DOPENSSL_ROOT_DIR=<it> <build directory>\nor configure without TLS (-DQB_WITH_SSL=OFF)")
        endif()
        string(CONCAT _qb_openssl_old_said
               "qb needs OpenSSL ${_QB_OPENSSL_MINIMUM} or later, and the one found is older: ${_qb_openssl_old} "
               "(OPENSSL_INCLUDE_DIR ${OPENSSL_INCLUDE_DIR}, OPENSSL_SSL_LIBRARY ${OPENSSL_SSL_LIBRARY}, "
               "OPENSSL_CRYPTO_LIBRARY ${OPENSSL_CRYPTO_LIBRARY}). qb calls OpenSSL ${_QB_OPENSSL_MINIMUM}'s EVP_MAC "
               "API, which its compile would not find (Huly QB-1213). ${_qb_openssl_old_remedy}")
        _qb_openssl_refused()
        qb_error_message("${_qb_openssl_old_said}")
    endif()
endmacro()

# _qb_openssl_makes_certificate(<command> <out_var>) -- TRUE in <out_var> when <command> makes a self-signed
# certificate here: an RSA key and a `req -x509`, the core of the test certificates' generator (which adds a
# subjectAltName where the command's version allows one). Answering `version` proves less: an OpenSSL without its
# openssl.cnf answers it, then fails `req`, and a target's binary does not run here at all.
function(_qb_openssl_makes_certificate command out_var)
    set(_dir "${CMAKE_BINARY_DIR}/CMakeFiles/qb-openssl-command")
    file(REMOVE_RECURSE "${_dir}")
    file(MAKE_DIRECTORY "${_dir}")
    execute_process(COMMAND "${command}" req -x509 -newkey rsa:2048 -keyout "${_dir}/key.pem" -out "${_dir}/cert.pem"
                            -days 1 -nodes -subj "/CN=localhost"
                    RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET TIMEOUT 60)
    file(REMOVE_RECURSE "${_dir}")
    set(_makes FALSE)
    if("${_rc}" STREQUAL "0")
        set(_makes TRUE)
    endif()
    set(${out_var} ${_makes} PARENT_SCOPE)
endfunction()

# _qb_openssl_command(<out_var> <named_var>) -- the openssl command that makes qb's test certificates, into <out_var>.
# An OPENSSL_EXECUTABLE already set is taken as given, as find_program(OPENSSL_EXECUTABLE) takes it, <named_var> then
# TRUE: named by hand (-DOPENSSL_EXECUTABLE=..., as qb's CI lanes pass it), by a parent project's or a toolchain's
# variable, or found by someone's find_program() -- who set a cache entry cannot be told, since find_program() gives the
# one it keeps its own help string, whoever named it; an empty value makes no certificates, and NOTFOUND or
# <name>-NOTFOUND is no value, as for find_program(). An entry with find_program()'s help string is said once: one an
# older qb configure left holds that configure's search (CMAKE_PREFIX_PATH's and CMAKE_PROGRAM_PATH's before PATH's).
# Else the first of these that makes a certificate here: the one in the bin directory beside the found OpenSSL's include
# directory -- not when cross-compiling, where that one is the target's -- the default search's (not re-rooted into the
# target's root when cross-compiling, whatever CMAKE_FIND_ROOT_PATH_MODE_PROGRAM says), then PATH's. The default search
# takes CMAKE_PREFIX_PATH's, CMAKE_PROGRAM_PATH's, then PATH's, and one given that directory as a hint still puts those
# two before it, which can hold another installation's (Homebrew links openssl@3's while qb builds against openssl@4;
# macOS's /usr/bin/openssl is LibreSSL) or, cross-compiling, the target's, which is taken only if it makes a certificate
# here (Huly QB-1175). Searched at every configure, so that it follows qb onto another OpenSSL; empty when none makes a
# certificate. qb's choice is kept as the cache entry, under _QB_OPENSSL_COMMAND_HELP, where there is none or qb's own:
# a find_program(OPENSSL_EXECUTABLE) run after qb in the same build takes it, as it took the entry qb's own
# find_program() left -- an empty one too, which find_program() keeps, where a removed or NOTFOUND one would have it
# search -- and the next configure chooses again. The entry is qb's own while it holds the value qb wrote
# (_QB_OPENSSL_COMMAND_CHOSEN): edited in place (ccmake, cmake-gui and an edited CMakeCache.txt keep the help string),
# it is a command named.
set(_QB_OPENSSL_COMMAND_HELP "The openssl command qb chose for its test certificates; set it to name one")
function(_qb_openssl_command out_var named_var)
    set(${named_var} FALSE PARENT_SCOPE)
    set(_mine FALSE) # the cache entry is qb's own last choice, as qb wrote it
    set(_help "")
    if(DEFINED CACHE{OPENSSL_EXECUTABLE})
        get_property(_help CACHE OPENSSL_EXECUTABLE PROPERTY HELPSTRING)
        if(_help STREQUAL _QB_OPENSSL_COMMAND_HELP AND DEFINED CACHE{_QB_OPENSSL_COMMAND_CHOSEN}
           AND "$CACHE{OPENSSL_EXECUTABLE}" STREQUAL "$CACHE{_QB_OPENSSL_COMMAND_CHOSEN}")
            set(_mine TRUE)
        endif()
    endif()
    if(DEFINED OPENSSL_EXECUTABLE AND NOT "${OPENSSL_EXECUTABLE}" MATCHES "(^|-)NOTFOUND$"
       AND NOT ("${OPENSSL_EXECUTABLE}" STREQUAL "$CACHE{OPENSSL_EXECUTABLE}" AND _mine))
        if("${OPENSSL_EXECUTABLE}" STREQUAL "$CACHE{OPENSSL_EXECUTABLE}" AND _help STREQUAL "Path to a program."
           AND NOT "${OPENSSL_EXECUTABLE}" STREQUAL "$CACHE{_QB_OPENSSL_SEARCH_SAID}")
            string(CONCAT _said "OPENSSL_EXECUTABLE (${OPENSSL_EXECUTABLE}) is a find_program() entry -- a parent "
                                "project's search, or an older qb configure's -- taken as given, as find_program() "
                                "takes it; one an older qb left, -U OPENSSL_EXECUTABLE lets qb take the found "
                                "OpenSSL's command (Huly QB-1175)")
            qb_status_message("${_said}") # one argument: several come back joined by ";"
            set(_QB_OPENSSL_SEARCH_SAID "${OPENSSL_EXECUTABLE}" CACHE INTERNAL "")
        endif()
        set(${out_var} "${OPENSSL_EXECUTABLE}" PARENT_SCOPE)
        set(${named_var} TRUE PARENT_SCOPE)
        return()
    endif()
    set(_candidates "")
    if(IS_ABSOLUTE "${OPENSSL_INCLUDE_DIR}" AND NOT CMAKE_CROSSCOMPILING)
        get_filename_component(_bin "${OPENSSL_INCLUDE_DIR}/../bin" ABSOLUTE)
        find_program(_qb_openssl_beside openssl HINTS "${_bin}" NO_DEFAULT_PATH NO_CACHE)
        list(APPEND _candidates "${_qb_openssl_beside}")
    endif()
    set(_where "")
    if(CMAKE_CROSSCOMPILING)
        set(_where NO_CMAKE_FIND_ROOT_PATH) # not re-rooted into the target's root
    endif()
    find_program(_qb_openssl_default openssl ${_where} NO_CACHE)
    find_program(_qb_openssl_path openssl NO_CMAKE_PATH NO_CMAKE_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH
                 NO_CMAKE_FIND_ROOT_PATH NO_CACHE) # PATH's alone, of this host
    list(APPEND _candidates "${_qb_openssl_default}" "${_qb_openssl_path}")
    set(_command "")
    foreach(_candidate IN LISTS _candidates)
        if(IS_ABSOLUTE "${_candidate}")
            _qb_openssl_makes_certificate("${_candidate}" _makes)
            if(_makes)
                set(_command "${_candidate}")
                break()
            endif()
        endif()
    endforeach()
    if(NOT DEFINED CACHE{OPENSSL_EXECUTABLE} OR _mine) # never over another's entry, a NOTFOUND one included
        set(OPENSSL_EXECUTABLE "${_command}" CACHE FILEPATH "${_QB_OPENSSL_COMMAND_HELP}" FORCE)
        set(_QB_OPENSSL_COMMAND_CHOSEN "${_command}" CACHE INTERNAL "")
    endif()
    set(${out_var} "${_command}" PARENT_SCOPE)
endfunction()

# One side's OpenSSL, for a message, into <out_var>: "OpenSSL <major> (<path>)" when its libssl and libcrypto are one
# major, else the libssl and the libcrypto each with its own.
function(_qb_quic_openssl_side ssl_major ssl_path crypto_major crypto_path out_var)
    if("${ssl_major}" STREQUAL "" AND "${crypto_major}" STREQUAL "")
        set(_side "an OpenSSL no tool could read")
    elseif("${crypto_major}" STREQUAL "" OR "${crypto_major}" STREQUAL "${ssl_major}")
        set(_side "OpenSSL ${ssl_major}")
        if(NOT "${ssl_path}" STREQUAL "")
            string(APPEND _side " (${ssl_path})")
        endif()
    elseif("${ssl_major}" STREQUAL "")
        set(_side "OpenSSL ${crypto_major}")
        if(NOT "${crypto_path}" STREQUAL "")
            string(APPEND _side " (${crypto_path})")
        endif()
    else()
        set(_side "the libssl of OpenSSL ${ssl_major}")
        if(NOT "${ssl_path}" STREQUAL "")
            string(APPEND _side " (${ssl_path})")
        endif()
        string(APPEND _side " with the libcrypto of OpenSSL ${crypto_major}")
        if(NOT "${crypto_path}" STREQUAL "")
            string(APPEND _side " (${crypto_path})")
        endif()
    endif()
    set(${out_var} "${_side}" PARENT_SCOPE)
endfunction()

# _qb_decide_quic() -- after find_package(Ngtcp2) in the QUIC block, with SSL found: reads, compares and reports, then
# sets QB_HAS_QUIC and appends the libngtcp2 targets to QB_EXTERNAL_LIBRARIES when QUIC is enabled; stops when a
# libngtcp2 this build directory found is gone and found nowhere else (Ngtcp2_VANISHED). Reads Ngtcp2_FOUND and the
# module's Ngtcp2_OPENSSL_* readings, OPENSSL_SSL_LIBRARY, OPENSSL_CRYPTO_LIBRARY, OPENSSL_VERSION and
# OPENSSL_INCLUDE_DIR, and _qb_quic_required (QB_WITH_QUIC=ON rather than AUTO).
#
# libngtcp2_crypto_ossl calls the OpenSSL it was built against, qb the one it found. Two majors in one process crash at
# the first QUIC handshake (a Homebrew update moved libngtcp2 onto openssl@4 while qb found openssl@3: SSL_set0_rbio of
# libssl.4 on an SSL of libssl.3, Huly QB-1179), so they disable QUIC -- a libcrypto of another major than its libssl
# included (QB-1185: a cache cleared in part leaves qb's so, which _qb_check_openssl() has refused already where it
# compares); two copies of one major -- a static libssl in qb, or two prefixes where Mach-O names them -- are reported
# and kept. qb's own libssl and libcrypto are read the same way (their headers' major when nothing reads them), unless
# a parent's FindNgtcp2 module won the search: only qb's module defines its readings (Ngtcp2_OPENSSL_MAJOR, empty when
# it read nothing), and nothing is compared without them. On Windows the helper is read from the DLL its import library
# names (Huly QB-1184): MSYS2's packages, or an installer's OpenSSL beside vcpkg's, can put libssl-3-x64.dll and
# libssl-4-x64.dll in one process; qb's own side is its headers' major there, the number OpenSSL names its DLLs with
# (MSVC's FindOpenSSL hands optimized/debug lists, which name no one file, and a DLL's imports do not name the DLL
# itself).
#
# Its arms, one rule (Huly QB-1284): libngtcp2 NOT FOUND -- nothing, or found without what qb needs of it -- turns QUIC
# off, said: a status line where QUIC is automatic, a degraded feature where QB_WITH_QUIC=ON asks for it. A libngtcp2
# FOUND AND UNUSABLE -- another OpenSSL major in the process, older than _QB_NGTCP2_FLOOR -- is a degraded feature
# whatever QB_WITH_QUIC says: an error under QB_REQUIRE_FEATURES, which means that a feature this host could have and
# does not get is an error; what automatic forgives is absence, not presence in a state qb cannot use. Each message
# names both ways out (fix the install, or QB_WITH_QUIC=OFF). Found is FindNgtcp2's verdict -- every part qb needs of
# libngtcp2 there -- and only what is found is judged on its age: a libngtcp2 older than the floor AND without a part
# qb needs (its OpenSSL helper, as a rule) is not found, its message naming its age first (_qb_quic_not_found()), so
# QUIC automatic says it and goes on, QB_REQUIRE_FEATURES or not. Incomplete, no libngtcp2 is one qb's QUIC can use, at
# any version: that is the absence automatic forgives, and the floor's error is for an install that is complete and
# too old. The overlap is Ubuntu 24.04's shape (0.12.1, no helper on that image), on which the Linux rows of qb's cmake
# lane configure QUIC automatic with QB_REQUIRE_FEATURES=ON: an error there would stop each of them for a QUIC that
# image cannot have.
#
# The files read become inputs of the configure (CMAKE_CONFIGURE_DEPENDS): `cmake --build` re-runs it when a package
# update rewrites one, removes one, or moves the link that names one (QB-1185), instead of keeping a verdict about
# libraries that are no longer the ones a binary loads -- each library as found, the file it resolves to, on Mach-O the
# install name dyld loads and its file, on Windows the DLL its import library names, and qb's opensslv.h, whose major
# stands in for a library nothing reads -- whoever set them, as _qb_find_openssl() says; libngtcp2's core library and
# headers, only searched for, where its search produced them. Only files that exist: a missing input re-runs every
# build.
set(_QB_NGTCP2_FLOOR 1.16.0) # the oldest libngtcp2 src/qb/io/quic.cpp compiles with (_qb_decide_quic() below)

# _qb_quic_not_found(<out>) -- what a search for libngtcp2 that did not succeed found, said as the first thing to fix
# (Huly QB-1284): headers older than the floor -- installing the missing OpenSSL helper alone would not do --, else
# what of a libngtcp2 found is missing (its OpenSSL helper's library or header, its core library), else "not found".
# Ubuntu 24.04's libngtcp2-dev 0.12.1 ships no OpenSSL helper: its rows read the first. What to install follows what is
# missing: its core library (libngtcp2); its OpenSSL helper, for the helper's library or its own header
# (ngtcp2_crypto_ossl.h); and ngtcp2/ngtcp2_crypto.h, the header every crypto helper includes, named as a file: ngtcp2
# installs it beside whichever helper it builds (its crypto/CMakeLists.txt, under HAVE_CRYPTO), Debian ships it in
# libngtcp2-dev, beside the core library's headers, and not in libngtcp2-crypto-ossl-dev. A module that said not found
# with every part qb reads set -- a parent project's FindNgtcp2, first on CMAKE_MODULE_PATH -- leaves nothing to
# install: the sentence names that module instead.
function(_qb_quic_not_found out)
    set(_nf_missing "")
    foreach(_nf_var IN ITEMS NGTCP2_LIBRARY NGTCP2_CRYPTO_OSSL_LIBRARY NGTCP2_CRYPTO_INCLUDE_DIR NGTCP2_CRYPTO_OSSL_INCLUDE_DIR)
        if(NOT ${_nf_var})
            list(APPEND _nf_missing ${_nf_var})
        endif()
    endforeach()
    list(JOIN _nf_missing ", " _nf_missing)
    _qb_ngtcp2_below_floor("${Ngtcp2_VERSION}" _nf_older)
    if(NOT NGTCP2_INCLUDE_DIR OR "${Ngtcp2_VERSION}" STREQUAL "")
        set(_nf_text "libngtcp2 not found")
    elseif(_nf_older)
        string(CONCAT _nf_text "libngtcp2 ${Ngtcp2_VERSION} (${NGTCP2_INCLUDE_DIR}) is older than ${_QB_NGTCP2_FLOOR}, the "
                               "oldest qb's QUIC compiles with -- install libngtcp2 ${_QB_NGTCP2_FLOOR} or later with its "
                               "OpenSSL helper")
        if(_nf_missing)
            string(APPEND _nf_text " (not found beside it: ${_nf_missing})")
        endif()
    elseif("${_nf_missing}" STREQUAL "")
        string(CONCAT _nf_text "libngtcp2 ${Ngtcp2_VERSION} (${NGTCP2_INCLUDE_DIR}) was reported not found by the "
                               "FindNgtcp2 module that searched for it, every entry qb reads of it set -- point that "
                               "module (a parent project's, first on CMAKE_MODULE_PATH) at a complete libngtcp2")
    else()
        set(_nf_install "")
        if(NOT NGTCP2_LIBRARY)
            list(APPEND _nf_install "its core library (libngtcp2)")
        endif()
        if(NOT NGTCP2_CRYPTO_OSSL_LIBRARY OR NOT NGTCP2_CRYPTO_OSSL_INCLUDE_DIR)
            list(APPEND _nf_install "its OpenSSL helper (libngtcp2_crypto_ossl)")
        endif()
        if(NOT NGTCP2_CRYPTO_INCLUDE_DIR)
            list(APPEND _nf_install "the header its crypto helpers share (ngtcp2/ngtcp2_crypto.h)")
        endif()
        list(POP_BACK _nf_install _nf_last) # "a, b and c"
        list(JOIN _nf_install ", " _nf_install)
        if(NOT "${_nf_install}" STREQUAL "")
            string(APPEND _nf_install " and ")
        endif()
        string(CONCAT _nf_text "libngtcp2 ${Ngtcp2_VERSION} (${NGTCP2_INCLUDE_DIR}) was found without ${_nf_missing} -- "
                               "install ${_nf_install}${_nf_last}")
    endif()
    set(${out} "${_nf_text}" PARENT_SCOPE)
endfunction()
macro(_qb_decide_quic)
    set(_qb_quic_conflict "")
    set(_qb_quic_inputs "")
    _qb_ngtcp2_below_floor("${Ngtcp2_VERSION}" _qb_quic_below_floor)
    if(Ngtcp2_FOUND AND DEFINED Ngtcp2_OPENSSL_MAJOR)
        set(_qb_quic_compared TRUE)
        _ngtcp2_linked_openssl("${OPENSSL_SSL_LIBRARY}" _qb_ssl_major _qb_ssl_path _qb_ssl_crypto_major
                               _qb_ssl_crypto_path)
        _ngtcp2_linked_openssl("${OPENSSL_CRYPTO_LIBRARY}" _qb_crypto_ssl_major _qb_crypto_ssl_path _qb_crypto_major
                               _qb_crypto_path)
        set(_qb_headers_major "${_qb_openssl_headers_major}") # the check's: the number they name libraries with
        if("${_qb_ssl_major}" STREQUAL "")
            set(_qb_ssl_major "${_qb_headers_major}")
        endif()
        if("${_qb_crypto_major}" STREQUAL "")
            set(_qb_crypto_major "${_qb_headers_major}")
        endif()
        set(_qb_ssl_static FALSE)
        if(NOT WIN32 AND "${OPENSSL_SSL_LIBRARY}" MATCHES "\\.a$")
            set(_qb_ssl_static TRUE)
        endif()
        _ngtcp2_openssl_conflict("${Ngtcp2_OPENSSL_MAJOR}" "${Ngtcp2_OPENSSL_LIBRARY}"
                                 "${Ngtcp2_OPENSSL_CRYPTO_MAJOR}" "${Ngtcp2_OPENSSL_CRYPTO_LIBRARY}"
                                 "${_qb_ssl_major}" "${_qb_ssl_path}" "${_qb_crypto_major}" "${_qb_crypto_path}"
                                 "${_qb_ssl_static}" _qb_quic_conflict)
        foreach(_qb_quic_read IN ITEMS "${NGTCP2_CRYPTO_OSSL_LIBRARY}" "${OPENSSL_SSL_LIBRARY}"
                                       "${OPENSSL_CRYPTO_LIBRARY}")
            if(IS_ABSOLUTE "${_qb_quic_read}" AND EXISTS "${_qb_quic_read}")
                _ngtcp2_loaded_file("${_qb_quic_read}" _qb_quic_loaded)
                file(REAL_PATH "${_qb_quic_read}" _qb_quic_read_real)
                file(REAL_PATH "${_qb_quic_loaded}" _qb_quic_loaded_real)
                list(APPEND _qb_quic_inputs "${_qb_quic_read}" "${_qb_quic_read_real}" "${_qb_quic_loaded}"
                     "${_qb_quic_loaded_real}")
            endif()
        endforeach()
        set(_qb_quic_read "${OPENSSL_INCLUDE_DIR}/openssl/opensslv.h")
        if(IS_ABSOLUTE "${OPENSSL_INCLUDE_DIR}" AND EXISTS "${_qb_quic_read}")
            file(REAL_PATH "${_qb_quic_read}" _qb_quic_read_real)
            list(APPEND _qb_quic_inputs "${_qb_quic_read}" "${_qb_quic_read_real}")
        endif()
        # libngtcp2's core library and headers, where its search produced them: their removal re-runs the configure
        # too, which searches them again (Huly QB-1192). qb's own _qb_held_file(): a parent's FindNgtcp2 may have won
        # the search, and FindNgtcp2.cmake's functions-only include defines no _ngtcp2_held_file().
        foreach(_qb_quic_spec IN ITEMS "NGTCP2_LIBRARY|" "NGTCP2_INCLUDE_DIR|/ngtcp2/ngtcp2.h"
                                       "NGTCP2_CRYPTO_INCLUDE_DIR|/ngtcp2/ngtcp2_crypto.h"
                                       "NGTCP2_CRYPTO_OSSL_INCLUDE_DIR|/ngtcp2/ngtcp2_crypto_ossl.h")
            string(REPLACE "|" ";" _qb_quic_spec "${_qb_quic_spec}")
            list(GET _qb_quic_spec 0 _qb_quic_entry)
            list(GET _qb_quic_spec 1 _qb_quic_probe)
            _qb_held_file("$CACHE{${_qb_quic_entry}}" "${_qb_quic_probe}" _qb_quic_read)
            if("$CACHE{${_qb_quic_entry}}" STREQUAL "$CACHE{_NGTCP2_FOUND_${_qb_quic_entry}}"
               AND IS_ABSOLUTE "${_qb_quic_read}" AND EXISTS "${_qb_quic_read}" AND NOT IS_DIRECTORY "${_qb_quic_read}")
                list(APPEND _qb_quic_inputs "${_qb_quic_read}")
            endif()
        endforeach()
        if(_qb_quic_inputs)
            list(REMOVE_DUPLICATES _qb_quic_inputs)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_qb_quic_inputs})
        endif()
    endif()
    if(_qb_quic_conflict)
        set(_qb_quic_remedy "the OpenSSL libngtcp2 uses")
        if("${Ngtcp2_OPENSSL_MAJOR}${Ngtcp2_OPENSSL_CRYPTO_MAJOR}" STREQUAL "")
            set(_qb_quic_remedy "one OpenSSL") # libngtcp2's was not read: qb's own libssl and libcrypto disagree
        endif()
        if("${Ngtcp2_OPENSSL_LIBRARY}" MATCHES "^(/.+)/lib/[^/]+$")
            string(APPEND _qb_quic_remedy " (-DOPENSSL_ROOT_DIR=${CMAKE_MATCH_1})")
        endif()
        _qb_quic_openssl_side("${Ngtcp2_OPENSSL_MAJOR}" "${Ngtcp2_OPENSSL_LIBRARY}" "${Ngtcp2_OPENSSL_CRYPTO_MAJOR}"
                              "${Ngtcp2_OPENSSL_CRYPTO_LIBRARY}" _qb_ngtcp2_ssl)
        # qb's libraries as FindOpenSSL gives them: MSVC's optimized/debug lists said as their files
        foreach(_qb_quic_name IN ITEMS SSL CRYPTO)
            set(_qb_quic_shown "${OPENSSL_${_qb_quic_name}_LIBRARY}")
            list(FILTER _qb_quic_shown EXCLUDE REGEX "^(optimized|debug|general)$")
            list(JOIN _qb_quic_shown ", " _qb_quic_${_qb_quic_name}_shown)
        endforeach()
        _qb_quic_openssl_side("${_qb_ssl_major}" "${_qb_quic_SSL_shown}" "${_qb_crypto_major}"
                              "${_qb_quic_CRYPTO_shown}" _qb_own_ssl)
        if(_qb_ssl_static)
            string(APPEND _qb_own_ssl " statically")
            string(APPEND _qb_quic_remedy ", shared (OPENSSL_USE_STATIC_LIBS off),")
        endif()
        set(_qb_quic_helper "${NGTCP2_CRYPTO_OSSL_LIBRARY}")
        _ngtcp2_loaded_file("${NGTCP2_CRYPTO_OSSL_LIBRARY}" _qb_quic_loaded)
        if(WIN32 AND NOT "${_qb_quic_loaded}" STREQUAL "${NGTCP2_CRYPTO_OSSL_LIBRARY}")
            string(APPEND _qb_quic_helper ", whose DLL ${_qb_quic_loaded} was read") # Huly QB-1184
        endif()
        string(CONCAT _qb_quic_pair
               "libngtcp2 (${_qb_quic_helper}) links ${_qb_ngtcp2_ssl} and qb links ${_qb_own_ssl} "
               "(headers ${OPENSSL_VERSION} in ${OPENSSL_INCLUDE_DIR})")
        string(CONCAT _qb_quic_cached "OPENSSL_INCLUDE_DIR, OPENSSL_SSL_LIBRARY and OPENSSL_CRYPTO_LIBRARY cached: "
                                      "remove all three")
        if(WIN32) # FindOpenSSL caches the libraries there as LIB_EAY and SSL_EAY (MSVC: _DEBUG and _RELEASE)
            string(CONCAT _qb_quic_cached "OPENSSL_INCLUDE_DIR cached, and the libraries as LIB_EAY* and SSL_EAY*: "
                                          "remove them (cmake -U OPENSSL_INCLUDE_DIR -U \"LIB_EAY*\" -U \"SSL_EAY*\")")
        endif()
        string(CONCAT _qb_quic_fix
               "qb against ${_qb_quic_remedy} in a new build directory (an existing one keeps ${_qb_quic_cached}, or "
               "configure with --fresh)")
    endif()
    if(_qb_quic_conflict STREQUAL "COPIES")
        string(CONCAT _qb_quic_copies
               "${_qb_quic_pair}: two copies of OpenSSL ${_qb_ssl_major} in one process. QUIC stays enabled -- one "
               "release in two copies was measured to work, on macOS -- but OpenSSL's ABI promise covers its "
               "public API, not an object one copy hands the other: to load one, build ${_qb_quic_fix}")
        qb_warning_message("${_qb_quic_copies}")
    endif()
    if(_qb_quic_conflict STREQUAL "MAJORS")
        string(CONCAT _qb_quic_majors
               "${_qb_quic_pair}: two OpenSSL majors in one process crash at the first QUIC handshake - QUIC "
               "support disabled. Build ${_qb_quic_fix}, or set QB_WITH_QUIC=OFF")
        qb_feature_degraded("${_qb_quic_majors}")
        set(QB_HAS_QUIC FALSE)
        set(_QB_HAD_QUIC FALSE CACHE INTERNAL "")
    elseif(Ngtcp2_FOUND AND NOT "${Ngtcp2_VERSION}" STREQUAL "" AND _qb_quic_below_floor)
        # Found but too old for quic.cpp: refused here, in words, not by a struct member missing deep in a build (Huly
        # QB-1284). The floor is the newest `version-added` of every ngtcp2 name quic.cpp compiles outside its
        # version-tested arms -- ngtcp2_conn_info's pkt_lost, 1.16.0 --; the install-consume row on Ubuntu 26.04's
        # libngtcp2 1.16.0 holds it.
        string(CONCAT _qb_quic_old
               "libngtcp2 ${Ngtcp2_VERSION} (${NGTCP2_INCLUDE_DIR}) is older than ${_QB_NGTCP2_FLOOR}, the oldest qb's QUIC "
               "compiles with - QUIC support disabled. Install libngtcp2 ${_QB_NGTCP2_FLOOR} or later, or set "
               "QB_WITH_QUIC=OFF")
        qb_feature_degraded("${_qb_quic_old}")
        set(QB_HAS_QUIC FALSE)
        set(_QB_HAD_QUIC FALSE CACHE INTERNAL "")
    elseif(Ngtcp2_FOUND)
        # Its version said when all is well -- the one the floor above was read against, its headers' (ngtcp2/version.h)
        # or pkg-config's --, so that a configure log names what QUIC is built on (Huly QB-1284). A libngtcp2 that tells
        # none is said so: the floor was not read against it.
        if("${Ngtcp2_VERSION}" STREQUAL "")
            qb_status_message("Found libngtcp2 QUIC transport stack (its version is told by no ngtcp2/version.h under ${NGTCP2_INCLUDE_DIR} and by no pkg-config: the ${_QB_NGTCP2_FLOOR} floor is not checked)")
        else()
            qb_status_message("Found libngtcp2 QUIC transport stack: ${Ngtcp2_VERSION} (${NGTCP2_INCLUDE_DIR})")
        endif()
        list(APPEND QB_EXTERNAL_LIBRARIES
            Ngtcp2::ngtcp2
            Ngtcp2::crypto_ossl
        )
        set(QB_HAS_QUIC TRUE)
        set(_QB_HAD_QUIC TRUE CACHE INTERNAL "")
    elseif(Ngtcp2_VANISHED AND (NOT DEFINED CACHE{_QB_HAD_QUIC} OR "$CACHE{_QB_HAD_QUIC}"))
        # Gone from a build whose QUIC linked it (Huly QB-1192): one QUIC was off for -- two OpenSSL majors -- loses
        # nothing, and stops nothing. A build directory QB-1185's code configured recorded no _QB_HAD_QUIC: it stops.
        string(REPLACE ";" ", " _qb_quic_gone "${Ngtcp2_VANISHED}")
        string(CONCAT _qb_quic_gone
               "the libngtcp2 this build directory found is gone and was found nowhere else -- ${_qb_quic_gone}: "
               "install it, point CMAKE_PREFIX_PATH at one, or configure with -DQB_WITH_QUIC=OFF")
        qb_error_message("${_qb_quic_gone}")
    elseif(_qb_quic_required)
        _qb_quic_not_found(_qb_quic_missing)
        qb_feature_degraded("${_qb_quic_missing} - QUIC support disabled")
        set(QB_HAS_QUIC FALSE)
        set(_QB_HAD_QUIC FALSE CACHE INTERNAL "")
    else()
        _qb_quic_not_found(_qb_quic_missing)
        qb_status_message("${_qb_quic_missing} - QUIC transport auto-disabled")
        set(QB_HAS_QUIC FALSE)
        set(_QB_HAD_QUIC FALSE CACHE INTERNAL "")
    endif()
endmacro()

# _qb_openssl_carries_version() -- called by _qb_check_openssl(): an OpenSSL whose opensslv.h exists and carries no
# version, FindOpenSSL reporting none either, is refused at the configure (Huly QB-1262). BoringSSL keeps its version in
# base.h, its opensslv.h a stand-in that includes crypto.h: it configured with SSL on and failed at the compile -- no
# EVP_MAC_fetch(), OpenSSL 3.0's API, in its evp.h (QB-1213's class). A version is any of OPENSSL_VERSION_NUMBER,
# OPENSSL_VERSION_STR and OPENSSL_VERSION_MAJOR defined in opensslv.h or in a file it includes with a relative quoted
# #include, two levels deep: Node's installed opensslv.h includes ./openssl_opensslv_asm.h (or _no-asm.h), which
# includes the ./archs/<target>/.../opensslv.h that carries it (nodejs/node main, read 2026-11-06). Comments are not
# read. A version found in an included file is held to the same minimum as opensslv.h's own (_qb_check_openssl() reads
# only that file), and BoringSSL's or AWS-LC's marker (OPENSSL_IS_BORINGSSL, OPENSSL_IS_AWSLC) in a file read refuses
# whatever version it says. Refused only when every file of that chain was read: one that cannot be read, an include
# naming a file not there, an absolute one, or one deeper than two levels decides nothing -- the configure goes on, as
# before, and a warning names the file. An angle include (BoringSSL's crypto.h includes <openssl/base.h>; a wrapper
# may include its version file so) is the compiler's to find, not followed: a refusal names it. LibreSSL's
# marker (LIBRESSL_VERSION_NUMBER) names it: refused by QB-1213's check instead. AWS-LC's opensslv.h keeps a copy of
# base.h's OPENSSL_VERSION_NUMBER under #if 0, which FindOpenSSL and QB-1213's reading take as 1.1: refused for its age.
# Refused, "had" is left as it was (_qb_openssl_refused()), as QB-1213's refusal leaves it.
macro(_qb_openssl_carries_version)
    if("${OPENSSL_VERSION}" STREQUAL "" AND NOT _qb_openssl_libressl)
        file(GLOB _qb_openssl_opensslv "${OPENSSL_INCLUDE_DIR}/openssl/opensslv.h") # readable or not: EXISTS is not
        if(_qb_openssl_opensslv OR EXISTS "${OPENSSL_INCLUDE_DIR}/openssl/opensslv.h") # GLOB misses one in a [ ] dir
            _qb_openssl_carries_version_read()
        endif()
    endif()
endmacro()
macro(_qb_openssl_carries_version_read)
    set(_qb_openssl_v_top "${OPENSSL_INCLUDE_DIR}/openssl/opensslv.h")
    _qb_openssl_read_version("${_qb_openssl_v_top}" 0 _qb_openssl_v_found _qb_openssl_v_said _qb_openssl_v_marker
                             _qb_openssl_v_unread _qb_openssl_v_read _qb_openssl_v_angles)
    set(_qb_openssl_v_refusal "")
    if(NOT "${_qb_openssl_v_marker}" STREQUAL "")
        string(APPEND _qb_openssl_v_refusal "qb needs OpenSSL ${_QB_OPENSSL_MINIMUM} or later, and the one found "
               "is not OpenSSL: ${_qb_openssl_v_marker}, read from ${_qb_openssl_v_top}. ")
    elseif(NOT "${_qb_openssl_v_found}" STREQUAL "")
        if(NOT "${_qb_openssl_v_said}" STREQUAL "" AND _qb_openssl_v_said VERSION_LESS _QB_OPENSSL_MINIMUM)
            string(APPEND _qb_openssl_v_refusal "qb needs OpenSSL ${_QB_OPENSSL_MINIMUM} or later, and the one found "
                   "is older: ${_qb_openssl_v_found} says ${_qb_openssl_v_said}, read from ${_qb_openssl_v_top}. ")
        endif() # else an OpenSSL that says its version: read by the checks that follow
    elseif(NOT "${_qb_openssl_v_unread}" STREQUAL "")
        list(JOIN _qb_openssl_v_unread "; " _qb_openssl_v_unread_said)
        string(CONCAT _qb_openssl_v_unread_said
               "Whether this OpenSSL carries a version was not read: ${_qb_openssl_v_unread_said} (Huly QB-1262). "
               "qb needs OpenSSL ${_QB_OPENSSL_MINIMUM} or later; one that carries none, as BoringSSL's opensslv.h "
               "does, fails at the compile, on OpenSSL ${_QB_OPENSSL_MINIMUM}'s EVP_MAC API.")
        qb_warning_message("${_qb_openssl_v_unread_said}")
    else()
        string(APPEND _qb_openssl_v_refusal "qb needs OpenSSL ${_QB_OPENSSL_MINIMUM} or later, and the one found "
               "carries no version: ${_qb_openssl_v_top} defines none of OPENSSL_VERSION_NUMBER, OPENSSL_VERSION_STR "
               "and OPENSSL_VERSION_MAJOR")
        list(REMOVE_AT _qb_openssl_v_read 0) # opensslv.h itself
        if(_qb_openssl_v_read)
            list(JOIN _qb_openssl_v_read ", " _qb_openssl_v_included)
            string(APPEND _qb_openssl_v_refusal ", nor does what it includes (${_qb_openssl_v_included})")
        endif()
        if(_qb_openssl_v_angles)
            list(JOIN _qb_openssl_v_angles ", " _qb_openssl_v_angled)
            string(APPEND _qb_openssl_v_refusal " -- its angle includes, the compiler's to find, not followed: "
                   "${_qb_openssl_v_angled}")
        endif()
        string(APPEND _qb_openssl_v_refusal ", and FindOpenSSL reports none. BoringSSL keeps its in base.h and is not "
               "supported, nor is AWS-LC: qb calls OpenSSL ${_QB_OPENSSL_MINIMUM}'s EVP_MAC API, which neither has. ")
    endif()
    if(NOT "${_qb_openssl_v_refusal}" STREQUAL "")
        _qb_openssl_minimum_remedy(_qb_openssl_v_remedy)
        string(APPEND _qb_openssl_v_refusal "(OPENSSL_INCLUDE_DIR ${OPENSSL_INCLUDE_DIR}, OPENSSL_SSL_LIBRARY "
               "${OPENSSL_SSL_LIBRARY}, OPENSSL_CRYPTO_LIBRARY ${OPENSSL_CRYPTO_LIBRARY}; Huly QB-1262.) "
               "${_qb_openssl_v_remedy}")
        _qb_openssl_refused()
        qb_error_message("${_qb_openssl_v_refusal}")
    endif()
endmacro()
# _qb_openssl_read_version(<file> <depth> <found_var> <said_var> <marker_var> <unread_var> <read_var> <angles_var>): the
# file, <file> or one it includes with a relative quoted #include down to depth 2, that defines a version (<found_var>,
# empty when none does) and, when it is not <file> itself, that version as MAJOR.MINOR (<said_var>, empty when unread:
# OpenSSL 3's OPENSSL_VERSION_NUMBER is an expression); BoringSSL's or AWS-LC's marker in a file read, said
# (<marker_var>); the files read (<read_var>), those not read, each said (<unread_var>), and the angle includes seen
# (<angles_var>). A file is read through `cmake -E cat`: file(STRINGS) stops the configure on one that cannot be read,
# and if(EXISTS) is false for it (CMake 4.4 measured): file(GLOB) tells a file there. /* */ comments are removed first;
# a // one hides no directive: only a line whose first character, blanks aside, is # is read.
function(_qb_openssl_read_version file depth found_var said_var marker_var unread_var read_var angles_var)
    set(_found "")
    set(_said "")
    set(_marker "")
    set(_unread "")
    set(_read "")
    set(_angles "")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E cat "${file}" RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_QUIET)
    if(NOT _rc EQUAL 0)
        list(APPEND _unread "${file} cannot be read")
    else()
        list(APPEND _read "${file}")
        string(REPLACE ";" "," _text "${_text}") # one string, never a list
        string(REPLACE "\r" "" _text "${_text}")
        string(REGEX REPLACE "/\\*([^*]|\\*+[^*/])*\\*+/" " " _text "${_text}") # /* ... */, over lines too
        set(_define "\n[ \t]*#[ \t]*define[ \t]+")
        if("\n${_text}" MATCHES "${_define}(OPENSSL_IS_BORINGSSL|OPENSSL_IS_AWSLC)([ \t]|\n|$)")
            if(CMAKE_MATCH_1 STREQUAL "OPENSSL_IS_BORINGSSL")
                set(_marker "the header is BoringSSL's: ${file} defines OPENSSL_IS_BORINGSSL")
            else()
                set(_marker "the header is AWS-LC's: ${file} defines OPENSSL_IS_AWSLC")
            endif()
        elseif("\n${_text}" MATCHES "${_define}(OPENSSL_VERSION_(NUMBER|STR|MAJOR))[ \t]")
            set(_found "${file}")
            if(NOT depth EQUAL 0) # opensslv.h's own: QB-1213's reading
                set(_hex "[0-9a-fA-F]")
                if("\n${_text}" MATCHES "${_define}OPENSSL_VERSION_NUMBER[ \t]+0[xX](${_hex})(${_hex}${_hex})")
                    math(EXPR _major "0x${CMAKE_MATCH_1}")
                    math(EXPR _minor "0x${CMAKE_MATCH_2}")
                    set(_said "${_major}.${_minor}")
                elseif("\n${_text}" MATCHES "${_define}OPENSSL_VERSION_STR[ \t]+\"([0-9]+\\.[0-9]+)")
                    set(_said "${CMAKE_MATCH_1}")
                elseif("\n${_text}" MATCHES "${_define}OPENSSL_VERSION_MAJOR[ \t]+([0-9]+)")
                    set(_said "${CMAKE_MATCH_1}.0")
                endif()
            endif()
        endif()
        string(REGEX MATCHALL "\n[ \t]*#[ \t]*include[ \t]*<[^>\n]+>" _angled "\n${_text}")
        foreach(_include IN LISTS _angled)
            string(REGEX REPLACE ".*(<[^>]+>)" "\\1" _include "${_include}")
            list(APPEND _angles "${file} includes ${_include}")
        endforeach()
        string(REGEX MATCHALL "\n[ \t]*#[ \t]*include[ \t]*\"[^\"\n]+\"" _includes "\n${_text}")
        get_filename_component(_dir "${file}" DIRECTORY)
        foreach(_include IN LISTS _includes)
            if(NOT "${_found}${_marker}" STREQUAL "")
                break()
            endif()
            string(REGEX REPLACE ".*\"([^\"]+)\"" "\\1" _included "${_include}")
            file(GLOB _there "${_dir}/${_included}")
            if(IS_ABSOLUTE "${_included}")
                list(APPEND _unread "${file} includes ${_included}, an absolute path not followed")
            elseif(depth GREATER_EQUAL 2)
                list(APPEND _unread "${file} includes ${_included}, deeper than the two levels followed")
            elseif(NOT EXISTS "${_dir}/${_included}" AND NOT _there)
                list(APPEND _unread "${file} includes ${_included}, which is not there")
            else()
                math(EXPR _deeper "${depth} + 1")
                get_filename_component(_path "${_dir}/${_included}" ABSOLUTE)
                _qb_openssl_read_version("${_path}" ${_deeper} _sub_found _sub_said _sub_marker _sub_unread _sub_read
                                         _sub_angles)
                list(APPEND _read ${_sub_read})
                list(APPEND _angles ${_sub_angles})
                if(NOT "${_sub_marker}" STREQUAL "")
                    set(_marker "${_sub_marker}")
                elseif(NOT "${_sub_found}" STREQUAL "")
                    set(_found "${_sub_found}")
                    set(_said "${_sub_said}")
                else()
                    list(APPEND _unread ${_sub_unread})
                endif()
            endif()
        endforeach()
    endif()
    if(NOT "${_found}${_marker}" STREQUAL "")
        set(_unread "") # a version, or a marker, found decides, whatever else was not read
    endif()
    foreach(_out found said marker unread read angles)
        set(${${_out}_var} "${_${_out}}" PARENT_SCOPE)
    endforeach()
endfunction()
# _qb_openssl_minimum_remedy(<out_var>): the remedy QB-1213's refusal prints for an OpenSSL older than qb's minimum, the
# command on a line of its own: CMake prints it unwrapped, so copied as printed it is one command.
function(_qb_openssl_minimum_remedy out_var)
    if(WIN32) # FindOpenSSL caches the libraries under other names there: -U OPENSSL_SSL_LIBRARY clears nothing
        string(CONCAT _remedy
               "Point OPENSSL_ROOT_DIR at an OpenSSL ${_QB_OPENSSL_MINIMUM} or later with this one's entries "
               "removed:\n  cmake -U OPENSSL_INCLUDE_DIR -U \"LIB_EAY*\" -U \"SSL_EAY*\" "
               "-DOPENSSL_ROOT_DIR=<it> <build directory>\nFindOpenSSL caches the libraries here as LIB_EAY and "
               "SSL_EAY, or MSVC's LIB_EAY_DEBUG/_RELEASE and SSL_EAY_DEBUG/_RELEASE, which removing "
               "OPENSSL_SSL_LIBRARY does not reach. Or configure without TLS (-DQB_WITH_SSL=OFF)")
    else()
        string(CONCAT _remedy
               "Point OPENSSL_ROOT_DIR at an OpenSSL ${_QB_OPENSSL_MINIMUM} or later with this one's three entries "
               "removed:\n  cmake -U OPENSSL_INCLUDE_DIR -U OPENSSL_SSL_LIBRARY -U OPENSSL_CRYPTO_LIBRARY "
               "-DOPENSSL_ROOT_DIR=<it> <build directory>\nor configure without TLS (-DQB_WITH_SSL=OFF)")
    endif()
    set(${out_var} "${_remedy}" PARENT_SCOPE)
endfunction()
# _qb_ngtcp2_below_floor(<version> <out>): whether libngtcp2 <version> is older than _QB_NGTCP2_FLOOR, for the floor's
# two places above (Huly QB-1284). A development snapshot -- "X.Y.Z-DEV": ngtcp2's main branch carries the release it
# leads to -- is older than that release: VERSION_LESS alone drops the suffix and takes 1.16.0-DEV for 1.16.0, which an
# early snapshot of it is not (it may lack ngtcp2_conn_info's pkt_lost, the floor's reason). Conservative: a late
# snapshot that has it is refused too, since no snapshot says how late it is; no CI image ships one. Any other suffix
# (a distribution's revision, "1.16.0-1") is the release.
function(_qb_ngtcp2_below_floor version out)
    set(_below FALSE)
    if(version VERSION_LESS _QB_NGTCP2_FLOOR)
        set(_below TRUE)
    elseif("${version}" MATCHES "^([0-9]+\\.[0-9]+\\.[0-9]+)-DEV")
        if(CMAKE_MATCH_1 VERSION_EQUAL _QB_NGTCP2_FLOOR)
            set(_below TRUE)
        endif()
    endif()
    set(${out} ${_below} PARENT_SCOPE)
endfunction()
